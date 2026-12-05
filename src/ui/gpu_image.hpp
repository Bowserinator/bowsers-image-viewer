#pragma once

#include <functional>
#include <memory>

#include <slint.h>

#include "image/view_transform.hpp"
#include "processing/channel_mode.hpp"
#include "processing/histogram.hpp"
#include "util/color.hpp"

namespace biv {

// Keeps the open image on the GPU, runs the analysis views on it, and
// resamples it there: shrunk images get a Catmull-Rom filtered copy at their
// on-screen size, and the image can be repeated across the whole viewport.
// The histogram and vectorscope of the image being shown are computed there
// too, and follow it as the source is replaced, such as by the frames of a
// video. The results are handed back as Slint images. UI thread only;
// everything GL happens inside the window's render callbacks.
class GpuImageView {
public:
    enum class Scope { None, Histogram, Vectorscope };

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
        // The histogram of the image now on screen.
        std::function<void(const channel::HistogramCounts&)> show_histogram;
        // The picture of the vectorscope of the image now on screen.
        std::function<void(slint::Image)> show_vectorscope;
        // The GPU cannot produce the chosen scope; the caller should compute it itself.
        std::function<void()> scope_unavailable;
    };

    GpuImageView(slint::Window& window, Hooks hooks);
    ~GpuImageView();
    GpuImageView(const GpuImageView&)            = delete;
    GpuImageView& operator=(const GpuImageView&) = delete;

    // False when the window has no GPU rendering to hook into.
    [[nodiscard]] bool usable() const;

    // Replaces the image; nullptr clears it.
    void set_source(std::shared_ptr<const colors::RgbaBuffer> pixels);

    // Chooses the analysis view, its settings and the heatmap the image is
    // drawn through.
    void set_effect(channel::Mode mode, bool heatmap, const channel::Params& params);

    // Chooses the scope kept up to date for the image being shown.
    void set_scope(Scope scope);

    // Hands `done` the image as currently displayed through the effect, on
    // the UI thread once it has been drawn. Gets nullptr when the effect
    // isn't active or can't be produced, in which case the plain image is
    // what is on screen.
    void read_filtered(std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> done);

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace biv
