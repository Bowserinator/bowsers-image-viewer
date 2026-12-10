#include "metadata.hpp"

#include "butil/str.hpp"
#include "butil/util.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <limits>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <vector>

#include "config.hpp"
#include "image/exiv2_util.hpp"
#include "image/rating.hpp"
#include "util/file.hpp"

namespace biv::sidebar {

namespace {

std::string format_label(const std::filesystem::path& path) {
    const auto ext = path.extension().string();
    if (ext.empty())
        return "Unknown";
    const auto upper = butil::upper(ext.substr(1));

    if (upper == "JPG" || upper == "JPEG")
        return "JPEG";
    if (upper == "TIF" || upper == "TIFF")
        return "TIFF";
    return upper;
}

// --- EXIF ------------------------------------------------------------------

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0' || s.back() == '\n' || s.back() == '\r'))
        s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && s[i] == ' ')
        ++i;
    return s.substr(i);
}

const Exiv2::Exifdatum* find_datum(const Exiv2::ExifData& d, const char* key) {
    const auto it = d.findKey(Exiv2::ExifKey(key));
    return it == d.end() ? nullptr : &*it;
}

// Human-readable text for a tag, or empty when absent.
std::string exif_value(const Exiv2::ExifData& d, const char* key) {
    const auto* datum = find_datum(d, key);
    return datum ? trim(datum->print(&d)) : std::string{};
}

// GPS coordinates are stored as three rationals (degrees/minutes/seconds).
std::optional<double> gps_component(const Exiv2::ExifData& d, const char* key) {
    const auto* datum = find_datum(d, key);
    if (!datum || datum->typeId() != Exiv2::unsignedRational || datum->count() < 3)
        return std::nullopt;

    const auto part = [&](std::size_t i) {
        const auto r = datum->toRational(i);
        return r.second ? static_cast<double>(r.first) / r.second : 0.0;
    };
    return part(0) + part(1) / 60.0 + part(2) / 3600.0;
}

std::optional<GpsCoords> extract_gps(const Exiv2::ExifData& d) {
    const auto lat = gps_component(d, "Exif.GPSInfo.GPSLatitude");
    const auto lon = gps_component(d, "Exif.GPSInfo.GPSLongitude");
    if (!lat || !lon)
        return std::nullopt;
    auto lat_v = *lat;
    auto lon_v = *lon;
    const auto* lat_ref = find_datum(d, "Exif.GPSInfo.GPSLatitudeRef");
    const auto* lon_ref = find_datum(d, "Exif.GPSInfo.GPSLongitudeRef");
    const auto lat_ref_text = lat_ref ? lat_ref->toString() : std::string{};
    const auto lon_ref_text = lon_ref ? lon_ref->toString() : std::string{};
    if (!lat_ref_text.empty() && (lat_ref_text[0] == 'S' || lat_ref_text[0] == 's'))
        lat_v = -lat_v;
    if (!lon_ref_text.empty() && (lon_ref_text[0] == 'W' || lon_ref_text[0] == 'w'))
        lon_v = -lon_v;
    return GpsCoords{lat_v, lon_v};
}

std::string format_gps(const Exiv2::ExifData& d) {
    const auto lat = gps_component(d, "Exif.GPSInfo.GPSLatitude");
    const auto lon = gps_component(d, "Exif.GPSInfo.GPSLongitude");
    if (!lat && !lon)
        return {};

    auto lat_v = lat.value_or(0.0);
    auto lon_v = lon.value_or(0.0);
    const auto* lat_ref = find_datum(d, "Exif.GPSInfo.GPSLatitudeRef");
    const auto* lon_ref = find_datum(d, "Exif.GPSInfo.GPSLongitudeRef");
    const auto lat_ref_text = lat_ref ? lat_ref->toString() : std::string{};
    const auto lon_ref_text = lon_ref ? lon_ref->toString() : std::string{};
    if (!lat_ref_text.empty() && (lat_ref_text[0] == 'S' || lat_ref_text[0] == 's'))
        lat_v = -lat_v;
    if (!lon_ref_text.empty() && (lon_ref_text[0] == 'W' || lon_ref_text[0] == 'w'))
        lon_v = -lon_v;

    char buf[64];
    if (lat && lon)
        std::snprintf(buf, sizeof(buf), "%.4f, %.4f", lat_v, lon_v);
    else if (lat)
        std::snprintf(buf, sizeof(buf), "%.4f", lat_v);
    else
        std::snprintf(buf, sizeof(buf), "%.4f", lon_v);
    return std::string(buf);
}

// --- Aspect ratio ------------------------------------------------------

struct CommonRatio {
    double value;       // width / height
    const char* label;  // "16:9", etc.
};

// Landscape entries plus their portrait reciprocals, ordered arbitrarily
// (the closest match wins regardless of order).
constexpr CommonRatio kCOMMON_RATIOS[] = {
    {1.0, "1:1"},
    {4.0 / 3.0, "4:3"},
    {3.0 / 4.0, "3:4"},
    {3.0 / 2.0, "3:2"},
    {2.0 / 3.0, "2:3"},
    {5.0 / 4.0, "5:4"},
    {4.0 / 5.0, "4:5"},
    {16.0 / 9.0, "16:9"},
    {9.0 / 16.0, "9:16"},
    {16.0 / 10.0, "16:10"},
    {10.0 / 16.0, "10:16"},
    {21.0 / 9.0, "21:9"},
    {9.0 / 21.0, "9:21"},
};

// Ratios within this relative tolerance of a common ratio are snapped to it.
constexpr double kASPECT_TOLERANCE = 0.006;

std::string join_with_space(const std::string& a, const std::string& b) {
    if (a.empty())
        return b;
    if (b.empty())
        return a;
    return a + " " + b;
}

std::string format_file_time(const std::filesystem::path& path) {
    std::error_code ec;
    const auto ft = std::filesystem::last_write_time(path, ec);
    if (ec)
        return {};
    const auto t = std::chrono::system_clock::to_time_t(std::chrono::clock_cast<std::chrono::system_clock>(ft));
    const std::tm* tm = std::localtime(&t);
    if (!tm)
        return {};
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", tm);
    return buf;
}

// Stars (0-5) from a stored rating. EXIF wins over XMP, and the percent
// form is the last resort.
int stars_from(const rating::RatingSnapshot& r) {
    if (r.exif_rating)
        return *r.exif_rating <= 5 ? *r.exif_rating : 0;
    if (r.xmp_rating)
        return std::clamp<int>(*r.xmp_rating, 0, 5);
    if (!r.exif_rating_percent)
        return 0;
    const int p = *r.exif_rating_percent;
    return p == 0 ? 0 : p <= 12 ? 1 : p <= 37 ? 2 : p <= 62 ? 3 : p <= 87 ? 4 : 5;
}

enum class Group { Camera, Exposure, Date, Location, Image, Description, Other };
constexpr std::array<const char*, 7> kGROUP_TITLES{
    "CAMERA", "EXPOSURE", "DATE", "LOCATION", "IMAGE", "DESCRIPTION", "OTHER"};

struct TagInfo {
    const char* key;
    Group group;
    const char* label;
};

// Known tags in display order within their section.
constexpr std::array kTAGS{
    TagInfo{"Exif.Image.Software", Group::Camera, "Software"},
    TagInfo{"Exif.Photo.BodySerialNumber", Group::Camera, "Serial"},
    TagInfo{"Exif.Photo.LensSerialNumber", Group::Camera, "Lens serial"},
    TagInfo{"Exif.Photo.ExposureTime", Group::Exposure, "Exposure"},
    TagInfo{"Exif.Photo.FNumber", Group::Exposure, "Aperture"},
    TagInfo{"Exif.Photo.ISOSpeedRatings", Group::Exposure, "ISO"},
    TagInfo{"Exif.Photo.FocalLength", Group::Exposure, "Focal length"},
    TagInfo{"Exif.Photo.FocalLengthIn35mmFilm", Group::Exposure, "Focal (35mm)"},
    TagInfo{"Exif.Photo.ExposureBiasValue", Group::Exposure, "Exp. bias"},
    TagInfo{"Exif.Photo.ExposureProgram", Group::Exposure, "Program"},
    TagInfo{"Exif.Photo.ExposureMode", Group::Exposure, "Exp. mode"},
    TagInfo{"Exif.Photo.MeteringMode", Group::Exposure, "Metering"},
    TagInfo{"Exif.Photo.Flash", Group::Exposure, "Flash"},
    TagInfo{"Exif.Photo.WhiteBalance", Group::Exposure, "White balance"},
    TagInfo{"Exif.Photo.LightSource", Group::Exposure, "Light source"},
    TagInfo{"Exif.Photo.SceneCaptureType", Group::Exposure, "Scene"},
    TagInfo{"Exif.Photo.SubjectDistance", Group::Exposure, "Subject dist."},
    TagInfo{"Exif.Photo.DigitalZoomRatio", Group::Exposure, "Digital zoom"},
    TagInfo{"Exif.Photo.MaxApertureValue", Group::Exposure, "Max aperture"},
    TagInfo{"Exif.Photo.BrightnessValue", Group::Exposure, "Brightness"},
    TagInfo{"Exif.Photo.Contrast", Group::Exposure, "Contrast"},
    TagInfo{"Exif.Photo.Saturation", Group::Exposure, "Saturation"},
    TagInfo{"Exif.Photo.Sharpness", Group::Exposure, "Sharpness"},
    TagInfo{"Exif.Photo.SensingMethod", Group::Exposure, "Sensing"},
    TagInfo{"Exif.Photo.DateTimeOriginal", Group::Date, "Taken"},
    TagInfo{"Exif.Photo.DateTimeDigitized", Group::Date, "Digitized"},
    TagInfo{"Exif.Image.DateTime", Group::Date, "Edited"},
    TagInfo{"Exif.Image.Orientation", Group::Image, "Orientation"},
    TagInfo{"Exif.Photo.ColorSpace", Group::Image, "Color space"},
    TagInfo{"Exif.Image.XResolution", Group::Image, "X resolution"},
    TagInfo{"Exif.Image.YResolution", Group::Image, "Y resolution"},
    TagInfo{"Exif.Image.ResolutionUnit", Group::Image, "Res. unit"},
    TagInfo{"Exif.Image.BitsPerSample", Group::Image, "Bits/sample"},
    TagInfo{"Exif.Image.ImageDescription", Group::Description, "Description"},
    TagInfo{"Exif.Image.Artist", Group::Description, "Artist"},
    TagInfo{"Exif.Image.Copyright", Group::Description, "Copyright"},
    TagInfo{"Exif.Photo.UserComment", Group::Description, "Comment"},
};

// Tags that are bookkeeping, binary, or already shown elsewhere.
constexpr std::array kSKIPPED_TAGS{
    0x927C, 0xC4A5, 0x9000, 0xA000, 0x9101, 0xA005, 0x8769, 0x8825, 0xA002, 0xA003, 0x0213, 0x0211, 0x0214,
    0x012D, 0x0201, 0x0202, 0x9290, 0x9291, 0x9292, 0x9C9B, 0x9C9C, 0x9C9D, 0x9C9E, 0x9C9F, 0x4746, 0x4749,
    0x0131, 0x010F, 0x0110, 0xA431, 0xA433, 0xA434, 0xA435};

struct ExifRow {
    Group group;
    std::size_t order;
    std::string label;
    std::string value;
    MetadataRow::Kind kind = MetadataRow::Kind::Text;
};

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

rating::RatingSnapshot rating_from_image(const Exiv2::Image& image) {
    return rating::RatingSnapshot{
        narrow<std::uint16_t>(find_int<Exiv2::ExifKey>(image.exifData(), "Exif.Image.Rating")),
        narrow<std::uint16_t>(find_int<Exiv2::ExifKey>(image.exifData(), "Exif.Image.RatingPercent")),
        narrow<std::int16_t>(find_int<Exiv2::XmpKey>(image.xmpData(), "Xmp.xmp.Rating")),
    };
}

std::vector<ExifRow> read_exif_rows_from(const Exiv2::ExifData& d) {
    std::vector<ExifRow> rows;
    if (d.empty())
        return rows;

    std::size_t order = 0;
    auto add          = [&](Group g, std::string label, std::string value, MetadataRow::Kind kind = MetadataRow::Kind::Text) {
        if (!value.empty())
            rows.push_back({g, order++, std::move(label), std::move(value), kind});
    };

    add(Group::Camera, "Camera",
        join_with_space(exif_value(d, "Exif.Image.Make"), exif_value(d, "Exif.Image.Model")));
    add(Group::Camera, "Lens",
        join_with_space(exif_value(d, "Exif.Photo.LensMake"), exif_value(d, "Exif.Photo.LensModel")));

    std::set<std::string> shown;
    for (const auto& info : kTAGS) {
        shown.insert(info.key);
        add(info.group, info.label, exif_value(d, info.key));
    }

    add(Group::Location, "Position", format_gps(d), MetadataRow::Kind::Link);
    add(Group::Location, "Altitude", exif_value(d, "Exif.GPSInfo.GPSAltitude"));

    for (const char* group : {"Image", "Photo"}) {
        for (const auto& e : d) {
            if (e.groupName() != group || shown.contains(e.key())
                || std::ranges::find(kSKIPPED_TAGS, static_cast<int>(e.tag())) != kSKIPPED_TAGS.end())
                continue;
            auto value = trim(e.print(&d));
            if (value.empty() || value[0] == '[' || value[0] == '(' || value.size() > 120)
                continue;
            const auto name  = e.tagName();
            const auto label = e.tagLabel();
            add(Group::Other, name.starts_with("0x") || label.empty() ? name : label, std::move(value));
            shown.insert(e.key());
        }
    }
    return rows;
}

FileMetadata build_basic_metadata(const ImageSource& src, const std::string& filename, int width, int height,
    std::filesystem::path* out_exif_path) {
    FileMetadata meta;
    auto text = [&](std::string label, std::string value) {
        if (!value.empty())
            meta.rows.push_back({MetadataRow::Kind::Text, std::move(label), std::move(value), 0, false});
    };
    auto text_elided = [&](std::string label, std::string value) {
        if (!value.empty())
            meta.rows.push_back({MetadataRow::Kind::Text, std::move(label), std::move(value), 0, false, true});
    };
    auto header = [&](std::string title) {
        meta.rows.push_back({MetadataRow::Kind::Header, std::move(title), {}, 0, false});
    };

    std::filesystem::path disk_path;
    std::filesystem::path exif_path;
    std::string source_label;
    std::visit(
        [&](const auto& s) {
            using T = std::decay_t<decltype(s)>;
            if constexpr (std::is_same_v<T, FileSource>) {
                disk_path    = s.path;
                source_label = "File";
                if (!butil::contains(kVIDEO_EXTENSIONS, butil::lower(s.path.extension().string())))
                    exif_path = s.path;
            } else if constexpr (std::is_same_v<T, ArchiveSource>) {
                disk_path    = s.archive_path;
                source_label = "Archive";
            } else {
                (void)s;
                source_label = "Clipboard";
            }
        },
        src);

    meta.size = disk_path.empty() ? std::string() : format_bytes(file_size_of(disk_path));

    header("METADATA");
    text_elided("Name", filename);
    text_elided("Path", path_to_utf8(disk_path));
    if (width > 0 && height > 0) {
        text("Dimensions", std::to_string(width) + " x " + std::to_string(height));
        const double mp = static_cast<double>(width) * height / 1e6;
        if (mp >= 0.1) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.1f MP", mp);
            text("Megapixels", buf);
        }
    }
    text("Aspect", format_aspect_ratio(width, height));
    text("Size", meta.size);
    if (!disk_path.empty())
        text("Format", format_label(disk_path));
    text("Source", source_label);
    meta.rows.back().translate_value = true;
    if (!disk_path.empty())
        text("Modified", format_file_time(disk_path));

    if (out_exif_path)
        *out_exif_path = std::move(exif_path);
    return meta;
}

}  // namespace

bool needs_async_metadata(const ImageSource& src) {
    const auto* f = std::get_if<FileSource>(&src);
    return f && !butil::contains(kVIDEO_EXTENSIONS, butil::lower(f->path.extension().string()));
}

FileMetadata collect_basic_metadata(const ImageSource& src, const std::string& filename, int width, int height) {
    return build_basic_metadata(src, filename, width, height, nullptr);
}

FileMetadata collect_metadata(const ImageSource& src, const std::string& filename, int width, int height) {
    std::filesystem::path exif_path;
    FileMetadata meta = build_basic_metadata(src, filename, width, height, &exif_path);
    if (exif_path.empty())
        return meta;

    auto header = [&](std::string title) {
        meta.rows.push_back({MetadataRow::Kind::Header, std::move(title), {}, 0, false});
    };

    std::vector<ExifRow> exif;
    try {
        const auto image = open_image(exif_path);
        image->readMetadata();
        const auto r = rating_from_image(*image);
        if (r.exif_rating || r.exif_rating_percent || r.xmp_rating)
            meta.rows.push_back({MetadataRow::Kind::Stars, "Rating", {}, stars_from(r), false});
        meta.gps = extract_gps(image->exifData());
        exif = read_exif_rows_from(image->exifData());
    } catch (const std::exception&) {
        return meta;
    }

    std::ranges::stable_sort(exif, [](const ExifRow& a, const ExifRow& b) {
        return a.group != b.group ? a.group < b.group : a.order < b.order;
    });
    std::optional<Group> current;
    for (auto& row : exif) {
        if (current != row.group) {
            current = row.group;
            header(kGROUP_TITLES[static_cast<std::size_t>(row.group)]);
        }
        meta.rows.push_back({row.kind, std::move(row.label), std::move(row.value), 0, false});
    }
    return meta;
}

std::string format_aspect_ratio(int width, int height) {
    if (width <= 0 || height <= 0)
        return {};

    const double ratio = static_cast<double>(width) / static_cast<double>(height);

    for (const auto& common : kCOMMON_RATIOS)
        if (std::abs(ratio - common.value) / common.value < kASPECT_TOLERANCE)
            return common.label;

    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f : 1", ratio);
    return std::string(buf);
}

}  // namespace biv::sidebar