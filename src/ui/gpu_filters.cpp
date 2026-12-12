#include "ui/gpu_filters.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>

#include "butil/log.hpp"
#include "config.hpp"
#include "ui/gl_program.hpp"

namespace biv {

namespace {

namespace g = gl;

// Widest Gaussian the blur shader walks, in taps either side of the centre.
// Larger blurs are done on a shrunken copy of the image.
constexpr int kBLUR_MAX_RADIUS = 12;
constexpr double kBLUR_MAX_SIGMA = kBLUR_MAX_RADIUS / kBLUR_RADIUS_FACTOR;

// Superpixels are clustered on a copy no larger than this on either side.
constexpr int kSLIC_MAX_SIDE     = 512;
constexpr int kSLIC_MAX_CLUSTERS = 512;
constexpr int kSLIC_MAX_WINDOW   = 129;  // 2 * radius + 1
constexpr int kMEDIAN_MAX_RADIUS = 5;

// CLAHE keeps one 256-bin histogram per tile, sampled on a grid of at most
// this many points either way, and no more than this many tiles.
constexpr int kCLAHE_SAMPLES   = 32;
constexpr int kCLAHE_MAX_TILES = 2048;

const std::string kCOMMON = R"(
uniform vec2 u_size;
uniform float u_heat;

float luma8(vec3 b) {
    return floor((54.0 * b.r + 183.0 * b.g + 19.0 * b.b + 128.0) / 256.0);
}

vec3 heatmap_color(float t) {
    t = clamp(t, 0.0, 1.0);
    float s = t * 4.0;
    float i = min(floor(s), 3.0);
    float f = s - i;
    vec3 a;
    vec3 b;
    if (i < 0.5) {
        a = vec3(0.30, 0.0, 0.50);
        b = vec3(0.0, 0.0, 1.0);
    } else if (i < 1.5) {
        a = vec3(0.0, 0.0, 1.0);
        b = vec3(0.0, 1.0, 0.0);
    } else if (i < 2.5) {
        a = vec3(0.0, 1.0, 0.0);
        b = vec3(1.0, 1.0, 0.0);
    } else {
        a = vec3(1.0, 1.0, 0.0);
        b = vec3(1.0, 0.0, 0.0);
    }
    return floor(clamp(mix(a, b, f) * 255.0, 0.0, 255.0));
}

// `b` holds 0..255 whole numbers; returns the colour to store, heatmapped if on.
vec3 finish(vec3 b) {
    if (u_heat > 0.5)
        return heatmap_color(luma8(b) / 255.0);
    return b;
}

vec2 uv() {
    return gl_FragCoord.xy / u_size;
}
)";

const std::string kSRGB = R"(
vec3 srgb_to_linear(vec3 c) {
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(0.04045, c));
}

vec3 linear_to_srgb(vec3 v) {
    v = clamp(v, 0.0, 1.0);
    return mix(12.92 * v, 1.055 * pow(v, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, v));
}
)";

const std::string kOKLAB = R"(
vec3 rgb_to_oklab(vec3 c) {
    vec3 r = srgb_to_linear(c);
    float l = 0.4122214708 * r.r + 0.5363325363 * r.g + 0.0514459929 * r.b;
    float m = 0.2119034982 * r.r + 0.6806995451 * r.g + 0.1073969597 * r.b;
    float s = 0.0883024619 * r.r + 0.2817188376 * r.g + 0.6299787005 * r.b;
    float l_ = pow(max(l, 0.0), 1.0 / 3.0);
    float m_ = pow(max(m, 0.0), 1.0 / 3.0);
    float s_ = pow(max(s, 0.0), 1.0 / 3.0);
    return vec3(0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_,
                1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_,
                0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_);
}

// Returns 0..255 whole numbers.
vec3 oklab_to_rgb(vec3 lab) {
    float l_ = lab.x + 0.3963377774 * lab.y + 0.2158037573 * lab.z;
    float m_ = lab.x - 0.1055613458 * lab.y - 0.0638541728 * lab.z;
    float s_ = lab.x - 0.0894841775 * lab.y - 1.2914855480 * lab.z;
    float l = l_ * l_ * l_;
    float m = m_ * m_ * m_;
    float s = s_ * s_ * s_;
    vec3 lin = vec3(4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
                    -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
                    -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s);
    return floor(clamp(linear_to_srgb(lin) * 255.0, 0.0, 255.0));
}
)";

// Single-pixel views: no neighbours needed.
const std::string kPOINT_BODY = R"(
uniform sampler2D u_t0;
uniform float u_mode;
uniform float u_bit;
uniform float u_threshold;
uniform float u_luma;
uniform float u_center;
uniform float u_width;
uniform float u_only;
uniform float u_variant;

// Hue in degrees, or -1 for greys.
float hue_degrees(vec3 c) {
    float mx = max(c.r, max(c.g, c.b));
    float mn = min(c.r, min(c.g, c.b));
    float d = mx - mn;
    if (d < 1e-9)
        return -1.0;
    float h;
    if (mx == c.r)
        h = mod((c.g - c.b) / d, 6.0);
    else if (mx == c.g)
        h = (c.b - c.r) / d + 2.0;
    else
        h = (c.r - c.g) / d + 4.0;
    return mod(h * 60.0, 360.0);
}

vec3 hue_view(vec3 c) {
    float mx = max(c.r, max(c.g, c.b));
    float mn = min(c.r, min(c.g, c.b));
    float d = mx - mn;
    const float v = 0.5;
    if (d < 1e-9)
        return vec3(v);
    float h;
    if (mx == c.r)
        h = mod((c.g - c.b) / d, 6.0);
    else if (mx == c.g)
        h = (c.b - c.r) / d + 2.0;
    else
        h = (c.r - c.g) / d + 4.0;
    float s = d / mx;
    float i = floor(h);
    float f = h - i;
    float p = v * (1.0 - s);
    float q = v * (1.0 - f * s);
    float t = v * (1.0 - (1.0 - f) * s);
    float k = mod(i, 6.0);
    if (k < 0.5) return vec3(v, t, p);
    if (k < 1.5) return vec3(q, v, p);
    if (k < 2.5) return vec3(p, v, t);
    if (k < 3.5) return vec3(p, q, v);
    if (k < 4.5) return vec3(t, p, v);
    return vec3(v, p, q);
}

void main() {
    vec4 s = texture2D(u_t0, uv());
    vec3 b = floor(s.rgb * 255.0 + 0.5);
    vec3 o = b;
    float alpha = s.a;
    float m = u_mode;
    if (m < 0.5) {
        o = b;
    } else if (m < 1.5) {
        o = vec3(luma8(b));
    } else if (m < 2.5) {
        float mx = max(b.r, max(b.g, b.b));
        float mn = min(b.r, min(b.g, b.b));
        o = vec3(mx > 0.0 ? floor(((mx - mn) * 255.0 + floor(mx / 2.0)) / mx) : 0.0);
    } else if (m < 3.5) {
        o = floor(clamp(hue_view(b / 255.0) * 255.0, 0.0, 255.0));
    } else if (m < 4.5) {
        o = vec3(b.r, 0.0, 0.0);
    } else if (m < 5.5) {
        o = vec3(0.0, b.g, 0.0);
    } else if (m < 6.5) {
        o = vec3(0.0, 0.0, b.b);
    } else if (m < 9.5) {
        o = vec3(255.0) - b;
    } else if (m < 12.5) {
        o = b;
    } else if (m < 13.5) {
        float d = u_bit < 0.5 ? 1.0 : 2.0;
        vec3 plane = mod(floor(b / d), 2.0);
        o = vec3(max(plane.r, max(plane.g, plane.b)) * 255.0);
    } else if (m < 14.5) {
        o = vec3(floor(s.a * 255.0 + 0.5));
        alpha = 1.0;
    } else if (m < 17.5) {
        float v = u_luma > 0.5 ? luma8(b) : max(b.r, max(b.g, b.b));
        o = vec3(v > u_threshold ? 255.0 : 0.0);
    } else if (m > 19.5) {
        vec3 lin = srgb_to_linear(b / 255.0);
        vec3 r0;
        vec3 r1;
        vec3 r2;
        if (u_variant < 0.5) {
            r0 = vec3(0.367322, 0.860646, -0.227968);
            r1 = vec3(0.280085, 0.672501, 0.047413);
            r2 = vec3(-0.011820, 0.042940, 0.968881);
        } else if (u_variant < 1.5) {
            r0 = vec3(0.152286, 1.052583, -0.204868);
            r1 = vec3(0.114503, 0.786281, 0.099216);
            r2 = vec3(-0.003882, -0.048116, 1.051998);
        } else {
            r0 = vec3(1.255528, -0.076749, -0.178779);
            r1 = vec3(-0.078411, 0.930809, 0.147602);
            r2 = vec3(0.004733, 0.691367, 0.303900);
        }
        vec3 sim = vec3(dot(r0, lin), dot(r1, lin), dot(r2, lin));
        o = floor(linear_to_srgb(sim) * 255.0 + 0.5);
    } else {
        bool inside;
        if (m < 18.5) {
            float h = hue_degrees(b);
            inside = u_width >= 359.5 || (h >= 0.0 && abs(mod(h - u_center + 180.0, 360.0) - 180.0) <= u_width * 0.5);
        } else {
            inside = abs(luma8(b) - u_center) <= u_width * 0.5;
        }
        alpha = inside ? s.a : (u_only > 0.5 ? 0.0 : s.a * 0.3);
    }
    gl_FragColor = vec4(finish(o) / 255.0, alpha);
}
)";

const std::string kLUMA_BODY = R"(
uniform sampler2D u_t0;
void main() {
    vec3 b = floor(texture2D(u_t0, uv()).rgb * 255.0 + 0.5);
    float l = dot(b, vec3(0.2126, 0.7152, 0.0722)) / 255.0;
    gl_FragColor = vec4(l, 0.0, 0.0, 1.0);
}
)";

// One separable Gaussian pass, clamp-to-edge.
const std::string kBLUR_BODY = R"(
uniform sampler2D u_t0;
uniform vec2 u_axis;
uniform float u_sigma;
uniform float u_radius;
void main() {
    vec4 sum = vec4(0.0);
    float total = 0.0;
    float s2 = 2.0 * u_sigma * u_sigma;
    for (int i = -MAX_RADIUS; i <= MAX_RADIUS; ++i) {
        float x = float(i);
        if (abs(x) > u_radius)
            continue;
        float w = exp(-(x * x) / s2);
        sum += w * texture2D(u_t0, (gl_FragCoord.xy + u_axis * x) / u_size);
        total += w;
    }
    gl_FragColor = sum / total;
}
)";

// Halves the size, averaging 2x2 blocks.
const std::string kDOWN_BODY = R"(
uniform sampler2D u_t0;
uniform vec2 u_insize;
void main() {
    vec2 base = floor(gl_FragCoord.xy) * 2.0;
    vec4 sum = vec4(0.0);
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            vec2 p = min(base + vec2(float(i), float(j)), u_insize - 1.0);
            sum += texture2D(u_t0, (p + 0.5) / u_insize);
        }
    }
    gl_FragColor = sum * 0.25;
}
)";

const std::string kDIFF_BODY = R"(
uniform sampler2D u_t0;
uniform sampler2D u_t1;
void main() {
    float d = texture2D(u_t0, uv()).r - texture2D(u_t1, uv()).r;
    gl_FragColor = vec4(d, 0.0, 0.0, 1.0);
}
)";

const std::string kSOBEL_BODY = R"(
uniform sampler2D u_t0;
float at(vec2 p) {
    return texture2D(u_t0, (p + 0.5) / u_size).r;
}
void main() {
    vec2 p = floor(gl_FragCoord.xy);
    float tl = at(p + vec2(-1.0, -1.0));
    float t  = at(p + vec2(0.0, -1.0));
    float tr = at(p + vec2(1.0, -1.0));
    float l  = at(p + vec2(-1.0, 0.0));
    float r  = at(p + vec2(1.0, 0.0));
    float bl = at(p + vec2(-1.0, 1.0));
    float b  = at(p + vec2(0.0, 1.0));
    float br = at(p + vec2(1.0, 1.0));
    float gx = (tr - tl) + 2.0 * (r - l) + (br - bl);
    float gy = (bl + 2.0 * b + br) - (tl + 2.0 * t + tr);
    gl_FragColor = vec4(sqrt(gx * gx + gy * gy), 0.0, 0.0, 1.0);
}
)";

// Reduces 4x4 blocks to (min, max); the first level reads plain values.
const std::string kMINMAX_BODY = R"(
uniform sampler2D u_t0;
uniform vec2 u_insize;
uniform float u_first;
void main() {
    vec2 base = floor(gl_FragCoord.xy) * 4.0;
    float mn = 1.0e30;
    float mx = -1.0e30;
    for (int j = 0; j < 4; ++j) {
        for (int i = 0; i < 4; ++i) {
            vec2 p = min(base + vec2(float(i), float(j)), u_insize - 1.0);
            vec4 s = texture2D(u_t0, (p + 0.5) / u_insize);
            mn = min(mn, s.r);
            mx = max(mx, u_first > 0.5 ? s.r : s.g);
        }
    }
    gl_FragColor = vec4(mn, mx, 0.0, 1.0);
}
)";

// Stretches values to the full range using the image-wide (min, max).
const std::string kNORM_BODY = R"(
uniform sampler2D u_t0;
uniform sampler2D u_t1;
uniform sampler2D u_t2;
void main() {
    float v = texture2D(u_t0, uv()).r * 255.0;
    vec2 mm = texture2D(u_t1, vec2(0.5)).rg * 255.0;
    float range = mm.y - mm.x;
    float o = range < 1.0e-6 ? 127.0 : floor(clamp((v - mm.x) * 255.0 / range, 0.0, 255.0));
    gl_FragColor = vec4(finish(vec3(o)) / 255.0, texture2D(u_t2, uv()).a);
}
)";

const std::string kHIGHPASS_BODY = R"(
uniform sampler2D u_t0;
uniform sampler2D u_t1;
void main() {
    vec4 s = texture2D(u_t0, uv());
    vec3 b = floor(s.rgb * 255.0 + 0.5);
    vec3 blurred = floor(texture2D(u_t1, uv()).rgb * 255.0 + 0.01);
    gl_FragColor = vec4(finish(clamp(b - blurred + 127.0, 0.0, 255.0)) / 255.0, s.a);
}
)";

const std::string kADAPTIVE_BODY = R"(
uniform sampler2D u_t0;
uniform sampler2D u_t1;
uniform float u_offset;
void main() {
    vec4 s = texture2D(u_t0, uv());
    vec3 b = floor(s.rgb * 255.0 + 0.5);
    vec3 mean = texture2D(u_t1, uv()).rgb * 255.0;
    vec3 o = vec3(b.r >= mean.r - u_offset ? 255.0 : 0.0,
                  b.g >= mean.g - u_offset ? 255.0 : 0.0,
                  b.b >= mean.b - u_offset ? 255.0 : 0.0);
    gl_FragColor = vec4(finish(o) / 255.0, s.a);
}
)";

// Posterizes luminance into evenly spaced tones across the image's own range.
const std::string kNOTAN_BODY = R"(
uniform sampler2D u_t0;
uniform sampler2D u_t1;
uniform sampler2D u_t2;
uniform float u_levels;
uniform float u_tone;
void main() {
    float v = texture2D(u_t0, uv()).r;
    vec2 mm = texture2D(u_t1, vec2(0.5)).rg;
    float range = mm.y - mm.x;
    float t = range < 1.0e-6 ? 0.0 : clamp((v - mm.x) / range, 0.0, 1.0);
    float band = min(floor(t * u_levels), u_levels - 1.0);
    float o = floor(band / (u_levels - 1.0) * u_tone * 255.0 + 0.5);
    gl_FragColor = vec4(finish(vec3(o)) / 255.0, texture2D(u_t2, uv()).a);
}
)";

const std::string kFILL_BODY = R"(
uniform vec4 u_color;
void main() {
    gl_FragColor = u_color;
}
)";

const std::string kOKLAB_BODY = R"(
uniform sampler2D u_t0;
void main() {
    vec3 b = floor(texture2D(u_t0, uv()).rgb * 255.0 + 0.5) / 255.0;
    gl_FragColor = vec4(rgb_to_oklab(b), 1.0);
}
)";

// Cluster table: one column per cluster. Row 0 holds (L, a, b), row 1 (x, y).
const std::string kSLIC_INIT_BODY = R"(
uniform sampler2D u_t0;
uniform vec2 u_lowsize;
uniform float u_step;
uniform float u_cols;

float gradient(vec2 p) {
    if (p.x <= 0.0 || p.x >= u_lowsize.x - 1.0 || p.y <= 0.0 || p.y >= u_lowsize.y - 1.0)
        return 1.0e30;
    vec3 left = texture2D(u_t0, (p + vec2(-1.0, 0.0) + 0.5) / u_lowsize).rgb;
    vec3 right = texture2D(u_t0, (p + vec2(1.0, 0.0) + 0.5) / u_lowsize).rgb;
    vec3 top = texture2D(u_t0, (p + vec2(0.0, -1.0) + 0.5) / u_lowsize).rgb;
    vec3 bottom = texture2D(u_t0, (p + vec2(0.0, 1.0) + 0.5) / u_lowsize).rgb;
    vec3 dx = right - left;
    vec3 dy = bottom - top;
    return dot(dx, dx) + dot(dy, dy);
}

void main() {
    float k = floor(gl_FragCoord.x);
    float row = floor(gl_FragCoord.y);
    float gx = mod(k, u_cols);
    float gy = floor(k / u_cols);
    vec2 seed = vec2(floor(u_step * 0.5) + gx * u_step, floor(u_step * 0.5) + gy * u_step);
    vec2 best = seed;
    float min_grad = gradient(best);
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            vec2 n = seed + vec2(float(dx), float(dy));
            float gr = gradient(n);
            if (gr < min_grad) {
                min_grad = gr;
                best = n;
            }
        }
    }
    if (row < 0.5)
        gl_FragColor = vec4(texture2D(u_t0, (best + 0.5) / u_lowsize).rgb, 1.0);
    else
        gl_FragColor = vec4(best, 0.0, 1.0);
}
)";

const std::string kSLIC_ASSIGN_BODY = R"(
uniform sampler2D u_t0;
uniform sampler2D u_t1;
uniform sampler2D u_t2;
uniform float u_step;
uniform float u_count;
uniform float u_weight;
void main() {
    vec2 p = floor(gl_FragCoord.xy);
    vec3 lab = texture2D(u_t0, uv()).rgb;
    float label = texture2D(u_t2, uv()).r;
    float best = 1.0e30;
    for (int c = 0; c < MAX_CLUSTERS; ++c) {
        if (float(c) >= u_count)
            break;
        float cx = (float(c) + 0.5) / u_count;
        vec4 c0 = texture2D(u_t1, vec2(cx, 0.25));
        vec4 c1 = texture2D(u_t1, vec2(cx, 0.75));
        vec2 centre = floor(c1.xy);
        if (abs(p.x - centre.x) > u_step || abs(p.y - centre.y) > u_step)
            continue;
        vec3 dc = lab - c0.rgb;
        vec2 ds = p - c1.xy;
        float dist = dot(dc, dc) + u_weight * dot(ds, ds);
        if (dist < best) {
            best = dist;
            label = float(c);
        }
    }
    gl_FragColor = vec4(label, 0.0, 0.0, 1.0);
}
)";

const std::string kSLIC_UPDATE_BODY = R"(
uniform sampler2D u_t0;
uniform sampler2D u_t1;
uniform sampler2D u_t2;
uniform vec2 u_lowsize;
uniform float u_step;
uniform float u_count;
void main() {
    float k = floor(gl_FragCoord.x);
    float row = floor(gl_FragCoord.y);
    float cx = (k + 0.5) / u_count;
    vec4 old0 = texture2D(u_t2, vec2(cx, 0.25));
    vec4 old1 = texture2D(u_t2, vec2(cx, 0.75));
    vec2 centre = floor(old1.xy);
    vec3 sum_lab = vec3(0.0);
    vec2 sum_pos = vec2(0.0);
    float n = 0.0;
    for (int j = 0; j < MAX_WINDOW; ++j) {
        float dy = float(j) - u_step;
        if (dy > u_step)
            break;
        float y = centre.y + dy;
        if (y < 0.0 || y > u_lowsize.y - 1.0)
            continue;
        for (int i = 0; i < MAX_WINDOW; ++i) {
            float dx = float(i) - u_step;
            if (dx > u_step)
                break;
            float x = centre.x + dx;
            if (x < 0.0 || x > u_lowsize.x - 1.0)
                continue;
            vec2 q = (vec2(x, y) + 0.5) / u_lowsize;
            if (abs(texture2D(u_t1, q).r - k) < 0.5) {
                sum_lab += texture2D(u_t0, q).rgb;
                sum_pos += vec2(x, y);
                n += 1.0;
            }
        }
    }
    if (n < 0.5) {
        gl_FragColor = row < 0.5 ? old0 : old1;
    } else if (row < 0.5) {
        gl_FragColor = vec4(sum_lab / n, 1.0);
    } else {
        gl_FragColor = vec4(sum_pos / n, 0.0, 1.0);
    }
}
)";

const std::string kSLIC_FINAL_BODY = R"(
uniform sampler2D u_t0;
uniform sampler2D u_t1;
uniform vec2 u_lowsize;
uniform float u_step;
uniform float u_count;
uniform float u_weight;
void main() {
    vec4 s = texture2D(u_t0, uv());
    vec3 b = floor(s.rgb * 255.0 + 0.5);
    vec3 lab = rgb_to_oklab(b / 255.0);
    vec2 p = (floor(gl_FragCoord.xy) + 0.5) * u_lowsize / u_size - 0.5;
    float best = 1.0e30;
    vec3 best_lab = vec3(0.0);
    bool found = false;
    for (int c = 0; c < MAX_CLUSTERS; ++c) {
        if (float(c) >= u_count)
            break;
        float cx = (float(c) + 0.5) / u_count;
        vec4 c0 = texture2D(u_t1, vec2(cx, 0.25));
        vec4 c1 = texture2D(u_t1, vec2(cx, 0.75));
        vec2 centre = floor(c1.xy);
        if (abs(p.x - centre.x) > u_step || abs(p.y - centre.y) > u_step)
            continue;
        vec3 dc = lab - c0.rgb;
        vec2 ds = p - c1.xy;
        float dist = dot(dc, dc) + u_weight * dot(ds, ds);
        if (dist < best) {
            best = dist;
            best_lab = c0.rgb;
            found = true;
        }
    }
    vec3 o = found ? oklab_to_rgb(best_lab) : b;
    gl_FragColor = vec4(finish(o) / 255.0, s.a);
}
)";

// Median of a (2r+1)^2 neighbourhood per channel: binary search over the
// 0..255 value range, counting how many neighbours are at or below the guess.
const std::string kMEDIAN_BODY = R"(
uniform sampler2D u_t0;
uniform float u_radius;
void main() {
    vec2 p = floor(gl_FragCoord.xy);
    float side = 2.0 * u_radius + 1.0;
    float need = floor(side * side * 0.5) + 1.0;
    vec3 lo = vec3(0.0);
    vec3 hi = vec3(255.0);
    for (int iter = 0; iter < 8; ++iter) {
        vec3 mid = floor((lo + hi) * 0.5);
        vec3 count = vec3(0.0);
        for (int j = -MAX_MEDIAN; j <= MAX_MEDIAN; ++j) {
            if (abs(float(j)) > u_radius)
                continue;
            for (int i = -MAX_MEDIAN; i <= MAX_MEDIAN; ++i) {
                if (abs(float(i)) > u_radius)
                    continue;
                vec3 v = floor(texture2D(u_t0, (p + vec2(float(i), float(j)) + 0.5) / u_size).rgb * 255.0 + 0.5);
                count += vec3(lessThanEqual(v, mid));
            }
        }
        vec3 enough = vec3(greaterThanEqual(count, vec3(need)));
        hi = mix(hi, mid, enough);
        lo = mix(mid + 1.0, lo, enough);
    }
    vec4 s = texture2D(u_t0, uv());
    gl_FragColor = vec4(finish(lo) / 255.0, s.a);
}
)";

// CLAHE, step 1: one column of 256 luminance counts per tile, from a grid of
// samples inside the tile. Output is 256 wide, one row per tile.
const std::string kCLAHE_HIST_BODY = R"(
uniform sampler2D u_t0;
uniform vec2 u_imgsize;
uniform vec2 u_grid;
uniform float u_tile;
uniform float u_stride;
void main() {
    float bin = floor(gl_FragCoord.x);
    float tile = floor(gl_FragCoord.y);
    vec2 cell = vec2(mod(tile, u_grid.x), floor(tile / u_grid.x));
    vec2 origin = cell * u_tile;
    vec2 limit = min(origin + u_tile, u_imgsize);
    float count = 0.0;
    for (int j = 0; j < CLAHE_SAMPLES; ++j) {
        for (int i = 0; i < CLAHE_SAMPLES; ++i) {
            vec2 p = origin + vec2(float(i), float(j)) * u_stride;
            if (p.x >= limit.x || p.y >= limit.y)
                continue;
            vec3 b = floor(texture2D(u_t0, (p + 0.5) / u_imgsize).rgb * 255.0 + 0.5);
            if (abs(luma8(b) - bin) < 0.5)
                count += 1.0;
        }
    }
    gl_FragColor = vec4(count, 0.0, 0.0, 1.0);
}
)";

// CLAHE, step 2: clip each histogram, spread the clipped counts evenly, and
// turn it into a mapping from old luminance to new (stored as 0..1).
const std::string kCLAHE_LUT_BODY = R"(
uniform sampler2D u_t0;
uniform vec2 u_grid;
uniform float u_clip;
void main() {
    float bin = floor(gl_FragCoord.x);
    float row = (floor(gl_FragCoord.y) + 0.5) / u_size.y;
    float total = 0.0;
    for (int i = 0; i < 256; ++i)
        total += texture2D(u_t0, vec2((float(i) + 0.5) / 256.0, row)).r;
    if (total < 0.5) {
        gl_FragColor = vec4(bin / 255.0, 0.0, 0.0, 1.0);
        return;
    }
    float limit = max(u_clip * total / 256.0, 1.0);
    float excess = 0.0;
    float below = 0.0;
    for (int i = 0; i < 256; ++i) {
        float h = texture2D(u_t0, vec2((float(i) + 0.5) / 256.0, row)).r;
        float kept = min(h, limit);
        excess += h - kept;
        if (float(i) <= bin)
            below += kept;
    }
    float cdf = below + excess / 256.0 * (bin + 1.0);
    gl_FragColor = vec4(clamp(cdf / total, 0.0, 1.0), 0.0, 0.0, 1.0);
}
)";

// CLAHE, step 3: map each pixel's luminance through the mappings of the four
// nearest tiles, blended bilinearly, and shift the colour by the difference.
const std::string kCLAHE_APPLY_BODY = R"(
uniform sampler2D u_t0;
uniform sampler2D u_t1;
uniform vec2 u_grid;
uniform float u_tile;
uniform float u_tiles;
float lookup(vec2 cell, float luma) {
    float tile = cell.y * u_grid.x + cell.x;
    return texture2D(u_t1, vec2((luma + 0.5) / 256.0, (tile + 0.5) / u_tiles)).r;
}
void main() {
    vec4 s = texture2D(u_t0, uv());
    vec3 b = floor(s.rgb * 255.0 + 0.5);
    float luma = luma8(b);
    vec2 f = (floor(gl_FragCoord.xy) + 0.5) / u_tile - 0.5;
    vec2 c0 = floor(f);
    vec2 w = f - c0;
    vec2 a = clamp(c0, vec2(0.0), u_grid - 1.0);
    vec2 z = clamp(c0 + 1.0, vec2(0.0), u_grid - 1.0);
    float top = mix(lookup(vec2(a.x, a.y), luma), lookup(vec2(z.x, a.y), luma), w.x);
    float bottom = mix(lookup(vec2(a.x, z.y), luma), lookup(vec2(z.x, z.y), luma), w.x);
    float mapped = floor(mix(top, bottom, w.y) * 255.0 + 0.5);
    vec3 o = clamp(b + (mapped - luma), 0.0, 255.0);
    gl_FragColor = vec4(finish(o) / 255.0, s.a);
}
)";

struct Tex {
    g::GLuint id = 0;
    int w        = 0;
    int h        = 0;
    bool half    = false;
    g::GLint filter = 0;
};

enum class Prog {
    Point, Luma, Blur, Down, Diff, Sobel, MinMax, Norm, HighPass, Adaptive, Fill,
    Oklab, SlicInit, SlicAssign, SlicUpdate, SlicFinal, Median, ClaheHist, ClaheLut, ClaheApply, Notan, Count
};

struct Input {
    g::GLuint id;
    bool linear = false;
};

// Slot numbers for scratch textures. A blur owns kBlurSlots consecutive ones
// so two blurs can be alive at once.
constexpr int kBlurSlots = 10;
enum Slot : int {
    kLum = 0,
    kValue,
    kLow,          // low-resolution copy, plus kSlotDownBase levels
    kLab,
    kCluster0,
    kCluster1,
    kLabels0,
    kLabels1,
    kMinMaxBase,   // up to 8 levels
    kBlurBase = kMinMaxBase + 8,
    kClaheHist = kBlurBase + 2 * kBlurSlots + 8,
    kClaheLut,
    kSlotCount,
};

constexpr const char* kUNIFORM_NAMES[] = {"u_t0", "u_t1", "u_t2", "u_size", "u_heat", "u_mode", "u_axis", "u_sigma", "u_radius",
    "u_insize", "u_first", "u_color", "u_lowsize", "u_step", "u_cols", "u_count", "u_weight", "u_bit", "u_threshold",
    "u_luma", "u_center", "u_width", "u_only", "u_offset", "u_imgsize", "u_grid", "u_tile", "u_stride", "u_clip",
    "u_tiles", "u_variant", "u_levels", "u_tone"};

}  // namespace

struct GpuFilters::Impl {
    Env env;
    std::array<g::Program, static_cast<std::size_t>(Prog::Count)> programs;
    std::array<Tex, kSlotCount> pool;
    g::GLint attrib = -1;
    bool ready      = false;

    g::Api& gl() { return *env.gl; }

    const g::Program& prog(Prog p) const { return programs[static_cast<std::size_t>(p)]; }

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

    // ---- Setup ----

    bool build(Prog which, const std::string& body, bool needs_oklab = false, bool needs_srgb = false) {
        std::string defs = "const int MAX_RADIUS = " + std::to_string(kBLUR_MAX_RADIUS) + ";\n"
                           "const int MAX_CLUSTERS = " + std::to_string(kSLIC_MAX_CLUSTERS) + ";\n"
                           "const int MAX_WINDOW = " + std::to_string(kSLIC_MAX_WINDOW) + ";\n"
                           "const int MAX_MEDIAN = " + std::to_string(kMEDIAN_MAX_RADIUS) + ";\n"
                           "const int CLAHE_SAMPLES = " + std::to_string(kCLAHE_SAMPLES) + ";\n";
        const std::string fs = std::string(g::kFRAGMENT_PRELUDE) + defs + kCOMMON + (needs_oklab || needs_srgb ? kSRGB : "") +
                               (needs_oklab ? kOKLAB : "") + body;
        std::vector<const char*> uniforms;
        for (const char* name : kUNIFORM_NAMES)
            if (fs.find(name) != std::string::npos)
                uniforms.push_back(name);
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
        switch (which) {
            case Prog::Point: return build(which, kPOINT_BODY, false, true);
            case Prog::Luma: return build(which, kLUMA_BODY);
            case Prog::Blur: return build(which, kBLUR_BODY);
            case Prog::Down: return build(which, kDOWN_BODY);
            case Prog::Diff: return build(which, kDIFF_BODY);
            case Prog::Sobel: return build(which, kSOBEL_BODY);
            case Prog::MinMax: return build(which, kMINMAX_BODY);
            case Prog::Norm: return build(which, kNORM_BODY);
            case Prog::HighPass: return build(which, kHIGHPASS_BODY);
            case Prog::Adaptive: return build(which, kADAPTIVE_BODY);
            case Prog::Fill: return build(which, kFILL_BODY);
            case Prog::Oklab: return build(which, kOKLAB_BODY, true);
            case Prog::SlicInit: return build(which, kSLIC_INIT_BODY);
            case Prog::SlicAssign: return build(which, kSLIC_ASSIGN_BODY);
            case Prog::SlicUpdate: return build(which, kSLIC_UPDATE_BODY);
            case Prog::SlicFinal: return build(which, kSLIC_FINAL_BODY, true);
            case Prog::Median: return build(which, kMEDIAN_BODY);
            case Prog::ClaheHist: return build(which, kCLAHE_HIST_BODY);
            case Prog::ClaheLut: return build(which, kCLAHE_LUT_BODY);
            case Prog::ClaheApply: return build(which, kCLAHE_APPLY_BODY);
            case Prog::Notan: return build(which, kNOTAN_BODY);
            case Prog::Count: break;
        }
        return false;
    }

    bool setup() {
        attrib = env.expected_attrib;
        ready  = true;
        return true;
    }

    void teardown() {
        if (!env.gl)
            return;
        for (auto& t : pool)
            if (t.id)
                gl().DeleteTextures(1, &t.id);
        pool = {};
        for (auto& p : programs) {
            if (p.id)
                gl().DeleteProgram(p.id);
            p = {};
        }
        attrib = -1;
        ready  = false;
    }

    // ---- Scratch textures ----

    // Scratch texture `slot` at the requested size and format; contents are
    // undefined until drawn into.
    Tex& scratch(int slot, int w, int h, bool half) {
        Tex& t = pool[static_cast<std::size_t>(slot)];
        if (t.id && t.w == w && t.h == h && t.half == half)
            return t;
        if (t.id)
            gl().DeleteTextures(1, &t.id);
        t = {};
        gl().GenTextures(1, &t.id);
        t.w    = w;
        t.h    = h;
        t.half = half;
        gl().BindTexture(g::kTEXTURE_2D, t.id);
        gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_WRAP_S, g::kCLAMP_TO_EDGE);
        gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_WRAP_T, g::kCLAMP_TO_EDGE);
        gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MIN_FILTER, g::kNEAREST);
        gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MAG_FILTER, g::kNEAREST);
        t.filter = static_cast<g::GLint>(g::kNEAREST);
        gl().TexImage2D(g::kTEXTURE_2D, 0,
            half ? static_cast<g::GLint>(g::kRGBA16F) : static_cast<g::GLint>(g::kRGBA), w, h, 0, g::kRGBA,
            half ? g::kHALF_FLOAT : g::kUNSIGNED_BYTE, nullptr);
        return t;
    }

    // Float intermediates where the context has them, bytes otherwise.
    bool float_format() const { return env.half_targets; }

    // ---- Drawing ----

    using Uniforms = std::function<void(const g::Program&)>;

    bool run(Prog which, g::GLuint target, int w, int h, std::initializer_list<Input> inputs,
        const Uniforms& set = {}, bool heatmap = false) {
        if (!ensure(which))
            return false;
        const auto& p = prog(which);
        gl().BindFramebuffer(g::kFRAMEBUFFER, env.fbo);
        gl().FramebufferTexture2D(g::kFRAMEBUFFER, g::kCOLOR_ATTACHMENT0, g::kTEXTURE_2D, target, 0);
        if (gl().CheckFramebufferStatus(g::kFRAMEBUFFER) != g::kFRAMEBUFFER_COMPLETE)
            return false;
        gl().Viewport(0, 0, w, h);
        gl().UseProgram(p.id);
        gl().BindBuffer(g::kARRAY_BUFFER, env.vbo);
        gl().EnableVertexAttribArray(static_cast<g::GLuint>(attrib));
        gl().VertexAttribPointer(static_cast<g::GLuint>(attrib), 2, g::kFLOAT, g::kFALSE, 0, nullptr);

        static constexpr std::array<const char*, 3> kSAMPLERS{"u_t0", "u_t1", "u_t2"};
        int unit = 0;
        for (const auto& in : inputs) {
            gl().ActiveTexture(g::kTEXTURE0 + static_cast<g::GLenum>(unit));
            gl().BindTexture(g::kTEXTURE_2D, in.id);
            const auto filter = static_cast<g::GLint>(in.linear ? g::kLINEAR : g::kNEAREST);
            gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MIN_FILTER, filter);
            gl().TexParameteri(g::kTEXTURE_2D, g::kTEXTURE_MAG_FILTER, filter);
            g::set_int(gl(), p, kSAMPLERS[static_cast<std::size_t>(unit)], unit);
            ++unit;
        }
        g::set_vec2(gl(), p, "u_size", static_cast<float>(w), static_cast<float>(h));
        g::set_float(gl(), p, "u_heat", heatmap ? 1.f : 0.f);
        if (set)
            set(p);
        gl().DrawArrays(g::kTRIANGLE_STRIP, 0, 4);
        gl().ActiveTexture(g::kTEXTURE0);
        return true;
    }

    // ---- Building blocks ----

    // Gaussian blur of `src`. Big blurs run on a shrunken copy; sample the
    // result with linear filtering at the source's normalised coordinates.
    // `set` picks which block of scratch slots to use (0 or 1).
    const Tex* blur(g::GLuint src, int w, int h, double sigma, int set) {
        const int base = kBlurBase + set * kBlurSlots;
        g::GLuint cur  = src;
        int cw = w, ch = h;
        double s = sigma;
        int level = 0;
        while (s > kBLUR_MAX_SIGMA && cw > 1 && ch > 1 && level < kBlurSlots - 2) {
            const int nw = (cw + 1) / 2, nh = (ch + 1) / 2;
            Tex& down = scratch(base + 2 + level, nw, nh, float_format());
            const float iw = static_cast<float>(cw), ih = static_cast<float>(ch);
            if (!run(Prog::Down, down.id, nw, nh, {{cur}},
                    [&](const g::Program& p) { g::set_vec2(gl(), p, "u_insize", iw, ih); }))
                return nullptr;
            cur = down.id;
            cw = nw;
            ch = nh;
            s *= 0.5;
            ++level;
        }
        Tex& tmp = scratch(base, cw, ch, float_format());
        Tex& out = scratch(base + 1, cw, ch, float_format());
        const auto radius = static_cast<float>(std::min<double>(std::ceil(s * kBLUR_RADIUS_FACTOR), kBLUR_MAX_RADIUS));
        const auto pass = [&](g::GLuint from, Tex& to, float ax, float ay) {
            return run(Prog::Blur, to.id, cw, ch, {{from}}, [&](const g::Program& p) {
                g::set_vec2(gl(), p, "u_axis", ax, ay);
                g::set_float(gl(), p, "u_sigma", static_cast<float>(s));
                g::set_float(gl(), p, "u_radius", radius);
            });
        };
        if (!pass(cur, tmp, 1.f, 0.f) || !pass(tmp.id, out, 0.f, 1.f))
            return nullptr;
        return &out;
    }

    // Image-wide (min, max) of the red channel of `values`, as a 1x1 texture.
    const Tex* min_max(const Tex& values) {
        g::GLuint cur = values.id;
        int cw = values.w, ch = values.h;
        bool first = true;
        int level  = 0;
        const Tex* out = nullptr;
        do {
            const int nw = (cw + 3) / 4, nh = (ch + 3) / 4;
            Tex& t = scratch(kMinMaxBase + level, nw, nh, true);
            const float iw = static_cast<float>(cw), ih = static_cast<float>(ch);
            const bool is_first = first;
            if (!run(Prog::MinMax, t.id, nw, nh, {{cur}}, [&](const g::Program& p) {
                    g::set_vec2(gl(), p, "u_insize", iw, ih);
                    g::set_float(gl(), p, "u_first", is_first ? 1.f : 0.f);
                }))
                return nullptr;
            cur   = t.id;
            cw    = nw;
            ch    = nh;
            first = false;
            out   = &t;
            ++level;
        } while ((cw > 1 || ch > 1) && level < 8);
        return out;
    }

    bool luma(g::GLuint src, int w, int h, Tex*& out) {
        out = &scratch(kLum, w, h, float_format());
        return run(Prog::Luma, out->id, w, h, {{src}});
    }

    // Normalised single-channel result `values` (+ heatmap) into `target`.
    bool normalise(const Tex& values, g::GLuint src, int w, int h, bool heat, g::GLuint target) {
        const Tex* mm = min_max(values);
        if (!mm)
            return false;
        return run(Prog::Norm, target, w, h, {{values.id}, {mm->id}, {src}}, {}, heat);
    }

    // ---- Views ----

    bool sobel(g::GLuint src, int w, int h, const channel::Params& pr, bool heat, g::GLuint target) {
        Tex* lum = nullptr;
        if (!luma(src, w, h, lum))
            return false;
        const Tex* blurred = blur(lum->id, w, h, std::max(0.3, static_cast<double>(pr.sobel_smoothing)), 0);
        if (!blurred)
            return false;
        Tex& values = scratch(kValue, w, h, true);
        if (!run(Prog::Sobel, values.id, w, h, {{blurred->id}}))
            return false;
        return normalise(values, src, w, h, heat, target);
    }

    bool dog(g::GLuint src, int w, int h, const channel::Params& pr, bool heat, g::GLuint target) {
        Tex* lum = nullptr;
        if (!luma(src, w, h, lum))
            return false;
        const Tex* fine   = blur(lum->id, w, h, std::max(0.2, static_cast<double>(pr.dog_fine)), 0);
        const Tex* coarse = fine ? blur(lum->id, w, h, std::max(0.2, static_cast<double>(pr.dog_coarse)), 1) : nullptr;
        if (!fine || !coarse)
            return false;
        Tex& values = scratch(kValue, w, h, true);
        if (!run(Prog::Diff, values.id, w, h, {{fine->id, true}, {coarse->id, true}}))
            return false;
        return normalise(values, src, w, h, heat, target);
    }

    bool high_pass(g::GLuint src, int w, int h, const channel::Params& pr, bool heat, g::GLuint target) {
        const Tex* blurred = blur(src, w, h, std::max(0.3, static_cast<double>(pr.high_pass_radius)), 0);
        return blurred && run(Prog::HighPass, target, w, h, {{src}, {blurred->id, true}}, {}, heat);
    }

    bool adaptive_binary(g::GLuint src, int w, int h, const channel::Params& pr, bool heat, g::GLuint target) {
        const double sigma = std::max(1.0, static_cast<double>(std::min(w, h)) * pr.adaptive_block_percent / 100.0);
        const Tex* mean    = blur(src, w, h, sigma, 0);
        return mean && run(Prog::Adaptive, target, w, h, {{src}, {mean->id, true}},
                           [&](const g::Program& p) { g::set_float(gl(), p, "u_offset", pr.adaptive_offset); }, heat);
    }

    bool superpixels(g::GLuint src, int w, int h, const channel::Params& pr, bool heat, g::GLuint target) {
        // Shrink until each region is small enough to cluster.
        g::GLuint cur = src;
        int lw = w, lh = h;
        const int max_step = (kSLIC_MAX_WINDOW - 1) / 2;
        const int wanted_count = std::max(pr.superpixel_count, 1);
        const auto step_for = [](int width, int height, int count) {
            const double n = static_cast<double>(width) * static_cast<double>(height);
            const double wanted = std::min(static_cast<double>(std::max(count, 1)), std::max(1.0, n));
            return std::max(1, static_cast<int>(std::sqrt(n / wanted)));
        };

        int ping = 0;
        for (int guard = 0; guard < 16 && lw > 2 && lh > 2 &&
                            (std::max(lw, lh) > kSLIC_MAX_SIDE || step_for(lw, lh, wanted_count) > max_step);
             ++guard) {
            const int nw = (lw + 1) / 2, nh = (lh + 1) / 2;
            Tex& down = scratch(kBlurBase + 2 * kBlurSlots + ping, nw, nh, false);
            const float iw = static_cast<float>(lw), ih = static_cast<float>(lh);
            if (!run(Prog::Down, down.id, nw, nh, {{cur}},
                    [&](const g::Program& p) { g::set_vec2(gl(), p, "u_insize", iw, ih); }))
                return false;
            cur = down.id;
            lw  = nw;
            lh  = nh;
            ping = 1 - ping;
        }

        const std::size_t n = static_cast<std::size_t>(lw) * static_cast<std::size_t>(lh);
        const std::size_t wanted = std::max<std::size_t>(1, std::min<std::size_t>(static_cast<std::size_t>(wanted_count), n));
        int step = std::min(step_for(lw, lh, static_cast<int>(wanted)), max_step);
        const auto seeds = [](int extent, int s) { return extent > s / 2 ? (extent - s / 2 + s - 1) / s : 0; };
        int cols = seeds(lw, step), rows = seeds(lh, step);
        if (cols * rows <= 0 || cols * rows > kSLIC_MAX_CLUSTERS)
            return false;
        const int count = cols * rows;
        const float weight = (pr.superpixel_compactness * pr.superpixel_compactness) / (static_cast<float>(step) * static_cast<float>(step));

        Tex& lab = scratch(kLab, lw, lh, true);
        if (!run(Prog::Oklab, lab.id, lw, lh, {{cur}}))
            return false;

        Tex* centres[2] = {&scratch(kCluster0, count, 2, true), &scratch(kCluster1, count, 2, true)};
        Tex* labels[2]  = {&scratch(kLabels0, lw, lh, true), &scratch(kLabels1, lw, lh, true)};
        const auto fcount = static_cast<float>(count);
        const auto fstep  = static_cast<float>(step);
        const float flw = static_cast<float>(lw), flh = static_cast<float>(lh);

        if (!run(Prog::SlicInit, centres[0]->id, count, 2, {{lab.id}}, [&](const g::Program& p) {
                g::set_vec2(gl(), p, "u_lowsize", flw, flh);
                g::set_float(gl(), p, "u_step", fstep);
                g::set_float(gl(), p, "u_cols", static_cast<float>(cols));
            }))
            return false;
        if (!run(Prog::Fill, labels[0]->id, lw, lh, {}, [&](const g::Program& p) {
                g::set_vec4(gl(), p, "u_color", -1.f, 0.f, 0.f, 1.f);
            }))
            return false;

        int c = 0, l = 0;  // current cluster table / label image
        for (int it = 0; it < std::clamp(pr.superpixel_iterations, 1, 50); ++it) {
            if (!run(Prog::SlicAssign, labels[1 - l]->id, lw, lh, {{lab.id}, {centres[c]->id}, {labels[l]->id}},
                    [&](const g::Program& p) {
                        g::set_float(gl(), p, "u_step", fstep);
                        g::set_float(gl(), p, "u_count", fcount);
                        g::set_float(gl(), p, "u_weight", weight);
                    }))
                return false;
            l = 1 - l;
            if (!run(Prog::SlicUpdate, centres[1 - c]->id, count, 2, {{lab.id}, {labels[l]->id}, {centres[c]->id}},
                    [&](const g::Program& p) {
                        g::set_vec2(gl(), p, "u_lowsize", flw, flh);
                        g::set_float(gl(), p, "u_step", fstep);
                        g::set_float(gl(), p, "u_count", fcount);
                    }))
                return false;
            c = 1 - c;
        }

        return run(Prog::SlicFinal, target, w, h, {{src}, {centres[c]->id}}, [&](const g::Program& p) {
            g::set_vec2(gl(), p, "u_lowsize", flw, flh);
            g::set_float(gl(), p, "u_step", fstep);
            g::set_float(gl(), p, "u_count", fcount);
            g::set_float(gl(), p, "u_weight", weight);
        }, heat);
    }

    bool notan(g::GLuint src, int w, int h, const channel::Params& pr, bool heat, g::GLuint target) {
        Tex* lum = nullptr;
        if (!luma(src, w, h, lum))
            return false;
        const Tex* range = min_max(*lum);
        if (!range)
            return false;
        const auto levels = static_cast<float>(std::clamp(pr.notan_levels, 2, 8));
        return run(Prog::Notan, target, w, h, {{lum->id}, {range->id}, {src}},
            [&](const g::Program& p) {
                g::set_float(gl(), p, "u_levels", levels);
                g::set_float(gl(), p, "u_tone", static_cast<float>(kNOTAN_MAX_TONE_PERCENT) / 100.f);
            },
            heat);
    }

    bool point(g::GLuint src, int w, int h, channel::Mode mode, const channel::Params& pr, bool heat,
        g::GLuint target) {
        return run(Prog::Point, target, w, h, {{src}},
            [&](const g::Program& p) {
                g::set_float(gl(), p, "u_mode", static_cast<float>(mode));
                g::set_float(gl(), p, "u_bit", static_cast<float>(pr.lsb_bit));
                g::set_float(gl(), p, "u_threshold", static_cast<float>(pr.threshold_value));
                g::set_float(gl(), p, "u_luma", pr.threshold_luma ? 1.f : 0.f);
                const bool hue = mode == channel::Mode::HueSweep;
                g::set_float(gl(), p, "u_center", hue ? pr.hue_center : pr.lum_center);
                g::set_float(gl(), p, "u_width", hue ? pr.hue_width : pr.lum_width);
                g::set_float(gl(), p, "u_only", (hue ? pr.hue_hide_outside : pr.lum_hide_outside) ? 1.f : 0.f);
                g::set_float(gl(), p, "u_variant", static_cast<float>(pr.color_blind_type));
            },
            heat);
    }

    bool median(g::GLuint src, int w, int h, const channel::Params& pr, bool heat, g::GLuint target) {
        const auto radius = static_cast<float>(std::clamp(pr.median_radius, 1, kMEDIAN_MAX_RADIUS));
        return run(Prog::Median, target, w, h, {{src}},
            [&](const g::Program& p) { g::set_float(gl(), p, "u_radius", radius); }, heat);
    }

    bool clahe(g::GLuint src, int w, int h, const channel::Params& pr, bool heat, g::GLuint target) {
        // Tiles no smaller than asked for, and not so many that the mapping
        // tables outgrow what a texture can hold.
        const int wanted = std::max(8, pr.clahe_tile);
        const int fit    = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(w) * h / kCLAHE_MAX_TILES)));
        const int tile   = std::max(wanted, fit);
        const int gx     = (w + tile - 1) / tile;
        const int gy     = (h + tile - 1) / tile;
        const int tiles  = gx * gy;
        if (tiles > kCLAHE_MAX_TILES * 2)
            return false;
        const float stride = std::ceil(static_cast<float>(tile) / kCLAHE_SAMPLES);

        Tex& hist = scratch(kClaheHist, 256, tiles, true);
        Tex& lut  = scratch(kClaheLut, 256, tiles, true);
        const auto grid = [&](const g::Program& p) { g::set_vec2(gl(), p, "u_grid", static_cast<float>(gx), static_cast<float>(gy)); };
        if (!run(Prog::ClaheHist, hist.id, 256, tiles, {{src}}, [&](const g::Program& p) {
                grid(p);
                g::set_vec2(gl(), p, "u_imgsize", static_cast<float>(w), static_cast<float>(h));
                g::set_float(gl(), p, "u_tile", static_cast<float>(tile));
                g::set_float(gl(), p, "u_stride", stride);
            }))
            return false;
        if (!run(Prog::ClaheLut, lut.id, 256, tiles, {{hist.id}}, [&](const g::Program& p) {
                grid(p);
                g::set_float(gl(), p, "u_clip", std::max(pr.clahe_clip, 1.0f));
            }))
            return false;
        return run(Prog::ClaheApply, target, w, h, {{src}, {lut.id}}, [&](const g::Program& p) {
            grid(p);
            g::set_float(gl(), p, "u_tile", static_cast<float>(tile));
            g::set_float(gl(), p, "u_tiles", static_cast<float>(tiles));
        }, heat);
    }
};

GpuFilters::GpuFilters() : m_impl(std::make_unique<Impl>()) {}

GpuFilters::~GpuFilters() = default;

bool GpuFilters::setup(const Env& env) {
    m_impl->env = env;
    if (!env.gl)
        return false;
    return m_impl->setup();
}

void GpuFilters::teardown() {
    m_impl->teardown();
}

gl::GLint GpuFilters::attrib() const {
    return m_impl->attrib;
}

bool GpuFilters::supports(channel::Mode mode) const {
    using M = channel::Mode;
    if (!m_impl->ready)
        return false;
    switch (mode) {
        case M::SobelEdge:
        case M::Dog:
        case M::Superpixels:
        case M::Notan:
        case M::Clahe: return m_impl->env.half_targets;
        default: return true;
    }
}

bool GpuFilters::render(gl::GLuint src, int w, int h, channel::Mode mode, const channel::Params& params,
    bool heatmap, gl::GLuint target) {
    auto& im = *m_impl;
    if (!im.ready || w <= 0 || h <= 0 || !supports(mode))
        return false;
    im.drain_errors();

    // Unit 0 is restored by the caller; the other units used here are put back.
    std::array<g::GLint, 3> saved{};
    for (int u = 1; u < 3; ++u) {
        im.gl().ActiveTexture(g::kTEXTURE0 + static_cast<g::GLenum>(u));
        im.gl().GetIntegerv(g::kTEXTURE_BINDING_2D, &saved[static_cast<std::size_t>(u)]);
    }
    im.gl().ActiveTexture(g::kTEXTURE0);

    using M = channel::Mode;
    bool ok = false;
    switch (mode) {
        case M::SobelEdge: ok = im.sobel(src, w, h, params, heatmap, target); break;
        case M::Dog: ok = im.dog(src, w, h, params, heatmap, target); break;
        case M::HighPass: ok = im.high_pass(src, w, h, params, heatmap, target); break;
        case M::AdaptiveBinary: ok = im.adaptive_binary(src, w, h, params, heatmap, target); break;
        case M::Superpixels: ok = im.superpixels(src, w, h, params, heatmap, target); break;
        case M::Median: ok = im.median(src, w, h, params, heatmap, target); break;
        case M::Notan: ok = im.notan(src, w, h, params, heatmap, target); break;
        case M::Clahe: ok = im.clahe(src, w, h, params, heatmap, target); break;
        default: ok = im.point(src, w, h, mode, params, heatmap, target); break;
    }

    for (int u = 1; u < 3; ++u) {
        im.gl().ActiveTexture(g::kTEXTURE0 + static_cast<g::GLenum>(u));
        im.gl().BindTexture(g::kTEXTURE_2D, static_cast<g::GLuint>(saved[static_cast<std::size_t>(u)]));
    }
    im.gl().ActiveTexture(g::kTEXTURE0);
    return ok && !im.had_error();
}

}  // namespace biv
