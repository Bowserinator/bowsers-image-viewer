#include "metadata.hpp"

#include "butil/str.hpp"
#include "butil/util.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <libexif/exif-data.h>
#include <optional>
#include <set>
#include <system_error>
#include <vector>

#include "config.hpp"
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

std::string exif_value(ExifData* d, ExifTag tag) {
    if (!d)
        return {};
    ExifEntry* e = exif_data_get_entry(d, tag);
    if (!e)
        return {};
    char buf[1024] = {};
    exif_entry_get_value(e, buf, sizeof(buf));
    return std::string(buf);
}

// GPS coordinates are stored as three rationals (degrees/minutes/seconds).
std::optional<double> gps_component(ExifData* d, ExifTag tag) {
    if (!d)
        return std::nullopt;
    ExifEntry* e = exif_data_get_entry(d, tag);
    if (!e || e->format != EXIF_FORMAT_RATIONAL || e->size < 3 * sizeof(ExifRational))
        return std::nullopt;

    // exif_get_rational() decodes an 8-byte rational at an arbitrary (possibly
    // unaligned) byte offset and honours the file's actual byte order, unlike
    // a reinterpret_cast<const ExifRational*> onto raw bytes, which assumes
    // both natural alignment and native byte order -- neither guaranteed for
    // EXIF data written by an arbitrary camera.
    const ExifByteOrder order = exif_data_get_byte_order(d);
    const ExifRational deg_r  = exif_get_rational(e->data, order);
    const ExifRational min_r  = exif_get_rational(e->data + sizeof(ExifRational), order);
    const ExifRational sec_r  = exif_get_rational(e->data + 2 * sizeof(ExifRational), order);
    const double deg          = deg_r.denominator ? static_cast<double>(deg_r.numerator) / deg_r.denominator : 0.0;
    const double min          = min_r.denominator ? static_cast<double>(min_r.numerator) / min_r.denominator : 0.0;
    const double sec = sec_r.denominator ? static_cast<double>(sec_r.numerator) / sec_r.denominator : 0.0;
    return deg + min / 60.0 + sec / 3600.0;
}

// Returns "lat, lon" (W/S negative) or empty when either coordinate is absent.
std::string format_gps(ExifData* d) {
    const auto lat = gps_component(d, static_cast<ExifTag>(EXIF_TAG_GPS_LATITUDE));
    const auto lon = gps_component(d, static_cast<ExifTag>(EXIF_TAG_GPS_LONGITUDE));
    if (!lat && !lon)
        return {};

    auto lat_v         = lat.value_or(0.0);
    auto lon_v         = lon.value_or(0.0);
    const auto lat_ref = exif_value(d, static_cast<ExifTag>(EXIF_TAG_GPS_LATITUDE_REF));
    const auto lon_ref = exif_value(d, static_cast<ExifTag>(EXIF_TAG_GPS_LONGITUDE_REF));
    if (lat_ref.size() > 0 && (lat_ref[0] == 'S' || lat_ref[0] == 's'))
        lat_v = -lat_v;
    if (lon_ref.size() > 0 && (lon_ref[0] == 'W' || lon_ref[0] == 'w'))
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

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0' || s.back() == '\n' || s.back() == '\r'))
        s.pop_back();
    std::size_t i = 0;
    while (i < s.size() && s[i] == ' ')
        ++i;
    return s.substr(i);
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

// Stars (0-5) from a stored rating, falling back to the percent form.
int stars_from(const rating::RatingSnapshot& r) {
    if (r.rating)
        return *r.rating <= 5 ? *r.rating : 0;
    if (!r.rating_percent)
        return 0;
    const int p = *r.rating_percent;
    return p == 0 ? 0 : p <= 12 ? 1 : p <= 37 ? 2 : p <= 62 ? 3 : p <= 87 ? 4 : 5;
}

enum class Group { Camera, Exposure, Date, Location, Image, Description, Other };
constexpr std::array<const char*, 7> kGROUP_TITLES{
    "CAMERA", "EXPOSURE", "DATE", "LOCATION", "IMAGE", "DESCRIPTION", "OTHER"};

struct TagInfo {
    ExifTag tag;
    Group group;
    const char* label;
};

constexpr ExifTag tag_of(unsigned v) {
    return static_cast<ExifTag>(v);
}

// Known tags in display order within their section.
const std::array kTAGS{
    TagInfo{tag_of(0x0131), Group::Camera, "Software"},
    TagInfo{tag_of(0xA431), Group::Camera, "Serial"},
    TagInfo{tag_of(0xA435), Group::Camera, "Lens serial"},
    TagInfo{EXIF_TAG_EXPOSURE_TIME, Group::Exposure, "Exposure"},
    TagInfo{EXIF_TAG_FNUMBER, Group::Exposure, "Aperture"},
    TagInfo{EXIF_TAG_ISO_SPEED_RATINGS, Group::Exposure, "ISO"},
    TagInfo{EXIF_TAG_FOCAL_LENGTH, Group::Exposure, "Focal length"},
    TagInfo{EXIF_TAG_FOCAL_LENGTH_IN_35MM_FILM, Group::Exposure, "Focal (35mm)"},
    TagInfo{EXIF_TAG_EXPOSURE_BIAS_VALUE, Group::Exposure, "Exp. bias"},
    TagInfo{EXIF_TAG_EXPOSURE_PROGRAM, Group::Exposure, "Program"},
    TagInfo{EXIF_TAG_EXPOSURE_MODE, Group::Exposure, "Exp. mode"},
    TagInfo{EXIF_TAG_METERING_MODE, Group::Exposure, "Metering"},
    TagInfo{EXIF_TAG_FLASH, Group::Exposure, "Flash"},
    TagInfo{EXIF_TAG_WHITE_BALANCE, Group::Exposure, "White balance"},
    TagInfo{EXIF_TAG_LIGHT_SOURCE, Group::Exposure, "Light source"},
    TagInfo{EXIF_TAG_SCENE_CAPTURE_TYPE, Group::Exposure, "Scene"},
    TagInfo{EXIF_TAG_SUBJECT_DISTANCE, Group::Exposure, "Subject dist."},
    TagInfo{EXIF_TAG_DIGITAL_ZOOM_RATIO, Group::Exposure, "Digital zoom"},
    TagInfo{EXIF_TAG_MAX_APERTURE_VALUE, Group::Exposure, "Max aperture"},
    TagInfo{EXIF_TAG_BRIGHTNESS_VALUE, Group::Exposure, "Brightness"},
    TagInfo{EXIF_TAG_CONTRAST, Group::Exposure, "Contrast"},
    TagInfo{EXIF_TAG_SATURATION, Group::Exposure, "Saturation"},
    TagInfo{EXIF_TAG_SHARPNESS, Group::Exposure, "Sharpness"},
    TagInfo{EXIF_TAG_SENSING_METHOD, Group::Exposure, "Sensing"},
    TagInfo{EXIF_TAG_DATE_TIME_ORIGINAL, Group::Date, "Taken"},
    TagInfo{EXIF_TAG_DATE_TIME_DIGITIZED, Group::Date, "Digitized"},
    TagInfo{EXIF_TAG_DATE_TIME, Group::Date, "Edited"},
    TagInfo{EXIF_TAG_ORIENTATION, Group::Image, "Orientation"},
    TagInfo{EXIF_TAG_COLOR_SPACE, Group::Image, "Color space"},
    TagInfo{EXIF_TAG_X_RESOLUTION, Group::Image, "X resolution"},
    TagInfo{EXIF_TAG_Y_RESOLUTION, Group::Image, "Y resolution"},
    TagInfo{EXIF_TAG_RESOLUTION_UNIT, Group::Image, "Res. unit"},
    TagInfo{EXIF_TAG_BITS_PER_SAMPLE, Group::Image, "Bits/sample"},
    TagInfo{EXIF_TAG_IMAGE_DESCRIPTION, Group::Description, "Description"},
    TagInfo{EXIF_TAG_ARTIST, Group::Description, "Artist"},
    TagInfo{EXIF_TAG_COPYRIGHT, Group::Description, "Copyright"},
    TagInfo{EXIF_TAG_USER_COMMENT, Group::Description, "Comment"},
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
};

ExifEntry* find_entry(ExifData* d, ExifTag tag) {
    for (const auto ifd : {EXIF_IFD_0, EXIF_IFD_EXIF})
        if (ExifEntry* e = exif_content_get_entry(d->ifd[ifd], tag))
            return e;
    return nullptr;
}

std::string entry_text(ExifEntry* e) {
    if (!e)
        return {};
    char buf[1024] = {};
    exif_entry_get_value(e, buf, sizeof(buf));
    return trim(buf);
}

std::string tag_text(ExifData* d, ExifTag tag) {
    return entry_text(find_entry(d, tag));
}

std::vector<ExifRow> read_exif_rows(const std::filesystem::path& path) {
    std::vector<ExifRow> rows;
    if (path.empty())
        return rows;

    // exif_data_new_from_file() opens the path itself via libexif's own
    // narrow-path fopen, which is decoded with the ANSI code page on
    // Windows and can't open a path with a character outside it. Read the
    // file ourselves instead -- fopen_path() uses the path's native
    // representation, sidestepping that -- and hand libexif the bytes.
    std::FILE* f = fopen_path(path, "rb");
    if (!f)
        return rows;
    std::fseek(f, 0, SEEK_END);
    const auto size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        std::fclose(f);
        return rows;
    }
    std::vector<unsigned char> buf(static_cast<std::size_t>(size));
    const auto read = std::fread(buf.data(), 1, buf.size(), f);
    std::fclose(f);
    if (read != buf.size())
        return rows;

    ExifData* d = exif_data_new_from_data(buf.data(), static_cast<unsigned int>(buf.size()));
    if (!d)
        return rows;

    std::size_t order = 0;
    auto add          = [&](Group g, std::string label, std::string value) {
        if (!value.empty())
            rows.push_back({g, order++, std::move(label), std::move(value)});
    };

    add(Group::Camera, "Camera", join_with_space(tag_text(d, EXIF_TAG_MAKE), tag_text(d, EXIF_TAG_MODEL)));
    add(Group::Camera, "Lens", join_with_space(tag_text(d, tag_of(0xA433)), tag_text(d, tag_of(0xA434))));

    std::set<int> shown;
    for (const auto& info : kTAGS) {
        shown.insert(static_cast<int>(info.tag));
        add(info.group, info.label, tag_text(d, info.tag));
    }

    add(Group::Location, "Position", format_gps(d));
    add(Group::Location, "Altitude", exif_value(d, static_cast<ExifTag>(EXIF_TAG_GPS_ALTITUDE)));

    // Everything else that reads as plain text.
    for (const auto ifd : {EXIF_IFD_0, EXIF_IFD_EXIF}) {
        const ExifContent* c = d->ifd[ifd];
        for (unsigned i = 0; i < c->count; ++i) {
            ExifEntry* e    = c->entries[i];
            const int tag   = static_cast<int>(e->tag);
            if (shown.count(tag) || std::ranges::find(kSKIPPED_TAGS, tag) != kSKIPPED_TAGS.end())
                continue;
            auto value = entry_text(e);
            if (value.empty() || value[0] == '[' || value.size() > 120)
                continue;
            const char* title = exif_tag_get_title_in_ifd(e->tag, ifd);
            char hex[16];
            std::snprintf(hex, sizeof(hex), "0x%04X", static_cast<unsigned>(tag));
            add(Group::Other, title ? title : hex, std::move(value));
            shown.insert(tag);
        }
    }

    exif_data_free(d);
    return rows;
}

}  // namespace

FileMetadata collect_metadata(const ImageSource& src, const std::string& filename, int width, int height) {
    FileMetadata meta;
    auto text = [&](std::string label, std::string value) {
        if (!value.empty())
            meta.rows.push_back({MetadataRow::Kind::Text, std::move(label), std::move(value), 0});
    };
    auto header = [&](std::string title) {
        meta.rows.push_back({MetadataRow::Kind::Header, std::move(title), {}, 0});
    };

    std::filesystem::path disk_path;
    std::filesystem::path exif_path;  // empty when EXIF can't be read
    std::string source_label;
    std::visit(
        [&](const auto& s) {
            using T = std::decay_t<decltype(s)>;
            if constexpr (std::is_same_v<T, FileSource>) {
                disk_path    = s.path;
                source_label = "File";
                // Videos have no EXIF; don't let libexif scan a multi-GB file.
                if (!butil::contains(kVIDEO_EXTENSIONS, butil::lower(s.path.extension().string())))
                    exif_path = s.path;
            } else {
                // EXIF for archive entries is skipped: reading it would require
                // re-extracting the entry on the UI thread.
                disk_path    = s.archive_path;
                source_label = "Archive";
            }
        },
        src);

    meta.size = format_bytes(file_size_of(disk_path));

    header("METADATA");
    text("Name", filename);
    text("Path", disk_path.string());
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
    text("Format", format_label(disk_path));
    text("Source", source_label);
    text("Modified", format_file_time(disk_path));
    if (!exif_path.empty() && rating::supported(exif_path)) {
        if (const auto r = rating::read(exif_path); r && (r->rating || r->rating_percent))
            meta.rows.push_back({MetadataRow::Kind::Stars, "Rating", {}, stars_from(*r)});
    }

    if (exif_path.empty())
        return meta;
    auto exif = read_exif_rows(exif_path);
    std::ranges::stable_sort(exif, [](const ExifRow& a, const ExifRow& b) {
        return a.group != b.group ? a.group < b.group : a.order < b.order;
    });
    std::optional<Group> current;
    for (auto& row : exif) {
        if (current != row.group) {
            current = row.group;
            header(kGROUP_TITLES[static_cast<std::size_t>(row.group)]);
        }
        text(std::move(row.label), std::move(row.value));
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