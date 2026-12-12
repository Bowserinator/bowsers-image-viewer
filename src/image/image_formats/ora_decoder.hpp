#pragma once

// OpenRaster (.ora) preview/merged-image decoder.

#include "image/image_formats/format_decoder.hpp"

namespace biv::image_formats {

class OraDecoder final : public FormatDecoder {
public:
    [[nodiscard]] bool supports_extension(std::string_view lower_ext) const override;
    [[nodiscard]] bool matches_magic(std::span<const std::byte> head) const override;
    [[nodiscard]] std::optional<colors::RgbaBuffer> decode_memory(
        std::span<const std::byte> bytes, int max_dim) const override;
    [[nodiscard]] std::optional<colors::RgbaBuffer> decode_file(
        const std::filesystem::path& path, int max_dim) const override;
};

}  // namespace biv::image_formats
