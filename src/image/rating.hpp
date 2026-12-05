#pragma once

// Reading and changing the star rating stored with an image file.

#include <cstdint>
#include <filesystem>
#include <optional>

namespace biv::rating {

// Everything a file carries about its rating, so a change can be put back
// exactly as it was (including "no rating at all").
struct RatingSnapshot {
    std::optional<std::uint16_t> exif_rating;
    std::optional<std::uint16_t> exif_rating_percent;
    std::optional<std::int16_t> xmp_rating;  // -1 means rejected
};

// True when a rating can be written to this file.
[[nodiscard]] bool supported(const std::filesystem::path& path);

// Snapshot for a 1-5 star rating.
[[nodiscard]] RatingSnapshot from_stars(int stars);

// Returns nullopt when the file can't be read.
[[nodiscard]] std::optional<RatingSnapshot> read(const std::filesystem::path& path);

// Replaces the file's rating with `snapshot`. Returns false when the file
// could not be updated; the original is left untouched in that case.
[[nodiscard]] bool write(const std::filesystem::path& path, const RatingSnapshot& snapshot);

}  // namespace biv::rating
