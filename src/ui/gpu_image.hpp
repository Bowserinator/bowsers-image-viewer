#pragma once

#include <functional>
#include <memory>

#include <slint.h>

#include "image/view_transform.hpp"
#include "util/color.hpp"

namespace biv {

// Keeps the open image on the GPU and resamples it there: shrunk images get a
// Catmull-Rom filtered copy at their on-screen size, and the image can be
// repeated across the whole viewport. The results are handed back as Slint
// images. UI thread only; everything GL happens inside the window's render
// callbacks.
class GpuImageView {
public:
    struct Hooks {
        // Current view state; an image_w of 0 means there is nothing to draw
        // (no image, or something else owns the picture).
        std::function<view::ViewInputs()> inputs;
        // The picture to draw in place of the plain image.
        std::function<void(slint::Image)> show_image;
        // The viewport-sized picture of the repeated image.
        std::function<void(slint::Image)> show_tiled;
        // Whether the GPU path can currently be used.
        std::function<void(bool)> availability;
        // The GPU cannot show this image; the caller should show it itself.
        std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> rejected;
    };

    GpuImageView(slint::Window& window, Hooks hooks);
    ~GpuImageView();
    GpuImageView(const GpuImageView&)            = delete;
    GpuImageView& operator=(const GpuImageView&) = delete;

    // False when the window has no GPU rendering to hook into.
    [[nodiscard]] bool usable() const;

    // Replaces the image; nullptr clears it.
    void set_source(std::shared_ptr<const colors::RgbaBuffer> pixels);

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace biv
