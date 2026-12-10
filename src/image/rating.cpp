#include "rating.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <exception>
#include <limits>
#include <system_error>

#include "image/exiv2_util.hpp"

namespace biv::rating {

namespace {

constexpr std::array<std::uint16_t, 5> kPERCENT_FOR_STARS{1, 25, 50, 75, 99};

constexpr const char* kEXIF_RATING         = "Exif.Image.Rating";
constexpr const char* kEXIF_RATING_PERCENT = "Exif.Image.RatingPercent";
constexpr const char* kXMP_RATING          = "Xmp.xmp.Rating";

bool can_write(const Exiv2::Image& image, Exiv2::MetadataId kind) {
    return (Exiv2::ImageFactory::checkMode(image.imageType(), kind) & Exiv2::amWrite) != 0;
}

template <class Key, class Data>
std::optional<std::int64_t> find_int(const Data& data, const char* key) {
    const auto it = data.findKey(Key(key));
    if (it == data.end())
        return std::nullopt;
    const auto value = exiv2_to_int64(*it);
    if (!it->value().ok())
        return std::nullopt;
    return value;
}

template <class Int>
std::optional<Int> narrow(const std::optional<std::int64_t>& v) {
    if (!v || *v < std::numeric_limits<Int>::min() || *v > std::numeric_limits<Int>::max())
        return std::nullopt;
    return static_cast<Int>(*v);
}

// Removes `key` and, when `value` is set, stores it in its place.
template <class Key, class Data, class T>
void assign(Data& data, const char* key, const std::optional<T>& value) {
    if (const auto it = data.findKey(Key(key)); it != data.end())
        data.erase(it);
    if (value)
        data[key] = *value;
}

void apply(Exiv2::Image& image, const RatingSnapshot& snapshot) {
    if (can_write(image, Exiv2::mdExif)) {
        assign<Exiv2::ExifKey>(image.exifData(), kEXIF_RATING, snapshot.exif_rating);
        assign<Exiv2::ExifKey>(image.exifData(), kEXIF_RATING_PERCENT, snapshot.exif_rating_percent);
    }
    if (can_write(image, Exiv2::mdXmp))
        assign<Exiv2::XmpKey>(image.xmpData(), kXMP_RATING, snapshot.xmp_rating);
}

}  // namespace

bool supported(const std::filesystem::path& path) {
    try {
        const auto image = open_image(path);
        return can_write(*image, Exiv2::mdExif) || can_write(*image, Exiv2::mdXmp);
    } catch (const std::exception&) {
        return false;
    }
}

RatingSnapshot from_stars(int stars) {
    stars = std::clamp(stars, 1, 5);
    const auto s = static_cast<std::size_t>(stars - 1);
    return {static_cast<std::uint16_t>(stars), kPERCENT_FOR_STARS[s], static_cast<std::int16_t>(stars)};
}

std::optional<RatingSnapshot> read(const std::filesystem::path& path) {
    try {
        const auto image = open_image(path);
        image->readMetadata();
        return RatingSnapshot{
            narrow<std::uint16_t>(find_int<Exiv2::ExifKey>(image->exifData(), kEXIF_RATING)),
            narrow<std::uint16_t>(find_int<Exiv2::ExifKey>(image->exifData(), kEXIF_RATING_PERCENT)),
            narrow<std::int16_t>(find_int<Exiv2::XmpKey>(image->xmpData(), kXMP_RATING)),
        };
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

bool write(const std::filesystem::path& path, const RatingSnapshot& snapshot) {
    // The edit happens on a copy that only replaces the original once it is
    // complete, so a failure never leaves a half-written image behind.
    auto tmp = path;
    tmp += ".biv-tmp";
    std::error_code ec;
    std::filesystem::copy_file(path, tmp, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec)
        return false;

    bool ok = false;
    try {
        const auto image = open_image(tmp);
        image->readMetadata();
        apply(*image, snapshot);
        image->writeMetadata();
        ok = true;
    } catch (const std::exception&) {
    }

    if (ok) {
        std::filesystem::permissions(tmp, std::filesystem::status(path, ec).permissions(), ec);
        std::filesystem::rename(tmp, path, ec);
        ok = !ec;
    }
    if (!ok)
        std::filesystem::remove(tmp, ec);
    return ok;
}

}  // namespace biv::rating
