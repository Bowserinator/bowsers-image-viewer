#include "rating.hpp"

#include "butil/str.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <system_error>
#include <vector>

#include "config.hpp"
#include "util/file.hpp"

namespace biv::rating {

namespace {

constexpr std::uint16_t kTAG_RATING         = 0x4746;
constexpr std::uint16_t kTAG_RATING_PERCENT = 0x4749;
constexpr std::uint16_t kTYPE_SHORT         = 3;
constexpr std::array<std::uint16_t, 5> kPERCENT_FOR_STARS{1, 25, 50, 75, 99};
constexpr std::array<unsigned char, 6> kEXIF_HEADER{'E', 'x', 'i', 'f', 0, 0};

std::uint16_t rd16(const unsigned char* p, bool le) {
    return le ? static_cast<std::uint16_t>(p[0] | (p[1] << 8)) : static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}

std::uint32_t rd32(const unsigned char* p, bool le) {
    return le ? (static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8)
                    | (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24))
              : (static_cast<std::uint32_t>(p[3]) | (static_cast<std::uint32_t>(p[2]) << 8)
                    | (static_cast<std::uint32_t>(p[1]) << 16) | (static_cast<std::uint32_t>(p[0]) << 24));
}

void wr16(unsigned char* p, std::uint16_t v, bool le) {
    p[le ? 0 : 1] = static_cast<unsigned char>(v & 0xFF);
    p[le ? 1 : 0] = static_cast<unsigned char>(v >> 8);
}

void wr32(unsigned char* p, std::uint32_t v, bool le) {
    for (int i = 0; i < 4; ++i)
        p[le ? i : 3 - i] = static_cast<unsigned char>((v >> (8 * i)) & 0xFF);
}

struct ExifSegment {
    std::size_t begin     = 0;  // offset of the 0xFF marker byte
    std::size_t end       = 0;  // one past the last payload byte
    std::size_t insert_at = 2;  // where a new segment goes if none exists
    bool found            = false;
};

// Walks the JPEG's header segments. Returns nullopt for anything that is not
// a well-formed JPEG.
std::optional<ExifSegment> locate_exif(const std::vector<unsigned char>& b) {
    if (b.size() < 4 || b[0] != 0xFF || b[1] != 0xD8)
        return std::nullopt;

    ExifSegment out;
    std::size_t pos = 2;
    bool first      = true;
    while (pos + 4 <= b.size() && b[pos] == 0xFF) {
        const unsigned char marker = b[pos + 1];
        if (marker == 0xFF) {
            ++pos;
            continue;
        }
        if (marker == 0xDA || marker == 0xD9)
            break;
        const std::size_t len = (static_cast<std::size_t>(b[pos + 2]) << 8) | b[pos + 3];
        if (len < 2 || pos + 2 + len > b.size())
            return std::nullopt;
        const std::size_t seg_end = pos + 2 + len;

        if (marker == 0xE1 && len >= 2 + kEXIF_HEADER.size()
            && std::memcmp(&b[pos + 4], kEXIF_HEADER.data(), kEXIF_HEADER.size()) == 0) {
            out.begin = pos;
            out.end   = seg_end;
            out.found = true;
            return out;
        }
        if (first && marker == 0xE0)
            out.insert_at = seg_end;  // keep the JFIF header first
        first = false;
        pos   = seg_end;
    }
    return out;
}

struct RawEntry {
    std::array<unsigned char, 12> bytes{};
    [[nodiscard]] std::uint16_t tag(bool le) const { return rd16(bytes.data(), le); }
};

// Parsed first directory of an embedded TIFF block.
struct Directory {
    bool le                 = true;
    std::size_t offset      = 0;  // position of the entry count within the block
    std::vector<RawEntry> entries;
    std::array<unsigned char, 4> next{};  // link to the following directory
};

std::optional<Directory> parse_directory(const unsigned char* t, std::size_t size) {
    if (size < 8 || t[0] != t[1] || (t[0] != 'I' && t[0] != 'M'))
        return std::nullopt;
    Directory dir;
    dir.le = t[0] == 'I';
    if (rd16(t + 2, dir.le) != 42)
        return std::nullopt;
    dir.offset = rd32(t + 4, dir.le);
    if (dir.offset + 2 > size)
        return std::nullopt;
    const std::size_t count = rd16(t + dir.offset, dir.le);
    const std::size_t table = dir.offset + 2;
    if (table + count * 12 + 4 > size)
        return std::nullopt;
    for (std::size_t i = 0; i < count; ++i) {
        RawEntry e;
        std::memcpy(e.bytes.data(), t + table + i * 12, 12);
        dir.entries.push_back(e);
    }
    std::memcpy(dir.next.data(), t + table + count * 12, 4);
    return dir;
}

std::optional<std::uint16_t> short_value(const Directory& dir, std::uint16_t tag) {
    for (const auto& e : dir.entries) {
        if (e.tag(dir.le) != tag)
            continue;
        if (rd16(e.bytes.data() + 2, dir.le) != kTYPE_SHORT || rd32(e.bytes.data() + 4, dir.le) < 1)
            return std::nullopt;
        return rd16(e.bytes.data() + 8, dir.le);
    }
    return std::nullopt;
}

RawEntry make_short_entry(std::uint16_t tag, std::uint16_t value, bool le) {
    RawEntry e;
    wr16(e.bytes.data(), tag, le);
    wr16(e.bytes.data() + 2, kTYPE_SHORT, le);
    wr32(e.bytes.data() + 4, 1, le);
    wr16(e.bytes.data() + 8, value, le);
    return e;
}

// Directory table written as it appears in the file.
void append_directory(std::vector<unsigned char>& t, const Directory& dir) {
    std::vector<unsigned char> head(2);
    wr16(head.data(), static_cast<std::uint16_t>(dir.entries.size()), dir.le);
    t.insert(t.end(), head.begin(), head.end());
    for (const auto& e : dir.entries)
        t.insert(t.end(), e.bytes.begin(), e.bytes.end());
    t.insert(t.end(), dir.next.begin(), dir.next.end());
}

// Applies `snapshot` to the TIFF block `t`. Entries are patched in place when
// possible; otherwise the first directory is re-written at the end of the
// block, which leaves every other offset in the block valid.
bool apply_snapshot(std::vector<unsigned char>& t, const RatingSnapshot& snapshot) {
    auto dir = parse_directory(t.data(), t.size());
    if (!dir)
        return false;
    const std::array<std::pair<std::uint16_t, std::optional<std::uint16_t>>, 2> wanted{{
        {kTAG_RATING, snapshot.rating},
        {kTAG_RATING_PERCENT, snapshot.rating_percent},
    }};

    bool in_place = true;
    for (const auto& [tag, value] : wanted) {
        const bool exists = std::ranges::any_of(dir->entries, [&](const RawEntry& e) { return e.tag(dir->le) == tag; });
        if (exists != value.has_value()
            || (exists && short_value(*dir, tag).has_value() != value.has_value()))
            in_place = false;
    }
    if (in_place) {
        const std::size_t table = dir->offset + 2;
        for (std::size_t i = 0; i < dir->entries.size(); ++i)
            for (const auto& [tag, value] : wanted)
                if (value && dir->entries[i].tag(dir->le) == tag)
                    wr16(&t[table + i * 12 + 8], *value, dir->le);
        return true;
    }

    std::erase_if(dir->entries, [&](const RawEntry& e) {
        const auto tag = e.tag(dir->le);
        return tag == kTAG_RATING || tag == kTAG_RATING_PERCENT;
    });
    for (const auto& [tag, value] : wanted)
        if (value)
            dir->entries.push_back(make_short_entry(tag, *value, dir->le));
    std::ranges::stable_sort(dir->entries,
        [&](const RawEntry& a, const RawEntry& b) { return a.tag(dir->le) < b.tag(dir->le); });

    if (t.size() % 2)
        t.push_back(0);
    const auto new_offset = static_cast<std::uint32_t>(t.size());
    append_directory(t, *dir);
    wr32(&t[4], new_offset, dir->le);
    return true;
}

std::vector<unsigned char> blank_block() {
    // Little-endian header whose first directory is empty.
    std::vector<unsigned char> t{'I', 'I', 42, 0, 8, 0, 0, 0};
    Directory dir;
    append_directory(t, dir);
    return t;
}

std::optional<std::vector<unsigned char>> read_all(const std::filesystem::path& path) {
    auto bytes = read_file_bytes(path, kMAX_IMAGE_FILE_BYTES);
    if (!bytes)
        return std::nullopt;
    std::vector<unsigned char> out(bytes->size());
    std::memcpy(out.data(), bytes->data(), bytes->size());
    return out;
}

// Writes next to `path` and renames over it, so a failure never leaves a
// half-written image behind.
bool replace_file(const std::filesystem::path& path, const std::vector<unsigned char>& bytes) {
    auto tmp = path;
    tmp += ".biv-tmp";
    std::FILE* f = fopen_path(tmp, "wb");
    if (!f)
        return false;
    const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    if (std::fclose(f) != 0 || !ok) {
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
        return false;
    }
    std::error_code ec;
    std::filesystem::permissions(tmp, std::filesystem::status(path, ec).permissions(), ec);
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

}  // namespace

bool supported(const std::filesystem::path& path) {
    const auto ext = butil::lower(path.extension().string());
    return ext == ".jpg" || ext == ".jpeg";
}

RatingSnapshot from_stars(int stars) {
    stars = std::clamp(stars, 1, 5);
    return {static_cast<std::uint16_t>(stars), kPERCENT_FOR_STARS[static_cast<std::size_t>(stars - 1)]};
}

std::optional<RatingSnapshot> read(const std::filesystem::path& path) {
    const auto bytes = read_all(path);
    if (!bytes)
        return std::nullopt;
    const auto seg = locate_exif(*bytes);
    if (!seg)
        return std::nullopt;
    if (!seg->found)
        return RatingSnapshot{};

    const std::size_t tiff = seg->begin + 4 + kEXIF_HEADER.size();
    const auto dir         = parse_directory(&(*bytes)[tiff], seg->end - tiff);
    if (!dir)
        return RatingSnapshot{};
    return RatingSnapshot{short_value(*dir, kTAG_RATING), short_value(*dir, kTAG_RATING_PERCENT)};
}

bool write(const std::filesystem::path& path, const RatingSnapshot& snapshot) {
    const auto bytes = read_all(path);
    if (!bytes)
        return false;
    const auto seg = locate_exif(*bytes);
    if (!seg)
        return false;

    std::vector<unsigned char> block;
    if (seg->found) {
        const std::size_t tiff = seg->begin + 4 + kEXIF_HEADER.size();
        block.assign(bytes->begin() + static_cast<std::ptrdiff_t>(tiff),
            bytes->begin() + static_cast<std::ptrdiff_t>(seg->end));
    } else {
        block = blank_block();
    }
    if (!apply_snapshot(block, snapshot))
        return false;

    // Segment length is a 16-bit field that counts itself.
    const std::size_t payload = kEXIF_HEADER.size() + block.size();
    if (payload + 2 > 0xFFFF)
        return false;

    const std::size_t cut_begin = seg->found ? seg->begin : seg->insert_at;
    const std::size_t cut_end   = seg->found ? seg->end : seg->insert_at;
    std::vector<unsigned char> out;
    out.reserve(bytes->size() + payload + 4);
    out.insert(out.end(), bytes->begin(), bytes->begin() + static_cast<std::ptrdiff_t>(cut_begin));
    out.push_back(0xFF);
    out.push_back(0xE1);
    out.push_back(static_cast<unsigned char>((payload + 2) >> 8));
    out.push_back(static_cast<unsigned char>((payload + 2) & 0xFF));
    out.insert(out.end(), kEXIF_HEADER.begin(), kEXIF_HEADER.end());
    out.insert(out.end(), block.begin(), block.end());
    out.insert(out.end(), bytes->begin() + static_cast<std::ptrdiff_t>(cut_end), bytes->end());

    return replace_file(path, out);
}

}  // namespace biv::rating
