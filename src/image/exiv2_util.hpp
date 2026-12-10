#pragma once

// Shared entry point for reading and writing image metadata through Exiv2.

#include <atomic>
#include <cstdint>
#include <exiv2/exiv2.hpp>
#include <filesystem>

#include "util/file.hpp"

namespace biv {

inline std::atomic<bool> g_xmp_initialized{false};

// Releases Exiv2's XMP state. Call once, after the last metadata use.
inline void shutdown_exiv2() {
    if (g_xmp_initialized.exchange(false))
        Exiv2::XmpParser::terminate();
}

// Throws Exiv2::Error when the file can't be opened or isn't a recognised image.
inline auto open_image(const std::filesystem::path& path) {
    static const bool kXMP_READY = (Exiv2::XmpParser::initialize(), g_xmp_initialized = true);
    (void)kXMP_READY;
    return Exiv2::ImageFactory::open(path_to_utf8(path));
}

template <class Datum>
inline std::int64_t exiv2_to_int64(const Datum& datum) {
#if EXIV2_TEST_VERSION(0, 28, 0)
    return datum.toInt64();
#else
    return static_cast<std::int64_t>(datum.toLong());
#endif
}

}  // namespace biv
