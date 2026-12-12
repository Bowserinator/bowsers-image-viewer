#include "gpu_image.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "butil/log.hpp"
#include "config.hpp"
#include "processing/vectorscope.hpp"
#include "ui/gl_api.hpp"
#include "ui/gl_program.hpp"
#include "ui/gpu_edits.hpp"
#include "ui/gpu_filters.hpp"
#include "ui/gpu_panorama.hpp"
#include "ui/gpu_scopes.hpp"

namespace biv {

namespace {

namespace g = gl;

constexpr g::GLenum kUNPACK_ROW_LENGTH_ENUM  = 0x0CF2;
constexpr g::GLenum kUNPACK_SKIP_ROWS_ENUM   = 0x0CF3;
constexpr g::GLenum kUNPACK_SKIP_PIXELS_ENUM = 0x0CF4;
constexpr std::uint64_t kRETIRE_FRAMES       = 2;

using g::kFRAGMENT_PRELUDE;
using g::kQUAD_VERTEX_SOURCE;
using g::Program;

constexpr const char* kRESAMPLE_BODY = R"(
uniform sampler2D u_src;
uniform vec2 u_axis;
uniform vec2 u_in_size;
uniform float u_out_len;
uniform float u_premultiply;
uniform float u_finish;

float catmull_rom(float x) {
    x = abs(x);
    if (x < 1.0) return 1.0 + x * x * (1.5 * x - 2.5);
    if (x < 2.0) return 2.0 + x * (x * (2.5 - 0.5 * x) - 4.0);
    return 0.0;
}

void main() {
    float in_len = dot(u_in_size, u_axis);
    float ratio = in_len / u_out_len;
    float stretch = max(ratio, 1.0);
    float out_index = dot(gl_FragCoord.xy, u_axis) - 0.5;
    float center = (out_index + 0.5) * ratio;
    float first = ceil(center - 2.0 * stretch - 0.5);
    vec2 across = gl_FragCoord.xy * (vec2(1.0) - u_axis);

    vec4 sum = vec4(0.0);
    float total = 0.0;
    for (int i = 0; i < MAX_TAPS; ++i) {
        float p = first + float(i);
        float d = (p + 0.5 - center) / stretch;
        if (d > 2.0) break;
        float w = catmull_rom(d);
        float q = clamp(p, 0.0, in_len - 1.0);
        vec4 s = texture2D(u_src, (across + u_axis * (q + 0.5)) / u_in_size);
        s.rgb *= mix(1.0, s.a, u_premultiply);
        sum += s * w;
        total += w;
    }
    sum /= total;
    if (u_finish > 0.5) {
        sum.rgb = sum.a > 0.0 ? sum.rgb / sum.a : vec3(0.0);
        sum = clamp(sum, 0.0, 1.0);
    }
    gl_FragColor = sum;
}
)";

constexpr const char* kTILE_BODY = R"(
uniform sampler2D u_tile;
uniform vec2 u_tile_size;
uniform vec2 u_img_size;
uniform vec4 u_map;
uniform vec2 u_offset;
uniform float u_nearest;
uniform float u_grid;

vec4 fetch(vec2 index) {
    return texture2D(u_tile, (mod(index, u_tile_size) + 0.5) / u_tile_size);
}

void main() {
    vec2 u = vec2(dot(u_map.xy, gl_FragCoord.xy), dot(u_map.zw, gl_FragCoord.xy)) + u_offset;
    vec2 w = u - u_img_size * floor(u / u_img_size);
    vec2 t = w * (u_tile_size / u_img_size);
    vec4 c;
    if (u_nearest > 0.5) {
        c = fetch(floor(t));
    } else {
        vec2 q = t - 0.5;
        vec2 i = floor(q);
        vec2 f = q - i;
        c = mix(mix(fetch(i), fetch(i + vec2(1.0, 0.0)), f.x),
                mix(fetch(i + vec2(0.0, 1.0)), fetch(i + vec2(1.0, 1.0)), f.x), f.y);
    }
    if (u_grid > 0.0) {
        vec2 fr = w - floor(w);
        float line = max(1.0 - step(u_grid, fr.x), 1.0 - step(u_grid, fr.y));
        float ga = 0.541 * line;
        float oa = ga + c.a * (1.0 - ga);
        vec3 oc = oa > 0.0 ? (vec3(0.502) * ga + c.rgb * c.a * (1.0 - ga)) / oa : vec3(0.0);
        c = vec4(oc, oa);
    }
    gl_FragColor = c;
}
)";

std::string framebuffer_status_name(g::GLenum status) {
    switch (status) {
        case 0x8CD6: return "incomplete attachment";
        case 0x8CD7: return "missing attachment";
        case 0x8CD9: return "incomplete dimensions";
        case 0x8CDD: return "unsupported format";
        default: return std::format("status 0x{:X}", status);
    }
}

struct Tex {
    g::GLuint id    = 0;
    int w           = 0;
    int h           = 0;
    bool half       = false;
    g::GLint filter = 0;
};

struct TileKey {
    g::GLuint tile_id     = 0;
    std::uint64_t content = 0;
    int w                 = 0;
    int h                 = 0;
    std::array<double, 4> a{};
    std::array<double, 2> b{};
    bool nearest     = false;
    bool grid        = false;
    double thickness = 0.0;

    bool operator==(const TileKey&) const = default;
};

struct FilterKey {
    std::uint64_t content = 0;
    int w                 = 0;
    int h                 = 0;

    bool operator==(const FilterKey&) const = default;
};

struct EditBaseKey {
    std::uint64_t src_gen     = 0;
    std::uint64_t actions_gen = 0;

    bool operator==(const EditBaseKey&) const = default;
};

struct EditPreviewKey {
    std::uint64_t base_tex_gen = 0;
    std::uint64_t preview_gen  = 0;

    bool operator==(const EditPreviewKey&) const = default;
};

bool has_non_identity(const std::vector<edit::EditAction>& actions) noexcept {
    return std::any_of(actions.begin(), actions.end(),
        [](const edit::EditAction& a) { return !edit::is_identity(a); });
}

struct FxKey {
    std::uint64_t src  = 0;
    channel::Mode mode = channel::Mode::RGB;
    bool heatmap       = false;
    channel::Params params;

    bool operator==(const FxKey&) const = default;
};

struct PanoKey {
    std::uint64_t base_gen = 0;
    int w                  = 0;
    int h                  = 0;
    PanoramaCamera cam;

    bool operator==(const PanoKey&) const = default;
};

struct Published {
    g::GLuint id = 0;
    int w        = 0;
    int h        = 0;

    bool operator==(const Published&) const = default;
};

struct PaneSlot {
    std::shared_ptr<const colors::RgbaBuffer> source;
    bool source_dirty         = false;
    std::uint64_t src_gen          = 0;
    std::uint64_t edit_actions_gen = 0;
    std::uint64_t edit_preview_gen = 0;
    std::uint64_t edit_base_gen    = 0;
    std::uint64_t edited_gen       = 0;
    std::uint64_t base_gen         = 0;
    std::uint64_t content_gen      = 0;

    std::vector<edit::EditAction> edit_actions;
    std::optional<edit::EditAction> edit_preview;

    channel::Mode mode = channel::Mode::RGB;
    bool heatmap       = false;
    channel::Params params;
    GpuImageView::Scope scope = GpuImageView::Scope::None;

    EditBaseKey edit_base_key;
    EditPreviewKey edit_preview_key;
    FxKey fx_key;
    FilterKey filter_key;
    TileKey tile_key;
    PanoKey pano_key;

    bool scope_stale            = false;
    std::uint64_t scope_gen     = 0;
    std::array<Tex, 2> scope_plot{};
    std::size_t scope_plot_next = 0;

    PanoramaCamera pano_cam;
    std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> pending_edit_base_read;
    std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> pending_edited_read;
    std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> pending_read;

    Tex src;
    Tex edit_base;
    Tex edited;
    Tex fx;
    Tex mid;
    Tex filtered;
    Tex tiled;
    Tex pano;

    Published pub_image;
    Published pub_tiled;
    Published pub_pano;
};

}  // namespace

struct GpuImageView::Impl {
    g::Api gl;
    Hooks hooks;
    slint::Window* window = nullptr;
    bool ready            = false;
    bool failed           = false;
    std::optional<CpuFallbackReason> failure;

    bool es2                 = false;
    bool vaos                = false;
    bool half_targets        = false;
    bool half_targets_probed = false;
    int max_texture          = 0;

    Program resample;
    Program tile;
    g::GLint attrib_resample = 0;
    g::GLint attrib_tile     = 0;
    g::GLuint vbo            = 0;
    g::GLuint vao            = 0;
    g::GLuint fbo            = 0;

    bool tile_attempted          = false;
    bool tile_origin_logged      = false;
    bool warned_output_clamp     = false;
    bool warned_panorama_failure = false;
    bool tile_ready              = false;

    GpuEdits edits;
    bool edits_attempted = false;
    bool edits_ready     = false;
    bool edits_failed    = false;

    GpuFilters filters;
    bool filters_attempted  = false;
    bool filters_ready      = false;
    bool warned_unsupported = false;

    GpuScopes scopes;
    bool scopes_attempted = false;
    bool scopes_ready     = false;

    GpuPanorama panorama;
    bool panorama_attempted = false;
    bool panorama_ready     = false;

    std::unordered_map<int, PaneSlot> panes;
    std::vector<int> pending_remove;
    std::vector<std::pair<g::GLuint, std::uint64_t>> retired;
    std::uint64_t frame_no = 0;

    class StateGuard {
    public:
        StateGuard(Impl& impl, g::GLint attrib, g::GLint attrib2 = -1) : m_impl(impl) {
            m_attribs[0].index = attrib;
            m_attribs[1].index = attrib2;
            auto& gl = impl.gl;
            gl.GetIntegerv(g::kCURRENT_PROGRAM, &m_program);
            gl.GetIntegerv(g::kARRAY_BUFFER_BINDING, &m_array_buffer);
            gl.GetIntegerv(g::kFRAMEBUFFER_BINDING, &m_framebuffer);
            gl.GetIntegerv(g::kVIEWPORT, m_viewport.data());
            gl.GetIntegerv(g::kACTIVE_TEXTURE, &m_active_texture);
            gl.ActiveTexture(g::kTEXTURE0);
            gl.GetIntegerv(g::kTEXTURE_BINDING_2D, &m_texture);
            gl.GetIntegerv(g::kUNPACK_ALIGNMENT, &m_alignment);
            gl.PixelStorei(g::kUNPACK_ALIGNMENT, 1);
            if (!impl.es2) {
                gl.GetIntegerv(kUNPACK_ROW_LENGTH_ENUM, &m_row_length);
                gl.GetIntegerv(kUNPACK_SKIP_ROWS_ENUM, &m_skip_rows);
                gl.GetIntegerv(kUNPACK_SKIP_PIXELS_ENUM, &m_skip_pixels);
                gl.PixelStorei(kUNPACK_ROW_LENGTH_ENUM, 0);
                gl.PixelStorei(kUNPACK_SKIP_ROWS_ENUM, 0);
                gl.PixelStorei(kUNPACK_SKIP_PIXELS_ENUM, 0);
            }
            if (impl.vaos) {
                gl.GetIntegerv(g::kVERTEX_ARRAY_BINDING, &m_vao);
                gl.BindVertexArray(impl.vao);
            }
            for (auto& a : m_attribs)
                save(a);
            for (std::size_t i = 0; i < kCAPS.size(); ++i)
                m_caps[i] = gl.IsEnabled(kCAPS[i]);
            gl.GetBooleanv(g::kCOLOR_WRITEMASK, m_mask.data());
            for (const auto cap : kCAPS)
                gl.Disable(cap);
            gl.ColorMask(g::kTRUE, g::kTRUE, g::kTRUE, g::kTRUE);
        }

        ~StateGuard() {
            auto& gl = m_impl.gl;
            for (std::size_t i = 0; i < kCAPS.size(); ++i)
                m_caps[i] ? gl.Enable(kCAPS[i]) : gl.Disable(kCAPS[i]);
            gl.ColorMask(m_mask[0], m_mask[1], m_mask[2], m_mask[3]);
            for (const auto& a : m_attribs)
                restore(a);
            if (m_impl.vaos)
                gl.BindVertexArray(static_cast<g::GLuint>(m_vao));
            if (!m_impl.es2) {
                gl.PixelStorei(kUNPACK_ROW_LENGTH_ENUM, m_row_length);
                gl.PixelStorei(kUNPACK_SKIP_ROWS_ENUM, m_skip_rows);
                gl.PixelStorei(kUNPACK_SKIP_PIXELS_ENUM, m_skip_pixels);
            }
            gl.PixelStorei(g::kUNPACK_ALIGNMENT, m_alignment);
            gl.BindTexture(g::kTEXTURE_2D, static_cast<g::GLuint>(m_texture));
            gl.ActiveTexture(static_cast<g::GLenum>(m_active_texture));
            gl.BindBuffer(g::kARRAY_BUFFER, static_cast<g::GLuint>(m_array_buffer));
            gl.BindFramebuffer(g::kFRAMEBUFFER, static_cast<g::GLuint>(m_framebuffer));
            gl.Viewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);
            gl.UseProgram(static_cast<g::GLuint>(m_program));
        }

        StateGuard(const StateGuard&)            = delete;
        StateGuard& operator=(const StateGuard&) = delete;

    private:
        struct Attrib {
            g::GLint index      = -1;
            g::GLint enabled    = 0;
            g::GLint size       = 4;
            g::GLint type       = static_cast<g::GLint>(g::kFLOAT);
            g::GLint normalized = 0;
            g::GLint stride     = 0;
            g::GLint buffer     = 0;
            void* pointer       = nullptr;
        };

        void save(Attrib& a) {
            if (a.index < 0)
                return;
            auto& gl         = m_impl.gl;
            const auto index = static_cast<g::GLuint>(a.index);
            gl.GetVertexAttribiv(index, g::kVERTEX_ATTRIB_ARRAY_ENABLED, &a.enabled);
            if (m_impl.vaos)
                return;
            gl.GetVertexAttribiv(index, g::kVERTEX_ATTRIB_ARRAY_SIZE, &a.size);
            gl.GetVertexAttribiv(index, g::kVERTEX_ATTRIB_ARRAY_TYPE, &a.type);
            gl.GetVertexAttribiv(index, g::kVERTEX_ATTRIB_ARRAY_NORMALIZED, &a.normalized);
            gl.GetVertexAttribiv(index, g::kVERTEX_ATTRIB_ARRAY_STRIDE, &a.stride);
            gl.GetVertexAttribiv(index, g::kVERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &a.buffer);
            gl.GetVertexAttribPointerv(index, g::kVERTEX_ATTRIB_ARRAY_POINTER, &a.pointer);
        }

        void restore(const Attrib& a) {
            if (a.index < 0)
                return;
            auto& gl         = m_impl.gl;
            const auto index = static_cast<g::GLuint>(a.index);
            if (!m_impl.vaos) {
                gl.BindBuffer(g::kARRAY_BUFFER, static_cast<g::GLuint>(a.buffer));
                gl.VertexAttribPointer(index, a.size, static_cast<g::GLenum>(a.type),
                    static_cast<g::GLboolean>(a.normalized), a.stride, a.pointer);
            }
            if (!a.enabled)
                gl.DisableVertexAttribArray(index);
        }

        static constexpr std::array<g::GLenum, 5> kCAPS{
            g::kBLEND, g::kSCISSOR_TEST, g::kDEPTH_TEST, g::kSTENCIL_TEST, g::kCULL_FACE};

        Impl& m_impl;
        std::array<Attrib, 2> m_attribs;
        g::GLint m_program = 0, m_array_buffer = 0, m_framebuffer = 0, m_active_texture = 0, m_texture = 0;
        g::GLint m_alignment = 4, m_row_length = 0, m_skip_rows = 0, m_skip_pixels = 0, m_vao = 0;
        std::array<g::GLint, 4> m_viewport{};
        std::array<g::GLboolean, 5> m_caps{};
        std::array<g::GLboolean, 4> m_mask{};
    };

    void drain_errors() {
        for (int i = 0; i < 8 && gl.GetError() != g::kNO_ERROR; ++i) {
        }
    }

    [[nodiscard]] bool had_error() {
        bool any = false;
        for (int i = 0; i < 8 && gl.GetError() != g::kNO_ERROR; ++i)
            any = true;
        return any;
    }

    void fail(CpuFallbackReason reason, std::string_view why) {
        butil::log.warn("GPU image path unavailable, using CPU path: {}", why);
        failed  = true;
        failure = reason;
        ready   = false;
        if (hooks.cpu_fallback)
            hooks.cpu_fallback(reason);
        if (hooks.availability)
            hooks.availability(false);
        for (auto& [pid, slot] : panes) {
            clear_pending_reads(slot);
            if (slot.source && hooks.rejected)
                hooks.rejected(pid, std::exchange(slot.source, nullptr));
            if (slot.scope != Scope::None && hooks.scope_unavailable)
                hooks.scope_unavailable(pid);
            slot.scope = Scope::None;
        }
    }

    bool compile(const std::string& vs, const std::string& fs, const std::vector<const char*>& uniform_names,
        Program& out, g::GLint& attrib) {
        return g::compile_program(gl, vs, fs, uniform_names, out, attrib);
    }

    [[nodiscard]] bool probe_half_targets() {
        if (es2 || !vaos)
            return false;
        drain_errors();
        Tex probe;
        if (!allocate(probe, 4, 4, true, nullptr, false))
            return false;
        gl.BindFramebuffer(g::kFRAMEBUFFER, fbo);
        gl.FramebufferTexture2D(g::kFRAMEBUFFER, g::kCOLOR_ATTACHMENT0, g::kTEXTURE_2D, probe.id, 0);
        const bool ok = gl.CheckFramebufferStatus(g::kFRAMEBUFFER) == g::kFRAMEBUFFER_COMPLETE && !had_error();
        gl.FramebufferTexture2D(g::kFRAMEBUFFER, g::kCOLOR_ATTACHMENT0, g::kTEXTURE_2D, 0, 0);
        destroy(probe);
        return ok;
    }

    void setup() {
        if (failed || ready)
            return;
        if (!g::load(gl))
            return fail(CpuFallbackReason::MissingEntryPoints, "OpenGL entry points missing");

        const auto* version_raw        = gl.GetString(g::kVERSION);
        const std::string_view version = version_raw ? reinterpret_cast<const char*>(version_raw) : "";
        es2                            = version.starts_with("OpenGL ES 2.");
        const auto digit               = version.find_first_of("0123456789");
        const int major                = digit == std::string_view::npos ? 0 : version[digit] - '0';
        vaos                           = !es2 && major >= 3 && gl.has_vertex_arrays();
        butil::log.info("OpenGL context: {}", version);
        if (version.starts_with("OpenGL ES"))
            butil::log.warn("OpenGL ES context: fragment shaders may use mediump float precision, which can "
                            "distort tiling and resampling coordinates on large images");
        butil::log.debug("GPU textures are freed {} frames after they are replaced", kRETIRE_FRAMES);

        g::GLint max_tex = 0;
        gl.GetIntegerv(g::kMAX_TEXTURE_SIZE, &max_tex);
        max_texture = max_tex;

        const std::string defs        = "const int MAX_TAPS = " + std::to_string(kGPU_FILTER_MAX_TAPS) + ";\n";
        const std::string resample_fs = std::string(kFRAGMENT_PRELUDE) + defs + kRESAMPLE_BODY;
        {
            const StateGuard guard(*this, -1);
            if (!compile(kQUAD_VERTEX_SOURCE, resample_fs,
                    {"u_src", "u_axis", "u_in_size", "u_out_len", "u_premultiply", "u_finish"}, resample,
                    attrib_resample))
                return fail(CpuFallbackReason::ShaderBuildFailed, "shader build failed");

            if (vaos) {
                gl.GenVertexArrays(1, &vao);
                gl.BindVertexArray(vao);
            }
            constexpr std::array<float, 8> kQUAD{-1.f, -1.f, 1.f, -1.f, -1.f, 1.f, 1.f, 1.f};
            gl.GenBuffers(1, &vbo);
            gl.BindBuffer(g::kARRAY_BUFFER, vbo);
            gl.BufferData(g::kARRAY_BUFFER, sizeof(kQUAD), kQUAD.data(), g::kSTATIC_DRAW);
            gl.GenFramebuffers(1, &fbo);
        }

        ready = true;
        if (hooks.availability)
            hooks.availability(true);
        if (window)
            window->request_redraw();
    }

    void clear_pending_reads(PaneSlot& slot) {
        if (slot.pending_edit_base_read)
            std::exchange(slot.pending_edit_base_read, nullptr)(nullptr);
        if (slot.pending_edited_read)
            std::exchange(slot.pending_edited_read, nullptr)(nullptr);
        if (slot.pending_read)
            std::exchange(slot.pending_read, nullptr)(nullptr);
    }

    void teardown_slot_textures(PaneSlot& slot, bool immediate) {
        for (Tex* t : {&slot.src, &slot.edit_base, &slot.edited, &slot.fx, &slot.mid, &slot.filtered, &slot.tiled,
                 &slot.pano, &slot.scope_plot[0], &slot.scope_plot[1]}) {
            if (immediate)
                destroy(*t);
            else
                retire(*t);
        }
    }

    void teardown() {
        if (ready) {
            edits.teardown();
            filters.teardown();
            scopes.teardown();
            panorama.teardown();
            for (auto& [pid, slot] : panes) {
                (void)pid;
                clear_pending_reads(slot);
                teardown_slot_textures(slot, true);
                slot.pub_image        = {};
                slot.pub_tiled        = {};
                slot.pub_pano         = {};
                slot.edit_base_key    = {};
                slot.edit_preview_key = {};
                slot.fx_key           = {};
                slot.filter_key       = {};
                slot.tile_key         = {};
                slot.pano_key         = {};
                if (slot.source)
                    slot.source_dirty = true;
                slot.scope_stale = true;
            }
            for (const auto& [id, frame] : retired) {
                (void)frame;
                gl.DeleteTextures(1, &id);
            }
            retired.clear();
            if (resample.id)
                gl.DeleteProgram(resample.id);
            if (tile.id)
                gl.DeleteProgram(tile.id);
            if (fbo)
                gl.DeleteFramebuffers(1, &fbo);
            if (vbo)
                gl.DeleteBuffers(1, &vbo);
            if (vao)
                gl.DeleteVertexArrays(1, &vao);
        }
        resample            = {};
        tile                = {};
        fbo                 = 0;
        vbo                 = 0;
        vao                 = 0;
        tile_attempted      = false;
        tile_ready          = false;
        edits_attempted     = false;
        edits_ready         = false;
        filters_attempted   = false;
        filters_ready       = false;
        scopes_attempted    = false;
        scopes_ready        = false;
        panorama_attempted  = false;
        panorama_ready      = false;
        half_targets_probed = false;
        half_targets        = false;
        ready               = false;
    }

    void destroy(Tex& t) {
        if (t.id)
            gl.DeleteTextures(1, &t.id);
        t = {};
    }

    void retire(Tex& t) {
        if (t.id)
            retired.emplace_back(t.id, frame_no);
        t = {};
    }

    void free_retired() {
        std::erase_if(retired, [&](const auto& entry) {
            if (frame_no < entry.second + kRETIRE_FRAMES)
                return false;
            gl.DeleteTextures(1, &entry.first);
            return true;
        });
    }

    bool allocate(Tex& t, int w, int h, bool half, const void* data, bool retire_old = true) {
        if (t.id && (t.w != w || t.h != h || t.half != half)) {
            if (retire_old)
                retire(t);
            else
                destroy(t);
        }
        bool created = false;
        if (!t.id) {
            created = true;
            gl.GenTextures(1, &t.id);
            t.w      = w;
            t.h      = h;
            t.half   = half;
            t.filter = 0;
        }
        gl.BindTexture(g::kTEXTURE_2D, t.id);
        if (t.filter != static_cast<g::GLint>(g::kNEAREST)) {
            gl.TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MIN_FILTER, g::kNEAREST);
            gl.TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MAG_FILTER, g::kNEAREST);
            gl.TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_WRAP_S, g::kCLAMP_TO_EDGE);
            gl.TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_WRAP_T, g::kCLAMP_TO_EDGE);
            t.filter = static_cast<g::GLint>(g::kNEAREST);
        }
        if (created || data) {
            drain_errors();
            gl.TexImage2D(g::kTEXTURE_2D, 0,
                half ? static_cast<g::GLint>(g::kRGBA16F) : static_cast<g::GLint>(g::kRGBA), w, h, 0, g::kRGBA,
                half ? g::kHALF_FLOAT : g::kUNSIGNED_BYTE, data);
            if (had_error()) {
                butil::log.warn("GPU texture allocation failed ({}x{}{})", w, h, half ? ", half float" : "");
                destroy(t);
                return false;
            }
        }
        return true;
    }

    void set_filter(Tex& t, g::GLenum filter) {
        if (t.filter == static_cast<g::GLint>(filter))
            return;
        gl.BindTexture(g::kTEXTURE_2D, t.id);
        gl.TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MIN_FILTER, filter);
        gl.TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MAG_FILTER, filter);
        t.filter = static_cast<g::GLint>(filter);
    }

    bool begin_pass(const Tex& target, const Program& program, g::GLint attrib) {
        drain_errors();
        gl.BindFramebuffer(g::kFRAMEBUFFER, fbo);
        gl.FramebufferTexture2D(g::kFRAMEBUFFER, g::kCOLOR_ATTACHMENT0, g::kTEXTURE_2D, target.id, 0);
        if (const auto status = gl.CheckFramebufferStatus(g::kFRAMEBUFFER); status != g::kFRAMEBUFFER_COMPLETE) {
            butil::log.warn("GPU render target incomplete ({}x{}, {})", target.w, target.h, framebuffer_status_name(status));
            return false;
        }
        gl.Viewport(0, 0, target.w, target.h);
        gl.UseProgram(program.id);
        gl.BindBuffer(g::kARRAY_BUFFER, vbo);
        gl.EnableVertexAttribArray(static_cast<g::GLuint>(attrib));
        gl.VertexAttribPointer(static_cast<g::GLuint>(attrib), 2, g::kFLOAT, g::kFALSE, 0, nullptr);
        return true;
    }

    void draw_quad() { gl.DrawArrays(g::kTRIANGLE_STRIP, 0, 4); }

    [[nodiscard]] bool end_pass(const char* what) {
        if (!had_error())
            return true;
        butil::log.warn("GPU {} pass reported an OpenGL error", what);
        return false;
    }

    bool resample_pass(const Tex& from, const Tex& to, bool horizontal, bool first) {
        if (!begin_pass(to, resample, attrib_resample))
            return false;
        gl.BindTexture(g::kTEXTURE_2D, from.id);
        gl.Uniform1i(resample.at("u_src"), 0);
        gl.Uniform2f(resample.at("u_axis"), horizontal ? 1.f : 0.f, horizontal ? 0.f : 1.f);
        gl.Uniform2f(resample.at("u_in_size"), static_cast<float>(from.w), static_cast<float>(from.h));
        gl.Uniform1f(resample.at("u_out_len"), static_cast<float>(horizontal ? to.w : to.h));
        gl.Uniform1f(resample.at("u_premultiply"), first ? 1.f : 0.f);
        gl.Uniform1f(resample.at("u_finish"), first ? 0.f : 1.f);
        draw_quad();
        return end_pass("resample");
    }

    bool ensure_half_targets() {
        if (!half_targets_probed) {
            half_targets_probed = true;
            half_targets        = probe_half_targets();
        }
        return half_targets;
    }

    bool ensure_tile() {
        if (!tile_attempted) {
            tile_attempted       = true;
            const std::string fs = std::string(kFRAGMENT_PRELUDE) + kTILE_BODY;
            tile_ready           = compile(kQUAD_VERTEX_SOURCE, fs,
                {"u_tile", "u_tile_size", "u_img_size", "u_map", "u_offset", "u_nearest", "u_grid"}, tile, attrib_tile);
            if (!tile_ready)
                butil::log.warn("GPU tiled view unavailable: tile shader failed to build, it will not be retried");
        }
        return tile_ready;
    }

    bool ensure_edits() {
        if (edits_failed)
            return false;
        if (!edits_attempted) {
            edits_attempted = true;
            edits_ready     = edits.setup({&gl, fbo, vbo, attrib_resample});
            if (!edits_ready) {
                edits.teardown();
                butil::log.warn("GPU image edits unavailable; using CPU path");
            }
        }
        return edits_ready;
    }

    bool ensure_filters() {
        if (!filters_attempted) {
            filters_attempted = true;
            (void)ensure_half_targets();
            filters_ready = filters.setup({&gl, fbo, vbo, half_targets, attrib_resample});
            if (!filters_ready) {
                filters.teardown();
                butil::log.warn("GPU analysis views unavailable; images are shown unmodified");
            }
        }
        return filters_ready;
    }

    bool ensure_scopes() {
        if (!scopes_attempted) {
            scopes_attempted = true;
            scopes_ready     = scopes.setup({&gl, fbo, vbo});
        }
        return scopes_ready;
    }

    bool ensure_panorama() {
        if (!panorama_attempted) {
            panorama_attempted = true;
            panorama_ready     = panorama.setup({&gl, fbo, vbo, attrib_resample});
            if (!panorama_ready) {
                panorama.teardown();
                butil::log.warn("GPU panorama shader unavailable");
            }
        }
        return panorama_ready;
    }

    static slint::Image to_image(const Tex& t) {
        return slint::Image::create_from_borrowed_gl_2d_rgba_texture(
            t.id, slint::Size<std::uint32_t>{static_cast<std::uint32_t>(t.w), static_cast<std::uint32_t>(t.h)});
    }

    static bool edits_active(const PaneSlot& slot) noexcept {
        return has_non_identity(slot.edit_actions) || (slot.edit_preview && !edit::is_identity(*slot.edit_preview));
    }

    static bool effect_active(const PaneSlot& slot) { return slot.mode != channel::Mode::RGB || slot.heatmap; }

    void release_derived(PaneSlot& slot) {
        retire(slot.edit_base);
        retire(slot.edited);
        slot.edit_base_key    = {};
        slot.edit_preview_key = {};
        retire(slot.fx);
        slot.fx_key = {};
        retire(slot.mid);
        retire(slot.filtered);
        retire(slot.tiled);
        retire(slot.pano);
        slot.filter_key = {};
        slot.tile_key   = {};
        slot.pano_key   = {};
    }

    void reject_source(int pid, PaneSlot& slot, std::string_view reason) {
        clear_pending_reads(slot);
        auto rejected = std::exchange(slot.source, nullptr);
        if (rejected)
            butil::log.warn("GPU path rejected a {}x{} image: {} (texture limit {}){}", rejected->width, rejected->height,
                reason, max_texture,
                slot.tiled.id ? "; its tiled texture is dropped and the UI tiled image is not cleared" : "");
        release_derived(slot);
        retire(slot.src);
        slot.pub_image = {};
        slot.pub_tiled = {};
        slot.pub_pano  = {};
        if (rejected && hooks.rejected)
            hooks.rejected(pid, std::move(rejected));
        if (slot.scope != Scope::None && hooks.scope_unavailable)
            hooks.scope_unavailable(pid);
    }

    void upload_source(int pid, PaneSlot& slot) {
        slot.source_dirty = false;
        if (!slot.source) {
            release_derived(slot);
            retire(slot.src);
            return;
        }
        if (!slot.source->valid())
            return reject_source(pid, slot, "invalid image data");
        if (slot.source->width > max_texture || slot.source->height > max_texture)
            return reject_source(pid, slot, "larger than one GPU texture, images are never split across textures");
        if (!allocate(slot.src, slot.source->width, slot.source->height, false, slot.source->pixels.data()))
            return reject_source(pid, slot, "texture upload failed");
        ++slot.src_gen;
        ++slot.edit_base_gen;
        ++slot.edited_gen;
        ++slot.base_gen;
        ++slot.content_gen;
        slot.edit_base_key    = {};
        slot.edit_preview_key = {};
        slot.fx_key           = {};
        slot.filter_key       = {};
        slot.tile_key         = {};
        slot.pano_key         = {};
        slot.pub_tiled        = {};
    }

    std::shared_ptr<colors::RgbaBuffer> read_texture(const Tex& tex) {
        if (!tex.id || tex.w <= 0 || tex.h <= 0)
            return nullptr;
        auto buf    = std::make_shared<colors::RgbaBuffer>();
        buf->width  = tex.w;
        buf->height = tex.h;
        buf->pixels.resize(buf->pixel_count() * kBYTES_PER_PIXEL);
        gl.BindFramebuffer(g::kFRAMEBUFFER, fbo);
        gl.FramebufferTexture2D(g::kFRAMEBUFFER, g::kCOLOR_ATTACHMENT0, g::kTEXTURE_2D, tex.id, 0);
        if (gl.CheckFramebufferStatus(g::kFRAMEBUFFER) != g::kFRAMEBUFFER_COMPLETE)
            return nullptr;
        gl.PixelStorei(g::kPACK_ALIGNMENT, 1);
        gl.ReadPixels(0, 0, tex.w, tex.h, g::kRGBA, g::kUNSIGNED_BYTE, buf->pixels.data());
        gl.PixelStorei(g::kPACK_ALIGNMENT, 4);
        if (had_error())
            return nullptr;
        return buf;
    }

    void answer_read(std::function<void(std::shared_ptr<const colors::RgbaBuffer>)>& pending, const Tex* tex) {
        if (!pending)
            return;
        auto done = std::exchange(pending, nullptr);
        done(tex ? read_texture(*tex) : nullptr);
    }

    void update_scope(int pid, PaneSlot& slot, Tex& source_tex) {
        if (slot.scope == Scope::None || !source_tex.id)
            return;
        if (!ensure_scopes()) {
            if (hooks.scope_unavailable)
                hooks.scope_unavailable(pid);
            return;
        }
        if (!slot.scope_stale && slot.scope_gen == slot.edited_gen)
            return;
        set_filter(source_tex, g::kNEAREST);
        bool ok = false;
        if (slot.scope == Scope::Histogram) {
            channel::HistogramCounts counts{};
            ok = scopes.histogram(source_tex.id, source_tex.w, source_tex.h, counts);
            if (ok && hooks.show_histogram)
                hooks.show_histogram(pid, counts);
        } else {
            Tex& plot = slot.scope_plot[slot.scope_plot_next];
            ok        = allocate(plot, channel::kVECTORSCOPE_SIZE, channel::kVECTORSCOPE_SIZE, false, nullptr) &&
                scopes.vectorscope(source_tex.id, source_tex.w, source_tex.h, plot.id);
            if (ok) {
                slot.scope_plot_next ^= 1;
                if (hooks.show_vectorscope)
                    hooks.show_vectorscope(pid, to_image(plot));
            }
        }
        if (!ok) {
            if (hooks.scope_unavailable)
                hooks.scope_unavailable(pid);
            return;
        }
        slot.scope_gen   = slot.edited_gen;
        slot.scope_stale = false;
    }

    bool render_filtered(PaneSlot& slot, Tex& from, int w, int h) {
        (void)ensure_half_targets();
        if (!allocate(slot.mid, w, from.h, half_targets, nullptr) || !allocate(slot.filtered, w, h, false, nullptr))
            return false;
        set_filter(from, g::kNEAREST);
        set_filter(slot.mid, g::kNEAREST);
        return resample_pass(from, slot.mid, true, true) && resample_pass(slot.mid, slot.filtered, false, false);
    }

    int output_extent(float view, float ratio, const char* what) {
        const int wanted = static_cast<int>(std::lround(view * ratio));
        const int limit  = std::max(max_texture, 1);
        if (wanted > limit && !warned_output_clamp) {
            warned_output_clamp = true;
            butil::log.warn("GPU {} output of {} px exceeds the texture limit of {}; it is stretched to the view", what,
                wanted, limit);
        }
        return std::clamp(wanted, 1, limit);
    }

    bool render_tiled(PaneSlot& slot, Tex& tile_tex, const view::ViewInputs& in, int out_w, int out_h) {
        const auto map = view::screen_to_image(in);
        const auto s   = view::draw_scale(in);
        TileKey key;
        key.tile_id   = tile_tex.id;
        key.content   = slot.content_gen;
        key.w         = out_w;
        key.h         = out_h;
        key.a         = map.a;
        key.b         = map.b;
        key.nearest   = in.nearest;
        key.grid      = in.grid;
        key.thickness = s > 0.0 ? std::min(1.0, 1.0 / s) : 0.0;
        if (slot.tiled.id && slot.tiled.w == out_w && slot.tiled.h == out_h && key == slot.tile_key)
            return true;

        slot.tile_key = {};
        if (!tile_origin_logged) {
            tile_origin_logged = true;
            butil::log.info("tiled view: shader maps gl_FragCoord (bottom-left origin) through screen_to_image, "
                            "whose view space is documented as top-left origin; verify the vertical orientation. "
                            "Tile mode also skips the image shadow and pixel grid overlay, and hover mapping "
                            "is disabled in fit mode");
        }
        butil::log.debug("tiled view: out {}x{} view {}x{} ratio {} image {}x{} map [{:.4f} {:.4f} {:.4f} {:.4f}] "
                         "offset [{:.2f} {:.2f}]",
            out_w, out_h, in.view_w, in.view_h, in.pixel_ratio, in.image_w, in.image_h, map.a[0], map.a[1], map.a[2],
            map.a[3], map.b[0], map.b[1]);
        if (!ensure_tile() || !allocate(slot.tiled, out_w, out_h, false, nullptr))
            return false;
        set_filter(tile_tex, g::kNEAREST);
        if (!begin_pass(slot.tiled, tile, attrib_tile))
            return false;
        gl.BindTexture(g::kTEXTURE_2D, tile_tex.id);
        gl.Uniform1i(tile.at("u_tile"), 0);
        gl.Uniform2f(tile.at("u_tile_size"), static_cast<float>(tile_tex.w), static_cast<float>(tile_tex.h));
        gl.Uniform2f(tile.at("u_img_size"), static_cast<float>(in.image_w), static_cast<float>(in.image_h));
        gl.Uniform4f(tile.at("u_map"), static_cast<float>(map.a[0]), static_cast<float>(map.a[1]),
            static_cast<float>(map.a[2]), static_cast<float>(map.a[3]));
        gl.Uniform2f(tile.at("u_offset"), static_cast<float>(map.b[0]), static_cast<float>(map.b[1]));
        gl.Uniform1f(tile.at("u_nearest"), in.nearest ? 1.f : 0.f);
        gl.Uniform1f(tile.at("u_grid"), in.grid ? static_cast<float>(key.thickness) : 0.f);
        draw_quad();
        if (!end_pass("tile"))
            return false;
        slot.tile_key = key;
        return true;
    }

    void render_pane(int pid, PaneSlot& slot) {
        if (slot.source_dirty)
            upload_source(pid, slot);
        if (!slot.src.id) {
            clear_pending_reads(slot);
            return;
        }

        const bool has_actions = has_non_identity(slot.edit_actions);
        const bool has_preview = slot.edit_preview && !edit::is_identity(*slot.edit_preview);
        const bool any_edits   = has_actions || has_preview;
        bool edits_ok          = true;

        Tex* edit_base_tex = &slot.src;
        if (has_actions && !edits_failed) {
            const EditBaseKey bkey{slot.src_gen, slot.edit_actions_gen};
            if (!slot.edit_base.id || bkey != slot.edit_base_key) {
                auto [bw, bh] = edit::edited_dimensions(slot.src.w, slot.src.h, slot.edit_actions);
                if (bw > 0 && bh > 0 && bw <= max_texture && bh <= max_texture && ensure_edits() &&
                    allocate(slot.edit_base, bw, bh, false, nullptr) &&
                    edits.render_stack(slot.src.id, slot.src.w, slot.src.h, slot.edit_actions, std::nullopt,
                        slot.edit_base.id, bw, bh)) {
                    slot.edit_base_key = bkey;
                } else {
                    edits_ok = false;
                    retire(slot.edit_base);
                    slot.edit_base_key = {};
                }
                ++slot.edit_base_gen;
                ++slot.edited_gen;
                ++slot.base_gen;
                ++slot.content_gen;
            }
            if (slot.edit_base.id)
                edit_base_tex = &slot.edit_base;
        } else if (slot.edit_base.id) {
            retire(slot.edit_base);
            slot.edit_base_key = {};
            ++slot.edit_base_gen;
            ++slot.edited_gen;
            ++slot.base_gen;
            ++slot.content_gen;
        }

        Tex* edited_tex = edit_base_tex;
        if (edits_ok && !edits_failed && has_preview) {
            const EditPreviewKey pkey{slot.edit_base_gen, slot.edit_preview_gen};
            if (!slot.edited.id || pkey != slot.edit_preview_key) {
                auto [ew, eh] = edit::edited_dimensions(edit_base_tex->w, edit_base_tex->h, {}, slot.edit_preview);
                if (ew > 0 && eh > 0 && ew <= max_texture && eh <= max_texture && ensure_edits() &&
                    allocate(slot.edited, ew, eh, false, nullptr) &&
                    edits.render_action(edit_base_tex->id, edit_base_tex->w, edit_base_tex->h,
                        *slot.edit_preview, slot.edited.id, ew, eh)) {
                    slot.edit_preview_key = pkey;
                } else {
                    edits_ok = false;
                    retire(slot.edited);
                    slot.edit_preview_key = {};
                }
                ++slot.edited_gen;
                ++slot.base_gen;
                ++slot.content_gen;
            }
            if (slot.edited.id)
                edited_tex = &slot.edited;
        } else if (slot.edited.id) {
            retire(slot.edited);
            slot.edit_preview_key = {};
            ++slot.edited_gen;
            ++slot.base_gen;
            ++slot.content_gen;
        }

        if (any_edits && !edits_ok && !edits_failed) {
            edits_failed = true;
            butil::log.warn("GPU image edits unavailable; falling back to CPU edits");
            if (hooks.edits_unavailable)
                hooks.edits_unavailable();
        }

        answer_read(slot.pending_edit_base_read,
            (!edits_failed && has_actions && edit_base_tex != &slot.src) ? edit_base_tex : nullptr);
        answer_read(slot.pending_edited_read,
            (!edits_failed && any_edits && edited_tex != &slot.src) ? edited_tex : nullptr);

        update_scope(pid, slot, *edited_tex);
        if (!hooks.inputs) {
            answer_read(slot.pending_read, nullptr);
            return;
        }
        auto in = hooks.inputs(pid);
        if (in.image_w <= 0 || in.image_h <= 0) {
            answer_read(slot.pending_read, nullptr);
            return;
        }
        in.image_w = edited_tex->w;
        in.image_h = edited_tex->h;

        Tex* base = edited_tex;
        if (effect_active(slot) && ensure_filters() && filters.supports(slot.mode)) {
            const FxKey key{slot.edited_gen, slot.mode, slot.heatmap, slot.params};
            if (!slot.fx.id || key != slot.fx_key) {
                set_filter(*edited_tex, g::kNEAREST);
                if (allocate(slot.fx, edited_tex->w, edited_tex->h, false, nullptr) &&
                    filters.render(edited_tex->id, edited_tex->w, edited_tex->h, slot.mode, slot.params,
                        slot.heatmap, slot.fx.id)) {
                    slot.fx_key = key;
                } else {
                    butil::log.warn("GPU analysis view failed; showing the image unmodified");
                    retire(slot.fx);
                    slot.fx_key = {};
                }
                ++slot.base_gen;
                ++slot.content_gen;
            }
            if (slot.fx.id)
                base = &slot.fx;
        } else {
            if (effect_active(slot) && !warned_unsupported) {
                warned_unsupported = true;
                butil::log.warn("this GPU cannot run the selected analysis view; showing the image unmodified");
            }
            if (slot.fx.id) {
                retire(slot.fx);
                slot.fx_key = {};
                ++slot.base_gen;
                ++slot.content_gen;
            }
        }

        answer_read(slot.pending_read, base != &slot.src ? base : nullptr);

        if (slot.pano_cam.mode != PanoramaProjection::None) {
            const int out_w = output_extent(in.view_w, in.pixel_ratio, "panorama");
            const int out_h = output_extent(in.view_h, in.pixel_ratio, "panorama");
            const PanoKey pkey{slot.base_gen, out_w, out_h, slot.pano_cam};
            if (!slot.pano.id || pkey != slot.pano_key) {
                if (ensure_panorama() && allocate(slot.pano, out_w, out_h, false, nullptr) &&
                    panorama.render(base->id, base->w, base->h, slot.pano_cam, out_w, out_h, slot.pano.id)) {
                    slot.pano_key = pkey;
                    // Re-publish as a fresh Slint image wrapper when content updates in-place.
                    if (hooks.show_panorama)
                        hooks.show_panorama(pid, to_image(slot.pano));
                    slot.pub_pano = {slot.pano.id, slot.pano.w, slot.pano.h};
                } else if (!warned_panorama_failure) {
                    warned_panorama_failure = true;
                    butil::log.warn("GPU panorama render failed");
                }
            }
            return;
        } else if (slot.pano.id) {
            retire(slot.pano);
            slot.pano_key = {};
            slot.pub_pano = {};
        }

        Tex* shown = base;
        if (const auto size = view::filtered_size(in)) {
            const FilterKey key{slot.base_gen, size->first, size->second};
            if (!slot.filtered.id || key != slot.filter_key) {
                if (render_filtered(slot, *base, size->first, size->second)) {
                    slot.filter_key = key;
                    ++slot.content_gen;
                } else {
                    butil::log.warn("GPU downscale failed; showing the image unfiltered");
                    retire(slot.mid);
                    retire(slot.filtered);
                    slot.filter_key = {};
                }
            }
            if (slot.filtered.id)
                shown = &slot.filtered;
        } else if (slot.filtered.id) {
            retire(slot.mid);
            retire(slot.filtered);
            slot.filter_key = {};
            ++slot.content_gen;
        }

        if (!in.tiled) {
            set_filter(*shown, in.nearest ? g::kNEAREST : g::kLINEAR);
            const Published now{shown->id, shown->w, shown->h};
            if (now != slot.pub_image) {
                slot.pub_image = now;
                if (hooks.show_image)
                    hooks.show_image(pid, to_image(*shown));
            }
            if (slot.tiled.id) {
                retire(slot.tiled);
                slot.tile_key  = {};
                slot.pub_tiled = {};
            }
            return;
        }

        const int out_w = output_extent(in.view_w, in.pixel_ratio, "tiled view");
        const int out_h = output_extent(in.view_h, in.pixel_ratio, "tiled view");
        const auto previous_key = slot.tile_key;
        if (!render_tiled(slot, *shown, in, out_w, out_h)) {
            butil::log.warn("GPU tiled view failed; showing the image untiled");
            retire(slot.tiled);
            slot.tile_key  = {};
            slot.pub_tiled = {};
            if (hooks.tile_unavailable)
                hooks.tile_unavailable();
            return;
        }
        const Published now{slot.tiled.id, slot.tiled.w, slot.tiled.h};
        // The texture is redrawn in place, so republish it whenever its content changed.
        if (now != slot.pub_tiled || !(slot.tile_key == previous_key)) {
            slot.pub_tiled = now;
            if (hooks.show_tiled)
                hooks.show_tiled(pid, to_image(slot.tiled));
        }
    }

    void flush_removals() {
        for (const int pid : pending_remove) {
            if (auto it = panes.find(pid); it != panes.end()) {
                teardown_slot_textures(it->second, false);
                panes.erase(it);
            }
        }
        pending_remove.clear();
    }

    void frame() {
        ++frame_no;
        free_retired();
        flush_removals();
        const StateGuard guard(*this, attrib_resample, attrib_tile);
        for (auto& [pid, slot] : panes)
            render_pane(pid, slot);
    }

    void on_render(slint::RenderingState state, slint::GraphicsAPI api) {
        switch (state) {
            case slint::RenderingState::RenderingSetup:
                if (api != slint::GraphicsAPI::OpenGL)
                    return fail(CpuFallbackReason::NoOpenGL, "renderer is not OpenGL");
                setup();
                break;
            case slint::RenderingState::BeforeRendering:
                if (ready)
                    frame();
                break;
            case slint::RenderingState::RenderingTeardown:
                teardown();
                break;
            default: break;
        }
    }
};

GpuImageView::GpuImageView(slint::Window& window, Hooks hooks) : m_impl(std::make_shared<Impl>()) {
    m_impl->hooks   = std::move(hooks);
    m_impl->window  = &window;
    const auto impl = m_impl;
    const auto err  = window.set_rendering_notifier(
        [impl](slint::RenderingState state, slint::GraphicsAPI api) { impl->on_render(state, api); });
    if (err) {
        m_impl->failed  = true;
        m_impl->failure = CpuFallbackReason::NoOpenGL;
        butil::log.warn("GPU image path unavailable, using CPU path: window has no OpenGL renderer");
    }
}

GpuImageView::~GpuImageView() {
    if (m_impl->window)
        m_impl->window->set_rendering_notifier([](slint::RenderingState, slint::GraphicsAPI) {});
    m_impl->hooks  = {};
    m_impl->window = nullptr;
}

bool GpuImageView::usable() const {
    return !m_impl->failed;
}

std::optional<CpuFallbackReason> GpuImageView::failure() const {
    return m_impl->failure;
}

void GpuImageView::set_effect(int pane_id, channel::Mode mode, bool heatmap, const channel::Params& params) {
    auto& impl = *m_impl;
    auto& slot = impl.panes[pane_id];
    if (slot.mode == mode && slot.heatmap == heatmap && slot.params == params)
        return;
    slot.mode               = mode;
    slot.heatmap            = heatmap;
    slot.params             = params;
    impl.warned_unsupported = false;
    if (impl.window)
        impl.window->request_redraw();
}

void GpuImageView::set_scope(int pane_id, Scope scope) {
    auto& impl       = *m_impl;
    auto& slot       = impl.panes[pane_id];
    slot.scope       = scope;
    slot.scope_stale = true;
    if (impl.window)
        impl.window->request_redraw();
}

void GpuImageView::set_panorama(int pane_id, const PanoramaCamera& cam) {
    auto& impl = *m_impl;
    auto& slot = impl.panes[pane_id];
    if (slot.pano_cam == cam)
        return;
    slot.pano_cam = cam;
    if (cam.mode == PanoramaProjection::None && impl.hooks.show_panorama)
        impl.hooks.show_panorama(pane_id, slint::Image());
    if (impl.window)
        impl.window->request_redraw();
}

void GpuImageView::set_edits(int pane_id, std::vector<edit::EditAction> actions,
    std::optional<edit::EditAction> preview) {
    auto& impl = *m_impl;
    auto& slot = impl.panes[pane_id];
    if (preview && edit::is_identity(*preview))
        preview.reset();
    bool changed = false;
    if (slot.edit_actions != actions) {
        slot.edit_actions = std::move(actions);
        ++slot.edit_actions_gen;
        changed = true;
    }
    if (slot.edit_preview != preview) {
        slot.edit_preview = std::move(preview);
        ++slot.edit_preview_gen;
        changed = true;
    }
    if (!changed)
        return;
    if (impl.window)
        impl.window->request_redraw();
}

void GpuImageView::read_edit_base(int pane_id, std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> done) {
    auto& impl = *m_impl;
    auto it    = impl.panes.find(pane_id);
    const bool has_src = it != impl.panes.end() && (it->second.src.id || (it->second.source && it->second.source->valid()));
    if (!impl.ready || impl.edits_failed || !has_src || !has_non_identity(it->second.edit_actions)) {
        done(nullptr);
        return;
    }
    if (it->second.pending_edit_base_read)
        it->second.pending_edit_base_read(nullptr);
    it->second.pending_edit_base_read = std::move(done);
    if (impl.window)
        impl.window->request_redraw();
}

void GpuImageView::read_edited(int pane_id, std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> done) {
    auto& impl = *m_impl;
    auto it    = impl.panes.find(pane_id);
    const bool has_src = it != impl.panes.end() && (it->second.src.id || (it->second.source && it->second.source->valid()));
    if (!impl.ready || impl.edits_failed || !has_src || !Impl::edits_active(it->second)) {
        done(nullptr);
        return;
    }
    if (it->second.pending_edited_read)
        it->second.pending_edited_read(nullptr);
    it->second.pending_edited_read = std::move(done);
    if (impl.window)
        impl.window->request_redraw();
}

void GpuImageView::read_filtered(int pane_id, std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> done) {
    auto& impl = *m_impl;
    auto it    = impl.panes.find(pane_id);
    const bool has_src = it != impl.panes.end() && (it->second.src.id || (it->second.source && it->second.source->valid()));
    const bool active  = it != impl.panes.end() &&
                         (Impl::effect_active(it->second) || (Impl::edits_active(it->second) && !impl.edits_failed));
    if (!impl.ready || !has_src || !active) {
        done(nullptr);
        return;
    }
    if (it->second.pending_read)
        it->second.pending_read(nullptr);
    it->second.pending_read = std::move(done);
    if (impl.window)
        impl.window->request_redraw();
}

void GpuImageView::set_source(int pane_id, std::shared_ptr<const colors::RgbaBuffer> pixels) {
    auto& impl        = *m_impl;
    auto& slot        = impl.panes[pane_id];
    slot.source       = std::move(pixels);
    slot.source_dirty = true;
    slot.scope_stale  = true;
    if (!slot.source) {
        slot.pub_image = {};
        slot.pub_tiled = {};
        slot.pub_pano  = {};
        if (impl.hooks.show_image)
            impl.hooks.show_image(pane_id, slint::Image());
        if (impl.hooks.show_tiled)
            impl.hooks.show_tiled(pane_id, slint::Image());
        if (impl.hooks.show_panorama)
            impl.hooks.show_panorama(pane_id, slint::Image());
    }
    if (impl.window)
        impl.window->request_redraw();
}

void GpuImageView::remove_pane(int pane_id) {
    auto& impl = *m_impl;
    if (auto it = impl.panes.find(pane_id); it != impl.panes.end()) {
        impl.clear_pending_reads(it->second);
        impl.pending_remove.push_back(pane_id);
        if (impl.window)
            impl.window->request_redraw();
    }
}

}  // namespace biv
