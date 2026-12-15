#include "ui/gpu_edits.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ui/gl_program.hpp"

namespace biv {

namespace {

namespace g = gl;

constexpr float kPERCENT_SCALE = 100.0f;
constexpr float kMIN_GAMMA     = 0.1f;
constexpr float kMAX_GAMMA     = 10.0f;
constexpr float kDEG_FULL      = 360.0f;
constexpr int kRESIZE_MAX_TAPS = 48;

constexpr const char* kCROP_BODY = R"(
uniform sampler2D u_t0;
uniform vec2 u_in_size;
uniform vec2 u_origin;

void main() {
    vec2 coord = floor(gl_FragCoord.xy) + u_origin + vec2(0.5);
    gl_FragColor = texture2D(u_t0, coord / u_in_size);
}
)";

constexpr const char* kBRIGHTNESS_CONTRAST_BODY = R"(
uniform sampler2D u_t0;
uniform vec2 u_size;
uniform vec4 u_params;

vec3 safe_pow(vec3 x, float e) {
    return vec3(
        x.r > 0.0 ? pow(x.r, e) : 0.0,
        x.g > 0.0 ? pow(x.g, e) : 0.0,
        x.b > 0.0 ? pow(x.b, e) : 0.0
    );
}

void main() {
    vec4 s = texture2D(u_t0, (floor(gl_FragCoord.xy) + vec2(0.5)) / u_size);
    vec3 v = clamp(s.rgb + u_params.x, 0.0, 1.0);
    v = safe_pow(v, u_params.y);
    v = clamp((v - 0.5) * u_params.z + 0.5, 0.0, 1.0);
    v = floor(v * 255.0 + 0.5) / 255.0;
    gl_FragColor = vec4(v, s.a);
}
)";

constexpr const char* kHSV_COMMON = R"(
vec3 rgb_to_hsv(vec3 c) {
    float mx = max(c.r, max(c.g, c.b));
    float mn = min(c.r, min(c.g, c.b));
    float d = mx - mn;
    float v = mx;
    float s = mx > 1e-4 ? d / mx : 0.0;
    float h = 0.0;
    if (d > 1e-4) {
        if (mx == c.r)
            h = mod((c.g - c.b) / d + 6.0, 6.0) / 6.0;
        else if (mx == c.g)
            h = ((c.b - c.r) / d + 2.0) / 6.0;
        else
            h = ((c.r - c.g) / d + 4.0) / 6.0;
    }
    return vec3(h, s, v);
}

vec3 hsv_to_rgb(vec3 hsv) {
    float h = hsv.x - floor(hsv.x);
    float s = clamp(hsv.y, 0.0, 1.0);
    float v = clamp(hsv.z, 0.0, 1.0);
    if (s <= 1e-4)
        return vec3(v);
    float hf = h * 6.0;
    float i = mod(floor(hf), 6.0);
    float f = hf - floor(hf);
    float p = v * (1.0 - s);
    float q = v * (1.0 - s * f);
    float t = v * (1.0 - s * (1.0 - f));
    if (i < 0.5) return vec3(v, t, p);
    if (i < 1.5) return vec3(q, v, p);
    if (i < 2.5) return vec3(p, v, t);
    if (i < 3.5) return vec3(p, q, v);
    if (i < 4.5) return vec3(t, p, v);
    return vec3(v, p, q);
}
)";

constexpr const char* kHSV_BODY = R"(
uniform sampler2D u_t0;
uniform vec2 u_size;
uniform vec4 u_params;

void main() {
    vec4 src = texture2D(u_t0, (floor(gl_FragCoord.xy) + vec2(0.5)) / u_size);
    vec3 hsv = rgb_to_hsv(src.rgb);
    hsv.x += u_params.x;
    if (u_params.y >= 0.0)
        hsv.y += (1.0 - hsv.y) * u_params.y * (hsv.y > 1e-4 ? 1.0 : 0.0);
    else
        hsv.y *= (1.0 + u_params.y);
    if (u_params.z >= 0.0)
        hsv.z = clamp(hsv.z + (1.0 - hsv.z) * u_params.z * 0.85 + u_params.z * 0.15, 0.0, 1.0);
    else
        hsv.z *= (1.0 + u_params.z);
    vec3 rgb = floor(clamp(hsv_to_rgb(hsv), 0.0, 1.0) * 255.0 + 0.5) / 255.0;
    gl_FragColor = vec4(rgb, src.a);
}
)";

constexpr const char* kLUTS_BODY = R"(
uniform sampler2D u_t0;
uniform sampler2D u_t1;
uniform vec2 u_size;
uniform float u_space;
uniform vec4 u_active;

const float kLAB_SCALE = 116.0;
const float kLAB_OFFSET = 16.0;
const float kLAB_EPSILON = 216.0 / 24389.0;
const float kLAB_KAPPA = 24389.0 / 27.0;

float srgb_to_linear(float v) {
    return v > 0.04045 ? pow((v + 0.055) / 1.055, 2.4) : v / 12.92;
}

float linear_to_srgb(float v) {
    v = clamp(v, 0.0, 1.0);
    return v > 0.0031308 ? 1.055 * pow(v, 1.0 / 2.4) - 0.055 : 12.92 * v;
}

float lab_f(float t) {
    return t > kLAB_EPSILON ? pow(t, 1.0 / 3.0) : (kLAB_KAPPA * t + kLAB_OFFSET) / kLAB_SCALE;
}

float lab_inv(float t) {
    float t3 = t * t * t;
    return t3 > kLAB_EPSILON ? t3 : (kLAB_SCALE * t - kLAB_OFFSET) / kLAB_KAPPA;
}

vec3 rgb_to_lch(vec3 c) {
    float rl = srgb_to_linear(c.r);
    float gl = srgb_to_linear(c.g);
    float bl = srgb_to_linear(c.b);
    float x = (0.4124564 * rl + 0.3575761 * gl + 0.1804375 * bl) / 0.95047;
    float y = 0.2126729 * rl + 0.7151522 * gl + 0.0721750 * bl;
    float z = (0.0193339 * rl + 0.1191920 * gl + 0.9503041 * bl) / 1.08883;
    float fx = lab_f(x);
    float fy = lab_f(y);
    float fz = lab_f(z);
    float L = clamp(kLAB_SCALE * fy - kLAB_OFFSET, 0.0, 100.0);
    float A = 500.0 * (fx - fy);
    float B = 200.0 * (fy - fz);
    float C = length(vec2(A, B));
    float h = (abs(A) < 1e-7 && abs(B) < 1e-7) ? 0.0 : atan(B, A);
    return vec3(L, C, h);
}

vec3 lch_to_rgb(vec3 lch) {
    float L = clamp(lch.x, 0.0, 100.0);
    float C = max(0.0, lch.y);
    float A = C * cos(lch.z);
    float B = C * sin(lch.z);
    float fy = (L + kLAB_OFFSET) / kLAB_SCALE;
    float fx = fy + A / 500.0;
    float fz = fy - B / 200.0;
    float x = lab_inv(fx) * 0.95047;
    float y = lab_inv(fy);
    float z = lab_inv(fz) * 1.08883;
    float rl =  3.2404542 * x - 1.5371385 * y - 0.4985314 * z;
    float gl = -0.9692660 * x + 1.8760108 * y + 0.0415560 * z;
    float bl =  0.0556434 * x - 0.2040259 * y + 1.0572252 * z;
    return vec3(linear_to_srgb(rl), linear_to_srgb(gl), linear_to_srgb(bl));
}

vec4 decode_lut_entry(float idx) {
    float u = (idx + 0.5) / 256.0;
    vec4 hi = floor(texture2D(u_t1, vec2(u, 0.25)) * 255.0 + 0.5);
    vec4 lo = floor(texture2D(u_t1, vec2(u, 0.75)) * 255.0 + 0.5);
    return (hi * 256.0 + lo) / 65535.0;
}

float sample_lut_ch(int ch, float x) {
    float pos = clamp(x, 0.0, 1.0) * 255.0;
    float i0 = floor(pos);
    float i1 = min(i0 + 1.0, 255.0);
    float f = pos - i0;
    vec4 v0 = decode_lut_entry(i0);
    vec4 v1 = decode_lut_entry(i1);
    float a = ch == 0 ? v0.r : (ch == 1 ? v0.g : (ch == 2 ? v0.b : v0.a));
    float b = ch == 0 ? v1.r : (ch == 1 ? v1.g : (ch == 2 ? v1.b : v1.a));
    return a + (b - a) * f;
}

void main() {
    vec4 s = texture2D(u_t0, (floor(gl_FragCoord.xy) + vec2(0.5)) / u_size);
    vec3 rgb = s.rgb;
    if (u_space < 0.5) {
        if (u_active.y > 0.5) rgb.r = sample_lut_ch(1, rgb.r);
        if (u_active.z > 0.5) rgb.g = sample_lut_ch(2, rgb.g);
        if (u_active.w > 0.5) rgb.b = sample_lut_ch(3, rgb.b);
        if (u_active.x > 0.5) {
            rgb.r = sample_lut_ch(0, rgb.r);
            rgb.g = sample_lut_ch(0, rgb.g);
            rgb.b = sample_lut_ch(0, rgb.b);
        }
    } else if (u_space < 1.5) {
        vec3 hsv = rgb_to_hsv(rgb);
        if (u_active.y > 0.5) hsv.x = sample_lut_ch(1, hsv.x);
        if (u_active.z > 0.5) hsv.y = sample_lut_ch(2, hsv.y);
        if (u_active.w > 0.5) hsv.z = sample_lut_ch(3, hsv.z);
        if (u_active.x > 0.5) hsv.z = sample_lut_ch(0, hsv.z);
        rgb = hsv_to_rgb(hsv);
    } else {
        vec3 lch = rgb_to_lch(rgb);
        float l_norm = clamp(lch.x / 100.0, 0.0, 1.0);
        float c_norm = clamp(lch.y / 135.0, 0.0, 1.0);
        float denom = length(vec2(lch.y, lch.x));
        float s_old = denom > 1e-4 ? clamp(lch.y / denom, 0.0, 1.0) : 0.0;
        if (u_active.y > 0.5) c_norm = sample_lut_ch(1, c_norm);
        float c_new = c_norm * 135.0;
        if (u_active.w > 0.5) l_norm = sample_lut_ch(3, l_norm);
        if (u_active.x > 0.5) l_norm = sample_lut_ch(0, l_norm);
        float l_new = l_norm * 100.0;
        if (u_active.z > 0.5) {
            float s_new = sample_lut_ch(2, s_old);
            if (s_old > 1e-4)
                c_new *= (s_new / s_old);
            else if (s_new > 1e-4)
                c_new = s_new * max(l_new, 10.0);
        }
        rgb = lch_to_rgb(vec3(l_new, c_new, lch.z));
    }
    rgb = floor(clamp(rgb, 0.0, 1.0) * 255.0 + 0.5) / 255.0;
    gl_FragColor = vec4(rgb, s.a);
}
)";

constexpr const char* kCOLOR_BALANCE_BODY = R"(
uniform sampler2D u_t0;
uniform vec2 u_size;
uniform vec4 u_params;

void main() {
    vec4 s = texture2D(u_t0, (floor(gl_FragCoord.xy) + vec2(0.5)) / u_size);
    vec3 c = s.rgb;
    const vec3 kLUMA = vec3(0.2126, 0.7152, 0.0722);
    float l_before = dot(c, kLUMA);
    float weight = 1.0 - abs(2.0 * l_before - 1.0) * 0.5;
    c = clamp(c + u_params.xyz * weight, 0.0, 1.0);
    if (u_params.w > 0.5) {
        float l_after = dot(c, kLUMA);
        c = clamp(c + (l_before - l_after), 0.0, 1.0);
    }
    c = floor(c * 255.0 + 0.5) / 255.0;
    gl_FragColor = vec4(c, s.a);
}
)";

constexpr const char* kVIBRANCE_BODY = R"(
uniform sampler2D u_t0;
uniform vec2 u_size;
uniform vec4 u_params;

void main() {
    vec4 s = texture2D(u_t0, (floor(gl_FragCoord.xy) + vec2(0.5)) / u_size);
    vec3 c = s.rgb;
    float mx = max(c.r, max(c.g, c.b));
    float mn = min(c.r, min(c.g, c.b));
    float hsv_s = mx > 1e-4 ? (mx - mn) / mx : 0.0;
    float vib = u_params.x;

    float skin_guard = 1.0;
    if (vib > 0.0 && c.r > c.g && c.g > c.b) {
        float warm = clamp((c.r - c.b) * 1.5, 0.0, 1.0);
        skin_guard = 1.0 - 0.35 * warm;
    }

    if (hsv_s > 1e-4 && abs(vib) > 1e-4) {
        float s_new = vib > 0.0
            ? 1.0 - pow(max(1.0 - hsv_s, 0.0), 1.0 + 2.0 * vib * skin_guard)
            : hsv_s * (1.0 + vib * hsv_s);
        c = mx + (c - mx) * (s_new / hsv_s);
    }

    if (abs(u_params.y) > 1e-4) {
        float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
        c = clamp(luma + (c - luma) * (1.0 + u_params.y), 0.0, 1.0);
    }

    c = floor(c * 255.0 + 0.5) / 255.0;
    gl_FragColor = vec4(c, s.a);
}
)";

constexpr const char* kRESIZE_BODY = R"(
uniform sampler2D u_t0;
uniform vec2 u_in_size;
uniform vec2 u_out_size;
uniform vec2 u_skip;
uniform vec4 u_kernel;
uniform float u_nearest;

float kernel_weight(float x) {
    x = abs(x);
    if (u_kernel.w > 0.5)
        return x < 1.0 ? 1.0 - x : 0.0;
    float b = u_kernel.y;
    float c = u_kernel.z;
    float x2 = x * x;
    float x3 = x2 * x;
    if (x < 1.0)
        return ((12.0 - 9.0 * b - 6.0 * c) * x3 + (-18.0 + 12.0 * b + 6.0 * c) * x2 + (6.0 - 2.0 * b)) / 6.0;
    if (x < 2.0)
        return ((-b - 6.0 * c) * x3 + (6.0 * b + 30.0 * c) * x2 + (-12.0 * b - 48.0 * c) * x + (8.0 * b + 24.0 * c)) / 6.0;
    return 0.0;
}

void main() {
    vec2 out_px = floor(gl_FragCoord.xy);
    vec2 scale = u_in_size / u_out_size;
    vec2 center = (out_px + 0.5) * scale;

    if (u_nearest > 0.5) {
        vec2 p = min(floor(center), u_in_size - 1.0);
        gl_FragColor = texture2D(u_t0, (p + 0.5) / u_in_size);
        return;
    }

    vec2 stretch = max(scale, vec2(1.0));
    vec2 limit = u_kernel.x * (vec2(1.0) - u_skip);
    vec2 reach = limit * stretch;
    vec2 first = ceil(center - reach - 0.5);
    vec2 step = max((ceil(2.0 * reach) + 1.0) / float(MAX_TAPS), vec2(1.0));

    float wx[MAX_TAPS];
    int nx = 0;
    float total_x = 0.0;
    for (int i = 0; i < MAX_TAPS; ++i) {
        float d = (first.x + float(i) * step.x + 0.5 - center.x) / stretch.x;
        if (d > limit.x) break;
        wx[i] = kernel_weight(d);
        total_x += wx[i];
        nx = i + 1;
    }

    vec4 sum = vec4(0.0);
    float total_y = 0.0;
    for (int j = 0; j < MAX_TAPS; ++j) {
        float py = first.y + float(j) * step.y;
        float dy = (py + 0.5 - center.y) / stretch.y;
        if (dy > limit.y) break;
        float wy = kernel_weight(dy);
        float qy = clamp(floor(py), 0.0, u_in_size.y - 1.0);
        vec4 row = vec4(0.0);
        for (int i = 0; i < MAX_TAPS; ++i) {
            if (i >= nx) break;
            float qx = clamp(floor(first.x + float(i) * step.x), 0.0, u_in_size.x - 1.0);
            vec4 t = texture2D(u_t0, (vec2(qx, qy) + 0.5) / u_in_size);
            row += vec4(t.rgb * t.a, t.a) * wx[i];
        }
        sum += row * wy;
        total_y += wy;
    }

    sum /= (total_x * total_y);
    float a = clamp(sum.a, 0.0, 1.0);
    vec3 rgb = a > 1e-4 ? clamp(sum.rgb / a, 0.0, 1.0) : vec3(0.0);
    gl_FragColor = vec4(rgb, a);
}
)";

bool is_lut_identity(const std::array<float, edit::kLUT_SIZE>& lut) noexcept {
    for (std::size_t i = 0; i < edit::kLUT_SIZE; ++i) {
        const float expected = static_cast<float>(i) / static_cast<float>(edit::kLUT_SIZE - 1);
        if (std::abs(lut[i] - expected) > 1.5e-3f)
            return false;
    }
    return true;
}

float space_code(edit::ColorSpace space) noexcept {
    switch (space) {
        case edit::ColorSpace::Rgb: return 0.0f;
        case edit::ColorSpace::Hsv: return 1.0f;
        case edit::ColorSpace::Hcl: return 2.0f;
    }
    return 0.0f;
}

}  // namespace

struct GpuEdits::Impl {
    enum class Prog {
        Crop,
        BrightnessContrast,
        Hsv,
        ChannelLuts,
        ColorBalance,
        Vibrance,
        Resize,
        Count,
    };

    struct Tex {
        g::GLuint id = 0;
        int w        = 0;
        int h        = 0;
    };

    Env env;
    bool ready       = false;
    g::GLint attrib  = -1;
    std::array<g::Program, static_cast<std::size_t>(Prog::Count)> programs{};
    std::array<Tex, 2> scratch{};
    Tex lut_tex{};

    g::Api& gl() { return *env.gl; }

    void drain_errors() {
        for (int i = 0; i < 8 && gl().GetError() != g::kNO_ERROR; ++i) {
        }
    }

    bool had_error() {
        bool any = false;
        for (int i = 0; i < 8 && gl().GetError() != g::kNO_ERROR; ++i)
            any = true;
        return any;
    }

    bool build(Prog which, const std::string& fs, const std::vector<const char*>& uniforms) {
        g::GLint a = -1;
        auto& out  = programs[static_cast<std::size_t>(which)];
        if (!g::compile_program(gl(), g::kQUAD_VERTEX_SOURCE, fs, uniforms, out, a))
            return false;
        if (attrib >= 0 && a != attrib) {
            if (out.id) {
                gl().DeleteProgram(out.id);
                out = {};
            }
            return false;
        }
        attrib = a;
        return true;
    }

    bool ensure(Prog which) {
        if (!ready)
            return false;
        if (programs[static_cast<std::size_t>(which)].id != 0)
            return true;
        const std::string prelude = g::kFRAGMENT_PRELUDE;
        switch (which) {
            case Prog::Crop:
                return build(which, prelude + kCROP_BODY, {"u_t0", "u_in_size", "u_origin"});
            case Prog::BrightnessContrast:
                return build(which, prelude + kBRIGHTNESS_CONTRAST_BODY, {"u_t0", "u_size", "u_params"});
            case Prog::Hsv:
                return build(which, prelude + kHSV_COMMON + kHSV_BODY, {"u_t0", "u_size", "u_params"});
            case Prog::ChannelLuts:
                return build(which, prelude + kHSV_COMMON + kLUTS_BODY,
                    {"u_t0", "u_t1", "u_size", "u_space", "u_active"});
            case Prog::ColorBalance:
                return build(which, prelude + kCOLOR_BALANCE_BODY, {"u_t0", "u_size", "u_params"});
            case Prog::Vibrance:
                return build(which, prelude + kVIBRANCE_BODY, {"u_t0", "u_size", "u_params"});
            case Prog::Resize: {
                const std::string defs = "const int MAX_TAPS = " + std::to_string(kRESIZE_MAX_TAPS) + ";\n";
                return build(which, prelude + defs + kRESIZE_BODY,
                    {"u_t0", "u_in_size", "u_out_size", "u_skip", "u_kernel", "u_nearest"});
            }
            case Prog::Count: break;
        }
        return false;
    }

    bool ensure_tex(Tex& t, int w, int h, const void* data) {
        if (!t.id) {
            gl().GenTextures(1, &t.id);
            t.w = 0;
            t.h = 0;
        }
        gl().BindTexture(g::kTEXTURE_2D, t.id);
        if (t.w != w || t.h != h || data) {
            gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_WRAP_S, g::kCLAMP_TO_EDGE);
            gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_WRAP_T, g::kCLAMP_TO_EDGE);
            gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MIN_FILTER, g::kNEAREST);
            gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MAG_FILTER, g::kNEAREST);
            gl().TexImage2D(g::kTEXTURE_2D, 0, static_cast<g::GLint>(g::kRGBA), w, h, 0, g::kRGBA,
                g::kUNSIGNED_BYTE, data);
            t.w = w;
            t.h = h;
        }
        return t.id != 0;
    }

    void set_nearest(g::GLuint tex_id) {
        gl().BindTexture(g::kTEXTURE_2D, tex_id);
        gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_WRAP_S, g::kCLAMP_TO_EDGE);
        gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_WRAP_T, g::kCLAMP_TO_EDGE);
        gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MIN_FILTER, g::kNEAREST);
        gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MAG_FILTER, g::kNEAREST);
    }

    bool run_pass(Prog which, g::GLuint src, g::GLuint target, int out_w, int out_h,
        const std::function<void(const g::Program&)>& set_uniforms) {
        if (!ensure(which))
            return false;
        const auto& p = programs[static_cast<std::size_t>(which)];
        gl().BindFramebuffer(g::kFRAMEBUFFER, env.fbo);
        gl().FramebufferTexture2D(g::kFRAMEBUFFER, g::kCOLOR_ATTACHMENT0, g::kTEXTURE_2D, target, 0);
        if (gl().CheckFramebufferStatus(g::kFRAMEBUFFER) != g::kFRAMEBUFFER_COMPLETE)
            return false;
        gl().Viewport(0, 0, out_w, out_h);
        gl().UseProgram(p.id);
        gl().BindBuffer(g::kARRAY_BUFFER, env.vbo);
        gl().EnableVertexAttribArray(static_cast<g::GLuint>(attrib));
        gl().VertexAttribPointer(static_cast<g::GLuint>(attrib), 2, g::kFLOAT, g::kFALSE, 0, nullptr);

        gl().ActiveTexture(g::kTEXTURE0);
        set_nearest(src);
        gl().Uniform1i(p.at("u_t0"), 0);
        if (set_uniforms)
            set_uniforms(p);
        gl().DrawArrays(g::kTRIANGLE_STRIP, 0, 4);
        gl().ActiveTexture(g::kTEXTURE0);
        return !had_error();
    }

    bool upload_luts(const std::array<std::array<float, edit::kLUT_SIZE>, edit::kEDIT_CHANNEL_COUNT>& luts) {
        std::array<std::uint8_t, edit::kLUT_SIZE * 2 * 4> packed{};
        for (std::size_t i = 0; i < edit::kLUT_SIZE; ++i) {
            for (std::size_t c = 0; c < edit::kEDIT_CHANNEL_COUNT; ++c) {
                const long q = std::clamp(std::lround(std::clamp(luts[c][i], 0.0f, 1.0f) * 65535.0f), 0L, 65535L);
                packed[i * 4 + c]                       = static_cast<std::uint8_t>((q >> 8) & 0xFF);
                packed[(edit::kLUT_SIZE + i) * 4 + c]   = static_cast<std::uint8_t>(q & 0xFF);
            }
        }
        return ensure_tex(lut_tex, static_cast<int>(edit::kLUT_SIZE), 2, packed.data());
    }

    bool render_luts(g::GLuint src, int w, int h, edit::ColorSpace space,
        const std::array<std::array<float, edit::kLUT_SIZE>, edit::kEDIT_CHANNEL_COUNT>& luts, g::GLuint target) {
        const std::array<bool, edit::kEDIT_CHANNEL_COUNT> active{
            !is_lut_identity(luts[0]),
            !is_lut_identity(luts[1]),
            !is_lut_identity(luts[2]),
            !is_lut_identity(luts[3]),
        };
        if (!active[0] && !active[1] && !active[2] && !active[3]) {
            return run_pass(Prog::Crop, src, target, w, h, [&](const g::Program& p) {
                gl().Uniform2f(p.at("u_in_size"), static_cast<float>(w), static_cast<float>(h));
                gl().Uniform2f(p.at("u_origin"), 0.0f, 0.0f);
            });
        }
        if (!upload_luts(luts))
            return false;
        return run_pass(Prog::ChannelLuts, src, target, w, h, [&](const g::Program& p) {
            gl().ActiveTexture(g::kTEXTURE0 + 1);
            gl().BindTexture(g::kTEXTURE_2D, lut_tex.id);
            gl().Uniform1i(p.at("u_t1"), 1);
            gl().ActiveTexture(g::kTEXTURE0);
            gl().Uniform2f(p.at("u_size"), static_cast<float>(w), static_cast<float>(h));
            gl().Uniform1f(p.at("u_space"), space_code(space));
            gl().Uniform4f(p.at("u_active"), active[0] ? 1.f : 0.f, active[1] ? 1.f : 0.f,
                active[2] ? 1.f : 0.f, active[3] ? 1.f : 0.f);
        });
    }

    bool render_one(g::GLuint src, int src_w, int src_h, const edit::EditAction& action, g::GLuint target,
        int out_w, int out_h) {
        return std::visit(
            [&](const auto& a) -> bool {
                using T = std::decay_t<decltype(a)>;
                if constexpr (std::is_same_v<T, edit::CropEdit>) {
                    const auto rect = edit::crop_rect(src_w, src_h, a);
                    if (rect.w != out_w || rect.h != out_h)
                        return false;
                    return run_pass(Prog::Crop, src, target, out_w, out_h, [&](const g::Program& p) {
                        gl().Uniform2f(p.at("u_in_size"), static_cast<float>(src_w), static_cast<float>(src_h));
                        gl().Uniform2f(p.at("u_origin"), static_cast<float>(rect.x), static_cast<float>(rect.y));
                    });
                } else if constexpr (std::is_same_v<T, edit::BrightnessContrastEdit>) {
                    if (src_w != out_w || src_h != out_h)
                        return false;
                    const float bright = a.brightness / kPERCENT_SCALE * 0.5f;
                    const float inv_g  = 1.0f / std::clamp(a.gamma, kMIN_GAMMA, kMAX_GAMMA);
                    const float c      = std::clamp(a.contrast, -kPERCENT_SCALE, kPERCENT_SCALE) / kPERCENT_SCALE;
                    const float factor = (1.0f + c) / std::max(0.01f, 1.0f - 0.99f * c);
                    return run_pass(Prog::BrightnessContrast, src, target, out_w, out_h, [&](const g::Program& p) {
                        gl().Uniform2f(p.at("u_size"), static_cast<float>(out_w), static_cast<float>(out_h));
                        gl().Uniform4f(p.at("u_params"), bright, inv_g, factor, 0.0f);
                    });
                } else if constexpr (std::is_same_v<T, edit::HsvEdit>) {
                    if (src_w != out_w || src_h != out_h)
                        return false;
                    const float dh = a.hue / kDEG_FULL;
                    const float ds = a.saturation / kPERCENT_SCALE;
                    const float dv = a.value / kPERCENT_SCALE;
                    return run_pass(Prog::Hsv, src, target, out_w, out_h, [&](const g::Program& p) {
                        gl().Uniform2f(p.at("u_size"), static_cast<float>(out_w), static_cast<float>(out_h));
                        gl().Uniform4f(p.at("u_params"), dh, ds, dv, 0.0f);
                    });
                } else if constexpr (std::is_same_v<T, edit::CurvesEdit>) {
                    if (src_w != out_w || src_h != out_h)
                        return false;
                    std::array<std::array<float, edit::kLUT_SIZE>, edit::kEDIT_CHANNEL_COUNT> luts{};
                    for (std::size_t c = 0; c < edit::kEDIT_CHANNEL_COUNT; ++c)
                        luts[c] = edit::build_curve_lut(a.channels[c]);
                    return render_luts(src, out_w, out_h, a.space, luts, target);
                } else if constexpr (std::is_same_v<T, edit::LevelsEdit>) {
                    if (src_w != out_w || src_h != out_h)
                        return false;
                    std::array<std::array<float, edit::kLUT_SIZE>, edit::kEDIT_CHANNEL_COUNT> luts{};
                    for (std::size_t c = 0; c < edit::kEDIT_CHANNEL_COUNT; ++c)
                        luts[c] = edit::build_levels_lut(a.channels[c]);
                    return render_luts(src, out_w, out_h, a.space, luts, target);
                } else if constexpr (std::is_same_v<T, edit::ColorBalanceEdit>) {
                    if (src_w != out_w || src_h != out_h)
                        return false;
                    const float dr = a.red / kPERCENT_SCALE * 0.5f;
                    const float dg = a.green / kPERCENT_SCALE * 0.5f;
                    const float db = a.blue / kPERCENT_SCALE * 0.5f;
                    return run_pass(Prog::ColorBalance, src, target, out_w, out_h, [&](const g::Program& p) {
                        gl().Uniform2f(p.at("u_size"), static_cast<float>(out_w), static_cast<float>(out_h));
                        gl().Uniform4f(p.at("u_params"), dr, dg, db, a.preserve_luminosity ? 1.0f : 0.0f);
                    });
                } else if constexpr (std::is_same_v<T, edit::ResizeEdit>) {
                    if (a.width != out_w || a.height != out_h)
                        return false;
                    float support = 2.0f, b = 0.0f, c = 0.5f, linear = 0.0f;
                    switch (a.method) {
                        case edit::ResizeMethod::BicubicSmoother: b = 1.0f; c = 0.0f; break;
                        case edit::ResizeMethod::Bicubic: b = 1.0f / 3.0f; c = 1.0f / 3.0f; break;
                        case edit::ResizeMethod::Bilinear: support = 1.0f; b = 0.0f; c = 0.0f; linear = 1.0f; break;
                        case edit::ResizeMethod::BicubicSharper:
                        case edit::ResizeMethod::Nearest: break;
                    }
                    return run_pass(Prog::Resize, src, target, out_w, out_h, [&](const g::Program& p) {
                        gl().Uniform2f(p.at("u_in_size"), static_cast<float>(src_w), static_cast<float>(src_h));
                        gl().Uniform2f(p.at("u_out_size"), static_cast<float>(out_w), static_cast<float>(out_h));
                        gl().Uniform2f(p.at("u_skip"), src_w == out_w ? 1.0f : 0.0f, src_h == out_h ? 1.0f : 0.0f);
                        gl().Uniform4f(p.at("u_kernel"), support, b, c, linear);
                        gl().Uniform1f(p.at("u_nearest"), a.method == edit::ResizeMethod::Nearest ? 1.0f : 0.0f);
                    });
                } else {
                    if (src_w != out_w || src_h != out_h)
                        return false;
                    const float vib = a.vibrance / kPERCENT_SCALE;
                    const float sat = a.saturation / kPERCENT_SCALE;
                    return run_pass(Prog::Vibrance, src, target, out_w, out_h, [&](const g::Program& p) {
                        gl().Uniform2f(p.at("u_size"), static_cast<float>(out_w), static_cast<float>(out_h));
                        gl().Uniform4f(p.at("u_params"), vib, sat, 0.0f, 0.0f);
                    });
                }
            },
            action);
    }

    void teardown() {
        if (!env.gl)
            return;
        for (auto& t : scratch) {
            if (t.id)
                gl().DeleteTextures(1, &t.id);
            t = {};
        }
        if (lut_tex.id)
            gl().DeleteTextures(1, &lut_tex.id);
        lut_tex = {};
        for (auto& p : programs) {
            if (p.id)
                gl().DeleteProgram(p.id);
            p = {};
        }
        attrib = -1;
        ready  = false;
    }
};

GpuEdits::GpuEdits() : m_impl(std::make_unique<Impl>()) {}

GpuEdits::~GpuEdits() = default;

bool GpuEdits::setup(const Env& env) {
    m_impl->env = env;
    if (!env.gl)
        return false;
    m_impl->attrib = env.expected_attrib;
    m_impl->ready  = true;
    return true;
}

void GpuEdits::teardown() {
    m_impl->teardown();
}

gl::GLint GpuEdits::attrib() const {
    return m_impl->attrib;
}

bool GpuEdits::render_action(gl::GLuint src, int src_w, int src_h, const edit::EditAction& action,
    gl::GLuint target, int out_w, int out_h) {
    auto& im = *m_impl;
    if (!im.ready || !src || !target || src_w <= 0 || src_h <= 0 || out_w <= 0 || out_h <= 0)
        return false;
    im.drain_errors();

    g::GLint saved_t1 = 0;
    im.gl().ActiveTexture(g::kTEXTURE0 + 1);
    im.gl().GetIntegerv(g::kTEXTURE_BINDING_2D, &saved_t1);
    im.gl().ActiveTexture(g::kTEXTURE0);

    bool ok = false;
    if (edit::is_identity(action)) {
        ok = src_w == out_w && src_h == out_h &&
             im.run_pass(Impl::Prog::Crop, src, target, out_w, out_h, [&](const g::Program& p) {
                 im.gl().Uniform2f(p.at("u_in_size"), static_cast<float>(src_w), static_cast<float>(src_h));
                 im.gl().Uniform2f(p.at("u_origin"), 0.0f, 0.0f);
             });
    } else {
        ok = im.render_one(src, src_w, src_h, action, target, out_w, out_h);
    }

    im.gl().ActiveTexture(g::kTEXTURE0 + 1);
    im.gl().BindTexture(g::kTEXTURE_2D, static_cast<g::GLuint>(saved_t1));
    im.gl().ActiveTexture(g::kTEXTURE0);
    return ok && !im.had_error();
}

bool GpuEdits::render_stack(gl::GLuint src, int src_w, int src_h,
    const std::vector<edit::EditAction>& actions, const std::optional<edit::EditAction>& preview,
    gl::GLuint target, int& out_w, int& out_h) {
    auto& im = *m_impl;
    if (!im.ready || !src || !target || src_w <= 0 || src_h <= 0)
        return false;
    im.drain_errors();

    std::vector<const edit::EditAction*> steps;
    steps.reserve(actions.size() + 1);
    for (const auto& action : actions) {
        if (!edit::is_identity(action))
            steps.push_back(&action);
    }
    if (preview && !edit::is_identity(*preview))
        steps.push_back(&*preview);

    g::GLint saved_t1 = 0;
    im.gl().ActiveTexture(g::kTEXTURE0 + 1);
    im.gl().GetIntegerv(g::kTEXTURE_BINDING_2D, &saved_t1);
    im.gl().ActiveTexture(g::kTEXTURE0);

    bool ok = true;
    if (steps.empty()) {
        out_w = src_w;
        out_h = src_h;
        ok    = im.run_pass(Impl::Prog::Crop, src, target, out_w, out_h, [&](const g::Program& p) {
            im.gl().Uniform2f(p.at("u_in_size"), static_cast<float>(src_w), static_cast<float>(src_h));
            im.gl().Uniform2f(p.at("u_origin"), 0.0f, 0.0f);
        });
    } else {
        g::GLuint cur_tex = src;
        int cur_w         = src_w;
        int cur_h         = src_h;
        int ping          = 0;

        for (std::size_t i = 0; i < steps.size(); ++i) {
            int next_w = cur_w;
            int next_h = cur_h;
            if (const auto* crop = std::get_if<edit::CropEdit>(steps[i])) {
                const auto rect = edit::crop_rect(cur_w, cur_h, *crop);
                next_w          = rect.w;
                next_h          = rect.h;
            } else if (const auto* resize = std::get_if<edit::ResizeEdit>(steps[i])) {
                next_w = resize->width;
                next_h = resize->height;
            }
            if (next_w <= 0 || next_h <= 0) {
                ok = false;
                break;
            }
            const bool last = (i + 1 == steps.size());
            g::GLuint dst_tex = target;
            if (!last) {
                auto& sc = im.scratch[static_cast<std::size_t>(ping)];
                if (!im.ensure_tex(sc, next_w, next_h, nullptr)) {
                    ok = false;
                    break;
                }
                dst_tex = sc.id;
            }
            if (!im.render_one(cur_tex, cur_w, cur_h, *steps[i], dst_tex, next_w, next_h)) {
                ok = false;
                break;
            }
            cur_tex = dst_tex;
            cur_w   = next_w;
            cur_h   = next_h;
            ping ^= 1;
        }
        if (ok) {
            out_w = cur_w;
            out_h = cur_h;
        }
    }

    im.gl().ActiveTexture(g::kTEXTURE0 + 1);
    im.gl().BindTexture(g::kTEXTURE_2D, static_cast<g::GLuint>(saved_t1));
    im.gl().ActiveTexture(g::kTEXTURE0);
    return ok && !im.had_error();
}

}  // namespace biv
