#pragma once

// Decoupled interface for specialized image format decoders.

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>

#include "config.hpp"
#include "util/color.hpp"
#include "util/file.hpp"

namespace biv::image_formats {

// Abstract interface implemented by specialized image format decoders.
class FormatDecoder {
public:
    virtual ~FormatDecoder() = default;

    // Returns true if this decoder handles files with `lower_ext` (lowercase, dot-included).
    [[nodiscard]] virtual bool supports_extension(std::string_view lower_ext) const = 0;

    // Returns true if the leading bytes match this format's signature.
    [[nodiscard]] virtual bool matches_magic(std::span<const std::byte> head) const = 0;

    // Decodes an image from an in-memory byte buffer. `max_dim > 0` requests a thumbnail.
    [[nodiscard]] virtual std::optional<colors::RgbaBuffer> decode_memory(
        std::span<const std::byte> bytes, int max_dim) const = 0;

    // Decodes an image from disk. Subclasses may override for streaming I/O.
    [[nodiscard]] virtual std::optional<colors::RgbaBuffer> decode_file(
        const std::filesystem::path& path, int max_dim) const {
        const auto bytes = read_file_bytes(path, kMAX_IMAGE_FILE_BYTES);
        if (!bytes || bytes->empty())
            return std::nullopt;
        return decode_memory(*bytes, max_dim);
    }
};

}  // namespace biv::image_formats
