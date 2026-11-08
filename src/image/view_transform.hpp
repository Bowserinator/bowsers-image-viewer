#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>

#include "config.hpp"

namespace biv::view {

// Everything that decides how an image lands on screen. Lengths are logical
// pixels unless noted; the viewport origin is its top-left corner.
struct ViewInputs {
    int image_w = 0;
    int image_h = 0;

    double view_w      = 0.0;
    double view_h      = 0.0;
    double pixel_ratio = 1.0;  // device pixels per logical pixel

    bool fit    = true;
    double zoom = 1.0;  // logical pixels per image pixel, when not fitting

    double pan_x = 0.0;
    double pan_y = 0.0;

    int rotation = 0;  // clockwise degrees, a multiple of 90
    bool flip_h  = false;
    bool flip_v  = false;

    bool nearest = false;  // sample without smoothing
    bool grid    = false;  // draw the pixel grid
    bool tiled   = false;  // repeat the image in every direction
};

// Logical pixels per image pixel as drawn.
[[nodiscard]] inline double draw_scale(const ViewInputs& in) noexcept {
    if (in.image_w <= 0 || in.image_h <= 0)
        return 0.0;
    if (in.fit)
        return std::min(in.view_w / in.image_w, in.view_h / in.image_h);
    return in.zoom;
}

[[nodiscard]] inline double device_scale(const ViewInputs& in) noexcept {
    return draw_scale(in) * in.pixel_ratio;
}

// On-screen size in device pixels of an image that is being shrunk and so
// needs a filtered copy; nullopt when plain texture sampling is good enough.
[[nodiscard]] inline std::optional<std::pair<int, int>> filtered_size(const ViewInputs& in) noexcept {
    const double scale = device_scale(in);
    if (!(scale > 0.0) || scale >= kZOOM_OUT_FILTER_MAX_SCALE)
        return std::nullopt;
    const int w = std::max(1, static_cast<int>(std::lround(in.image_w * scale)));
    const int h = std::max(1, static_cast<int>(std::lround(in.image_h * scale)));
    if (w >= in.image_w && h >= in.image_h)
        return std::nullopt;
    if (static_cast<std::int64_t>(w) * h > kZOOM_OUT_FILTER_MAX_PIXELS)
        return std::nullopt;
    constexpr int kMAX_SHRINK = (kGPU_FILTER_MAX_TAPS - 2) / 4;
    if (in.image_w / w > kMAX_SHRINK || in.image_h / h > kMAX_SHRINK)
        return std::nullopt;
    return std::pair{w, h};
}

// Maps a device-pixel position in the viewport to image pixels:
//   u = (a[0] * x + a[1] * y + b[0],  a[2] * x + a[3] * y + b[1])
// `b` is reduced modulo the image size, which keeps float precision when the
// view is panned far from the origin of an endlessly repeating image.
struct ScreenToImage {
    std::array<double, 4> a{1.0, 0.0, 0.0, 1.0};
    std::array<double, 2> b{0.0, 0.0};
};

[[nodiscard]] inline ScreenToImage screen_to_image(const ViewInputs& in) noexcept {
    const double s = draw_scale(in);
    ScreenToImage out;
    if (!(s > 0.0) || in.pixel_ratio <= 0.0)
        return out;

    const double iw = in.image_w;
    const double ih = in.image_h;

    // The wrapper the UI rotates/flips about its centre, and the image's
    // rectangle inside it (centred while fitting).
    const double wrap_w = in.fit ? in.view_w : iw * s;
    const double wrap_h = in.fit ? in.view_h : ih * s;
    const double img_x  = (wrap_w - iw * s) / 2.0;
    const double img_y  = (wrap_h - ih * s) / 2.0;
    const double cx     = -in.pan_x + wrap_w / 2.0;
    const double cy     = -in.pan_y + wrap_h / 2.0;

    const int quarter = ((in.rotation / 90) % 4 + 4) % 4;
    constexpr std::array<int, 4> kCOS{1, 0, -1, 0};
    constexpr std::array<int, 4> kSIN{0, 1, 0, -1};
    const double c = kCOS[static_cast<std::size_t>(quarter)];
    const double n = -kSIN[static_cast<std::size_t>(quarter)];  // sin of the inverse rotation
    const double fx = in.flip_h ? -1.0 : 1.0;
    const double fy = in.flip_v ? -1.0 : 1.0;

    // M = flip * rotate(-rotation)
    const double m00 = fx * c;
    const double m01 = fx * -n;
    const double m10 = fy * n;
    const double m11 = fy * c;

    const double k = 1.0 / (in.pixel_ratio * s);
    out.a          = {m00 * k, m01 * k, m10 * k, m11 * k};

    const double bx = (-(m00 * cx + m01 * cy) + wrap_w / 2.0 - img_x) / s;
    const double by = (-(m10 * cx + m11 * cy) + wrap_h / 2.0 - img_y) / s;
    const auto wrap = [](double v, double size) {
        const double r = std::fmod(v, size);
        return r < 0.0 ? r + size : r;
    };
    out.b = {wrap(bx, iw), wrap(by, ih)};
    return out;
}

}  // namespace biv::view
