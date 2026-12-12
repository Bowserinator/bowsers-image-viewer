#include "image/image_formats/ora_decoder.hpp"

#include <cstring>
#include <string_view>

#include "butil/log.hpp"
#include "filesystem/archive_source.hpp"
#include "image/decode.hpp"

namespace biv::image_formats {
namespace {

constexpr std::string_view kZIP_MAGIC        = std::string_view("PK\x03\x04", 4);
constexpr std::string_view kORA_MIMETYPE     = "image/openraster";
constexpr std::string_view kMERGED_ENTRY     = "mergedimage.png";
constexpr std::string_view kTHUMBNAIL_ENTRY  = "Thumbnails/thumbnail.png";

}  // namespace

bool OraDecoder::supports_extension(std::string_view lower_ext) const {
    return lower_ext == ".ora";
}

bool OraDecoder::matches_magic(std::span<const std::byte> head) const {
    if (head.size() < kZIP_MAGIC.size() || std::memcmp(head.data(), kZIP_MAGIC.data(), kZIP_MAGIC.size()) != 0)
        return false;
    const std::string_view text(reinterpret_cast<const char*>(head.data()), head.size());
    return text.find(kORA_MIMETYPE) != std::string_view::npos;
}

std::optional<colors::RgbaBuffer> OraDecoder::decode_memory(std::span<const std::byte> bytes, int max_dim) const {
    const std::string_view primary   = max_dim > 0 ? kTHUMBNAIL_ENTRY : kMERGED_ENTRY;
    const std::string_view secondary = max_dim > 0 ? kMERGED_ENTRY : kTHUMBNAIL_ENTRY;

    auto png = archive::read_entry_from_memory(bytes, primary);
    if (!png || png->empty())
        png = archive::read_entry_from_memory(bytes, secondary);
    if (!png || png->empty()) {
        butil::log.error("OraDecoder: no thumbnail or mergedimage PNG found in .ora archive");
        return std::nullopt;
    }
    return decode_image_memory(*png, max_dim);
}

std::optional<colors::RgbaBuffer> OraDecoder::decode_file(const std::filesystem::path& path, int max_dim) const {
    const std::string primary   = std::string(max_dim > 0 ? kTHUMBNAIL_ENTRY : kMERGED_ENTRY);
    const std::string secondary = std::string(max_dim > 0 ? kMERGED_ENTRY : kTHUMBNAIL_ENTRY);

    auto png = archive::read_entry(path, primary);
    if (!png || png->empty())
        png = archive::read_entry(path, secondary);
    if (!png || png->empty()) {
        butil::log.error("OraDecoder: no thumbnail or mergedimage PNG found in '{}'", path_to_utf8(path));
        return std::nullopt;
    }
    return decode_image_memory(*png, max_dim);
}

}  // namespace biv::image_formats
