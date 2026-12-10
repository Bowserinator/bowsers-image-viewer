#pragma once

#include <memory>
#include <optional>

#include "config.hpp"
#include "core/source.hpp"
#include "util/color.hpp"

namespace biv {

// Owns one decoded image.
class ImageDocument {
public:
    static std::optional<ImageDocument> load(ImageSource source);

    // Wraps already-decoded pixels.
    static ImageDocument from_pixels(ImageSource source, std::shared_ptr<const colors::RgbaBuffer> pixels) {
        return ImageDocument(std::move(source), std::move(pixels));
    }

    [[nodiscard]] const ImageSource& source() const noexcept { return m_source; }

    [[nodiscard]] int width() const noexcept { return m_original->width; }

    [[nodiscard]] int height() const noexcept { return m_original->height; }

    // True when the pixels are a smaller version of the file's image.
    [[nodiscard]] bool downscaled() const noexcept { return m_original->downscaled; }

    // Pixel-perfect interpolation for small images
    [[nodiscard]] bool should_use_nearest_neighbor() const;

    [[nodiscard]] const colors::RgbaBuffer& pixels() const noexcept { return *m_original; }

    // Same buffer, shared: lets the display keep reading the pixels while the
    // UI moves on to another image. Buffers are immutable once created.
    [[nodiscard]] std::shared_ptr<const colors::RgbaBuffer> pixels_shared() const noexcept { return m_original; }

private:
    explicit ImageDocument(ImageSource source, colors::RgbaBuffer original)
        : m_source(std::move(source)),
          m_original(std::make_shared<const colors::RgbaBuffer>(std::move(original))) {}

    ImageDocument(ImageSource source, std::shared_ptr<const colors::RgbaBuffer> original)
        : m_source(std::move(source)), m_original(std::move(original)) {}

    ImageSource m_source;
    std::shared_ptr<const colors::RgbaBuffer> m_original;
};

}  // namespace biv
