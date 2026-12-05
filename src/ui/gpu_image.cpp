#include "gpu_image.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "butil/log.hpp"
#include "config.hpp"
#include "processing/vectorscope.hpp"
#include "ui/gl_api.hpp"
#include "ui/gl_program.hpp"
#include "ui/gpu_filters.hpp"
#include "ui/gpu_scopes.hpp"

namespace biv {

namespace {

namespace g = gl;

constexpr g::GLenum kUNPACK_ROW_LENGTH_ENUM = 0x0CF2;
constexpr g::GLenum kUNPACK_SKIP_ROWS_ENUM  = 0x0CF3;
constexpr g::GLenum kUNPACK_SKIP_PIXELS_ENUM = 0x0CF4;

// Frames a deleted texture is kept alive for, so a picture Slint is still
// drawing never loses its texture mid-frame.
constexpr std::uint64_t kRETIRE_FRAMES = 2;

using g::kFRAGMENT_PRELUDE;
using g::kQUAD_VERTEX_SOURCE;
using g::Program;

// One separable pass of a Catmull-Rom resample, scaled by the shrink factor
// like stb_image_resize2 does, with alpha-weighted averaging.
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

// Draws the image repeated over the whole viewport.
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

struct Tex {
    g::GLuint id      = 0;
    int w             = 0;
    int h             = 0;
    bool half         = false;
    g::GLint filter   = 0;
};

struct TileKey {
    g::GLuint tile_id    = 0;
    std::uint64_t content = 0;
    int w                 = 0;
    int h                 = 0;
    std::array<double, 4> a{};
    std::array<double, 2> b{};
    bool nearest = false;
    bool grid    = false;
    double thickness = 0.0;
    bool operator==(const TileKey&) const = default;
};

struct FilterKey {
    std::uint64_t content = 0;
    int w                 = 0;
    int h                 = 0;
    bool operator==(const FilterKey&) const = default;
};

struct FxKey {
    std::uint64_t src = 0;
    channel::Mode mode = channel::Mode::RGB;
    bool heatmap       = false;
    channel::Params params;
    bool operator==(const FxKey&) const = default;
};

struct Published {
    g::GLuint id = 0;
    int w        = 0;
    int h        = 0;
    bool operator==(const Published&) const = default;
};

}  // namespace

struct GpuImageView::Impl {
    g::Api gl;
    Hooks hooks;
    slint::Window* window = nullptr;

    bool ready  = false;
    bool failed = false;
    bool es2                 = false;
    bool vaos                = false;
    bool half_targets        = false;
    bool half_targets_probed = false;
    int max_texture          = 0;

    Program resample;
    Program tile;
    g::GLint attrib_resample = 0;
    g::GLint attrib_tile     = 0;
    g::GLuint vbo = 0;
    g::GLuint vao = 0;
    g::GLuint fbo = 0;

    std::shared_ptr<const colors::RgbaBuffer> source;
    bool source_dirty = false;
    std::uint64_t src_gen     = 0;  // bumped when the source pixels change
    std::uint64_t content_gen = 0;  // bumped when the texture the tiles come from changes

    bool tile_attempted = false;
    bool tile_ready     = false;

    GpuFilters filters;
    bool filters_attempted = false;
    bool filters_ready     = false;
    channel::Mode mode = channel::Mode::RGB;
    channel::Params params;
    bool heatmap       = false;
    bool warned_unsupported = false;
    std::uint64_t base_gen  = 0;  // bumped when the texture everything is drawn from changes
    FxKey fx_key;

    GpuScopes scopes;
    bool scopes_attempted = false;
    bool scopes_ready     = false;
    Scope scope       = Scope::None;
    bool scope_stale  = false;  // the scope was just chosen, so it has not been drawn yet
    std::uint64_t scope_gen = 0;  // the src_gen the shown scope was drawn from
    std::array<Tex, 2> scope_plot;  // the vectorscope picture, alternated so Slint sees each as new
    std::size_t scope_plot_next = 0;
    std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> pending_read;

    Tex src;
    Tex fx;  // `src` with the analysis view applied
    Tex mid;
    Tex filtered;
    Tex tiled;
    FilterKey filter_key;
    TileKey tile_key;
    Published pub_image;
    Published pub_tiled;

    std::vector<std::pair<g::GLuint, std::uint64_t>> retired;
    std::uint64_t frame_no = 0;

    // Saves the GL state the renderer touches and puts it back afterwards:
    // Slint's own drawing shares the context.
    class StateGuard {
    public:
        StateGuard(Impl& impl, g::GLint attrib) : m_impl(impl), m_attrib(attrib) {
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
            if (m_attrib >= 0)
                gl.GetVertexAttribiv(static_cast<g::GLuint>(m_attrib), g::kVERTEX_ATTRIB_ARRAY_ENABLED, &m_attrib_on);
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
            if (m_attrib >= 0 && !m_attrib_on)
                gl.DisableVertexAttribArray(static_cast<g::GLuint>(m_attrib));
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
        static constexpr std::array<g::GLenum, 5> kCAPS{
            g::kBLEND, g::kSCISSOR_TEST, g::kDEPTH_TEST, g::kSTENCIL_TEST, g::kCULL_FACE};

        Impl& m_impl;
        g::GLint m_attrib;
        g::GLint m_program = 0, m_array_buffer = 0, m_framebuffer = 0, m_active_texture = 0, m_texture = 0;
        g::GLint m_alignment = 4, m_row_length = 0, m_skip_rows = 0, m_skip_pixels = 0, m_vao = 0, m_attrib_on = 0;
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

    // ---- Setup / teardown ----

    void fail(std::string_view why) {
        butil::log.warn("GPU image path unavailable: {}", why);
        failed = true;
        ready  = false;
        if (hooks.availability)
            hooks.availability(false);
        if (source && hooks.rejected)
            hooks.rejected(std::exchange(source, nullptr));
        scope_failed();
    }

    // The chosen scope cannot be drawn: the caller takes over.
    void scope_failed() {
        if (std::exchange(scope, Scope::None) != Scope::None && hooks.scope_unavailable)
            hooks.scope_unavailable();
    }

    bool compile(const std::string& vs, const std::string& fs, const std::vector<const char*>& uniform_names,
        Program& out, g::GLint& attrib) {
        return g::compile_program(gl, vs, fs, uniform_names, out, attrib);
    }

    [[nodiscard]] bool probe_half_targets() {
        if (es2 || !vaos)  // half-float targets need a context of at least OpenGL ES 3 / OpenGL 3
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
            return fail("OpenGL entry points missing");

        const auto* version_raw = gl.GetString(g::kVERSION);
        const std::string_view version = version_raw ? reinterpret_cast<const char*>(version_raw) : "";
        es2 = version.starts_with("OpenGL ES 2.");
        const auto digit = version.find_first_of("0123456789");
        const int major  = digit == std::string_view::npos ? 0 : version[digit] - '0';
        vaos             = !es2 && major >= 3 && gl.has_vertex_arrays();

        g::GLint max_tex = 0;
        gl.GetIntegerv(g::kMAX_TEXTURE_SIZE, &max_tex);
        max_texture = max_tex;

        const std::string defs = "const int MAX_TAPS = " + std::to_string(kGPU_FILTER_MAX_TAPS) + ";\n";
        const std::string resample_fs = std::string(kFRAGMENT_PRELUDE) + defs + kRESAMPLE_BODY;

        {
            const StateGuard guard(*this, -1);
            if (!compile(kQUAD_VERTEX_SOURCE, resample_fs, {"u_src", "u_axis", "u_in_size", "u_out_len", "u_premultiply", "u_finish"},
                    resample, attrib_resample))
                return fail("shader build failed");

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

    void teardown() {
        if (ready) {
            filters.teardown();
            scopes.teardown();
            for (Tex* t : {&src, &fx, &mid, &filtered, &tiled, &scope_plot[0], &scope_plot[1]})
                destroy(*t);
            for (const auto& [id, frame] : retired) {
                (void)frame;
                gl.DeleteTextures(1, &id);
            }
            retired.clear();
            if (resample.id)
                gl.DeleteProgram(resample.id);
            if (tile.id)
                gl.DeleteProgram(tile.id);
            if (vbo)
                gl.DeleteBuffers(1, &vbo);
            if (fbo)
                gl.DeleteFramebuffers(1, &fbo);
            if (vao && vaos)
                gl.DeleteVertexArrays(1, &vao);
        }
        resample = {};
        tile     = {};
        vbo = vao = fbo = 0;
        filter_key = {};
        tile_key   = {};
        fx_key     = {};
        half_targets        = false;
        half_targets_probed = false;
        tile_attempted      = false;
        tile_ready          = false;
        filters_attempted   = false;
        filters_ready       = false;
        scopes_attempted    = false;
        scopes_ready        = false;
        pub_image  = {};
        pub_tiled  = {};
        source_dirty = source != nullptr;
        ready        = false;
        // Do not call hooks.availability() here: RenderingTeardown is delivered
        // from the backend's suspend() while it holds a mutable borrow of the
        // window adapter. Touching Slint properties would mark the window dirty
        // and re-enter request_redraw(), panicking with "RefCell already
        // mutably borrowed". The availability flag only matters while the
        // window is visible, and setup() re-announces it when rendering resumes.
    }

    // ---- Textures ----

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

    // (Re)creates `t` at the given size; with `data`, fills it. False if the
    // driver refuses.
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
            gl.TexImage2D(g::kTEXTURE_2D, 0, half ? static_cast<g::GLint>(g::kRGBA16F) : static_cast<g::GLint>(g::kRGBA), w, h, 0,
                g::kRGBA, half ? g::kHALF_FLOAT : g::kUNSIGNED_BYTE, data);
            if (had_error()) {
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

    // ---- Drawing ----

    bool begin_pass(const Tex& target, const Program& program, g::GLint attrib) {
        gl.BindFramebuffer(g::kFRAMEBUFFER, fbo);
        gl.FramebufferTexture2D(g::kFRAMEBUFFER, g::kCOLOR_ATTACHMENT0, g::kTEXTURE_2D, target.id, 0);
        if (gl.CheckFramebufferStatus(g::kFRAMEBUFFER) != g::kFRAMEBUFFER_COMPLETE)
            return false;
        gl.Viewport(0, 0, target.w, target.h);
        gl.UseProgram(program.id);
        gl.BindBuffer(g::kARRAY_BUFFER, vbo);
        gl.EnableVertexAttribArray(static_cast<g::GLuint>(attrib));
        gl.VertexAttribPointer(static_cast<g::GLuint>(attrib), 2, g::kFLOAT, g::kFALSE, 0, nullptr);
        return true;
    }

    void draw_quad() { gl.DrawArrays(g::kTRIANGLE_STRIP, 0, 4); }

    void resample_pass(const Tex& from, const Tex& to, bool horizontal, bool first) {
        if (!begin_pass(to, resample, attrib_resample))
            return;
        gl.BindTexture(g::kTEXTURE_2D, from.id);
        gl.Uniform1i(resample.at("u_src"), 0);
        gl.Uniform2f(resample.at("u_axis"), horizontal ? 1.f : 0.f, horizontal ? 0.f : 1.f);
        gl.Uniform2f(resample.at("u_in_size"), static_cast<float>(from.w), static_cast<float>(from.h));
        gl.Uniform1f(resample.at("u_out_len"), static_cast<float>(horizontal ? to.w : to.h));
        gl.Uniform1f(resample.at("u_premultiply"), first ? 1.f : 0.f);
        gl.Uniform1f(resample.at("u_finish"), first ? 0.f : 1.f);
        draw_quad();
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
            tile_ready = compile(kQUAD_VERTEX_SOURCE, fs,
                {"u_tile", "u_tile_size", "u_img_size", "u_map", "u_offset", "u_nearest", "u_grid"}, tile, attrib_tile);
            if (tile_ready && attrib_tile != attrib_resample) {
                gl.DeleteProgram(tile.id);
                tile       = {};
                tile_ready = false;
            }
        }
        return tile_ready;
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

    bool render_filtered(Tex& from, int w, int h) {
        (void)ensure_half_targets();
        if (!allocate(mid, w, from.h, half_targets, nullptr) || !allocate(filtered, w, h, false, nullptr))
            return false;
        set_filter(from, g::kNEAREST);
        set_filter(mid, g::kNEAREST);
        resample_pass(from, mid, true, true);
        resample_pass(mid, filtered, false, false);
        return true;
    }

    bool render_tiled(Tex& tile_tex, const view::ViewInputs& in, int out_w, int out_h) {
        const auto map = view::screen_to_image(in);
        const auto s   = view::draw_scale(in);
        TileKey key;
        key.tile_id   = tile_tex.id;
        key.content   = content_gen;
        key.w         = out_w;
        key.h         = out_h;
        key.a         = map.a;
        key.b         = map.b;
        key.nearest   = in.nearest;
        key.grid      = in.grid;
        key.thickness = s > 0.0 ? std::min(1.0, 1.0 / s) : 0.0;
        if (tiled.id && tiled.w == out_w && tiled.h == out_h && key == tile_key)
            return true;

        if (!ensure_tile() || !allocate(tiled, out_w, out_h, false, nullptr))
            return false;
        set_filter(tile_tex, g::kNEAREST);
        if (!begin_pass(tiled, tile, attrib_tile))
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
        tile_key = key;
        return true;
    }

    // ---- Per-frame work ----

    void release_derived() {
        retire(fx);
        fx_key = {};
        retire(mid);
        retire(filtered);
        retire(tiled);
        filter_key = {};
        tile_key   = {};
    }

    void reject_source() {
        auto rejected = std::exchange(source, nullptr);
        release_derived();
        retire(src);
        pub_image = {};
        pub_tiled = {};
        if (rejected && hooks.rejected)
            hooks.rejected(std::move(rejected));
        scope_failed();
    }

    void upload_source() {
        source_dirty = false;
        if (!source) {
            release_derived();
            retire(src);
            return;
        }
        if (!source->valid() || source->width > max_texture || source->height > max_texture)
            return reject_source();
        if (!allocate(src, source->width, source->height, false, source->pixels.data()))
            return reject_source();
        ++src_gen;
        ++base_gen;
        ++content_gen;
        filter_key = {};
        tile_key   = {};
    }

    static slint::Image to_image(const Tex& t) {
        return slint::Image::create_from_borrowed_gl_2d_rgba_texture(
            t.id, slint::Size<std::uint32_t>{static_cast<std::uint32_t>(t.w), static_cast<std::uint32_t>(t.h)});
    }

    bool effect_active() const { return mode != channel::Mode::RGB || heatmap; }

    // Completes a read_filtered() request: the effect's pixels if `base` is
    // them, nullptr if the plain image is what is being shown.
    void answer_pending_read(const Tex* base) {
        if (!pending_read)
            return;
        auto done = std::exchange(pending_read, nullptr);
        if (base != &fx || !fx.id)
            return done(nullptr);
        auto buf    = std::make_shared<colors::RgbaBuffer>();
        buf->width  = fx.w;
        buf->height = fx.h;
        buf->pixels.resize(buf->pixel_count() * kBYTES_PER_PIXEL);
        gl.BindFramebuffer(g::kFRAMEBUFFER, fbo);
        gl.FramebufferTexture2D(g::kFRAMEBUFFER, g::kCOLOR_ATTACHMENT0, g::kTEXTURE_2D, fx.id, 0);
        if (gl.CheckFramebufferStatus(g::kFRAMEBUFFER) != g::kFRAMEBUFFER_COMPLETE)
            return done(nullptr);
        gl.PixelStorei(g::kPACK_ALIGNMENT, 1);
        gl.ReadPixels(0, 0, fx.w, fx.h, g::kRGBA, g::kUNSIGNED_BYTE, buf->pixels.data());
        gl.PixelStorei(g::kPACK_ALIGNMENT, 4);
        done(std::move(buf));
    }

    // Redraws the chosen scope when the image it describes has changed.
    void update_scope() {
        if (scope == Scope::None || !src.id)
            return;
        if (!ensure_scopes())
            return scope_failed();
        if (!scope_stale && scope_gen == src_gen)
            return;
        set_filter(src, g::kNEAREST);
        bool ok = false;
        if (scope == Scope::Histogram) {
            channel::HistogramCounts counts{};
            ok = scopes.histogram(src.id, src.w, src.h, counts);
            if (ok && hooks.show_histogram)
                hooks.show_histogram(counts);
        } else {
            Tex& plot = scope_plot[scope_plot_next];
            ok        = allocate(plot, channel::kVECTORSCOPE_SIZE, channel::kVECTORSCOPE_SIZE, false, nullptr) &&
                scopes.vectorscope(src.id, src.w, src.h, plot.id);
            if (ok) {
                scope_plot_next ^= 1;
                if (hooks.show_vectorscope)
                    hooks.show_vectorscope(to_image(plot));
            }
        }
        if (!ok)
            return scope_failed();
        scope_gen   = src_gen;
        scope_stale = false;
    }

    void frame() {
        ++frame_no;
        free_retired();

        const StateGuard guard(*this, attrib_resample);
        if (source_dirty)
            upload_source();
        update_scope();
        if (!src.id || !hooks.inputs)
            return;
        auto in = hooks.inputs();
        if (in.image_w <= 0 || in.image_h <= 0)
            return;
        in.image_w = src.w;
        in.image_h = src.h;

        Tex* base = &src;
        if (effect_active() && ensure_filters() && filters.supports(mode)) {
            const FxKey key{src_gen, mode, heatmap, params};
            if (!fx.id || key != fx_key) {
                set_filter(src, g::kNEAREST);
                if (allocate(fx, src.w, src.h, false, nullptr) &&
                    filters.render(src.id, src.w, src.h, mode, params, heatmap, fx.id)) {
                    fx_key = key;
                } else {
                    butil::log.warn("GPU analysis view failed; showing the image unmodified");
                    retire(fx);
                    fx_key = {};
                }
                ++base_gen;
                ++content_gen;
            }
            if (fx.id)
                base = &fx;
        } else {
            if (effect_active() && !warned_unsupported) {
                warned_unsupported = true;
                butil::log.warn("this GPU cannot run the selected analysis view; showing the image unmodified");
            }
            if (fx.id) {
                retire(fx);
                fx_key = {};
                ++base_gen;
                ++content_gen;
            }
        }
        answer_pending_read(base);

        Tex* shown = base;
        if (const auto size = view::filtered_size(in)) {
            const FilterKey key{base_gen, size->first, size->second};
            if (!filtered.id || key != filter_key) {
                if (render_filtered(*base, size->first, size->second)) {
                    filter_key = key;
                    ++content_gen;
                } else {
                    retire(mid);
                    retire(filtered);
                    filter_key = {};
                }
            }
            if (filtered.id)
                shown = &filtered;
        } else if (filtered.id) {
            retire(mid);
            retire(filtered);
            filter_key = {};
            ++content_gen;
        }

        if (!in.tiled) {
            set_filter(*shown, in.nearest ? g::kNEAREST : g::kLINEAR);
            const Published now{shown->id, shown->w, shown->h};
            if (now != pub_image) {
                pub_image = now;
                if (hooks.show_image)
                    hooks.show_image(to_image(*shown));
            }
            if (tiled.id) {
                retire(tiled);
                tile_key  = {};
                pub_tiled = {};
            }
            return;
        }

        const int out_w = std::clamp(static_cast<int>(std::lround(in.view_w * in.pixel_ratio)), 1, std::max(max_texture, 1));
        const int out_h = std::clamp(static_cast<int>(std::lround(in.view_h * in.pixel_ratio)), 1, std::max(max_texture, 1));
        if (!render_tiled(*shown, in, out_w, out_h))
            return;
        const Published now{tiled.id, tiled.w, tiled.h};
        if (now != pub_tiled) {
            pub_tiled = now;
            if (hooks.show_tiled)
                hooks.show_tiled(to_image(tiled));
        }
    }

    void on_render(slint::RenderingState state, slint::GraphicsAPI api) {
        switch (state) {
            case slint::RenderingState::RenderingSetup:
                if (api != slint::GraphicsAPI::NativeOpenGL)
                    return fail("renderer is not OpenGL");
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
    m_impl->hooks  = std::move(hooks);
    m_impl->window = &window;
    const auto impl = m_impl;
    const auto err  = window.set_rendering_notifier(
        [impl](slint::RenderingState state, slint::GraphicsAPI api) { impl->on_render(state, api); });
    if (err) {
        m_impl->failed = true;
        butil::log.info("GPU image path unavailable: window has no OpenGL renderer");
    }
}

GpuImageView::~GpuImageView() {
    // Remove the callback before the window begins tearing down its renderer.
    if (m_impl->window)
        m_impl->window->set_rendering_notifier(
            [](slint::RenderingState, slint::GraphicsAPI) {});
    m_impl->hooks  = {};
    m_impl->window = nullptr;
}

bool GpuImageView::usable() const {
    return !m_impl->failed;
}

void GpuImageView::set_effect(channel::Mode mode, bool heatmap, const channel::Params& params) {
    auto& impl = *m_impl;
    if (impl.mode == mode && impl.heatmap == heatmap && impl.params == params)
        return;
    impl.mode               = mode;
    impl.heatmap            = heatmap;
    impl.params             = params;
    impl.warned_unsupported = false;
    if (impl.window)
        impl.window->request_redraw();
}

void GpuImageView::set_scope(Scope scope) {
    auto& impl       = *m_impl;
    impl.scope       = scope;
    impl.scope_stale = true;
    if (impl.window)
        impl.window->request_redraw();
}

void GpuImageView::read_filtered(std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> done) {
    auto& impl = *m_impl;
    if (!impl.ready || !impl.src.id || !impl.effect_active()) {
        done(nullptr);
        return;
    }
    if (impl.pending_read)
        impl.pending_read(nullptr);
    impl.pending_read = std::move(done);
    if (impl.window)
        impl.window->request_redraw();
}

void GpuImageView::set_source(std::shared_ptr<const colors::RgbaBuffer> pixels) {
    auto& impl = *m_impl;
    impl.source       = std::move(pixels);
    impl.source_dirty = true;
    if (!impl.source) {
        impl.pub_image = {};
        impl.pub_tiled = {};
        if (impl.hooks.show_image)
            impl.hooks.show_image(slint::Image());
        if (impl.hooks.show_tiled)
            impl.hooks.show_tiled(slint::Image());
    }
    if (impl.window)
        impl.window->request_redraw();
}

}  // namespace biv
