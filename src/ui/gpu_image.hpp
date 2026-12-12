#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include <slint.h>

#include "image/view_transform.hpp"
#include "processing/channel_mode.hpp"
#include "processing/edit_stack.hpp"
#include "processing/histogram.hpp"
#include "ui/gpu_panorama.hpp"
#include "util/color.hpp"

namespace biv {

// Why images are shown by the CPU path instead of the GPU path.
enum class CpuFallbackReason {
    NoOpenGL,
    MissingEntryPoints,
    ShaderBuildFailed,
};

// Multi-pane OpenGL image renderer sharing a single window context for effects,
// Catmull-Rom downscaling, tiled views, 3D panorama/globe projections, and
// per-pane histogram/vectorscope analysis. UI thread only.
class GpuImageView {
public:
    enum class Scope { None, Histogram, Vectorscope };

    struct Hooks {
        std::function<view::ViewInputs(int /* pane_id */)> inputs;
        std::function<void(int /* pane_id */, slint::Image)> show_image;
        std::function<void(int /* pane_id */, slint::Image)> show_tiled;
        std::function<void(int /* pane_id */, slint::Image)> show_panorama;
        std::function<void(bool)> availability;
        std::function<void(int /* pane_id */, std::shared_ptr<const colors::RgbaBuffer>)> rejected;
        std::function<void(int /* pane_id */, const channel::HistogramCounts&)> show_histogram;
        std::function<void(int /* pane_id */, slint::Image)> show_vectorscope;
        std::function<void(int /* pane_id */)> scope_unavailable;
        std::function<void(CpuFallbackReason)> cpu_fallback;
        std::function<void()> tile_unavailable;
        std::function<void()> edits_unavailable;
    };

    GpuImageView(slint::Window& window, Hooks hooks);
    ~GpuImageView();

    GpuImageView(const GpuImageView&)            = delete;
    GpuImageView& operator=(const GpuImageView&) = delete;

    [[nodiscard]] bool usable() const;

    // Why the GPU path is unavailable; empty while it is usable.
    [[nodiscard]] std::optional<CpuFallbackReason> failure() const;

    void set_source(int pane_id, std::shared_ptr<const colors::RgbaBuffer> pixels);
    void remove_pane(int pane_id);
    void set_panorama(int pane_id, const PanoramaCamera& cam);
    void set_edits(int pane_id, std::vector<edit::EditAction> actions,
        std::optional<edit::EditAction> preview = std::nullopt);
    void set_effect(int pane_id, channel::Mode mode, bool heatmap, const channel::Params& params);
    void set_scope(int pane_id, Scope scope);
    void read_edit_base(int pane_id, std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> done);
    void read_edited(int pane_id, std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> done);
    void read_filtered(int pane_id, std::function<void(std::shared_ptr<const colors::RgbaBuffer>)> done);

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace biv
