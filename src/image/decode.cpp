#include "decode.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <span>
#include <vector>

#include "config.hpp"

#define STBI_MAX_DIMENSIONS biv::kMAX_IMAGE_DIMENSION
#define STB_IMAGE_IMPLEMENTATION
#define STBI_FAILURE_USERMSG
#include <stb_image.h>

#ifdef BIV_ENABLE_AVIF
    #include <avif/avif.h>
#endif
#ifdef BIV_ENABLE_WEBP
    #include <webp/decode.h>
    #include <webp/demux.h>
#endif
#ifdef BIV_ENABLE_JXL
    #include <jxl/codestream_header.h>
    #include <jxl/color_encoding.h>
    #include <jxl/decode.h>
#endif

#include "butil/log.hpp"
#include "butil/str.hpp"
#include "butil/util.hpp"
#include "filesystem/archive_source.hpp"
#include "image/image_formats/format_registry.hpp"
#include "image/image_formats/tone_map.hpp"
#include "image/thumbnail.hpp"
#include "util/file.hpp"
#include "util/image_format.hpp"
#include "util/image_limits.hpp"

#ifdef BIV_ENABLE_VIDEO
    #include "video/video_player.hpp"
#endif

namespace biv {
namespace {

colors::RgbaBuffer to_rgba(const std::uint8_t* pixels, int width, int height, std::size_t stride, int max_dim) {
    if (max_dim > 0)
        return channel::make_thumbnail(pixels, width, height, stride, max_dim);
    const std::size_t row = static_cast<std::size_t>(width) * kBYTES_PER_PIXEL;
    colors::RgbaBuffer buf;
    buf.width  = width;
    buf.height = height;
    buf.pixels.resize(row * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y)
        std::memcpy(buf.pixels.data() + static_cast<std::size_t>(y) * row, pixels + static_cast<std::size_t>(y) * stride, row);
    return buf;
}

#ifdef BIV_ENABLE_AVIF
struct AvifDecoderDeleter {
    void operator()(avifDecoder* d) const { avifDecoderDestroy(d); }
};

struct AvifRgbImage {
    avifRGBImage image{};
    ~AvifRgbImage() { avifRGBImageFreePixels(&image); }
};

std::optional<colors::RgbaBuffer> decode_avif(std::span<const std::byte> bytes, int max_dim) {
    std::unique_ptr<avifDecoder, AvifDecoderDeleter> decoder(avifDecoderCreate());
    if (!decoder) {
        butil::log.error("Failed to create AVIF decoder");
        return std::nullopt;
    }
    decoder->imageSizeLimit = static_cast<std::uint32_t>(kMAX_IMAGE_PIXELS);
    avifResult result =
        avifDecoderSetIOMemory(decoder.get(), reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    if (result != AVIF_RESULT_OK) {
        butil::log.error("avifDecoderSetIOMemory failed: {}", avifResultToString(result));
        return std::nullopt;
    }
    result = avifDecoderParse(decoder.get());
    if (result != AVIF_RESULT_OK) {
        butil::log.error("avifDecoderParse failed: {}", avifResultToString(result));
        return std::nullopt;
    }
    if (!rgba_byte_size(decoder->image->width, decoder->image->height)) {
        butil::log.error("AVIF has unsupported dimensions {}x{}", decoder->image->width, decoder->image->height);
        return std::nullopt;
    }
    result = avifDecoderNextImage(decoder.get());
    if (result != AVIF_RESULT_OK) {
        butil::log.error("avifDecoderNextImage failed: {}", avifResultToString(result));
        return std::nullopt;
    }

    const auto tc     = decoder->image->transferCharacteristics;
    const bool is_pq  = tc == AVIF_TRANSFER_CHARACTERISTICS_SMPTE2084;
    const bool is_hlg = tc == AVIF_TRANSFER_CHARACTERISTICS_HLG;
    const bool is_hdr = is_pq || is_hlg || tc == AVIF_TRANSFER_CHARACTERISTICS_LINEAR;
    const bool bt2020 = decoder->image->colorPrimaries == AVIF_COLOR_PRIMARIES_BT2020;

    AvifRgbImage rgb;
    avifRGBImageSetDefaults(&rgb.image, decoder->image);
    rgb.image.format = AVIF_RGB_FORMAT_RGBA;
    rgb.image.depth  = is_hdr ? 16 : 8;
    if (!rgba_byte_size(rgb.image.width, rgb.image.height)) {
        butil::log.error("AVIF has unsupported dimensions {}x{}", rgb.image.width, rgb.image.height);
        return std::nullopt;
    }
#if AVIF_VERSION >= 1000000
    result = avifRGBImageAllocatePixels(&rgb.image);
    if (result != AVIF_RESULT_OK) {
        butil::log.error("avifRGBImageAllocatePixels failed: {}", avifResultToString(result));
        return std::nullopt;
    }
#else
    avifRGBImageAllocatePixels(&rgb.image);
    if (!rgb.image.pixels) {
        butil::log.error("avifRGBImageAllocatePixels failed");
        return std::nullopt;
    }
#endif
    result = avifImageYUVToRGB(decoder->image, &rgb.image);
    if (result != AVIF_RESULT_OK) {
        butil::log.error("avifImageYUVToRGB failed: {}", avifResultToString(result));
        return std::nullopt;
    }

    if (is_hdr) {
        const auto xfer = is_pq ? image_formats::HdrTransfer::Pq
                        : is_hlg ? image_formats::HdrTransfer::Hlg
                                 : image_formats::HdrTransfer::Linear;
        auto mapped = image_formats::tonemap_rgba_u16(reinterpret_cast<const std::uint16_t*>(rgb.image.pixels),
            static_cast<int>(rgb.image.width), static_cast<int>(rgb.image.height), rgb.image.rowBytes, 16, xfer, bt2020);
        if (max_dim > 0)
            return channel::make_thumbnail(mapped, max_dim);
        return mapped;
    }

    return to_rgba(rgb.image.pixels,
        static_cast<int>(rgb.image.width),
        static_cast<int>(rgb.image.height),
        rgb.image.rowBytes,
        max_dim);
}
#endif

#ifdef BIV_ENABLE_WEBP
std::optional<colors::RgbaBuffer> decode_webp_first_frame(
    std::span<const std::byte> bytes, const WebPBitstreamFeatures& features, int max_dim) {
    WebPData webp_data{reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()};
    WebPAnimDecoderOptions dec_options;
    WebPAnimDecoderOptionsInit(&dec_options);
    dec_options.color_mode = MODE_RGBA;
    std::unique_ptr<WebPAnimDecoder, void (*)(WebPAnimDecoder*)> dec(
        WebPAnimDecoderNew(&webp_data, &dec_options), &WebPAnimDecoderDelete);
    WebPAnimInfo info;
    if (!dec || !WebPAnimDecoderGetInfo(dec.get(), &info)) {
        butil::log.error("WebPAnimDecoderNew failed");
        return std::nullopt;
    }
    if (!rgba_byte_size(info.canvas_width, info.canvas_height) || static_cast<int>(info.canvas_width) != features.width
        || static_cast<int>(info.canvas_height) != features.height) {
        butil::log.error("Animated WebP has inconsistent dimensions");
        return std::nullopt;
    }
    uint8_t* frame = nullptr;
    int timestamp  = 0;
    if (!WebPAnimDecoderHasMoreFrames(dec.get()) || !WebPAnimDecoderGetNext(dec.get(), &frame, &timestamp) || !frame) {
        butil::log.error("WebPAnimDecoderGetNext failed");
        return std::nullopt;
    }
    return to_rgba(frame,
        static_cast<int>(info.canvas_width),
        static_cast<int>(info.canvas_height),
        static_cast<std::size_t>(info.canvas_width) * kBYTES_PER_PIXEL,
        max_dim);
}

std::optional<colors::RgbaBuffer> decode_webp(std::span<const std::byte> bytes, int max_dim) {
    const auto* raw = reinterpret_cast<const uint8_t*>(bytes.data());
    WebPBitstreamFeatures features;
    if (WebPGetFeatures(raw, bytes.size(), &features) != VP8_STATUS_OK) {
        butil::log.error("WebPGetFeatures failed");
        return std::nullopt;
    }
    if (!rgba_byte_size(features.width, features.height)) {
        butil::log.error("WebP has unsupported dimensions {}x{}", features.width, features.height);
        return std::nullopt;
    }
    if (features.has_animation)
        return decode_webp_first_frame(bytes, features, max_dim);

    const auto size = max_dim > 0 ? channel::thumbnail_size(features.width, features.height, max_dim)
                                  : channel::ThumbSize{features.width, features.height};
    colors::RgbaBuffer buf;
    buf.width  = size.width;
    buf.height = size.height;
    buf.pixels.resize(*rgba_byte_size(size.width, size.height));

    WebPDecoderConfig config;
    if (!WebPInitDecoderConfig(&config)) {
        butil::log.error("WebPInitDecoderConfig failed");
        return std::nullopt;
    }
    config.options.use_threads = 1;
    if (size.width != features.width || size.height != features.height) {
        config.options.use_scaling   = 1;
        config.options.scaled_width  = size.width;
        config.options.scaled_height = size.height;
    }
    config.output.colorspace         = MODE_RGBA;
    config.output.is_external_memory = 1;
    config.output.u.RGBA.rgba        = buf.pixels.data();
    config.output.u.RGBA.stride      = size.width * kBYTES_PER_PIXEL;
    config.output.u.RGBA.size        = buf.pixels.size();

    if (WebPDecode(raw, bytes.size(), &config) != VP8_STATUS_OK) {
        butil::log.error("WebPDecode failed");
        return std::nullopt;
    }
    return buf;
}
#endif

#ifdef BIV_ENABLE_JXL
struct JxlDecoderDeleter {
    void operator()(JxlDecoder* d) const { JxlDecoderDestroy(d); }
};

std::optional<colors::RgbaBuffer> decode_jxl(std::span<const std::byte> bytes, int max_dim) {
    std::unique_ptr<JxlDecoder, JxlDecoderDeleter> dec(JxlDecoderCreate(nullptr));
    if (!dec) {
        butil::log.error("Failed to create JXL decoder");
        return std::nullopt;
    }
    JxlDecoderSetUnpremultiplyAlpha(dec.get(), JXL_TRUE);
    if (JxlDecoderSubscribeEvents(dec.get(), JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FULL_IMAGE)
        != JXL_DEC_SUCCESS) {
        butil::log.error("JxlDecoderSubscribeEvents failed");
        return std::nullopt;
    }
    JxlDecoderSetInput(dec.get(), reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
    JxlDecoderCloseInput(dec.get());

    JxlBasicInfo info{};
    colors::RgbaBuffer buf;
    std::vector<float> float_buf;
    bool have_info = false;
    bool is_hdr    = false;
    bool bt2020    = false;
    auto transfer  = image_formats::HdrTransfer::Linear;

    while (true) {
        const JxlDecoderStatus status = JxlDecoderProcessInput(dec.get());
        switch (status) {
            case JXL_DEC_ERROR: butil::log.error("JxlDecoderProcessInput failed"); return std::nullopt;
            case JXL_DEC_NEED_MORE_INPUT: butil::log.error("Truncated JXL file"); return std::nullopt;
            case JXL_DEC_BASIC_INFO: {
                if (JxlDecoderGetBasicInfo(dec.get(), &info) != JXL_DEC_SUCCESS) {
                    butil::log.error("JxlDecoderGetBasicInfo failed");
                    return std::nullopt;
                }
                if (!rgba_byte_size(static_cast<std::int64_t>(info.xsize), static_cast<std::int64_t>(info.ysize))) {
                    butil::log.error("JXL has unsupported dimensions {}x{}", info.xsize, info.ysize);
                    return std::nullopt;
                }
                have_info = true;
                break;
            }
            case JXL_DEC_COLOR_ENCODING: {
                JxlColorEncoding enc{};
                if (JxlDecoderGetColorAsEncodedProfile(dec.get(), JXL_COLOR_PROFILE_TARGET_DATA, &enc)
                    == JXL_DEC_SUCCESS) {
                    if (enc.transfer_function == JXL_TRANSFER_FUNCTION_PQ) {
                        is_hdr   = true;
                        transfer = image_formats::HdrTransfer::Pq;
                    } else if (enc.transfer_function == JXL_TRANSFER_FUNCTION_HLG) {
                        is_hdr   = true;
                        transfer = image_formats::HdrTransfer::Hlg;
                    } else if (enc.transfer_function == JXL_TRANSFER_FUNCTION_LINEAR && info.bits_per_sample > 8) {
                        is_hdr   = true;
                        transfer = image_formats::HdrTransfer::Linear;
                    }
                    bt2020 = enc.primaries == JXL_PRIMARIES_2100;
                }
                break;
            }
            case JXL_DEC_NEED_IMAGE_OUT_BUFFER: {
                if (!have_info) {
                    butil::log.error("JXL asked for pixels before reporting dimensions");
                    return std::nullopt;
                }
                buf.width  = static_cast<int>(info.xsize);
                buf.height = static_cast<int>(info.ysize);
                if (is_hdr) {
                    const std::size_t elems = static_cast<std::size_t>(buf.width) * buf.height * kBYTES_PER_PIXEL;
                    float_buf.resize(elems);
                    const JxlPixelFormat format{4, JXL_TYPE_FLOAT, JXL_NATIVE_ENDIAN, 0};
                    if (JxlDecoderSetImageOutBuffer(dec.get(), &format, float_buf.data(), float_buf.size() * sizeof(float))
                        != JXL_DEC_SUCCESS) {
                        butil::log.error("JxlDecoderSetImageOutBuffer failed");
                        return std::nullopt;
                    }
                } else {
                    buf.pixels.resize(*rgba_byte_size(buf.width, buf.height));
                    const JxlPixelFormat format{4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
                    if (JxlDecoderSetImageOutBuffer(dec.get(), &format, buf.pixels.data(), buf.pixels.size())
                        != JXL_DEC_SUCCESS) {
                        butil::log.error("JxlDecoderSetImageOutBuffer failed");
                        return std::nullopt;
                    }
                }
                break;
            }
            case JXL_DEC_FULL_IMAGE:
                if (is_hdr) {
                    if (float_buf.empty())
                        return std::nullopt;
                    auto mapped = image_formats::tonemap_rgba_f32(float_buf.data(), buf.width, buf.height, transfer, bt2020);
                    if (max_dim > 0)
                        return channel::make_thumbnail(mapped, max_dim);
                    return mapped;
                }
                if (buf.pixels.empty())
                    return std::nullopt;
                return to_rgba(buf.pixels.data(),
                    buf.width,
                    buf.height,
                    static_cast<std::size_t>(buf.width) * kBYTES_PER_PIXEL,
                    max_dim);
            case JXL_DEC_SUCCESS:
                butil::log.error("JXL decoder finished without producing pixels");
                return std::nullopt;
            default:
                butil::log.error("Unexpected JXL decoder status {}", static_cast<int>(status));
                return std::nullopt;
        }
    }
}
#endif

std::optional<colors::RgbaBuffer> decode_stb(std::span<const std::byte> bytes, int max_dim) {
    const auto* data = reinterpret_cast<const stbi_uc*>(bytes.data());
    const int len    = static_cast<int>(bytes.size());
    int w = 0, h = 0, channels_in_file = 0;
    if (!stbi_info_from_memory(data, len, &w, &h, &channels_in_file)) {
        butil::log.error("stbi_info_from_memory failed: {}", stbi_failure_reason());
        return std::nullopt;
    }
    if (!rgba_byte_size(w, h)) {
        butil::log.error("Image has unsupported dimensions {}x{}", w, h);
        return std::nullopt;
    }

    if (stbi_is_hdr_from_memory(data, len)) {
        float* fp = stbi_loadf_from_memory(data, len, &w, &h, &channels_in_file, 4);
        if (!fp) {
            butil::log.error("stbi_loadf_from_memory failed: {}", stbi_failure_reason());
            return std::nullopt;
        }
        std::unique_ptr<float, decltype(&stbi_image_free)> owner(fp, &stbi_image_free);
        if (!rgba_byte_size(w, h))
            return std::nullopt;
        auto mapped = image_formats::tonemap_rgba_f32(fp, w, h, image_formats::HdrTransfer::Linear, false);
        if (max_dim > 0)
            return channel::make_thumbnail(mapped, max_dim);
        return mapped;
    }

    stbi_uc* pixels = stbi_load_from_memory(data, len, &w, &h, &channels_in_file, 4);
    if (!pixels) {
        butil::log.error("stbi_load_from_memory failed: {}", stbi_failure_reason());
        return std::nullopt;
    }
    std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> owner(pixels, &stbi_image_free);
    if (!rgba_byte_size(w, h))
        return std::nullopt;
    return to_rgba(pixels, w, h, static_cast<std::size_t>(w) * kBYTES_PER_PIXEL, max_dim);
}

std::optional<colors::RgbaBuffer> decode_source(const ImageSource& src, int max_dim) {
    return std::visit(
        [max_dim](const auto& s) -> std::optional<colors::RgbaBuffer> {
            using T = std::decay_t<decltype(s)>;
            if constexpr (std::is_same_v<T, FileSource>) {
                const std::string ext = butil::lower(path_to_utf8(s.path.extension()));
#ifdef BIV_ENABLE_VIDEO
                if (butil::contains(kVIDEO_EXTENSIONS, ext))
                    return video::decode_poster_frame(s.path, max_dim);
#endif
                if (const auto* dec = image_formats::FormatRegistry::instance().find_by_extension(ext)) {
                    if (auto img = dec->decode_file(s.path, max_dim))
                        return img;
                }
                const auto bytes = read_file_bytes(s.path, kMAX_IMAGE_FILE_BYTES);
                if (!bytes || bytes->empty()) {
                    butil::log.error("Failed to read '{}'", path_to_utf8(s.path));
                    return std::nullopt;
                }
                return decode_image_memory(*bytes, max_dim);
            } else if constexpr (std::is_same_v<T, ArchiveSource>) {
#ifdef BIV_ENABLE_ARCHIVES
                auto blob = archive::read_entry(s.archive_path, s.entry_name);
                if (!blob) {
                    butil::log.error("Failed to extract '{}' from '{}'", s.entry_name, path_to_utf8(s.archive_path));
                    return std::nullopt;
                }
                return decode_image_memory(*blob, max_dim);
#else
                butil::log.error("Archive support disabled at build time (BIV_ENABLE_ARCHIVES=OFF)");
                return std::nullopt;
#endif
            } else {
                (void)s;
                return std::nullopt;
            }
        },
        src);
}

}  // namespace

std::optional<colors::RgbaBuffer> decode_image_memory(std::span<const std::byte> bytes, int max_dim) {
    const auto head = bytes.first(std::min(bytes.size(), kIMAGE_SNIFF_BYTES));
    switch (sniff_image_format(head)) {
#ifdef BIV_ENABLE_AVIF
        case ImageFormat::Avif: return decode_avif(bytes, max_dim);
#endif
#ifdef BIV_ENABLE_WEBP
        case ImageFormat::Webp:
        case ImageFormat::WebpAnimated: return decode_webp(bytes, max_dim);
#endif
#ifdef BIV_ENABLE_JXL
        case ImageFormat::Jxl: return decode_jxl(bytes, max_dim);
#endif
        default: break;
    }
    if (const auto* dec = image_formats::FormatRegistry::instance().find_by_magic(head)) {
        if (auto img = dec->decode_memory(bytes, max_dim))
            return img;
    }
    return decode_stb(bytes, max_dim);
}

std::optional<colors::RgbaBuffer> decode_image(const ImageSource& src) {
    return decode_source(src, 0);
}

std::optional<colors::RgbaBuffer> decode_thumbnail(const ImageSource& src, int max_dim) {
    return decode_source(src, std::max(max_dim, 1));
}

}  // namespace biv
