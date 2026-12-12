#include "image/image_formats/format_registry.hpp"

#include "image/image_formats/clip_decoder.hpp"
#include "image/image_formats/kra_decoder.hpp"
#include "image/image_formats/ora_decoder.hpp"
#include "util/image_format.hpp"

#ifdef BIV_ENABLE_JPEG
    #include "image/image_formats/jpeg_scaled.hpp"
#endif
#ifdef BIV_ENABLE_PNG
    #include "image/image_formats/png_scaled.hpp"
#endif
#ifdef BIV_ENABLE_SVG
    #include "image/image_formats/svg_scaled.hpp"
#endif

namespace biv::image_formats {
namespace {

#ifdef BIV_ENABLE_JPEG
class JpegFormatDecoder final : public FormatDecoder {
public:
    bool supports_extension(std::string_view lower_ext) const override {
        return lower_ext == ".jpg" || lower_ext == ".jpeg";
    }
    bool matches_magic(std::span<const std::byte> head) const override {
        return sniff_image_format(head) == ImageFormat::Jpeg;
    }
    std::optional<colors::RgbaBuffer> decode_memory(std::span<const std::byte> bytes, int max_dim) const override {
        return decode_jpeg_scaled(bytes, max_dim);
    }
    std::optional<colors::RgbaBuffer> decode_file(const std::filesystem::path& path, int max_dim) const override {
        return decode_jpeg_scaled(path, max_dim);
    }
};
#endif

#ifdef BIV_ENABLE_PNG
class PngFormatDecoder final : public FormatDecoder {
public:
    bool supports_extension(std::string_view lower_ext) const override { return lower_ext == ".png"; }
    bool matches_magic(std::span<const std::byte> head) const override {
        return sniff_image_format(head) == ImageFormat::Png;
    }
    std::optional<colors::RgbaBuffer> decode_memory(std::span<const std::byte> bytes, int max_dim) const override {
        return decode_png_scaled(bytes, max_dim);
    }
    std::optional<colors::RgbaBuffer> decode_file(const std::filesystem::path& path, int max_dim) const override {
        return decode_png_scaled(path, max_dim);
    }
};
#endif

#ifdef BIV_ENABLE_SVG
class SvgFormatDecoder final : public FormatDecoder {
public:
    bool supports_extension(std::string_view lower_ext) const override { return lower_ext == ".svg"; }
    bool matches_magic(std::span<const std::byte> head) const override {
        return sniff_image_format(head) == ImageFormat::Svg;
    }
    std::optional<colors::RgbaBuffer> decode_memory(std::span<const std::byte> bytes, int max_dim) const override {
        return decode_svg_scaled(bytes, max_dim);
    }
};
#endif

}  // namespace

FormatRegistry::FormatRegistry() {
    m_decoders.push_back(std::make_unique<ClipDecoder>());
    m_decoders.push_back(std::make_unique<KraDecoder>());
    m_decoders.push_back(std::make_unique<OraDecoder>());
#ifdef BIV_ENABLE_JPEG
    m_decoders.push_back(std::make_unique<JpegFormatDecoder>());
#endif
#ifdef BIV_ENABLE_PNG
    m_decoders.push_back(std::make_unique<PngFormatDecoder>());
#endif
#ifdef BIV_ENABLE_SVG
    m_decoders.push_back(std::make_unique<SvgFormatDecoder>());
#endif
}

const FormatRegistry& FormatRegistry::instance() {
    static const FormatRegistry registry;
    return registry;
}

const FormatDecoder* FormatRegistry::find_by_extension(std::string_view lower_ext) const {
    for (const auto& dec : m_decoders)
        if (dec->supports_extension(lower_ext))
            return dec.get();
    return nullptr;
}

const FormatDecoder* FormatRegistry::find_by_magic(std::span<const std::byte> head) const {
    for (const auto& dec : m_decoders)
        if (dec->matches_magic(head))
            return dec.get();
    return nullptr;
}

}  // namespace biv::image_formats
