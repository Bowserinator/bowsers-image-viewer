#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <format>
#include <string>

#include "util/color.hpp"

namespace biv::hover {

// CIE L*C*h(ab) of an sRGB colour, rounded for display.
struct Hcl {
    int hue       = 0;  // degrees, [0, 360)
    int chroma    = 0;
    int luminance = 0;  // [0, 100]
};

inline Hcl rgb_to_hcl(std::uint8_t r8, std::uint8_t g8, std::uint8_t b8) noexcept {
    const double r = colors::srgb_to_linear(r8 / 255.0);
    const double g = colors::srgb_to_linear(g8 / 255.0);
    const double b = colors::srgb_to_linear(b8 / 255.0);

    const double x = (0.4124564 * r + 0.3575761 * g + 0.1804375 * b) / 0.95047;
    const double y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b;
    const double z = (0.0193339 * r + 0.1191920 * g + 0.9503041 * b) / 1.08883;

    const auto f = [](double t) {
        return t > 216.0 / 24389.0 ? std::cbrt(t) : (24389.0 / 27.0 * t + 16.0) / 116.0;
    };
    const double fx = f(x), fy = f(y), fz = f(z);
    const double l  = 116.0 * fy - 16.0;
    const double a  = 500.0 * (fx - fy);
    const double bb = 200.0 * (fy - fz);

    double hue = std::atan2(bb, a) * 180.0 / 3.14159265358979323846;
    if (hue < 0.0)
        hue += 360.0;
    return {static_cast<int>(std::lround(hue)) % 360, static_cast<int>(std::lround(std::hypot(a, bb))),
        static_cast<int>(std::lround(std::clamp(l, 0.0, 100.0)))};
}

// Each comma-separated group is padded (after its comma) to the width of its
// widest possible value so the following groups stay column-aligned as the
// cursor moves over different pixels.
inline std::string format_pixel_info(int x, int y, int image_w, int image_h, std::uint8_t r, std::uint8_t g,
    std::uint8_t b, std::uint8_t a) {
    const Hcl hcl = rgb_to_hcl(r, g, b);

    const auto group = [](std::string s, std::size_t width) {
        s += ", ";
        s.append(width - (s.size() - 2), ' ');
        return s;
    };

    const std::string x_group    = std::format("X: {}", x);
    const std::string y_group    = std::format("Y: {}", y);
    const std::string rgba_group = std::format("rgba({}, {}, {}, {})", static_cast<int>(r), static_cast<int>(g),
        static_cast<int>(b), static_cast<int>(a));
    const std::string hcl_group  = std::format("hcl({}, {}, {})", hcl.hue, hcl.chroma, hcl.luminance);

    return group(x_group, std::format("X: {}", std::max(image_w - 1, 0)).size())
        + group(y_group, std::format("Y: {}", std::max(image_h - 1, 0)).size())
        + group(rgba_group, std::string("rgba(255, 255, 255, 255)").size())
        + group(hcl_group, std::string("hcl(999, 999, 999)").size())
        + std::format("[#{:02X}{:02X}{:02X}]", r, g, b);
}

}  // namespace biv::hover
