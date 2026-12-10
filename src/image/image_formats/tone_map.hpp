#pragma once

// HDR transfer-function decoding, wide-gamut conversion, and ACES filmic
// tone mapping to sRGB RGBA8.

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "config.hpp"
#include "util/color.hpp"

namespace biv::image_formats {

enum class HdrTransfer { Linear, Pq, Hlg };

inline float pq_to_linear(float v) noexcept {
    constexpr float kM1             = 0.1593017578125f;
    constexpr float kM2             = 78.84375f;
    constexpr float kC1             = 0.8359375f;
    constexpr float kC2             = 18.8515625f;
    constexpr float kC3             = 18.6875f;
    constexpr float kPQ_PEAK_NITS   = 10000.0f;
    constexpr float kSDR_WHITE_NITS = 203.0f;
    v               = std::clamp(v, 0.0f, 1.0f);
    const float vp  = std::pow(v, 1.0f / kM2);
    const float num = std::max(vp - kC1, 0.0f);
    const float den = std::max(kC2 - kC3 * vp, 1e-6f);
    const float l   = std::pow(num / den, 1.0f / kM1);
    return l * (kPQ_PEAK_NITS / kSDR_WHITE_NITS);
}

inline float hlg_oetf_inv(float v) noexcept {
    constexpr float kA = 0.17883277f;
    constexpr float kB = 0.28466892f;
    constexpr float kC = 0.55991073f;
    v = std::clamp(v, 0.0f, 1.0f);
    if (v <= 0.5f)
        return (v * v) / 3.0f;
    return (std::exp((v - kC) / kA) + kB) / 12.0f;
}

inline void bt2020_to_bt709(float& r, float& g, float& b) noexcept {
    const float nr =  1.6604910f * r - 0.5876411f * g - 0.0728499f * b;
    const float ng = -0.1245505f * r + 1.1328999f * g - 0.0083494f * b;
    const float nb = -0.0181508f * r - 0.1005789f * g + 1.1187297f * b;
    r = std::max(nr, 0.0f);
    g = std::max(ng, 0.0f);
    b = std::max(nb, 0.0f);
}

inline float aces_tonemap(float x) noexcept {
    x = std::max(x, 0.0f);
    const float num = x * (2.51f * x + 0.03f);
    const float den = x * (2.43f * x + 0.59f) + 0.14f;
    return std::clamp(num / den, 0.0f, 1.0f);
}

inline std::uint8_t linear_to_srgb_u8(float c) noexcept {
    c = std::clamp(c, 0.0f, 1.0f);
    const float s = c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
    return static_cast<std::uint8_t>(std::lround(std::clamp(s, 0.0f, 1.0f) * kU8_MAX_F));
}

inline void tonemap_pixel(
    float r, float g, float b, float a, HdrTransfer transfer, bool bt2020, std::uint8_t* dst) noexcept {
    if (transfer == HdrTransfer::Pq) {
        r = pq_to_linear(r);
        g = pq_to_linear(g);
        b = pq_to_linear(b);
    } else if (transfer == HdrTransfer::Hlg) {
        r = hlg_oetf_inv(r);
        g = hlg_oetf_inv(g);
        b = hlg_oetf_inv(b);
        const float lum  = 0.2627f * r + 0.6780f * g + 0.0593f * b;
        const float gain = lum > 0.0f ? std::pow(lum, 0.2f) * 3.5f : 0.0f;
        r *= gain;
        g *= gain;
        b *= gain;
    }
    if (bt2020)
        bt2020_to_bt709(r, g, b);

    dst[0] = linear_to_srgb_u8(aces_tonemap(r));
    dst[1] = linear_to_srgb_u8(aces_tonemap(g));
    dst[2] = linear_to_srgb_u8(aces_tonemap(b));
    dst[3] = static_cast<std::uint8_t>(std::lround(std::clamp(a, 0.0f, 1.0f) * kU8_MAX_F));
}

inline colors::RgbaBuffer tonemap_rgba_f32(
    const float* rgba, int width, int height, HdrTransfer transfer, bool bt2020) {
    colors::RgbaBuffer out;
    out.width  = width;
    out.height = height;
    const std::size_t n = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    out.pixels.resize(n * kBYTES_PER_PIXEL);

    colors::parallel_for(n, n, [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            const float* src = rgba + i * kBYTES_PER_PIXEL;
            tonemap_pixel(src[0], src[1], src[2], src[3], transfer, bt2020,
                out.pixels.data() + i * kBYTES_PER_PIXEL);
        }
    });
    return out;
}

inline colors::RgbaBuffer tonemap_rgba_u16(const std::uint16_t* rgba, int width, int height, std::size_t row_bytes,
    int bit_depth, HdrTransfer transfer, bool bt2020) {
    colors::RgbaBuffer out;
    out.width  = width;
    out.height = height;
    const std::size_t n = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    out.pixels.resize(n * kBYTES_PER_PIXEL);

    const float inv_max = 1.0f / static_cast<float>((1u << std::clamp(bit_depth, 8, 16)) - 1u);
    const auto* base    = reinterpret_cast<const std::uint8_t*>(rgba);

    colors::parallel_for(static_cast<std::size_t>(height), n, [&](std::size_t y_begin, std::size_t y_end) {
        for (std::size_t y = y_begin; y < y_end; ++y) {
            const auto* row       = reinterpret_cast<const std::uint16_t*>(base + y * row_bytes);
            std::uint8_t* dst_row = out.pixels.data() + y * static_cast<std::size_t>(width) * kBYTES_PER_PIXEL;
            for (int x = 0; x < width; ++x) {
                const std::uint16_t* src = row + static_cast<std::size_t>(x) * kBYTES_PER_PIXEL;
                tonemap_pixel(static_cast<float>(src[0]) * inv_max, static_cast<float>(src[1]) * inv_max,
                    static_cast<float>(src[2]) * inv_max, static_cast<float>(src[3]) * inv_max, transfer, bt2020,
                    dst_row + static_cast<std::size_t>(x) * kBYTES_PER_PIXEL);
            }
        }
    });
    return out;
}

}  // namespace biv::image_formats
