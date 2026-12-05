#include "gpu_scopes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "butil/log.hpp"
#include "processing/vectorscope.hpp"
#include "ui/gl_program.hpp"

namespace biv {

namespace {

namespace g = gl;

using g::kFRAGMENT_PRELUDE;
using g::kQUAD_VERTEX_SOURCE;
using g::Program;

// Samples are drawn as points, one lattice tile per draw call.
constexpr int kTILE                   = 256;
constexpr std::size_t kMAX_SAMPLES    = 4'000'000;
constexpr int kHISTOGRAM_BINS         = 256;
constexpr int kVS                     = channel::kVECTORSCOPE_SIZE;

// The vectorscope's peak is found by shrinking the accumulated counts to a
// single texel with block-wise maxima.
struct ReduceStep {
    int block;
    int out;
};
constexpr std::array<ReduceStep, 3> kREDUCE_STEPS{{{8, kVS / 8}, {8, kVS / 64}, {kVS / 64, 1}}};
static_assert(kVS % 64 == 0 && kVS / 64 <= 8, "vectorscope size must reduce to one texel in three steps");

constexpr const char* kSCATTER_VERTEX_HEAD = R"(#version 100
attribute vec2 a_pos;
uniform sampler2D u_src;
uniform vec2 u_size;
uniform vec2 u_origin;
uniform float u_step;

bool fetch_sample(out vec4 c) {
    vec2 p = (u_origin + a_pos) * u_step;
    if (p.x >= u_size.x || p.y >= u_size.y)
        return false;
    c = texture2D(u_src, (p + 0.5) / u_size);
    return true;
}
)";

// One point per sampled pixel, at the bin of the picked channel value.
constexpr const char* kHISTOGRAM_VERTEX_BODY = R"(
uniform vec4 u_weights;
uniform float u_bias;
uniform float u_div;

void main() {
    vec4 c;
    gl_PointSize = 1.0;
    if (!fetch_sample(c)) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    vec3 v = floor(c.rgb * 255.0 + 0.5);
    float bin = floor((dot(v, u_weights.rgb) + u_bias) / u_div);
    gl_Position = vec4((bin + 0.5) / 256.0 * 2.0 - 1.0, 0.0, 0.0, 1.0);
}
)";

// One point per sampled pixel, at its chroma position.
constexpr const char* kVECTORSCOPE_VERTEX_BODY = R"(
void main() {
    vec4 c;
    gl_PointSize = 1.0;
    if (!fetch_sample(c) || c.a < 0.001) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        return;
    }
    vec3 v = floor(c.rgb * 255.0 + 0.5);
    float cb = -0.168736 * v.r - 0.331264 * v.g + 0.5 * v.b;
    float cr = 0.5 * v.r - 0.418688 * v.g - 0.081312 * v.b;
    vec2 f = vec2(MID + cb * MID / 128.0, MID - cr * MID / 128.0);
    vec2 cell = clamp(floor(f), 0.0, N - 1.0);
    gl_Position = vec4((cell + 0.5) / N * 2.0 - 1.0, 0.0, 1.0);
}
)";

constexpr const char* kADD_ONE_BODY = R"(
void main() {
    gl_FragColor = vec4(1.0);
}
)";

constexpr const char* kSOLID_BODY = R"(
uniform vec4 u_value;

void main() {
    gl_FragColor = u_value;
}
)";

constexpr const char* kREDUCE_BODY = R"(
uniform sampler2D u_src;
uniform vec2 u_in;
uniform float u_block;

void main() {
    vec2 base = floor(gl_FragCoord.xy) * u_block;
    float m = 0.0;
    for (int j = 0; j < 8; ++j) {
        if (float(j) >= u_block)
            break;
        for (int i = 0; i < 8; ++i) {
            if (float(i) >= u_block)
                break;
            m = max(m, texture2D(u_src, (base + vec2(float(i), float(j)) + 0.5) / u_in).r);
        }
    }
    gl_FragColor = vec4(m);
}
)";

// Draws the trace, graticule and color targets of the vectorscope from the
// accumulated counts and their peak.
constexpr const char* kRESOLVE_BODY = R"(
uniform sampler2D u_acc;
uniform sampler2D u_peak;

vec2 project(vec3 c) {
    float cb = -0.168736 * c.r - 0.331264 * c.g + 0.5 * c.b;
    float cr = 0.5 * c.r - 0.418688 * c.g - 0.081312 * c.b;
    return vec2(MID + cb * MID / 128.0, MID - cr * MID / 128.0);
}

float ring(vec2 cell, float radius) {
    vec2 lo = cell - MID;
    vec2 hi = lo + 1.0;
    float d_min = length(clamp(vec2(0.0), lo, hi));
    float d_max = length(max(abs(lo), abs(hi)));
    return (d_min <= radius && radius <= d_max) ? 1.0 : 0.0;
}

vec3 trace_color(vec2 d) {
    float luma = 0.299 * 120.0 + 0.587 * 255.0 + 0.114 * 140.0;
    float dist = length(d);
    float k = dist > 0.0 ? 55.0 * min(1.0, dist / 40.0) / dist : 0.0;
    float cb = d.x * k;
    float cr = d.y * k;
    vec3 rgb = vec3(luma + 1.402 * cr, luma - 0.344136 * cb - 0.714136 * cr, luma + 1.772 * cb);
    return floor(clamp(rgb, 0.0, 255.0)) / 255.0;
}

vec4 target_px(vec2 cell, vec3 t) {
    vec2 d = cell - floor(project(t));
    if (max(abs(d.x), abs(d.y)) != 4.0)
        return vec4(0.0);
    return vec4(t.r > 0.0 ? 1.0 : 90.0 / 255.0, t.g > 0.0 ? 1.0 : 90.0 / 255.0, t.b > 0.0 ? 1.0 : 90.0 / 255.0, 1.0);
}

void main() {
    vec2 cell = floor(gl_FragCoord.xy);
    vec4 px = vec4(0.0);
    if (ring(cell, MID - 1.0) > 0.5 || ring(cell, MID / 2.0) > 0.5)
        px = vec4(vec3(150.0 / 255.0), 110.0 / 255.0);
    if (cell.x == MID || cell.y == MID)
        px = vec4(vec3(150.0 / 255.0), 80.0 / 255.0);

    vec2 skin_dir = vec2(-0.544639035, -0.838670568);
    vec2 skin_p = cell + 0.5 - MID;
    float skin_proj = clamp(dot(skin_p, skin_dir), 0.0, MID - 1.0);
    float skin_dist = length(skin_p - skin_proj * skin_dir);
    if (skin_dist < 1.0) {
        float a = (95.0 / 255.0) * (1.0 - skin_dist);
        if (a > px.a)
            px = vec4(220.0 / 255.0, 175.0 / 255.0, 135.0 / 255.0, a);
    }

    float count = texture2D(u_acc, (cell + 0.5) / N).r;
    if (count > 0.5) {
        float peak = texture2D(u_peak, vec2(0.5)).r;
        float v = clamp(0.35 + 0.65 * log(1.0 + count) / log(1.0 + peak), 0.0, 1.0);
        px = vec4(trace_color(vec2(cell.x - MID, MID - cell.y)), floor(v * 255.0) / 255.0);
    }

    vec4 t = target_px(cell, vec3(191.0, 0.0, 0.0));
    if (t.a > 0.0) px = t;
    t = target_px(cell, vec3(0.0, 191.0, 0.0));
    if (t.a > 0.0) px = t;
    t = target_px(cell, vec3(0.0, 0.0, 191.0));
    if (t.a > 0.0) px = t;
    t = target_px(cell, vec3(0.0, 191.0, 191.0));
    if (t.a > 0.0) px = t;
    t = target_px(cell, vec3(191.0, 0.0, 191.0));
    if (t.a > 0.0) px = t;
    t = target_px(cell, vec3(191.0, 191.0, 0.0));
    if (t.a > 0.0) px = t;
    gl_FragColor = px;
}
)";

struct Tex {
    g::GLuint id = 0;
    int w        = 0;
    int h        = 0;
};

struct Lattice {
    int step    = 1;
    int tiles_x = 0;
    int tiles_y = 0;
};

Lattice make_lattice(int w, int h) {
    const double total = static_cast<double>(w) * static_cast<double>(h);
    Lattice lat;
    if (total > static_cast<double>(kMAX_SAMPLES))
        lat.step = static_cast<int>(std::ceil(std::sqrt(total / static_cast<double>(kMAX_SAMPLES))));
    const int cols = (w + lat.step - 1) / lat.step;
    const int rows = (h + lat.step - 1) / lat.step;
    lat.tiles_x    = (cols + kTILE - 1) / kTILE;
    lat.tiles_y    = (rows + kTILE - 1) / kTILE;
    return lat;
}

std::string size_defs() {
    return "const float N = " + std::to_string(kVS) + ".0;\nconst float MID = " + std::to_string(kVS / 2) + ".0;\n";
}

}  // namespace

struct GpuScopes::Impl {
    Env env;
    g::Api* gl  = nullptr;
    bool ready  = false;

    Program solid, hist, scatter, reduce, resolve;
    g::GLint a_solid = 0, a_hist = 0, a_scatter = 0, a_reduce = 0, a_resolve = 0;
    g::GLuint lattice = 0;
    Tex hist_acc;
    Tex vs_acc;
    std::array<Tex, 3> peak;

    // Additive blending of the points; puts the blend state back afterwards.
    class Accumulate {
    public:
        explicit Accumulate(g::Api& gl) : m_gl(gl) {
            gl.GetIntegerv(g::kBLEND_SRC_RGB, &m_func[0]);
            gl.GetIntegerv(g::kBLEND_DST_RGB, &m_func[1]);
            gl.GetIntegerv(g::kBLEND_SRC_ALPHA, &m_func[2]);
            gl.GetIntegerv(g::kBLEND_DST_ALPHA, &m_func[3]);
            gl.BlendFuncSeparate(g::kONE, g::kONE, g::kONE, g::kONE);
            gl.Enable(g::kBLEND);
        }

        ~Accumulate() {
            m_gl.Disable(g::kBLEND);
            m_gl.BlendFuncSeparate(static_cast<g::GLenum>(m_func[0]), static_cast<g::GLenum>(m_func[1]),
                static_cast<g::GLenum>(m_func[2]), static_cast<g::GLenum>(m_func[3]));
            m_gl.ColorMask(g::kTRUE, g::kTRUE, g::kTRUE, g::kTRUE);
        }

        Accumulate(const Accumulate&)            = delete;
        Accumulate& operator=(const Accumulate&) = delete;

    private:
        g::Api& m_gl;
        std::array<g::GLint, 4> m_func{};
    };

    [[nodiscard]] bool had_error() {
        bool any = false;
        for (int i = 0; i < 8 && gl->GetError() != g::kNO_ERROR; ++i)
            any = true;
        return any;
    }

    bool make_tex(Tex& t, int w, int h) {
        gl->GenTextures(1, &t.id);
        t.w = w;
        t.h = h;
        gl->BindTexture(g::kTEXTURE_2D, t.id);
        gl->TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MIN_FILTER, g::kNEAREST);
        gl->TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MAG_FILTER, g::kNEAREST);
        gl->TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_WRAP_S, g::kCLAMP_TO_EDGE);
        gl->TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_WRAP_T, g::kCLAMP_TO_EDGE);
        (void)had_error();
        gl->TexImage2D(g::kTEXTURE_2D, 0, static_cast<g::GLint>(g::kRGBA32F), w, h, 0, g::kRGBA, g::kFLOAT, nullptr);
        return !had_error();
    }

    bool bind_target_id(g::GLuint texture, int w, int h) {
        gl->BindFramebuffer(g::kFRAMEBUFFER, env.fbo);
        gl->FramebufferTexture2D(g::kFRAMEBUFFER, g::kCOLOR_ATTACHMENT0, g::kTEXTURE_2D, texture, 0);
        if (gl->CheckFramebufferStatus(g::kFRAMEBUFFER) != g::kFRAMEBUFFER_COMPLETE)
            return false;
        gl->Viewport(0, 0, w, h);
        return true;
    }

    bool bind_target(const Tex& t) { return bind_target_id(t.id, t.w, t.h); }

    void set_attrib(g::GLint attrib, g::GLuint buffer) {
        gl->BindBuffer(g::kARRAY_BUFFER, buffer);
        gl->EnableVertexAttribArray(static_cast<g::GLuint>(attrib));
        gl->VertexAttribPointer(static_cast<g::GLuint>(attrib), 2, g::kFLOAT, g::kFALSE, 0, nullptr);
    }

    void draw_quad(const Program& program, g::GLint attrib) {
        gl->UseProgram(program.id);
        set_attrib(attrib, env.vbo);
        gl->DrawArrays(g::kTRIANGLE_STRIP, 0, 4);
    }

    // Fills the bound target with one value.
    void fill(float value) {
        gl->UseProgram(solid.id);
        gl->Uniform4f(solid.at("u_value"), value, value, value, value);
        draw_quad(solid, a_solid);
    }

    // Draws every tile of sample points; the program's other uniforms are set.
    void draw_tiles(const Program& program, g::GLint attrib, const Lattice& lat) {
        set_attrib(attrib, lattice);
        for (int ty = 0; ty < lat.tiles_y; ++ty) {
            for (int tx = 0; tx < lat.tiles_x; ++tx) {
                gl->Uniform2f(program.at("u_origin"), static_cast<float>(tx * kTILE), static_cast<float>(ty * kTILE));
                gl->DrawArrays(g::kPOINTS, 0, kTILE * kTILE);
            }
        }
    }

    void use_samples(const Program& program, g::GLuint src, int w, int h, const Lattice& lat) {
        gl->UseProgram(program.id);
        gl->BindTexture(g::kTEXTURE_2D, src);
        gl->Uniform1i(program.at("u_src"), 0);
        gl->Uniform2f(program.at("u_size"), static_cast<float>(w), static_cast<float>(h));
        gl->Uniform1f(program.at("u_step"), static_cast<float>(lat.step));
    }

    void release() {
        if (!gl)
            return;
        for (Tex* t : {&hist_acc, &vs_acc, &peak[0], &peak[1], &peak[2]}) {
            if (t->id)
                gl->DeleteTextures(1, &t->id);
            *t = {};
        }
        for (Program* p : {&solid, &hist, &scatter, &reduce, &resolve}) {
            if (p->id)
                gl->DeleteProgram(p->id);
            *p = {};
        }
        if (lattice)
            gl->DeleteBuffers(1, &lattice);
        lattice = 0;
        ready   = false;
    }

    // Float targets that add up, and reading them back, are optional in
    // OpenGL ES, so check them with a real draw.
    bool probe() {
        if (!bind_target(peak[2]))
            return false;
        fill(0.f);
        {
            const Accumulate blend(*gl);
            fill(1.f);
            fill(1.f);
        }
        float value = 0.f;
        (void)had_error();
        gl->ReadPixels(0, 0, 1, 1, g::kRGBA, g::kFLOAT, &value);
        return !had_error() && value == 2.f;
    }

    bool setup() {
        release();
        (void)had_error();

        g::GLint vertex_units = 0;
        gl->GetIntegerv(g::kMAX_VERTEX_TEXTURE_IMAGE_UNITS, &vertex_units);
        if (vertex_units <= 0) {
            butil::log.warn("GPU scopes unavailable: vertex shaders cannot read textures");
            return false;
        }

        const std::string defs   = size_defs();
        const std::string prelude = std::string(kFRAGMENT_PRELUDE);
        const std::string head    = std::string(kSCATTER_VERTEX_HEAD);
        const std::string hist_vs = head + kHISTOGRAM_VERTEX_BODY;
        const std::string vs_vs   = head + defs + kVECTORSCOPE_VERTEX_BODY;

        const bool built =
            g::compile_program(*gl, kQUAD_VERTEX_SOURCE, prelude + kSOLID_BODY, {"u_value"}, solid, a_solid) &&
            g::compile_program(*gl, hist_vs, prelude + kADD_ONE_BODY,
                {"u_src", "u_size", "u_origin", "u_step", "u_weights", "u_bias", "u_div"}, hist, a_hist) &&
            g::compile_program(*gl, vs_vs, prelude + kADD_ONE_BODY, {"u_src", "u_size", "u_origin", "u_step"}, scatter,
                a_scatter) &&
            g::compile_program(*gl, kQUAD_VERTEX_SOURCE, prelude + kREDUCE_BODY, {"u_src", "u_in", "u_block"}, reduce,
                a_reduce) &&
            g::compile_program(*gl, kQUAD_VERTEX_SOURCE, prelude + defs + kRESOLVE_BODY, {"u_acc", "u_peak"}, resolve,
                a_resolve);
        if (!built) {
            release();
            return false;
        }

        std::vector<float> points(static_cast<std::size_t>(kTILE) * kTILE * 2);
        for (int j = 0; j < kTILE; ++j) {
            for (int i = 0; i < kTILE; ++i) {
                const std::size_t k = (static_cast<std::size_t>(j) * kTILE + i) * 2;
                points[k]           = static_cast<float>(i);
                points[k + 1]       = static_cast<float>(j);
            }
        }
        gl->GenBuffers(1, &lattice);
        gl->BindBuffer(g::kARRAY_BUFFER, lattice);
        gl->BufferData(g::kARRAY_BUFFER, static_cast<g::GLsizeiptr>(points.size() * sizeof(float)), points.data(),
            g::kSTATIC_DRAW);

        bool textures = make_tex(hist_acc, kHISTOGRAM_BINS, 1) && make_tex(vs_acc, kVS, kVS);
        for (std::size_t i = 0; textures && i < peak.size(); ++i)
            textures = make_tex(peak[i], kREDUCE_STEPS[i].out, kREDUCE_STEPS[i].out);
        if (!textures || !probe()) {
            butil::log.warn("GPU scopes unavailable: this context cannot accumulate into float textures");
            release();
            return false;
        }
        ready = true;
        return true;
    }
};

GpuScopes::GpuScopes() : m_impl(std::make_unique<Impl>()) {}

GpuScopes::~GpuScopes() = default;

bool GpuScopes::setup(const Env& env) {
    auto& m = *m_impl;
    m.env   = env;
    m.gl    = env.gl;
    return m.gl && m.setup();
}

void GpuScopes::teardown() {
    m_impl->release();
}

bool GpuScopes::histogram(g::GLuint src, int w, int h, channel::HistogramCounts& out) {
    auto& m = *m_impl;
    if (!m.ready || w <= 0 || h <= 0 || !m.bind_target(m.hist_acc))
        return false;
    (void)m.had_error();
    const Lattice lat = make_lattice(w, h);
    m.fill(0.f);

    {
        const Impl::Accumulate blend(*m.gl);
        m.use_samples(m.hist, src, w, h, lat);
        // Each channel is counted by its own pass, which writes only that
        // channel's component of the target.
        struct Pick {
            std::array<float, 3> weights;
            float bias;
            float div;
        };
        constexpr std::array<Pick, 4> picks{{{{1.f, 0.f, 0.f}, 0.f, 1.f}, {{0.f, 1.f, 0.f}, 0.f, 1.f},
            {{0.f, 0.f, 1.f}, 0.f, 1.f},
            {{static_cast<float>(kLUMA_INT_R), static_cast<float>(kLUMA_INT_G), static_cast<float>(kLUMA_INT_B)},
                static_cast<float>(kLUMA_INT_ROUND), 256.f}}};
        for (std::size_t c = 0; c < picks.size(); ++c) {
            m.gl->ColorMask(c == 0 ? g::kTRUE : g::kFALSE, c == 1 ? g::kTRUE : g::kFALSE,
                c == 2 ? g::kTRUE : g::kFALSE, c == 3 ? g::kTRUE : g::kFALSE);
            m.gl->Uniform4f(m.hist.at("u_weights"), picks[c].weights[0], picks[c].weights[1], picks[c].weights[2], 0.f);
            m.gl->Uniform1f(m.hist.at("u_bias"), picks[c].bias);
            m.gl->Uniform1f(m.hist.at("u_div"), picks[c].div);
            m.draw_tiles(m.hist, m.a_hist, lat);
        }
    }

    std::vector<float> values(static_cast<std::size_t>(kHISTOGRAM_BINS) * 4);
    m.gl->PixelStorei(g::kPACK_ALIGNMENT, 1);
    m.gl->ReadPixels(0, 0, kHISTOGRAM_BINS, 1, g::kRGBA, g::kFLOAT, values.data());
    m.gl->PixelStorei(g::kPACK_ALIGNMENT, 4);
    if (m.had_error())
        return false;
    for (std::size_t c = 0; c < 4; ++c)
        for (std::size_t bin = 0; bin < static_cast<std::size_t>(kHISTOGRAM_BINS); ++bin)
            out[c][bin] = static_cast<std::uint64_t>(std::llround(values[bin * 4 + c]));
    return true;
}

bool GpuScopes::vectorscope(g::GLuint src, int w, int h, g::GLuint target) {
    auto& m = *m_impl;
    if (!m.ready || w <= 0 || h <= 0 || !m.bind_target(m.vs_acc))
        return false;
    (void)m.had_error();
    const Lattice lat = make_lattice(w, h);
    m.fill(0.f);
    {
        const Impl::Accumulate blend(*m.gl);
        m.use_samples(m.scatter, src, w, h, lat);
        m.draw_tiles(m.scatter, m.a_scatter, lat);
    }

    const Tex* from = &m.vs_acc;
    for (std::size_t i = 0; i < kREDUCE_STEPS.size(); ++i) {
        const Tex& to = m.peak[i];
        if (!m.bind_target(to))
            return false;
        m.gl->UseProgram(m.reduce.id);
        m.gl->BindTexture(g::kTEXTURE_2D, from->id);
        m.gl->Uniform1i(m.reduce.at("u_src"), 0);
        m.gl->Uniform2f(m.reduce.at("u_in"), static_cast<float>(from->w), static_cast<float>(from->h));
        m.gl->Uniform1f(m.reduce.at("u_block"), static_cast<float>(kREDUCE_STEPS[i].block));
        m.draw_quad(m.reduce, m.a_reduce);
        from = &to;
    }

    if (!m.bind_target_id(target, kVS, kVS))
        return false;
    constexpr g::GLenum kPEAK_UNIT = g::kTEXTURE0 + 1;
    g::GLint previous_peak         = 0;
    m.gl->ActiveTexture(kPEAK_UNIT);
    m.gl->GetIntegerv(g::kTEXTURE_BINDING_2D, &previous_peak);
    m.gl->BindTexture(g::kTEXTURE_2D, m.peak.back().id);
    m.gl->ActiveTexture(g::kTEXTURE0);
    m.gl->BindTexture(g::kTEXTURE_2D, m.vs_acc.id);
    m.gl->UseProgram(m.resolve.id);
    m.gl->Uniform1i(m.resolve.at("u_acc"), 0);
    m.gl->Uniform1i(m.resolve.at("u_peak"), 1);
    m.draw_quad(m.resolve, m.a_resolve);
    m.gl->ActiveTexture(kPEAK_UNIT);
    m.gl->BindTexture(g::kTEXTURE_2D, static_cast<g::GLuint>(previous_peak));
    m.gl->ActiveTexture(g::kTEXTURE0);
    return !m.had_error();
}

}  // namespace biv
