#pragma once

// Shared entry point for reading and writing image metadata through Exiv2.

#include <exiv2/exiv2.hpp>
#include <filesystem>

#include "util/file.hpp"

namespace biv {

// Throws Exiv2::Error when the file can't be opened or isn't a recognised image.
inline Exiv2::Image::UniquePtr open_image(const std::filesystem::path& path) {
    static const bool kXMP_READY = (Exiv2::XmpParser::initialize(), true);
    (void)kXMP_READY;
    return Exiv2::ImageFactory::open(path_to_utf8(path));
}

}  // namespace biv
