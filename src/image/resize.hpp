#pragma once

#include <cstddef>
#include <cstdint>

namespace biv::channel {

// Thumbnail-quality resize of tightly or loosely packed RGBA8 (`stride` bytes
// between rows) into `out` (out_w * out_h * 4 bytes, tightly packed).
// Averages in linear light with alpha weighting. Returns false if the resize
// itself failed.
[[nodiscard]] bool resize_rgba_srgb(
    const std::uint8_t* rgba, int width, int height, std::size_t stride, std::uint8_t* out, int out_w, int out_h);

}  // namespace biv::channel
