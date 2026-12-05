#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "util/color.hpp"

namespace biv::channel {

inline constexpr int kVECTORSCOPE_SIZE = 320;

struct VectorscopeMarker {
    float x = 0.0f;
    float y = 0.0f;
};

inline VectorscopeMarker vectorscope_marker_pos(std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    constexpr double mid = kVECTORSCOPE_SIZE / 2.0;
    const double cb      = -0.168736 * r - 0.331264 * g + 0.5 * b;
    const double cr      = 0.5 * r - 0.418688 * g - 0.081312 * b;
    const double x       = std::clamp(mid + cb * mid / 128.0, 0.0, static_cast<double>(kVECTORSCOPE_SIZE));
    const double y       = std::clamp(mid - cr * mid / 128.0, 0.0, static_cast<double>(kVECTORSCOPE_SIZE));
    return {static_cast<float>(x), static_cast<float>(y)};
}

// Chroma distribution of an image, drawn the way video vectorscopes do: blue
// difference on the horizontal axis, red difference on the vertical axis,
// brighter where more pixels land. The result is a square RGBA image with a
// graticule and color targets.
inline colors::RgbaBuffer compute_vectorscope(const colors::RgbaBuffer& src) {
    constexpr int n      = kVECTORSCOPE_SIZE;
    constexpr double mid = n / 2.0;

    const auto project = [](double r, double g, double b) {
        const double cb = -0.168736 * r - 0.331264 * g + 0.5 * b;
        const double cr = 0.5 * r - 0.418688 * g - 0.081312 * b;
        return std::pair{mid + cb * mid / 128.0, mid - cr * mid / 128.0};
    };

    std::vector<std::uint32_t> counts(static_cast<std::size_t>(n) * n, 0);
    std::uint32_t peak = 0;
    const std::size_t total = src.pixel_count();
    const std::size_t step  = std::max<std::size_t>(1, total / 4'000'000);
    for (std::size_t i = 0; i < total; i += step) {
        const std::uint8_t* p = src.pixels.data() + i * kBYTES_PER_PIXEL;
        if (p[3] == 0)
            continue;
        const auto [fx, fy] = project(p[0], p[1], p[2]);
        const int x         = std::clamp(static_cast<int>(fx), 0, n - 1);
        const int y         = std::clamp(static_cast<int>(fy), 0, n - 1);
        peak                = std::max(peak, ++counts[static_cast<std::size_t>(y) * n + x]);
    }

    colors::RgbaBuffer out;
    out.width  = n;
    out.height = n;
    out.pixels.assign(out.pixel_count() * kBYTES_PER_PIXEL, 0);

    const auto put = [&](int x, int y, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
        if (x < 0 || y < 0 || x >= n || y >= n)
            return;
        std::uint8_t* p = out.pixels.data() + (static_cast<std::size_t>(y) * n + x) * kBYTES_PER_PIXEL;
        p[0] = r;
        p[1] = g;
        p[2] = b;
        p[3] = a;
    };

    // Graticule: outer circle, half circle and the axes.
    for (const double radius : {mid - 1.0, mid / 2.0}) {
        const int steps = static_cast<int>(radius * 12);
        for (int i = 0; i < steps; ++i) {
            const double t = 2.0 * 3.14159265358979323846 * i / steps;
            put(static_cast<int>(mid + radius * std::cos(t)), static_cast<int>(mid + radius * std::sin(t)), 150, 150,
                150, 110);
        }
    }
    for (int i = 0; i < n; ++i) {
        put(i, n / 2, 150, 150, 150, 80);
        put(n / 2, i, 150, 150, 150, 80);
    }

    // Skin-tone line along the 123 deg +I axis, drawn beneath the trace.
    constexpr double skin_cos = -0.544639035;
    constexpr double skin_sin = -0.838670568;
    const int skin_end        = static_cast<int>(mid);
    for (int y = 0; y <= skin_end; ++y) {
        for (int x = 0; x <= skin_end; ++x) {
            const double px_dx = (x + 0.5) - mid;
            const double px_dy = (y + 0.5) - mid;
            const double proj  = std::clamp(px_dx * skin_cos + px_dy * skin_sin, 0.0, mid - 1.0);
            const double dist  = std::hypot(px_dx - proj * skin_cos, px_dy - proj * skin_sin);
            if (dist < 1.0) {
                const auto a = static_cast<std::uint8_t>(95.0 * (1.0 - dist));
                const auto* cur =
                    out.pixels.data() + (static_cast<std::size_t>(y) * n + x) * kBYTES_PER_PIXEL;
                if (a > cur[3])
                    put(x, y, 220, 175, 135, a);
            }
        }
    }

    // Constant-luma light green nudged toward the hue the point sits at.
    const auto trace_color = [&](double dx, double dy) {
        constexpr double luma = 0.299 * 120 + 0.587 * 255 + 0.114 * 140;
        constexpr double tint = 55.0;
        const double dist     = std::hypot(dx, dy);
        const double k        = dist > 0.0 ? tint * std::min(1.0, dist / 40.0) / dist : 0.0;
        const double cb       = dx * k;
        const double cr       = dy * k;
        const auto clamp8     = [](double c) { return static_cast<std::uint8_t>(std::clamp(c, 0.0, 255.0)); };
        return std::array<std::uint8_t, 3>{clamp8(luma + 1.402 * cr), clamp8(luma - 0.344136 * cb - 0.714136 * cr),
            clamp8(luma + 1.772 * cb)};
    };

    // Trace.
    if (peak > 0) {
        const double scale = 1.0 / std::log1p(static_cast<double>(peak));
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                const std::uint32_t c = counts[static_cast<std::size_t>(y) * n + x];
                if (c == 0)
                    continue;
                const double v = std::clamp(0.35 + 0.65 * std::log1p(static_cast<double>(c)) * scale, 0.0, 1.0);
                const auto [r, g, b] = trace_color(x - mid, mid - y);
                put(x, y, r, g, b, static_cast<std::uint8_t>(v * 255.0));
            }
        }
    }

    // Targets for the primary and secondary colors at 75% saturation.
    struct Target {
        double r, g, b;
    };
    constexpr std::array<Target, 6> targets{{{191, 0, 0}, {0, 191, 0}, {0, 0, 191}, {0, 191, 191}, {191, 0, 191},
        {191, 191, 0}}};
    for (const auto& t : targets) {
        const auto [fx, fy] = project(t.r, t.g, t.b);
        const int cx        = static_cast<int>(fx);
        const int cy        = static_cast<int>(fy);
        const auto r        = static_cast<std::uint8_t>(t.r > 0 ? 255 : 90);
        const auto g        = static_cast<std::uint8_t>(t.g > 0 ? 255 : 90);
        const auto b        = static_cast<std::uint8_t>(t.b > 0 ? 255 : 90);
        for (int d = -4; d <= 4; ++d) {
            put(cx + d, cy - 4, r, g, b, 255);
            put(cx + d, cy + 4, r, g, b, 255);
            put(cx - 4, cy + d, r, g, b, 255);
            put(cx + 4, cy + d, r, g, b, 255);
        }
    }
    return out;
}

}  // namespace biv::channel
