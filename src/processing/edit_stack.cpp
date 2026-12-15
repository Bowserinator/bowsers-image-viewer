// Multithreaded evaluation of non-destructive image edits, spline LUTs, and channel histograms.

#include "processing/edit_stack.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <string>

#include "config.hpp"
#include "util/image_limits.hpp"

namespace biv::edit {
namespace {

constexpr float kEPS              = 1e-4f;
constexpr float kCURVE_EPS        = 1e-3f;
constexpr float kPERCENT_SCALE    = 100.0f;
constexpr float kMIN_GAMMA        = 0.1f;
constexpr float kMAX_GAMMA        = 10.0f;
constexpr float kMAX_CHROMA       = 135.0f;
constexpr float kLAB_L_MAX        = 100.0f;
constexpr float kDEG_FULL         = 360.0f;
constexpr float kHUE_SECTORS      = 6.0f;
constexpr float kVIBRANCE_CURVE   = 2.0f;
constexpr float kLUMA_R           = 0.2126f;
constexpr float kLUMA_G           = 0.7152f;
constexpr float kLUMA_B           = 0.0722f;
constexpr double kLAB_SCALE       = 116.0;
constexpr double kLAB_OFFSET      = 16.0;
constexpr double kLAB_EPSILON     = 216.0 / 24389.0;
constexpr double kLAB_KAPPA       = 24389.0 / 27.0;
constexpr std::size_t kHIST_BINS  = 128;

inline float clamp01(float v) noexcept {
    return std::clamp(v, 0.0f, 1.0f);
}

inline std::uint8_t float_to_u8(float v) noexcept {
    return static_cast<std::uint8_t>(std::lround(clamp01(v) * kU8_MAX_F));
}

inline float sample_lut(const std::array<float, kLUT_SIZE>& lut, float x) noexcept {
    const float pos = clamp01(x) * static_cast<float>(kLUT_SIZE - 1);
    const auto i0   = static_cast<std::size_t>(pos);
    const auto i1   = std::min(i0 + 1, kLUT_SIZE - 1);
    const float f   = pos - static_cast<float>(i0);
    return lut[i0] + (lut[i1] - lut[i0]) * f;
}

inline void rgb_to_hsv(float r, float g, float b, float& h, float& s, float& v) noexcept {
    const float mx = std::max({r, g, b});
    const float mn = std::min({r, g, b});
    const float d  = mx - mn;
    v              = mx;
    s              = mx > kEPS ? d / mx : 0.0f;
    if (d <= kEPS) {
        h = 0.0f;
        return;
    }
    if (mx == r)
        h = std::fmod((g - b) / d + kHUE_SECTORS, kHUE_SECTORS) / kHUE_SECTORS;
    else if (mx == g)
        h = ((b - r) / d + 2.0f) / kHUE_SECTORS;
    else
        h = ((r - g) / d + 4.0f) / kHUE_SECTORS;
}

inline void hsv_to_rgb(float h, float s, float v, float& r, float& g, float& b) noexcept {
    h = h - std::floor(h);
    s = clamp01(s);
    v = clamp01(v);
    if (s <= kEPS) {
        r = g = b = v;
        return;
    }
    const float hf = h * kHUE_SECTORS;
    const int i    = static_cast<int>(std::floor(hf)) % 6;
    const float f  = hf - std::floor(hf);
    const float p  = v * (1.0f - s);
    const float q  = v * (1.0f - s * f);
    const float t  = v * (1.0f - s * (1.0f - f));
    switch (i) {
        case 0: r = v; g = t; b = p; break;
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
    }
}

inline void rgb_to_lch(float r, float g, float b, float& l, float& c, float& h_rad) noexcept {
    const double rl = colors::srgb_to_linear(r);
    const double gl = colors::srgb_to_linear(g);
    const double bl = colors::srgb_to_linear(b);

    const double x = (0.4124564 * rl + 0.3575761 * gl + 0.1804375 * bl) / 0.95047;
    const double y = 0.2126729 * rl + 0.7151522 * gl + 0.0721750 * bl;
    const double z = (0.0193339 * rl + 0.1191920 * gl + 0.9503041 * bl) / 1.08883;

    const auto f = [](double t) {
        return t > kLAB_EPSILON ? std::cbrt(t) : (kLAB_KAPPA * t + kLAB_OFFSET) / kLAB_SCALE;
    };
    const double fx = f(x), fy = f(y), fz = f(z);
    const double L  = kLAB_SCALE * fy - kLAB_OFFSET;
    const double A  = 500.0 * (fx - fy);
    const double B  = 200.0 * (fy - fz);

    l     = static_cast<float>(std::clamp(L, 0.0, 100.0));
    c     = static_cast<float>(std::hypot(A, B));
    h_rad = static_cast<float>(std::atan2(B, A));
}

inline void lch_to_rgb(float l, float c, float h_rad, float& r, float& g, float& b) noexcept {
    const double L  = std::clamp(static_cast<double>(l), 0.0, 100.0);
    const double C  = std::max(0.0, static_cast<double>(c));
    const double A  = C * std::cos(static_cast<double>(h_rad));
    const double B  = C * std::sin(static_cast<double>(h_rad));

    const double fy = (L + kLAB_OFFSET) / kLAB_SCALE;
    const double fx = fy + A / 500.0;
    const double fz = fy - B / 200.0;

    const auto inv = [](double t) {
        const double t3 = t * t * t;
        return t3 > kLAB_EPSILON ? t3 : (kLAB_SCALE * t - kLAB_OFFSET) / kLAB_KAPPA;
    };
    const double x = inv(fx) * 0.95047;
    const double y = inv(fy);
    const double z = inv(fz) * 1.08883;

    const double rl =  3.2404542 * x - 1.5371385 * y - 0.4985314 * z;
    const double gl = -0.9692660 * x + 1.8760108 * y + 0.0415560 * z;
    const double bl =  0.0556434 * x - 0.2040259 * y + 1.0572252 * z;

    r = static_cast<float>(colors::linear_to_srgb(rl));
    g = static_cast<float>(colors::linear_to_srgb(gl));
    b = static_cast<float>(colors::linear_to_srgb(bl));
}

std::vector<CurvePoint> sanitize_curve(const std::vector<CurvePoint>& input) {
    std::vector<CurvePoint> pts;
    pts.reserve(std::min(input.size() + 2, kMAX_CURVE_POINTS));
    for (const auto& p : input)
        pts.push_back({clamp01(p.x), clamp01(p.y)});

    std::sort(pts.begin(), pts.end(), [](const CurvePoint& a, const CurvePoint& b) { return a.x < b.x; });

    std::vector<CurvePoint> dedup;
    for (const auto& p : pts) {
        if (!dedup.empty() && std::abs(p.x - dedup.back().x) < kCURVE_EPS)
            dedup.back().y = p.y;
        else
            dedup.push_back(p);
    }

    if (dedup.empty())
        return {{0.0f, 0.0f}, {1.0f, 1.0f}};
    if (dedup.front().x > kCURVE_EPS)
        dedup.insert(dedup.begin(), {0.0f, dedup.front().y});
    else
        dedup.front().x = 0.0f;
    if (dedup.back().x < 1.0f - kCURVE_EPS)
        dedup.push_back({1.0f, dedup.back().y});
    else
        dedup.back().x = 1.0f;
    return dedup;
}

bool is_lut_identity(const std::array<float, kLUT_SIZE>& lut) noexcept {
    for (std::size_t i = 0; i < kLUT_SIZE; ++i) {
        const float expected = static_cast<float>(i) / static_cast<float>(kLUT_SIZE - 1);
        if (std::abs(lut[i] - expected) > 1.5e-3f)
            return false;
    }
    return true;
}

void apply_channel_luts(colors::RgbaBuffer& dst, const colors::RgbaBuffer& src, ColorSpace space,
    const std::array<std::array<float, kLUT_SIZE>, kEDIT_CHANNEL_COUNT>& luts) {
    const std::array<bool, kEDIT_CHANNEL_COUNT> active{
        !is_lut_identity(luts[0]),
        !is_lut_identity(luts[1]),
        !is_lut_identity(luts[2]),
        !is_lut_identity(luts[3]),
    };
    if (!active[0] && !active[1] && !active[2] && !active[3]) {
        dst = src;
        return;
    }

    const std::size_t count = src.pixel_count();
    dst.width               = src.width;
    dst.height              = src.height;
    dst.downscaled          = src.downscaled;
    dst.pixels.resize(src.pixels.size());

    const std::uint8_t* in  = src.pixels.data();
    std::uint8_t* out       = dst.pixels.data();

    if (space == ColorSpace::Rgb) {
        std::array<std::uint8_t, kLUT_SIZE> lut_r{};
        std::array<std::uint8_t, kLUT_SIZE> lut_g{};
        std::array<std::uint8_t, kLUT_SIZE> lut_b{};
        for (std::size_t i = 0; i < kLUT_SIZE; ++i) {
            const float x = static_cast<float>(i) / static_cast<float>(kLUT_SIZE - 1);
            float r       = active[1] ? sample_lut(luts[1], x) : x;
            float g       = active[2] ? sample_lut(luts[2], x) : x;
            float b       = active[3] ? sample_lut(luts[3], x) : x;
            if (active[0]) {
                r = sample_lut(luts[0], r);
                g = sample_lut(luts[0], g);
                b = sample_lut(luts[0], b);
            }
            lut_r[i] = float_to_u8(r);
            lut_g[i] = float_to_u8(g);
            lut_b[i] = float_to_u8(b);
        }

        colors::parallel_for(count, count, [&](std::size_t b0, std::size_t b1) {
            for (std::size_t i = b0; i < b1; ++i) {
                const std::size_t idx = i * kBYTES_PER_PIXEL;
                out[idx + 0]          = lut_r[in[idx + 0]];
                out[idx + 1]          = lut_g[in[idx + 1]];
                out[idx + 2]          = lut_b[in[idx + 2]];
                out[idx + 3]          = in[idx + 3];
            }
        });
        return;
    }

    if (space == ColorSpace::Hsv) {
        colors::parallel_for(count, count, [&](std::size_t b0, std::size_t b1) {
            for (std::size_t i = b0; i < b1; ++i) {
                const std::size_t idx = i * kBYTES_PER_PIXEL;
                float h = 0.0f, s = 0.0f, v = 0.0f;
                rgb_to_hsv(in[idx + 0] / kU8_MAX_F, in[idx + 1] / kU8_MAX_F, in[idx + 2] / kU8_MAX_F, h, s, v);
                if (active[1])
                    h = sample_lut(luts[1], h);
                if (active[2])
                    s = sample_lut(luts[2], s);
                if (active[3])
                    v = sample_lut(luts[3], v);
                if (active[0])
                    v = sample_lut(luts[0], v);
                float r = 0.0f, g = 0.0f, b = 0.0f;
                hsv_to_rgb(h, s, v, r, g, b);
                out[idx + 0] = float_to_u8(r);
                out[idx + 1] = float_to_u8(g);
                out[idx + 2] = float_to_u8(b);
                out[idx + 3] = in[idx + 3];
            }
        });
        return;
    }

    // ColorSpace::Hcl (channel 0: master luminance, 1: chroma, 2: saturation, 3: luminance)
    colors::parallel_for(count, count, [&](std::size_t b0, std::size_t b1) {
        for (std::size_t i = b0; i < b1; ++i) {
            const std::size_t idx = i * kBYTES_PER_PIXEL;
            float l = 0.0f, c = 0.0f, h_rad = 0.0f;
            rgb_to_lch(in[idx + 0] / kU8_MAX_F, in[idx + 1] / kU8_MAX_F, in[idx + 2] / kU8_MAX_F, l, c, h_rad);

            float l_norm = clamp01(l / kLAB_L_MAX);
            float c_norm = clamp01(c / kMAX_CHROMA);
            const float denom = std::hypot(c, l);
            const float s_old = denom > kEPS ? clamp01(c / denom) : 0.0f;

            if (active[1])
                c_norm = sample_lut(luts[1], c_norm);
            float c_new = c_norm * kMAX_CHROMA;

            if (active[3])
                l_norm = sample_lut(luts[3], l_norm);
            if (active[0])
                l_norm = sample_lut(luts[0], l_norm);
            const float l_new = l_norm * kLAB_L_MAX;

            if (active[2]) {
                const float s_new = sample_lut(luts[2], s_old);
                if (s_old > kEPS)
                    c_new *= (s_new / s_old);
                else if (s_new > kEPS)
                    c_new = s_new * std::max(l_new, 10.0f);
            }

            float r = 0.0f, g = 0.0f, b = 0.0f;
            lch_to_rgb(l_new, c_new, h_rad, r, g, b);
            out[idx + 0] = float_to_u8(r);
            out[idx + 1] = float_to_u8(g);
            out[idx + 2] = float_to_u8(b);
            out[idx + 3] = in[idx + 3];
        }
    });
}

colors::RgbaBuffer apply_crop(const colors::RgbaBuffer& src, const CropEdit& e) {
    if (e.is_identity() || !src.valid())
        return src;
    const CropRect rect = crop_rect(src.width, src.height, e);
    if (rect.w <= 0 || rect.h <= 0 || (rect.x == 0 && rect.y == 0 && rect.w == src.width && rect.h == src.height))
        return src;
    const int x0 = rect.x;
    const int y0 = rect.y;
    const int nw = rect.w;
    const int nh = rect.h;

    colors::RgbaBuffer out;
    out.width      = nw;
    out.height     = nh;
    out.downscaled = src.downscaled;
    out.pixels.resize(out.pixel_count() * kBYTES_PER_PIXEL);

    const std::size_t src_stride = static_cast<std::size_t>(src.width) * kBYTES_PER_PIXEL;
    const std::size_t dst_stride = static_cast<std::size_t>(nw) * kBYTES_PER_PIXEL;
    const std::size_t x_off      = static_cast<std::size_t>(x0) * kBYTES_PER_PIXEL;

    colors::parallel_for(static_cast<std::size_t>(nh), out.pixel_count(), [&](std::size_t r0, std::size_t r1) {
        for (std::size_t row = r0; row < r1; ++row) {
            std::memcpy(out.pixels.data() + row * dst_stride,
                src.pixels.data() + (static_cast<std::size_t>(y0) + row) * src_stride + x_off, dst_stride);
        }
    });
    return out;
}

colors::RgbaBuffer apply_brightness_contrast(const colors::RgbaBuffer& src, const BrightnessContrastEdit& e) {
    if (e.is_identity() || !src.valid())
        return src;

    const float bright = e.brightness / kPERCENT_SCALE * 0.5f;
    const float inv_g  = 1.0f / std::clamp(e.gamma, kMIN_GAMMA, kMAX_GAMMA);
    const float c      = std::clamp(e.contrast, -kPERCENT_SCALE, kPERCENT_SCALE) / kPERCENT_SCALE;
    const float factor = (1.0f + c) / std::max(0.01f, 1.0f - 0.99f * c);

    std::array<std::uint8_t, kLUT_SIZE> lut{};
    for (std::size_t i = 0; i < kLUT_SIZE; ++i) {
        float v = static_cast<float>(i) / static_cast<float>(kLUT_SIZE - 1);
        v       = clamp01(v + bright);
        v       = std::pow(v, inv_g);
        v       = clamp01((v - 0.5f) * factor + 0.5f);
        lut[i]  = float_to_u8(v);
    }

    colors::RgbaBuffer dst;
    dst.width      = src.width;
    dst.height     = src.height;
    dst.downscaled = src.downscaled;
    dst.pixels.resize(src.pixels.size());
    const std::size_t count = src.pixel_count();
    const std::uint8_t* in  = src.pixels.data();
    std::uint8_t* out       = dst.pixels.data();

    colors::parallel_for(count, count, [&](std::size_t b0, std::size_t b1) {
        for (std::size_t i = b0; i < b1; ++i) {
            const std::size_t idx = i * kBYTES_PER_PIXEL;
            out[idx + 0]          = lut[in[idx + 0]];
            out[idx + 1]          = lut[in[idx + 1]];
            out[idx + 2]          = lut[in[idx + 2]];
            out[idx + 3]          = in[idx + 3];
        }
    });
    return dst;
}

colors::RgbaBuffer apply_hsv(const colors::RgbaBuffer& src, const HsvEdit& e) {
    if (e.is_identity() || !src.valid())
        return src;

    const float dh = e.hue / kDEG_FULL;
    const float ds = e.saturation / kPERCENT_SCALE;
    const float dv = e.value / kPERCENT_SCALE;

    colors::RgbaBuffer dst;
    dst.width      = src.width;
    dst.height     = src.height;
    dst.downscaled = src.downscaled;
    dst.pixels.resize(src.pixels.size());
    const std::size_t count = src.pixel_count();
    const std::uint8_t* in  = src.pixels.data();
    std::uint8_t* out       = dst.pixels.data();

    colors::parallel_for(count, count, [&](std::size_t b0, std::size_t b1) {
        for (std::size_t i = b0; i < b1; ++i) {
            const std::size_t idx = i * kBYTES_PER_PIXEL;
            float h = 0.0f, s = 0.0f, v = 0.0f;
            rgb_to_hsv(in[idx + 0] / kU8_MAX_F, in[idx + 1] / kU8_MAX_F, in[idx + 2] / kU8_MAX_F, h, s, v);
            h = h + dh;
            if (ds >= 0.0f)
                s = s + (1.0f - s) * ds * (s > kEPS ? 1.0f : 0.0f);
            else
                s = s * (1.0f + ds);
            if (dv >= 0.0f)
                v = clamp01(v + (1.0f - v) * dv * 0.85f + dv * 0.15f);
            else
                v = v * (1.0f + dv);
            float r = 0.0f, g = 0.0f, b = 0.0f;
            hsv_to_rgb(h, s, v, r, g, b);
            out[idx + 0] = float_to_u8(r);
            out[idx + 1] = float_to_u8(g);
            out[idx + 2] = float_to_u8(b);
            out[idx + 3] = in[idx + 3];
        }
    });
    return dst;
}

colors::RgbaBuffer apply_color_balance(const colors::RgbaBuffer& src, const ColorBalanceEdit& e) {
    if (e.is_identity() || !src.valid())
        return src;

    const float dr = e.red / kPERCENT_SCALE * 0.5f;
    const float dg = e.green / kPERCENT_SCALE * 0.5f;
    const float db = e.blue / kPERCENT_SCALE * 0.5f;

    colors::RgbaBuffer dst;
    dst.width      = src.width;
    dst.height     = src.height;
    dst.downscaled = src.downscaled;
    dst.pixels.resize(src.pixels.size());
    const std::size_t count = src.pixel_count();
    const std::uint8_t* in  = src.pixels.data();
    std::uint8_t* out       = dst.pixels.data();

    colors::parallel_for(count, count, [&](std::size_t b0, std::size_t b1) {
        for (std::size_t i = b0; i < b1; ++i) {
            const std::size_t idx = i * kBYTES_PER_PIXEL;
            float r               = in[idx + 0] / kU8_MAX_F;
            float g               = in[idx + 1] / kU8_MAX_F;
            float b               = in[idx + 2] / kU8_MAX_F;
            const float l_before  = kLUMA_R * r + kLUMA_G * g + kLUMA_B * b;

            // Midtone-weighted shift so black/white endpoints stay natural.
            const float weight = 1.0f - std::abs(2.0f * l_before - 1.0f) * 0.5f;
            r                  = clamp01(r + dr * weight);
            g                  = clamp01(g + dg * weight);
            b                  = clamp01(b + db * weight);

            if (e.preserve_luminosity) {
                const float l_after = kLUMA_R * r + kLUMA_G * g + kLUMA_B * b;
                const float diff    = l_before - l_after;
                r                   = clamp01(r + diff);
                g                   = clamp01(g + diff);
                b                   = clamp01(b + diff);
            }

            out[idx + 0] = float_to_u8(r);
            out[idx + 1] = float_to_u8(g);
            out[idx + 2] = float_to_u8(b);
            out[idx + 3] = in[idx + 3];
        }
    });
    return dst;
}

colors::RgbaBuffer apply_vibrance(const colors::RgbaBuffer& src, const VibranceEdit& e) {
    if (e.is_identity() || !src.valid())
        return src;

    const float vib = e.vibrance / kPERCENT_SCALE;
    const float sat = e.saturation / kPERCENT_SCALE;

    colors::RgbaBuffer dst;
    dst.width      = src.width;
    dst.height     = src.height;
    dst.downscaled = src.downscaled;
    dst.pixels.resize(src.pixels.size());
    const std::size_t count = src.pixel_count();
    const std::uint8_t* in  = src.pixels.data();
    std::uint8_t* out       = dst.pixels.data();

    colors::parallel_for(count, count, [&](std::size_t b0, std::size_t b1) {
        for (std::size_t i = b0; i < b1; ++i) {
            const std::size_t idx = i * kBYTES_PER_PIXEL;
            float r               = in[idx + 0] / kU8_MAX_F;
            float g               = in[idx + 1] / kU8_MAX_F;
            float b               = in[idx + 2] / kU8_MAX_F;

            const float mx   = std::max({r, g, b});
            const float mn   = std::min({r, g, b});
            const float s    = mx > kEPS ? (mx - mn) / mx : 0.0f;

            // Gentle skin-tone attenuation for positive vibrance on warm red/orange hues.
            float skin_guard = 1.0f;
            if (vib > 0.0f && r > g && g > b) {
                const float warm = clamp01((r - b) * 1.5f);
                skin_guard       = 1.0f - 0.35f * warm;
            }

            // Boosts mostly the muted colors, cuts mostly the vivid ones; scaling
            // toward the brightest channel keeps every channel in range.
            if (s > kEPS && std::abs(vib) > kEPS) {
                const float s_new = vib > 0.0f
                    ? 1.0f - std::pow(1.0f - s, 1.0f + kVIBRANCE_CURVE * vib * skin_guard)
                    : s * (1.0f + vib * s);
                const float k = s_new / s;
                r             = mx + (r - mx) * k;
                g             = mx + (g - mx) * k;
                b             = mx + (b - mx) * k;
            }

            if (std::abs(sat) > kEPS) {
                const float luma     = kLUMA_R * r + kLUMA_G * g + kLUMA_B * b;
                const float s_factor = 1.0f + sat;
                r                    = clamp01(luma + (r - luma) * s_factor);
                g                    = clamp01(luma + (g - luma) * s_factor);
                b                    = clamp01(luma + (b - luma) * s_factor);
            }

            out[idx + 0] = float_to_u8(r);
            out[idx + 1] = float_to_u8(g);
            out[idx + 2] = float_to_u8(b);
            out[idx + 3] = in[idx + 3];
        }
    });
    return dst;
}


struct ResizeKernel {
    float support = 2.0f;
    float b       = 0.0f;
    float c       = 0.5f;
    bool linear   = false;
};

ResizeKernel resize_kernel(ResizeMethod method) noexcept {
    switch (method) {
        case ResizeMethod::BicubicSmoother: return {2.0f, 1.0f, 0.0f, false};
        case ResizeMethod::Bicubic: return {2.0f, 1.0f / 3.0f, 1.0f / 3.0f, false};
        case ResizeMethod::Bilinear: return {1.0f, 0.0f, 0.0f, true};
        case ResizeMethod::BicubicSharper:
        case ResizeMethod::Nearest: break;
    }
    return {2.0f, 0.0f, 0.5f, false};
}

float resize_weight(const ResizeKernel& k, float x) noexcept {
    x = std::abs(x);
    if (k.linear)
        return x < 1.0f ? 1.0f - x : 0.0f;
    const float x2 = x * x;
    const float x3 = x2 * x;
    if (x < 1.0f)
        return ((12.0f - 9.0f * k.b - 6.0f * k.c) * x3 + (-18.0f + 12.0f * k.b + 6.0f * k.c) * x2 +
                   (6.0f - 2.0f * k.b)) / 6.0f;
    if (x < 2.0f)
        return ((-k.b - 6.0f * k.c) * x3 + (6.0f * k.b + 30.0f * k.c) * x2 + (-12.0f * k.b - 48.0f * k.c) * x +
                   (8.0f * k.b + 24.0f * k.c)) / 6.0f;
    return 0.0f;
}

struct AxisTaps {
    int in_len = 0;
    int stride = 0;
    std::vector<int> first;
    std::vector<int> count;
    std::vector<float> weights;
};

// The kernel widens when shrinking so every source pixel contributes.
AxisTaps build_axis_taps(int in_len, int out_len, const ResizeKernel& k) {
    AxisTaps t;
    t.in_len            = in_len;
    const float scale   = static_cast<float>(in_len) / static_cast<float>(out_len);
    const float stretch = std::max(scale, 1.0f);
    const float reach   = k.support * stretch;
    t.stride            = static_cast<int>(std::ceil(2.0f * reach)) + 2;
    t.first.resize(static_cast<std::size_t>(out_len));
    t.count.resize(static_cast<std::size_t>(out_len));
    t.weights.assign(static_cast<std::size_t>(out_len) * static_cast<std::size_t>(t.stride), 0.0f);

    for (int o = 0; o < out_len; ++o) {
        const float center = (static_cast<float>(o) + 0.5f) * scale;
        const int first    = static_cast<int>(std::ceil(center - reach - 0.5f));
        float* w           = &t.weights[static_cast<std::size_t>(o) * static_cast<std::size_t>(t.stride)];
        int n              = 0;
        float total        = 0.0f;
        for (; n < t.stride; ++n) {
            const float d = (static_cast<float>(first + n) + 0.5f - center) / stretch;
            if (d > k.support)
                break;
            w[n] = resize_weight(k, d);
            total += w[n];
        }
        if (std::abs(total) > kEPS) {
            for (int i = 0; i < n; ++i)
                w[i] /= total;
        }
        t.first[static_cast<std::size_t>(o)] = first;
        t.count[static_cast<std::size_t>(o)] = n;
    }
    return t;
}

using Px4 = std::array<float, 4>;

// One separable pass over premultiplied pixels.
template <class Load, class Store>
void resample_pass(bool horizontal, int out_w, int out_h, const AxisTaps& taps, Load load, Store store) {
    const std::size_t total = static_cast<std::size_t>(out_w) * static_cast<std::size_t>(out_h);
    colors::parallel_for(static_cast<std::size_t>(out_h), total, [&](std::size_t y0, std::size_t y1) {
        for (std::size_t yy = y0; yy < y1; ++yy) {
            const int y = static_cast<int>(yy);
            for (int x = 0; x < out_w; ++x) {
                const auto o     = static_cast<std::size_t>(horizontal ? x : y);
                const int first  = taps.first[o];
                const int n      = taps.count[o];
                const float* w   = &taps.weights[o * static_cast<std::size_t>(taps.stride)];
                Px4 acc{};
                for (int i = 0; i < n; ++i) {
                    const int idx = std::clamp(first + i, 0, taps.in_len - 1);
                    const Px4 v   = horizontal ? load(idx, y) : load(x, idx);
                    for (int c = 0; c < 4; ++c)
                        acc[static_cast<std::size_t>(c)] += w[i] * v[static_cast<std::size_t>(c)];
                }
                store(x, y, acc);
            }
        }
    });
}

colors::RgbaBuffer resize_nearest(const colors::RgbaBuffer& src, int out_w, int out_h) {
    colors::RgbaBuffer dst;
    dst.width      = out_w;
    dst.height     = out_h;
    dst.downscaled = src.downscaled;
    dst.pixels.resize(dst.pixel_count() * kBYTES_PER_PIXEL);
    const float sx = static_cast<float>(src.width) / static_cast<float>(out_w);
    const float sy = static_cast<float>(src.height) / static_cast<float>(out_h);
    colors::parallel_for(static_cast<std::size_t>(out_h), dst.pixel_count(), [&](std::size_t y0, std::size_t y1) {
        for (std::size_t y = y0; y < y1; ++y) {
            const int src_y = std::clamp(static_cast<int>((static_cast<float>(y) + 0.5f) * sy), 0, src.height - 1);
            for (int x = 0; x < out_w; ++x) {
                const int src_x = std::clamp(static_cast<int>((static_cast<float>(x) + 0.5f) * sx), 0, src.width - 1);
                std::memcpy(&dst.pixels[(y * static_cast<std::size_t>(out_w) + static_cast<std::size_t>(x)) * kBYTES_PER_PIXEL],
                    &src.pixels[(static_cast<std::size_t>(src_y) * static_cast<std::size_t>(src.width) +
                                    static_cast<std::size_t>(src_x)) * kBYTES_PER_PIXEL],
                    kBYTES_PER_PIXEL);
            }
        }
    });
    return dst;
}

colors::RgbaBuffer apply_resize(const colors::RgbaBuffer& src, const ResizeEdit& e) {
    if (e.is_identity() || !src.valid() || !rgba_byte_size(e.width, e.height))
        return src;
    if (e.width == src.width && e.height == src.height)
        return src;
    if (e.method == ResizeMethod::Nearest)
        return resize_nearest(src, e.width, e.height);

    const ResizeKernel kernel = resize_kernel(e.method);
    const bool do_h           = e.width != src.width;
    const bool do_v           = e.height != src.height;

    colors::RgbaBuffer dst;
    dst.width      = e.width;
    dst.height     = e.height;
    dst.downscaled = src.downscaled;
    dst.pixels.resize(dst.pixel_count() * kBYTES_PER_PIXEL);

    const std::uint8_t* in = src.pixels.data();
    const auto load_u8     = [&](int x, int y) -> Px4 {
        const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(src.width) +
                                    static_cast<std::size_t>(x)) * kBYTES_PER_PIXEL;
        const float a = in[idx + 3] / kU8_MAX_F;
        return {in[idx] / kU8_MAX_F * a, in[idx + 1] / kU8_MAX_F * a, in[idx + 2] / kU8_MAX_F * a, a};
    };
    std::uint8_t* out      = dst.pixels.data();
    const auto store_u8 = [&](int x, int y, const Px4& v) {
        const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(dst.width) +
                                    static_cast<std::size_t>(x)) * kBYTES_PER_PIXEL;
        const float a = clamp01(v[3]);
        const float inv = a > kEPS ? 1.0f / a : 0.0f;
        out[idx]     = float_to_u8(v[0] * inv);
        out[idx + 1] = float_to_u8(v[1] * inv);
        out[idx + 2] = float_to_u8(v[2] * inv);
        out[idx + 3] = float_to_u8(a);
    };

    if (do_h != do_v) {
        const AxisTaps taps = do_h ? build_axis_taps(src.width, e.width, kernel)
                                   : build_axis_taps(src.height, e.height, kernel);
        resample_pass(do_h, e.width, e.height, taps, load_u8, store_u8);
        return dst;
    }

    const AxisTaps taps_x = build_axis_taps(src.width, e.width, kernel);
    const AxisTaps taps_y = build_axis_taps(src.height, e.height, kernel);

    // The pass order that keeps the intermediate image smaller.
    const bool horizontal_first = static_cast<std::size_t>(e.width) * static_cast<std::size_t>(src.height) <=
                                  static_cast<std::size_t>(src.width) * static_cast<std::size_t>(e.height);
    const int mid_w = horizontal_first ? e.width : src.width;
    const int mid_h = horizontal_first ? src.height : e.height;

    constexpr float kU16_MAX_F = 65535.0f;
    std::vector<std::uint16_t> mid(static_cast<std::size_t>(mid_w) * static_cast<std::size_t>(mid_h) * 4);
    const auto store_mid = [&](int x, int y, const Px4& v) {
        const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(mid_w) +
                                    static_cast<std::size_t>(x)) * 4;
        for (std::size_t c = 0; c < 4; ++c)
            mid[idx + c] = static_cast<std::uint16_t>(std::lround(clamp01(v[c]) * kU16_MAX_F));
    };
    const auto load_mid = [&](int x, int y) -> Px4 {
        const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(mid_w) +
                                    static_cast<std::size_t>(x)) * 4;
        return {mid[idx] / kU16_MAX_F, mid[idx + 1] / kU16_MAX_F, mid[idx + 2] / kU16_MAX_F,
            mid[idx + 3] / kU16_MAX_F};
    };

    resample_pass(horizontal_first, mid_w, mid_h, horizontal_first ? taps_x : taps_y, load_u8, store_mid);
    resample_pass(!horizontal_first, e.width, e.height, horizontal_first ? taps_y : taps_x, load_mid, store_u8);
    return dst;
}

}  // namespace

bool CropEdit::is_identity() const noexcept {
    return x <= kEPS && y <= kEPS && w >= 1.0f - kEPS && h >= 1.0f - kEPS;
}

bool BrightnessContrastEdit::is_identity() const noexcept {
    return std::abs(brightness) <= kEPS && std::abs(gamma - 1.0f) <= kEPS && std::abs(contrast) <= kEPS;
}

bool HsvEdit::is_identity() const noexcept {
    return std::abs(hue) <= kEPS && std::abs(saturation) <= kEPS && std::abs(value) <= kEPS;
}

CurvesEdit::CurvesEdit() {
    reset_all();
}

void CurvesEdit::reset_channel(std::size_t channel) {
    if (channel < kEDIT_CHANNEL_COUNT)
        channels[channel] = {{0.0f, 0.0f}, {1.0f, 1.0f}};
}

void CurvesEdit::reset_all() {
    for (std::size_t c = 0; c < kEDIT_CHANNEL_COUNT; ++c)
        reset_channel(c);
}

bool CurvesEdit::is_identity() const noexcept {
    for (const auto& ch : channels) {
        if (ch.size() != 2)
            return false;
        if (std::abs(ch[0].x) > kEPS || std::abs(ch[0].y) > kEPS)
            return false;
        if (std::abs(ch[1].x - 1.0f) > kEPS || std::abs(ch[1].y - 1.0f) > kEPS)
            return false;
    }
    return true;
}

bool ChannelLevels::is_identity() const noexcept {
    return std::abs(in_black) <= kEPS && std::abs(gamma - 1.0f) <= kEPS && std::abs(in_white - 1.0f) <= kEPS &&
           std::abs(out_black) <= kEPS && std::abs(out_white - 1.0f) <= kEPS;
}

void LevelsEdit::reset_channel(std::size_t channel) {
    if (channel < kEDIT_CHANNEL_COUNT)
        channels[channel] = ChannelLevels{};
}

void LevelsEdit::reset_all() {
    for (std::size_t c = 0; c < kEDIT_CHANNEL_COUNT; ++c)
        reset_channel(c);
}

bool LevelsEdit::is_identity() const noexcept {
    for (const auto& ch : channels)
        if (!ch.is_identity())
            return false;
    return true;
}

bool ColorBalanceEdit::is_identity() const noexcept {
    return std::abs(red) <= kEPS && std::abs(green) <= kEPS && std::abs(blue) <= kEPS;
}

bool VibranceEdit::is_identity() const noexcept {
    return std::abs(vibrance) <= kEPS && std::abs(saturation) <= kEPS;
}

bool ResizeEdit::is_identity() const noexcept {
    return width <= 0 || height <= 0;
}

bool is_identity(const EditAction& action) noexcept {
    return std::visit([](const auto& a) { return a.is_identity(); }, action);
}

CropRect crop_rect(int width, int height, const CropEdit& e) noexcept {
    if (width <= 0 || height <= 0)
        return {};
    if (e.is_identity())
        return {0, 0, width, height};
    const int x0 = std::clamp(static_cast<int>(std::lround(e.x * width)), 0, width - 1);
    const int y0 = std::clamp(static_cast<int>(std::lround(e.y * height)), 0, height - 1);
    const int x1 = std::clamp(static_cast<int>(std::lround((e.x + e.w) * width)), x0 + 1, width);
    const int y1 = std::clamp(static_cast<int>(std::lround((e.y + e.h) * height)), y0 + 1, height);
    return {x0, y0, x1 - x0, y1 - y0};
}

std::pair<int, int> resize_dimensions(
    int base_w, int base_h, int value, bool set_width, int other, bool keep_aspect) noexcept {
    const auto clamp_side = [](long long v) {
        return static_cast<int>(std::clamp<long long>(v, 1, kMAX_IMAGE_DIMENSION));
    };
    int w = clamp_side(set_width ? value : other);
    int h = clamp_side(set_width ? other : value);
    if (keep_aspect && base_w > 0 && base_h > 0) {
        if (set_width)
            h = clamp_side(std::llround(static_cast<double>(w) * base_h / base_w));
        else
            w = clamp_side(std::llround(static_cast<double>(h) * base_w / base_h));
    }

    const auto pixels = static_cast<unsigned long long>(w) * static_cast<unsigned long long>(h);
    if (pixels > kMAX_IMAGE_PIXELS) {
        if (keep_aspect) {
            const double k = std::sqrt(static_cast<double>(kMAX_IMAGE_PIXELS) / static_cast<double>(pixels));
            w              = std::max(1, static_cast<int>(std::floor(w * k)));
            h              = std::max(1, static_cast<int>(std::floor(h * k)));
        } else if (set_width) {
            w = std::max(1, static_cast<int>(kMAX_IMAGE_PIXELS / static_cast<std::size_t>(h)));
        } else {
            h = std::max(1, static_cast<int>(kMAX_IMAGE_PIXELS / static_cast<std::size_t>(w)));
        }
    }
    return {w, h};
}

std::pair<int, int> edited_dimensions(
    int width, int height,
    const std::vector<EditAction>& actions,
    const std::optional<EditAction>& preview) noexcept {
    if (width <= 0 || height <= 0)
        return {0, 0};
    auto apply_dim = [&](const EditAction& action) {
        if (const auto* crop = std::get_if<CropEdit>(&action); crop && !crop->is_identity()) {
            const CropRect rect = crop_rect(width, height, *crop);
            width               = rect.w;
            height              = rect.h;
        } else if (const auto* resize = std::get_if<ResizeEdit>(&action); resize && !resize->is_identity()) {
            width  = resize->width;
            height = resize->height;
        }
    };
    for (const auto& action : actions)
        apply_dim(action);
    if (preview && !is_identity(*preview))
        apply_dim(*preview);
    return {width, height};
}

void EditHistory::push(EditAction action) {
    if (is_identity(action))
        return;
    m_actions.push_back(std::move(action));
    m_redo.clear();
    m_redo_state_ids.clear();
    m_state_id = m_next_state_id++;
    m_state_stack.push_back(m_state_id);
}

bool EditHistory::undo() {
    if (m_actions.empty())
        return false;
    m_redo.push_back(std::move(m_actions.back()));
    m_actions.pop_back();
    m_redo_state_ids.push_back(m_state_stack.back());
    m_state_stack.pop_back();
    m_state_id = m_state_stack.back();
    return true;
}

bool EditHistory::redo() {
    if (m_redo.empty())
        return false;
    m_actions.push_back(std::move(m_redo.back()));
    m_redo.pop_back();
    m_state_id = m_redo_state_ids.back();
    m_redo_state_ids.pop_back();
    m_state_stack.push_back(m_state_id);
    return true;
}

void EditHistory::clear() {
    m_actions.clear();
    m_redo.clear();
    m_state_stack.assign(1, 0);
    m_redo_state_ids.clear();
    m_state_id       = 0;
    m_saved_state_id = 0;
}

std::array<float, kLUT_SIZE> build_curve_lut(const std::vector<CurvePoint>& points) {
    const auto pts = sanitize_curve(points);
    const std::size_t n = pts.size();
    std::array<float, kLUT_SIZE> lut{};

    if (n == 2) {
        const float dx = std::max(kEPS, pts[1].x - pts[0].x);
        const float dy = pts[1].y - pts[0].y;
        for (std::size_t i = 0; i < kLUT_SIZE; ++i) {
            const float x = static_cast<float>(i) / static_cast<float>(kLUT_SIZE - 1);
            lut[i]        = clamp01(pts[0].y + (x - pts[0].x) / dx * dy);
        }
        return lut;
    }

    // Fritsch-Carlson monotone cubic Hermite tangents prevent overshoot.
    std::vector<float> h(n - 1);
    std::vector<float> d(n - 1);
    for (std::size_t i = 0; i + 1 < n; ++i) {
        h[i] = std::max(kEPS, pts[i + 1].x - pts[i].x);
        d[i] = (pts[i + 1].y - pts[i].y) / h[i];
    }

    std::vector<float> m(n, 0.0f);
    m[0]     = d[0];
    m[n - 1] = d[n - 2];
    for (std::size_t i = 1; i + 1 < n; ++i) {
        if (d[i - 1] * d[i] <= 0.0f) {
            m[i] = 0.0f;
        } else {
            const float w1 = 2.0f * h[i] + h[i - 1];
            const float w2 = h[i] + 2.0f * h[i - 1];
            m[i]           = (w1 + w2) / (w1 / d[i - 1] + w2 / d[i]);
        }
    }

    for (std::size_t i = 0; i + 1 < n; ++i) {
        if (std::abs(d[i]) <= kEPS) {
            m[i]     = 0.0f;
            m[i + 1] = 0.0f;
        } else {
            const float a = m[i] / d[i];
            const float b = m[i + 1] / d[i];
            const float s = a * a + b * b;
            if (s > 9.0f) {
                const float tau = 3.0f / std::sqrt(s);
                m[i]            = tau * a * d[i];
                m[i + 1]        = tau * b * d[i];
            }
        }
    }

    std::size_t seg = 0;
    for (std::size_t i = 0; i < kLUT_SIZE; ++i) {
        const float x = static_cast<float>(i) / static_cast<float>(kLUT_SIZE - 1);
        while (seg + 2 < n && x > pts[seg + 1].x)
            ++seg;
        const float t   = std::clamp((x - pts[seg].x) / h[seg], 0.0f, 1.0f);
        const float t2  = t * t;
        const float t3  = t2 * t;
        const float h00 = 2.0f * t3 - 3.0f * t2 + 1.0f;
        const float h10 = t3 - 2.0f * t2 + t;
        const float h01 = -2.0f * t3 + 3.0f * t2;
        const float h11 = t3 - t2;
        const float y   = h00 * pts[seg].y + h10 * h[seg] * m[seg] + h01 * pts[seg + 1].y + h11 * h[seg] * m[seg + 1];
        lut[i]          = clamp01(y);
    }
    return lut;
}

std::array<float, kLUT_SIZE> build_levels_lut(const ChannelLevels& lv) {
    std::array<float, kLUT_SIZE> lut{};
    const float in_b  = clamp01(lv.in_black);
    const float in_w  = std::max(in_b + kCURVE_EPS, clamp01(lv.in_white));
    const float inv_g = 1.0f / std::clamp(lv.gamma, kMIN_GAMMA, kMAX_GAMMA);
    const float out_b = clamp01(lv.out_black);
    const float out_w = clamp01(lv.out_white);
    const float span  = in_w - in_b;

    for (std::size_t i = 0; i < kLUT_SIZE; ++i) {
        const float x = static_cast<float>(i) / static_cast<float>(kLUT_SIZE - 1);
        const float t = clamp01((x - in_b) / span);
        const float g = std::pow(t, inv_g);
        lut[i]        = clamp01(out_b + g * (out_w - out_b));
    }
    return lut;
}

std::string build_curve_svg_path(const std::vector<CurvePoint>& points, float width, float height) {
    const auto lut = build_curve_lut(points);
    std::string path;
    path.reserve(2048);
    char buf[48];
    constexpr int kSTEPS = 64;
    for (int i = 0; i <= kSTEPS; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSTEPS);
        const float y = sample_lut(lut, t);
        const float px = t * width;
        const float py = (1.0f - y) * height;
        std::snprintf(buf, sizeof(buf), "%c%.1f %.1f ", i == 0 ? 'M' : 'L', px, py);
        path += buf;
    }
    return path;
}

std::string build_channel_histogram_path(
    const colors::RgbaBuffer& image, ColorSpace space, int channel, float width, float height) {
    if (!image.valid() || width <= 0.0f || height <= 0.0f)
        return {};

    std::array<std::uint64_t, kHIST_BINS> bins{};
    const std::size_t count = image.pixel_count();
    const std::size_t step  = std::max<std::size_t>(1, count / 131072);
    const std::uint8_t* p   = image.pixels.data();

    for (std::size_t i = 0; i < count; i += step) {
        const std::size_t idx = i * kBYTES_PER_PIXEL;
        const float r         = p[idx + 0] / kU8_MAX_F;
        const float g         = p[idx + 1] / kU8_MAX_F;
        const float b         = p[idx + 2] / kU8_MAX_F;
        float val             = 0.0f;

        if (space == ColorSpace::Rgb) {
            if (channel == 1)
                val = r;
            else if (channel == 2)
                val = g;
            else if (channel == 3)
                val = b;
            else
                val = kLUMA_R * r + kLUMA_G * g + kLUMA_B * b;
        } else if (space == ColorSpace::Hsv) {
            float h = 0.0f, s = 0.0f, v = 0.0f;
            rgb_to_hsv(r, g, b, h, s, v);
            if (channel == 1)
                val = h;
            else if (channel == 2)
                val = s;
            else
                val = v;
        } else {
            float l = 0.0f, c = 0.0f, h_rad = 0.0f;
            rgb_to_lch(r, g, b, l, c, h_rad);
            if (channel == 1)
                val = clamp01(c / kMAX_CHROMA);
            else if (channel == 2) {
                const float denom = std::hypot(c, l);
                val               = denom > kEPS ? clamp01(c / denom) : 0.0f;
            } else {
                val = clamp01(l / kLAB_L_MAX);
            }
        }

        const auto bin = std::min<std::size_t>(
            kHIST_BINS - 1, static_cast<std::size_t>(clamp01(val) * static_cast<float>(kHIST_BINS - 1)));
        ++bins[bin];
    }

    const std::uint64_t peak = *std::max_element(bins.begin(), bins.end());
    if (peak == 0)
        return {};

    std::string path;
    path.reserve(2048);
    char buf[48];
    std::snprintf(buf, sizeof(buf), "M0 %.1f ", height);
    path += buf;
    for (std::size_t i = 0; i < kHIST_BINS; ++i) {
        const float px = static_cast<float>(i) / static_cast<float>(kHIST_BINS - 1) * width;
        const float h  = static_cast<float>(bins[i]) / static_cast<float>(peak) * (height * 0.85f);
        std::snprintf(buf, sizeof(buf), "L%.1f %.1f ", px, height - h);
        path += buf;
    }
    std::snprintf(buf, sizeof(buf), "L%.1f %.1f Z", width, height);
    path += buf;
    return path;
}

colors::RgbaBuffer apply_edit_action(const colors::RgbaBuffer& src, const EditAction& action) {
    if (!src.valid() || is_identity(action))
        return src;

    return std::visit(
        [&src](const auto& a) -> colors::RgbaBuffer {
            using T = std::decay_t<decltype(a)>;
            if constexpr (std::is_same_v<T, CropEdit>) {
                return apply_crop(src, a);
            } else if constexpr (std::is_same_v<T, BrightnessContrastEdit>) {
                return apply_brightness_contrast(src, a);
            } else if constexpr (std::is_same_v<T, HsvEdit>) {
                return apply_hsv(src, a);
            } else if constexpr (std::is_same_v<T, CurvesEdit>) {
                std::array<std::array<float, kLUT_SIZE>, kEDIT_CHANNEL_COUNT> luts{};
                for (std::size_t c = 0; c < kEDIT_CHANNEL_COUNT; ++c)
                    luts[c] = build_curve_lut(a.channels[c]);
                colors::RgbaBuffer dst;
                apply_channel_luts(dst, src, a.space, luts);
                return dst;
            } else if constexpr (std::is_same_v<T, LevelsEdit>) {
                std::array<std::array<float, kLUT_SIZE>, kEDIT_CHANNEL_COUNT> luts{};
                for (std::size_t c = 0; c < kEDIT_CHANNEL_COUNT; ++c)
                    luts[c] = build_levels_lut(a.channels[c]);
                colors::RgbaBuffer dst;
                apply_channel_luts(dst, src, a.space, luts);
                return dst;
            } else if constexpr (std::is_same_v<T, ColorBalanceEdit>) {
                return apply_color_balance(src, a);
            } else if constexpr (std::is_same_v<T, ResizeEdit>) {
                return apply_resize(src, a);
            } else {
                return apply_vibrance(src, a);
            }
        },
        action);
}

colors::RgbaBuffer apply_edit_stack(
    const colors::RgbaBuffer& original,
    const std::vector<EditAction>& actions,
    const std::optional<EditAction>& preview) {
    if (!original.valid())
        return original;
    colors::RgbaBuffer cur = original;
    for (const auto& action : actions)
        cur = apply_edit_action(cur, action);
    if (preview && !is_identity(*preview))
        cur = apply_edit_action(cur, *preview);
    return cur;
}

}  // namespace biv::edit
