#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

#include "config.hpp"

namespace biv {
namespace colors {

// Worker-thread cap for parallel_for(), defaulting to kDEFAULT_PARALLEL_THREADS
// and overridable at startup via set_thread_count() (wired to the -j/--jobs
// CLI flag in main.cpp).
inline std::atomic<std::size_t>& thread_count_slot() {
    static std::atomic<std::size_t> count{kDEFAULT_PARALLEL_THREADS};
    return count;
}

inline void set_thread_count(std::size_t n) noexcept {
    thread_count_slot().store(std::max<std::size_t>(1, n), std::memory_order_relaxed);
}

inline std::size_t thread_count() noexcept {
    return thread_count_slot().load(std::memory_order_relaxed);
}

struct RgbaBuffer {
    int width  = 0;
    int height = 0;
    std::vector<std::uint8_t> pixels;  // RGBA8, width*height*4 bytes
    // True when the pixels are a smaller version of the image they came from.
    bool downscaled = false;

    [[nodiscard]] std::size_t pixel_count() const noexcept {
        return static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    }

    [[nodiscard]] bool valid() const noexcept {
        return width > 0 && height > 0 && pixels.size() == pixel_count() * kBYTES_PER_PIXEL;
    }
};

inline double srgb_to_linear(double value) noexcept {
    return value > 0.04045 ? std::pow((value + 0.055) / 1.055, 2.4) : value / 12.92;
}

inline double linear_to_srgb(double value) noexcept {
    value = std::clamp(value, 0.0, 1.0);
    return value > 0.0031308 ? 1.055 * std::pow(value, 1.0 / 2.4) - 0.055 : 12.92 * value;
}

// Splits [0, count) into contiguous chunks and runs fn(begin, end) on each,
// in parallel once `total_work` is big enough to amortise thread startup.
template <class F>
void parallel_for(std::size_t count, std::size_t total_work, F&& fn) {
    const std::size_t nt = std::min(thread_count(), count);
    if (nt <= 1 || total_work < kPARALLEL_THRESHOLD) {
        fn(std::size_t{0}, count);
        return;
    }
    const std::size_t chunk = (count + nt - 1) / nt;
    std::vector<std::jthread> pool;  // joins on scope exit
    pool.reserve(nt - 1);
    for (std::size_t t = 1; t < nt; ++t) {
        const std::size_t b = t * chunk;
        const std::size_t e = std::min(count, b + chunk);
        if (b >= e)
            break;
        pool.emplace_back([&fn, b, e] { fn(b, e); });
    }
    fn(std::size_t{0}, std::min(count, chunk));
}

// Integer Rec.709 luma (weights 54/183/19 of 256), result in [0, 255].
inline std::uint8_t luma8(std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept {
    return static_cast<std::uint8_t>((kLUMA_INT_R * r + kLUMA_INT_G * g + kLUMA_INT_B * b + kLUMA_INT_ROUND) >> 8);
}

// Applies the same content transforms used by the viewport: horizontal/vertical
// flips followed by clockwise rotation. Zoom and pan are intentionally excluded.
inline RgbaBuffer apply_orientation(const RgbaBuffer& src, int rotation_degrees, bool flip_h, bool flip_v) {
    if (!src.valid())
        return src;

    rotation_degrees %= 360;
    if (rotation_degrees < 0)
        rotation_degrees += 360;
    if (!flip_h && !flip_v && rotation_degrees == 0)
        return src;

    const int src_w = src.width;
    const int src_h = src.height;
    const bool swap_dims = rotation_degrees == 90 || rotation_degrees == 270;

    RgbaBuffer out;
    out.width = swap_dims ? src_h : src_w;
    out.height = swap_dims ? src_w : src_h;
    out.pixels.resize(out.pixel_count() * kBYTES_PER_PIXEL);

    const std::size_t src_stride = static_cast<std::size_t>(src_w) * kBYTES_PER_PIXEL;
    const std::size_t dst_stride = static_cast<std::size_t>(out.width) * kBYTES_PER_PIXEL;
    const std::uint8_t* p = src.pixels.data();
    std::uint8_t* d = out.pixels.data();

    parallel_for(static_cast<std::size_t>(src_h), src.pixel_count(), [&](std::size_t y0, std::size_t y1) {
        for (std::size_t y = y0; y < y1; ++y) {
            for (int x = 0; x < src_w; ++x) {
                const int sx = flip_h ? src_w - 1 - x : x;
                const int sy = flip_v ? src_h - 1 - static_cast<int>(y) : static_cast<int>(y);

                int dx = 0;
                int dy = 0;
                switch (rotation_degrees) {
                    case 90:
                        dx = src_h - 1 - sy;
                        dy = sx;
                        break;
                    case 180:
                        dx = src_w - 1 - sx;
                        dy = src_h - 1 - sy;
                        break;
                    case 270:
                        dx = sy;
                        dy = src_w - 1 - sx;
                        break;
                    default:
                        dx = sx;
                        dy = sy;
                        break;
                }

                const auto* in = p + y * src_stride + static_cast<std::size_t>(x) * kBYTES_PER_PIXEL;
                auto* out_px = d + static_cast<std::size_t>(dy) * dst_stride + static_cast<std::size_t>(dx) * kBYTES_PER_PIXEL;
                std::copy_n(in, kBYTES_PER_PIXEL, out_px);
            }
        }
    });

    return out;
}

}  // namespace colors
}  // namespace biv

// Much of the image code names these types and helpers unqualified.
using namespace biv::colors;
