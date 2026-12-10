#include "image/image_formats/clip_decoder.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <sqlite3.h>
#include <string_view>

#include "butil/log.hpp"
#include "image/decode.hpp"

namespace biv::image_formats {
namespace {

constexpr std::string_view kCLIP_MAGIC        = "CSFCHUNK";
constexpr std::string_view kSQLI_CHUNK_TAG    = "CHNKSQLi";
constexpr std::string_view kSQLITE_MAGIC      = std::string_view("SQLite format 3\0", 16);
constexpr std::size_t kCLIP_HEADER_BYTES      = 24;
constexpr std::size_t kCHUNK_HEADER_BYTES     = 16;

std::uint64_t read_be64(const std::byte* p) noexcept {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
        v = (v << 8) | static_cast<std::uint64_t>(std::to_integer<unsigned char>(p[i]));
    return v;
}

std::span<const std::byte> locate_sqlite_payload(std::span<const std::byte> clip_bytes) {
    // Walk top-level CSFCHUNK chunks to find CHNKSQLi.
    if (clip_bytes.size() >= kCLIP_HEADER_BYTES
        && std::memcmp(clip_bytes.data(), kCLIP_MAGIC.data(), kCLIP_MAGIC.size()) == 0) {
        const std::uint64_t header_len = read_be64(clip_bytes.data() + 16);
        std::size_t offset = header_len >= kCLIP_HEADER_BYTES ? static_cast<std::size_t>(header_len) : kCLIP_HEADER_BYTES;
        while (offset + kCHUNK_HEADER_BYTES <= clip_bytes.size()) {
            const std::uint64_t payload_len = read_be64(clip_bytes.data() + offset + 8);
            const std::size_t payload_start = offset + kCHUNK_HEADER_BYTES;
            if (payload_len > clip_bytes.size() - payload_start)
                break;
            if (std::memcmp(clip_bytes.data() + offset, kSQLI_CHUNK_TAG.data(), kSQLI_CHUNK_TAG.size()) == 0) {
                return clip_bytes.subspan(payload_start, static_cast<std::size_t>(payload_len));
            }
            offset = payload_start + static_cast<std::size_t>(payload_len);
        }
    }

    // Fallback: scan directly for the SQLite 3 magic header.
    const auto* raw = reinterpret_cast<const char*>(clip_bytes.data());
    std::string_view view(raw, clip_bytes.size());
    const auto pos = view.find(kSQLITE_MAGIC);
    if (pos == std::string_view::npos)
        return {};
    return clip_bytes.subspan(pos);
}

}  // namespace

std::optional<std::vector<std::byte>> extract_clip_preview_png(std::span<const std::byte> clip_bytes) {
    const auto db_span = locate_sqlite_payload(clip_bytes);
    if (db_span.size() < kSQLITE_MAGIC.size()
        || std::memcmp(db_span.data(), kSQLITE_MAGIC.data(), kSQLITE_MAGIC.size()) != 0) {
        return std::nullopt;
    }

    sqlite3* db = nullptr;
    if (sqlite3_open(":memory:", &db) != SQLITE_OK || !db) {
        if (db)
            sqlite3_close(db);
        return std::nullopt;
    }
    struct DbGuard {
        sqlite3* ptr = nullptr;
        ~DbGuard() {
            if (ptr)
                sqlite3_close(ptr);
        }
    } guard{db};

    const auto sz = static_cast<sqlite3_int64>(db_span.size());
    auto* copy    = static_cast<unsigned char*>(sqlite3_malloc64(static_cast<sqlite3_uint64>(sz)));
    if (!copy)
        return std::nullopt;
    std::memcpy(copy, db_span.data(), db_span.size());

    const int rc = sqlite3_deserialize(
        db, "main", copy, sz, sz, SQLITE_DESERIALIZE_FREEONCLOSE | SQLITE_DESERIALIZE_READONLY);
    if (rc != SQLITE_OK) {
        sqlite3_free(copy);
        butil::log.error("ClipDecoder: sqlite3_deserialize failed ({})", rc);
        return std::nullopt;
    }

    sqlite3_stmt* stmt = nullptr;
    constexpr const char* kQUERY = "SELECT ImageData FROM CanvasPreview WHERE ImageData IS NOT NULL LIMIT 1;";
    if (sqlite3_prepare_v2(db, kQUERY, -1, &stmt, nullptr) != SQLITE_OK)
        return std::nullopt;

    std::optional<std::vector<std::byte>> result;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const void* blob = sqlite3_column_blob(stmt, 0);
        const int bytes  = sqlite3_column_bytes(stmt, 0);
        if (blob && bytes > 0) {
            std::vector<std::byte> out(static_cast<std::size_t>(bytes));
            std::memcpy(out.data(), blob, static_cast<std::size_t>(bytes));
            result = std::move(out);
        }
    }
    sqlite3_finalize(stmt);
    return result;
}

bool ClipDecoder::supports_extension(std::string_view lower_ext) const {
    return lower_ext == ".clip";
}

bool ClipDecoder::matches_magic(std::span<const std::byte> head) const {
    return head.size() >= kCLIP_MAGIC.size()
        && std::memcmp(head.data(), kCLIP_MAGIC.data(), kCLIP_MAGIC.size()) == 0;
}

std::optional<colors::RgbaBuffer> ClipDecoder::decode_memory(std::span<const std::byte> bytes, int max_dim) const {
    const auto png = extract_clip_preview_png(bytes);
    if (!png || png->empty()) {
        butil::log.error("ClipDecoder: failed to extract CanvasPreview PNG");
        return std::nullopt;
    }
    return decode_image_memory(*png, max_dim);
}

}  // namespace biv::image_formats
