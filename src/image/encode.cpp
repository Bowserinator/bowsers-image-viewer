// Image file encoders dispatched by destination extension.

#include "image/encode.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>
#include <vector>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#ifdef BIV_ENABLE_AVIF
    #include <avif/avif.h>
#endif
#ifdef BIV_ENABLE_WEBP
    #include <webp/encode.h>
#endif
#ifdef BIV_ENABLE_JXL
    #include <jxl/color_encoding.h>
    #include <jxl/encode.h>
#endif

#include "butil/log.hpp"
#include "butil/str.hpp"
#include "config.hpp"
#include "util/file.hpp"

namespace biv::encode {
namespace {

constexpr int kJPEG_QUALITY          = 92;
constexpr int kRGB_CHANNELS          = 3;
constexpr unsigned kMAX_CHANNEL      = 255u;
constexpr unsigned kBITS_PER_CHANNEL = 8;
#ifdef BIV_ENABLE_WEBP
constexpr float kWEBP_QUALITY = 92.0f;
#endif
#ifdef BIV_ENABLE_AVIF
constexpr int kAVIF_QUALITY = 75;
constexpr int kAVIF_SPEED   = 6;
#endif
#ifdef BIV_ENABLE_JXL
constexpr std::size_t kJXL_CHUNK = 65536;
#endif

struct FileCloser {
    void operator()(std::FILE* f) const noexcept {
        if (f)
            std::fclose(f);
    }
};
using UniqueFile = std::unique_ptr<std::FILE, FileCloser>;

struct WriteContext {
    std::FILE* file = nullptr;
    bool ok         = true;
};

void stbi_file_write(void* ctx_ptr, void* data, int size) {
    auto* ctx = static_cast<WriteContext*>(ctx_ptr);
    if (!ctx->ok || size <= 0)
        return;
    const auto n = static_cast<std::size_t>(size);
    if (std::fwrite(data, 1, n, ctx->file) != n)
        ctx->ok = false;
}

std::vector<std::uint8_t> flatten_rgba_to_rgb(const colors::RgbaBuffer& image) {
    const std::size_t count = image.pixel_count();
    std::vector<std::uint8_t> rgb(count * kRGB_CHANNELS);
    const std::uint8_t* src = image.pixels.data();
    std::uint8_t* dst       = rgb.data();
    for (std::size_t i = 0; i < count; ++i, src += kBYTES_PER_PIXEL, dst += kRGB_CHANNELS) {
        const unsigned a = src[3];
        if (a == kMAX_CHANNEL) {
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
        } else {
            const unsigned inv = kMAX_CHANNEL * (kMAX_CHANNEL - a) + (kMAX_CHANNEL / 2u);
            dst[0]             = static_cast<std::uint8_t>((src[0] * a + inv) / kMAX_CHANNEL);
            dst[1]             = static_cast<std::uint8_t>((src[1] * a + inv) / kMAX_CHANNEL);
            dst[2]             = static_cast<std::uint8_t>((src[2] * a + inv) / kMAX_CHANNEL);
        }
    }
    return rgb;
}

#if defined(BIV_ENABLE_WEBP) || defined(BIV_ENABLE_AVIF) || defined(BIV_ENABLE_JXL)
bool write_all_bytes(const std::filesystem::path& path, const std::uint8_t* data, std::size_t size) {
    UniqueFile f(fopen_path(path, "wb"));
    if (!f)
        return false;
    const bool written = (size == 0 || std::fwrite(data, 1, size, f.get()) == size);
    const bool flushed = (std::fflush(f.get()) == 0);
    return written && flushed;
}
#endif

#ifdef BIV_ENABLE_WEBP
Result save_webp(const colors::RgbaBuffer& image, const std::filesystem::path& path) {
    std::uint8_t* out = nullptr;
    const std::size_t bytes =
        WebPEncodeRGBA(image.pixels.data(), image.width, image.height, image.width * kBYTES_PER_PIXEL, kWEBP_QUALITY, &out);
    if (bytes == 0 || !out)
        return {Error::WriteFailed, "WebP encode failed"};
    const bool ok = write_all_bytes(path, out, bytes);
    WebPFree(out);
    return ok ? Result{} : Result{Error::WriteFailed, "Failed to write WebP file"};
}
#endif

#ifdef BIV_ENABLE_AVIF
struct AvifImageDeleter {
    void operator()(avifImage* img) const noexcept { avifImageDestroy(img); }
};
struct AvifEncoderDeleter {
    void operator()(avifEncoder* enc) const noexcept { avifEncoderDestroy(enc); }
};

Result save_avif(const colors::RgbaBuffer& image, const std::filesystem::path& path) {
    std::unique_ptr<avifImage, AvifImageDeleter> avif_img(
        avifImageCreate(static_cast<std::uint32_t>(image.width), static_cast<std::uint32_t>(image.height),
            kBITS_PER_CHANNEL, AVIF_PIXEL_FORMAT_YUV444));
    if (!avif_img)
        return {Error::WriteFailed, "AVIF allocation failed"};

    avifRGBImage rgb{};
    avifRGBImageSetDefaults(&rgb, avif_img.get());
    rgb.format   = AVIF_RGB_FORMAT_RGBA;
    rgb.depth    = kBITS_PER_CHANNEL;
    rgb.pixels   = const_cast<std::uint8_t*>(image.pixels.data());
    rgb.rowBytes = static_cast<std::uint32_t>(image.width * kBYTES_PER_PIXEL);

    if (avifImageRGBToYUV(avif_img.get(), &rgb) != AVIF_RESULT_OK)
        return {Error::WriteFailed, "AVIF color conversion failed"};

    std::unique_ptr<avifEncoder, AvifEncoderDeleter> encoder(avifEncoderCreate());
    if (!encoder)
        return {Error::WriteFailed, "AVIF encoder creation failed"};
    encoder->quality      = kAVIF_QUALITY;
    encoder->qualityAlpha = kAVIF_QUALITY;
    encoder->speed        = kAVIF_SPEED;

    avifRWData out = AVIF_DATA_EMPTY;
    const avifResult res = avifEncoderWrite(encoder.get(), avif_img.get(), &out);
    if (res != AVIF_RESULT_OK) {
        avifRWDataFree(&out);
        return {Error::WriteFailed, avifResultToString(res)};
    }
    const bool ok = write_all_bytes(path, out.data, out.size);
    avifRWDataFree(&out);
    return ok ? Result{} : Result{Error::WriteFailed, "Failed to write AVIF file"};
}
#endif

#ifdef BIV_ENABLE_JXL
struct JxlEncoderDeleter {
    void operator()(JxlEncoder* enc) const noexcept { JxlEncoderDestroy(enc); }
};

Result save_jxl(const colors::RgbaBuffer& image, const std::filesystem::path& path) {
    std::unique_ptr<JxlEncoder, JxlEncoderDeleter> enc(JxlEncoderCreate(nullptr));
    if (!enc)
        return {Error::WriteFailed, "JXL encoder creation failed"};

    JxlBasicInfo info{};
    JxlEncoderInitBasicInfo(&info);
    info.xsize                    = static_cast<std::uint32_t>(image.width);
    info.ysize                    = static_cast<std::uint32_t>(image.height);
    info.bits_per_sample          = kBITS_PER_CHANNEL;
    info.alpha_bits               = kBITS_PER_CHANNEL;
    info.num_color_channels       = kRGB_CHANNELS;
    info.num_extra_channels       = 1;
    info.uses_original_profile    = JXL_FALSE;
    if (JxlEncoderSetBasicInfo(enc.get(), &info) != JXL_ENC_SUCCESS)
        return {Error::WriteFailed, "JXL basic info rejected"};

    JxlColorEncoding color{};
    JxlColorEncodingSetToSRGB(&color, JXL_FALSE);
    if (JxlEncoderSetColorEncoding(enc.get(), &color) != JXL_ENC_SUCCESS)
        return {Error::WriteFailed, "JXL color encoding rejected"};

    JxlEncoderFrameSettings* settings = JxlEncoderFrameSettingsCreate(enc.get(), nullptr);
    JxlPixelFormat fmt{4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
    if (JxlEncoderAddImageFrame(settings, &fmt, image.pixels.data(), image.pixels.size()) != JXL_ENC_SUCCESS)
        return {Error::WriteFailed, "JXL frame encode failed"};
    JxlEncoderCloseInput(enc.get());

    std::vector<std::uint8_t> compressed(kJXL_CHUNK);
    std::uint8_t* next_out = compressed.data();
    std::size_t avail_out  = compressed.size();
    JxlEncoderStatus st    = JXL_ENC_NEED_MORE_OUTPUT;
    while (st == JXL_ENC_NEED_MORE_OUTPUT) {
        st = JxlEncoderProcessOutput(enc.get(), &next_out, &avail_out);
        if (st == JXL_ENC_NEED_MORE_OUTPUT) {
            const std::size_t offset = static_cast<std::size_t>(next_out - compressed.data());
            compressed.resize(compressed.size() * 2);
            next_out  = compressed.data() + offset;
            avail_out = compressed.size() - offset;
        }
    }
    if (st != JXL_ENC_SUCCESS)
        return {Error::WriteFailed, "JXL output failed"};

    const std::size_t total = static_cast<std::size_t>(next_out - compressed.data());
    if (!write_all_bytes(path, compressed.data(), total))
        return {Error::WriteFailed, "Failed to write JXL file"};
    return {};
}
#endif

}  // namespace

bool is_writable_extension(std::string_view lower_ext) noexcept {
    if (lower_ext == ".png" || lower_ext == ".jpg" || lower_ext == ".jpeg" || lower_ext == ".bmp" || lower_ext == ".tga")
        return true;
#ifdef BIV_ENABLE_WEBP
    if (lower_ext == ".webp")
        return true;
#endif
#ifdef BIV_ENABLE_AVIF
    if (lower_ext == ".avif")
        return true;
#endif
#ifdef BIV_ENABLE_JXL
    if (lower_ext == ".jxl")
        return true;
#endif
    return false;
}

std::vector<std::string> save_dialog_filters() {
    std::string all_globs = "*.png *.jpg *.jpeg *.bmp *.tga";
#ifdef BIV_ENABLE_WEBP
    all_globs += " *.webp";
#endif
#ifdef BIV_ENABLE_AVIF
    all_globs += " *.avif";
#endif
#ifdef BIV_ENABLE_JXL
    all_globs += " *.jxl";
#endif
    std::vector<std::string> filters{
        "Image Files", all_globs,
        "PNG (*.png)", "*.png",
        "JPEG (*.jpg *.jpeg)", "*.jpg *.jpeg",
        "BMP (*.bmp)", "*.bmp",
        "TGA (*.tga)", "*.tga",
    };
#ifdef BIV_ENABLE_WEBP
    filters.emplace_back("WebP (*.webp)");
    filters.emplace_back("*.webp");
#endif
#ifdef BIV_ENABLE_AVIF
    filters.emplace_back("AVIF (*.avif)");
    filters.emplace_back("*.avif");
#endif
#ifdef BIV_ENABLE_JXL
    filters.emplace_back("JPEG XL (*.jxl)");
    filters.emplace_back("*.jxl");
#endif
    filters.emplace_back("All Files");
    filters.emplace_back("*");
    return filters;
}

Result save_image(const colors::RgbaBuffer& image, const std::filesystem::path& path) {
    if (!image.valid())
        return {Error::InvalidImage, "Invalid image buffer"};

    const std::string ext = butil::lower(path_to_utf8(path.extension()));
    if (!is_writable_extension(ext))
        return {Error::UnsupportedFormat, ext.empty() ? "missing extension" : ext};

#ifdef BIV_ENABLE_WEBP
    if (ext == ".webp")
        return save_webp(image, path);
#endif
#ifdef BIV_ENABLE_AVIF
    if (ext == ".avif")
        return save_avif(image, path);
#endif
#ifdef BIV_ENABLE_JXL
    if (ext == ".jxl")
        return save_jxl(image, path);
#endif

    UniqueFile file(fopen_path(path, "wb"));
    if (!file)
        return {Error::WriteFailed, "Could not open file for writing"};

    WriteContext ctx{file.get(), true};
    int rc = 0;
    if (ext == ".png") {
        rc = stbi_write_png_to_func(
            stbi_file_write, &ctx, image.width, image.height, kBYTES_PER_PIXEL, image.pixels.data(),
            image.width * kBYTES_PER_PIXEL);
    } else if (ext == ".jpg" || ext == ".jpeg") {
        const auto rgb = flatten_rgba_to_rgb(image);
        rc = stbi_write_jpg_to_func(
            stbi_file_write, &ctx, image.width, image.height, kRGB_CHANNELS, rgb.data(), kJPEG_QUALITY);
    } else if (ext == ".bmp") {
        const auto rgb = flatten_rgba_to_rgb(image);
        rc             = stbi_write_bmp_to_func(stbi_file_write, &ctx, image.width, image.height, kRGB_CHANNELS, rgb.data());
    } else if (ext == ".tga") {
        rc = stbi_write_tga_to_func(
            stbi_file_write, &ctx, image.width, image.height, kBYTES_PER_PIXEL, image.pixels.data());
    }

    const bool flushed = (std::fflush(file.get()) == 0);
    if (rc == 0 || !ctx.ok || !flushed) {
        butil::log.error("save_image failed for '{}'", path_to_utf8(path));
        return {Error::WriteFailed, "Failed to write image data"};
    }
    return {};
}

}  // namespace biv::encode
