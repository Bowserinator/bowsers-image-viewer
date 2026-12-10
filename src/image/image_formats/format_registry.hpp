#pragma once

// Registry of specialized image format decoders.

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "image/image_formats/format_decoder.hpp"

namespace biv::image_formats {

class FormatRegistry {
public:
    static const FormatRegistry& instance();

    [[nodiscard]] const FormatDecoder* find_by_extension(std::string_view lower_ext) const;
    [[nodiscard]] const FormatDecoder* find_by_magic(std::span<const std::byte> head) const;

private:
    FormatRegistry();

    std::vector<std::unique_ptr<FormatDecoder>> m_decoders;
};

}  // namespace biv::image_formats
