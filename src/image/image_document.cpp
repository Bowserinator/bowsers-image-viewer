#include "image_document.hpp"

#include <filesystem>

#include "butil/log.hpp"
#include "butil/str.hpp"

#include "decode.hpp"
#include "util/file.hpp"

namespace biv {

namespace {

bool is_svg_source(const ImageSource& source) {
    const std::string ext = std::visit(
        [](const auto& s) -> std::string {
            using T = std::decay_t<decltype(s)>;
            if constexpr (std::is_same_v<T, FileSource>)
                return path_to_utf8(s.path.extension());
            else if constexpr (std::is_same_v<T, ArchiveSource>)
                return std::filesystem::path(s.entry_name).extension().string();
            else
                return (void)s, std::string();
        },
        source);
    return butil::lower(ext) == ".svg";
}

}  // namespace

bool ImageDocument::should_use_nearest_neighbor() const {
    if (is_svg_source(m_source))
        return false;
    return width() < kPIXEL_PERFECT_THRESHOLD || height() < kPIXEL_PERFECT_THRESHOLD;
}

std::optional<ImageDocument> ImageDocument::load(ImageSource source) {
    auto decoded = decode_image(source);
    if (!decoded) {
        butil::log.error("ImageDocument::load failed for '{}'", display_name(source));
        return std::nullopt;
    }
    return ImageDocument(std::move(source), std::move(*decoded));
}

}  // namespace biv
