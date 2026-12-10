#pragma once

#include <optional>
#include <string>
#include <vector>

#include "core/source.hpp"

namespace biv::sidebar {

// One line of the metadata page: a section title, a label/value pair, or a
// label with a 0-5 star rating.
struct MetadataRow {
    enum class Kind { Header, Text, Stars, Link };
    Kind kind = Kind::Text;
    std::string label;
    std::string value;
    int stars = 0;
    // The value is itself a fixed label that should be translated.
    bool translate_value = false;
    // Keep the value on one line and truncate it instead of wrapping.
    bool elide = false;
};

struct GpsCoords {
    double latitude  = 0.0;
    double longitude = 0.0;
};

struct FileMetadata {
    std::string size;  // human-readable, e.g. "3.4 MB"
    // Everything the metadata page shows, grouped into titled sections.
    // Details the file doesn't carry are left out.
    std::vector<MetadataRow> rows;
    std::optional<GpsCoords> gps;
};

// `filename`, `width` and `height` describe the decoded image being shown.
[[nodiscard]] FileMetadata collect_basic_metadata(const ImageSource& src, const std::string& filename, int width, int height);
[[nodiscard]] FileMetadata collect_metadata(const ImageSource& src, const std::string& filename, int width, int height);
[[nodiscard]] bool needs_async_metadata(const ImageSource& src);

// Formats width:height as a human-friendly aspect ratio for the metadata
// page. When the ratio is close to a well-known one (16:9, 4:3, ...) that
// ratio's integers are shown (e.g. "16:9"); otherwise the ratio is shown as
// a decimal against 1, rounded to three places (e.g. "1.415 : 1"). Returns
// an empty string when either dimension is non-positive.
[[nodiscard]] std::string format_aspect_ratio(int width, int height);

}  // namespace biv::sidebar
