#pragma once

// Encodes an RGBA8 image buffer to disk based on the destination file extension.

#include <filesystem>
#include <string>
#include <vector>

#include "util/color.hpp"

namespace biv::encode {

enum class Error {
    None,
    InvalidImage,
    UnsupportedFormat,
    WriteFailed,
};

struct Result {
    Error error = Error::None;
    std::string detail;

    [[nodiscard]] bool ok() const noexcept { return error == Error::None; }
};

[[nodiscard]] bool is_writable_extension(std::string_view lower_ext) noexcept;
[[nodiscard]] std::vector<std::string> save_dialog_filters();
[[nodiscard]] Result save_image(const colors::RgbaBuffer& image, const std::filesystem::path& path);

}  // namespace biv::encode
