#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>

#include "util/color.hpp"

namespace biv {

// Decodes a JPEG via libjpeg-turbo: scaled to fit within `max_dim` on the
// long edge when `max_dim > 0`, or at full resolution when `max_dim == 0`.
// A full-size decode of an image over the pixel limit is returned reduced by
// the smallest power of two (up to 1/8) that fits. Returns nullopt if the input
// cannot be decoded by this path (e.g. CMYK, misnamed format, or invalid
// dimensions) so the caller can fall back.
[[nodiscard]] std::optional<colors::RgbaBuffer> decode_jpeg_scaled(const std::filesystem::path& path, int max_dim);
[[nodiscard]] std::optional<colors::RgbaBuffer> decode_jpeg_scaled(std::span<const std::byte> bytes, int max_dim);

}  // namespace biv
