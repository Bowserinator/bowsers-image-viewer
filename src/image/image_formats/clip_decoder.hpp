#pragma once

// Clip Studio Paint (.clip) preview decoder.

#include "image/image_formats/format_decoder.hpp"

namespace biv::image_formats {

class ClipDecoder final : public FormatDecoder {
public:
    [[nodiscard]] bool supports_extension(std::string_view lower_ext) const override;
    [[nodiscard]] bool matches_magic(std::span<const std::byte> head) const override;
    [[nodiscard]] std::optional<colors::RgbaBuffer> decode_memory(
        std::span<const std::byte> bytes, int max_dim) const override;
};

// Extracts raw PNG preview bytes from a .clip byte stream.
[[nodiscard]] std::optional<std::vector<std::byte>> extract_clip_preview_png(std::span<const std::byte> clip_bytes);

}  // namespace biv::image_formats
