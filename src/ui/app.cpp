#include "app.hpp"

#include <algorithm>
#include <any>
#include <cctype>
#include <chrono>
#include <clip.h>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <optional>
#include <portable-file-dialogs.h>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <vector>

#include "butil/log.hpp"
#include "butil/str.hpp"
#include "butil/util.hpp"
#include "config.hpp"
#include "filesystem/archive_source.hpp"
#include "platform/window_features.hpp"
#include "platform/windows_folder_sort.hpp"
#include "processing/histogram.hpp"
#include "processing/hover_info.hpp"
#include "processing/vectorscope.hpp"
#include "ui/sidebar/metadata.hpp"
#include "ui/slint_image.hpp"
#include "util/cross_platform_dialog.hpp"
#include "util/file.hpp"
#include "util/store.hpp"
#include "util/store_sqlite.hpp"

namespace biv {

namespace {

constexpr std::int32_t kThumbPriorityAdjacent = 5;
constexpr std::int32_t kThumbPriorityVisible  = 10;
constexpr float kMIN_PANE_FRACTION            = 0.15f;
constexpr float kPANO_DRAG_SENSITIVITY        = 0.006f;
constexpr float kKEY_ZOOM_FACTOR              = 1.25f;
constexpr float kKEY_PAN_STEP                 = 80.0f;
constexpr float kCURVE_VIEW_W                 = 210.0f;
constexpr float kCURVE_VIEW_H                 = 164.0f;
constexpr float kLEVELS_HIST_W                = 210.0f;
constexpr float kLEVELS_HIST_H                = 76.0f;
constexpr float kCURVE_HIT_RADIUS             = 0.055f;
constexpr float kCURVE_MIN_X_GAP              = 0.01f;
constexpr float kMIN_CROP_SIZE                = 0.02f;

channel::Mode to_channel_mode(ChannelMode m, const FilterParams& p) {
    switch (m) {
        case ChannelMode::Invert: return channel::Mode::Invert;
        case ChannelMode::Histogram: return channel::Mode::RGB;
        case ChannelMode::ColorChannels:
            if (p.color_channel == 1)
                return channel::Mode::ChannelG;
            if (p.color_channel == 2)
                return channel::Mode::ChannelB;
            return channel::Mode::ChannelR;
        case ChannelMode::ColorBlindness: return channel::Mode::ColorBlindness;
        case ChannelMode::Notan: return channel::Mode::Notan;
        case ChannelMode::Luminance: return channel::Mode::Luminance;
        case ChannelMode::Saturation: return channel::Mode::Saturation;
        case ChannelMode::SatHue: return channel::Mode::SatHue;
        case ChannelMode::SobelEdge: return channel::Mode::SobelEdge;
        case ChannelMode::Dog: return channel::Mode::Dog;
        case ChannelMode::AdaptiveBinary: return channel::Mode::AdaptiveBinary;
        case ChannelMode::Superpixels: return channel::Mode::Superpixels;
        case ChannelMode::HighPass: return channel::Mode::HighPass;
        case ChannelMode::Lsb: return channel::Mode::Lsb;
        case ChannelMode::Alpha: return channel::Mode::Alpha;
        case ChannelMode::Median: return channel::Mode::Median;
        case ChannelMode::Clahe: return channel::Mode::Clahe;
        case ChannelMode::Threshold: return channel::Mode::Threshold;
        case ChannelMode::HueSweep: return channel::Mode::HueSweep;
        case ChannelMode::LumSweep: return channel::Mode::LumSweep;
        case ChannelMode::Vectorscope: return channel::Mode::RGB;
        case ChannelMode::Rgb:
        default: return channel::Mode::RGB;
    }
}

PanoramaProjection to_panorama_projection(PanoramaMode m) {
    switch (m) {
        case PanoramaMode::Equirectangular: return PanoramaProjection::Equirectangular;
        case PanoramaMode::Cylindrical: return PanoramaProjection::Cylindrical;
        case PanoramaMode::Spherical: return PanoramaProjection::Spherical;
        case PanoramaMode::GlobeEquirectangular: return PanoramaProjection::GlobeEquirectangular;
        case PanoramaMode::GlobeWebMercator: return PanoramaProjection::GlobeWebMercator;
        case PanoramaMode::Disabled:
        default: return PanoramaProjection::None;
    }
}

PanoramaMode to_panorama_mode(PanoramaProjection p) {
    switch (p) {
        case PanoramaProjection::Equirectangular: return PanoramaMode::Equirectangular;
        case PanoramaProjection::Cylindrical: return PanoramaMode::Cylindrical;
        case PanoramaProjection::Spherical: return PanoramaMode::Spherical;
        case PanoramaProjection::GlobeEquirectangular: return PanoramaMode::GlobeEquirectangular;
        case PanoramaProjection::GlobeWebMercator: return PanoramaMode::GlobeWebMercator;
        case PanoramaProjection::None:
        default: return PanoramaMode::Disabled;
    }
}

channel::Params to_params(const FilterParams& p) {
    channel::Params out;
    out.high_pass_radius       = std::clamp(p.high_pass_radius, 0.5f, 20.0f);
    out.dog_fine               = std::clamp(p.dog_fine, 0.2f, 5.0f);
    out.dog_coarse             = std::clamp(p.dog_coarse, 1.0f, 20.0f);
    out.sobel_smoothing        = std::clamp(p.sobel_smoothing, 0.3f, 5.0f);
    out.adaptive_block_percent = std::clamp(p.adaptive_block_percent, 0.5f, 25.0f);
    out.adaptive_offset        = std::clamp(p.adaptive_offset, 0.0f, 40.0f);
    out.superpixel_count       = std::clamp(p.superpixel_count, 4, 400);
    out.superpixel_iterations  = std::clamp(p.superpixel_iterations, 1, 30);
    out.superpixel_compactness = std::clamp(p.superpixel_compactness, 0.02f, 0.6f);
    out.lsb_bit                = std::clamp(p.lsb_bit, 0, 1);
    out.median_radius          = std::clamp(p.median_radius, 1, 5);
    out.clahe_tile             = std::clamp(p.clahe_tile, 16, 256);
    out.clahe_clip             = std::clamp(p.clahe_clip, 1.0f, 10.0f);
    out.threshold_value        = std::clamp(p.threshold_value, 0, 255);
    out.threshold_luma         = p.threshold_luma;
    out.hue_center             = std::clamp(p.hue_center, 0.0f, 360.0f);
    out.hue_width              = std::clamp(p.hue_width, 0.0f, 360.0f);
    out.hue_hide_outside       = p.hue_hide_outside;
    out.lum_center             = std::clamp(p.lum_center, 0.0f, 255.0f);
    out.lum_width              = std::clamp(p.lum_width, 0.0f, 255.0f);
    out.lum_hide_outside       = p.lum_hide_outside;
    out.color_blind_type       = static_cast<channel::ColorBlindType>(std::clamp(p.color_blind_type, 0, 2));
    out.notan_levels           = std::clamp(p.notan_levels, 2, 8);
    return out;
}

std::string serialize_params(const FilterParams& p) {
    return std::format("{} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}", p.high_pass_radius, p.dog_fine,
        p.dog_coarse, p.sobel_smoothing, p.adaptive_block_percent, p.adaptive_offset, p.superpixel_count,
        p.superpixel_iterations, p.superpixel_compactness, p.lsb_bit, p.median_radius, p.clahe_tile, p.clahe_clip,
        p.threshold_value, p.threshold_luma ? 1 : 0, p.hue_center, p.hue_width, p.hue_hide_outside ? 1 : 0,
        p.lum_center, p.lum_width, p.lum_hide_outside ? 1 : 0, p.color_channel, p.color_blind_type, p.notan_levels);
}

std::optional<FilterParams> parse_params(const std::string& text, FilterParams p) {
    std::istringstream in(text);
    int luma = 0;
    in >> p.high_pass_radius >> p.dog_fine >> p.dog_coarse >> p.sobel_smoothing >> p.adaptive_block_percent >>
        p.adaptive_offset >> p.superpixel_count >> p.superpixel_iterations >> p.superpixel_compactness >> p.lsb_bit >>
        p.median_radius >> p.clahe_tile >> p.clahe_clip >> p.threshold_value >> luma;
    if (in.fail())
        return std::nullopt;
    p.threshold_luma = luma != 0;
    float hue_center = 0.0f, hue_width = 0.0f, lum_center = 0.0f, lum_width = 0.0f;
    int hue_hide = 0, lum_hide = 0;
    if (in >> hue_center >> hue_width >> hue_hide >> lum_center >> lum_width >> lum_hide) {
        p.hue_center       = hue_center;
        p.hue_width        = hue_width;
        p.hue_hide_outside = hue_hide != 0;
        p.lum_center       = lum_center;
        p.lum_width        = lum_width;
        p.lum_hide_outside = lum_hide != 0;
    }
    int color_channel = 0, color_blind_type = 0, notan_levels = 2;
    if (in >> color_channel >> color_blind_type >> notan_levels) {
        p.color_channel    = color_channel;
        p.color_blind_type = color_blind_type;
        p.notan_levels     = notan_levels;
    }
    return p;
}

std::string open_target_name(const std::filesystem::path& path) {
    return path_to_utf8(path.filename().empty() ? path : path.filename());
}

SidebarTab sidebar_tab_from_int(int v) {
    switch (v) {
        case 0: return SidebarTab::Ops;
        case 2: return SidebarTab::Folder;
        default: return SidebarTab::Metadata;
    }
}

BgColorMode bg_color_mode_from_int(int v) {
    switch (v) {
        case 1: return BgColorMode::White;
        case 2: return BgColorMode::Checkerboard;
        default: return BgColorMode::Black;
    }
}

SortMode sort_mode_from_int(int v) {
    switch (v) {
        case 1: return SortMode::Size;
        case 2: return SortMode::MTime;
        case 3: return SortMode::Random;
        default: return SortMode::Name;
    }
}

SortMode to_sort_mode(SortOption o) {
    switch (o) {
        case SortOption::Size: return SortMode::Size;
        case SortOption::Mtime: return SortMode::MTime;
        case SortOption::Random: return SortMode::Random;
        case SortOption::Name:
        default: return SortMode::Name;
    }
}

SortOption to_sort_option(SortMode m) {
    switch (m) {
        case SortMode::Size: return SortOption::Size;
        case SortMode::MTime: return SortOption::Mtime;
        case SortMode::Random: return SortOption::Random;
        case SortMode::Name:
        default: return SortOption::Name;
    }
}

std::string source_extension_lower(const ImageSource& src) {
    const std::string name = std::visit(
        [](const auto& s) -> std::string {
            using T = std::decay_t<decltype(s)>;
            if constexpr (std::is_same_v<T, FileSource>)
                return s.path.extension().string();
            else if constexpr (std::is_same_v<T, ArchiveSource>)
                return std::filesystem::path(s.entry_name).extension().string();
            else
                return std::string();
        },
        src);
    return butil::lower(name);
}

std::shared_ptr<const colors::RgbaBuffer> read_clipboard_image() {
    if (!clip::has(clip::image_format()))
        return nullptr;
    clip::image img;
    if (!clip::get_image(img))
        return nullptr;
    const clip::image_spec& spec = img.spec();
    if (spec.bits_per_pixel != 32 || spec.width == 0 || spec.height == 0)
        return nullptr;

    auto out    = std::make_shared<colors::RgbaBuffer>();
    out->width  = static_cast<int>(spec.width);
    out->height = static_cast<int>(spec.height);
    out->pixels.resize(out->pixel_count() * kBYTES_PER_PIXEL);

    const auto channel = [](std::uint32_t c, unsigned long mask, unsigned long shift) {
        return static_cast<std::uint8_t>((c & mask) >> shift);
    };
    for (unsigned long y = 0; y < spec.height; ++y) {
        const auto* row   = reinterpret_cast<const std::uint8_t*>(img.data()) + y * spec.bytes_per_row;
        std::uint8_t* dst = out->pixels.data() + y * spec.width * kBYTES_PER_PIXEL;
        for (unsigned long x = 0; x < spec.width; ++x, dst += kBYTES_PER_PIXEL) {
            std::uint32_t c;
            std::memcpy(&c, row + x * sizeof(c), sizeof(c));
            dst[0] = channel(c, spec.red_mask, spec.red_shift);
            dst[1] = channel(c, spec.green_mask, spec.green_shift);
            dst[2] = channel(c, spec.blue_mask, spec.blue_shift);
            dst[3] = spec.alpha_mask ? channel(c, spec.alpha_mask, spec.alpha_shift) : 255;
        }
    }
    return out;
}

std::shared_ptr<const colors::RgbaBuffer> slint_image_to_rgba(const slint::Image& img) {
    const auto buf = img.to_rgba8();
    if (!buf || buf->width() == 0 || buf->height() == 0)
        return nullptr;
    auto out    = std::make_shared<colors::RgbaBuffer>();
    out->width  = static_cast<int>(buf->width());
    out->height = static_cast<int>(buf->height());
    out->pixels.resize(out->pixel_count() * kBYTES_PER_PIXEL);
    std::memcpy(out->pixels.data(), buf->begin(), out->pixels.size());
    return out;
}

bool has_transparent_pixels(const colors::RgbaBuffer& buf) {
    for (std::size_t i = 3; i < buf.pixels.size(); i += kBYTES_PER_PIXEL)
        if (buf.pixels[i] != 255)
            return true;
    return false;
}

std::string to_std(const slint::SharedString& s) {
    return std::string(std::string_view(s));
}

const char* bool_str(bool v) noexcept {
    return v ? "true" : "false";
}

bool has_supported_open_extension(const std::filesystem::path& path, bool include_videos, bool include_art) {
    const auto ext = butil::lower(path_to_utf8(path.extension()));
    return is_supported_extension(ext, include_videos, include_art);
}

std::int64_t mtime_of_source(const ImageSource& src) {
    if (const auto* f = std::get_if<FileSource>(&src))
        return file_mtime_ticks(f->path).value_or(0);
    return 0;
}

edit::ColorSpace to_edit_color_space(EditColorSpace space) {
    switch (space) {
        case EditColorSpace::Hcl: return edit::ColorSpace::Hcl;
        case EditColorSpace::Hsv: return edit::ColorSpace::Hsv;
        case EditColorSpace::Rgb:
        default: return edit::ColorSpace::Rgb;
    }
}

edit::ResizeMethod to_edit_resize_method(ResizeMethod method) {
    switch (method) {
        case ResizeMethod::BicubicSharper: return edit::ResizeMethod::BicubicSharper;
        case ResizeMethod::Bicubic: return edit::ResizeMethod::Bicubic;
        case ResizeMethod::Bilinear: return edit::ResizeMethod::Bilinear;
        case ResizeMethod::Nearest: return edit::ResizeMethod::Nearest;
        case ResizeMethod::BicubicSmoother:
        default: return edit::ResizeMethod::BicubicSmoother;
    }
}

ResizeMethod to_ui_resize_method(edit::ResizeMethod method) {
    switch (method) {
        case edit::ResizeMethod::BicubicSharper: return ResizeMethod::BicubicSharper;
        case edit::ResizeMethod::Bicubic: return ResizeMethod::Bicubic;
        case edit::ResizeMethod::Bilinear: return ResizeMethod::Bilinear;
        case edit::ResizeMethod::Nearest: return ResizeMethod::Nearest;
        case edit::ResizeMethod::BicubicSmoother:
        default: return ResizeMethod::BicubicSmoother;
    }
}

EditParams default_edit_params(int img_w, int img_h) {
    EditParams p{};
    p.crop_x             = 0.0f;
    p.crop_y             = 0.0f;
    p.crop_w             = 1.0f;
    p.crop_h             = 1.0f;
    p.crop_px_w          = std::max(0, img_w);
    p.crop_px_h          = std::max(0, img_h);
    p.brightness         = 0.0f;
    p.gamma              = 1.0f;
    p.contrast           = 0.0f;
    p.hsv_hue            = 0.0f;
    p.hsv_saturation     = 0.0f;
    p.hsv_value          = 0.0f;
    p.curves_space       = EditColorSpace::Rgb;
    p.curves_channel     = 0;
    p.levels_space       = EditColorSpace::Rgb;
    p.levels_channel     = 0;
    p.levels_in_black    = 0.0f;
    p.levels_gamma       = 1.0f;
    p.levels_in_white    = 1.0f;
    p.levels_out_black   = 0.0f;
    p.levels_out_white   = 1.0f;
    p.cb_red             = 0.0f;
    p.cb_green           = 0.0f;
    p.cb_blue            = 0.0f;
    p.cb_preserve_luma   = true;
    p.vibrance           = 0.0f;
    p.vibrance_saturation = 0.0f;
    return p;
}

bool paths_refer_to_same_file(const std::filesystem::path& a, const std::filesystem::path& b) {
    if (a.empty() || b.empty())
        return false;
    std::error_code ec;
    if (std::filesystem::exists(a, ec) && !ec && std::filesystem::exists(b, ec) && !ec) {
        if (std::filesystem::equivalent(a, b, ec) && !ec)
            return true;
    }
    const auto ca = std::filesystem::weakly_canonical(a, ec);
    const auto cb = std::filesystem::weakly_canonical(b, ec);
    if (!ec && !ca.empty() && !cb.empty()) {
#ifdef _WIN32
        return butil::lower(path_to_utf8(ca)) == butil::lower(path_to_utf8(cb));
#else
        return ca == cb;
#endif
    }
#ifdef _WIN32
    return butil::lower(path_to_utf8(a.lexically_normal())) == butil::lower(path_to_utf8(b.lexically_normal()));
#else
    return a.lexically_normal() == b.lexically_normal();
#endif
}

std::filesystem::path suggested_save_copy_path(
    const ImageSource& src, const std::filesystem::path& fallback_dir) {
    std::filesystem::path dir = fallback_dir;
    std::string stem          = "image";
    std::string ext           = ".png";

    if (const auto* f = std::get_if<FileSource>(&src)) {
        if (!f->path.parent_path().empty())
            dir = f->path.parent_path();
        if (!f->path.stem().empty())
            stem = path_to_utf8(f->path.stem());
        const auto lower_ext = butil::lower(path_to_utf8(f->path.extension()));
        if (encode::is_writable_extension(lower_ext))
            ext = lower_ext;
    } else if (const auto* a = std::get_if<ArchiveSource>(&src)) {
        if (!a->archive_path.parent_path().empty())
            dir = a->archive_path.parent_path();
        const auto entry_path = std::filesystem::path(a->entry_name);
        if (!entry_path.stem().empty())
            stem = path_to_utf8(entry_path.stem());
        const auto lower_ext = butil::lower(path_to_utf8(entry_path.extension()));
        if (encode::is_writable_extension(lower_ext))
            ext = lower_ext;
    }

    const auto filename = path_from_utf8(stem + "_copy" + ext);
    return dir.empty() ? filename : (dir / filename);
}

}  // namespace

AppController::AppController(slint::ComponentHandle<AppWindow> window) : m_window(std::move(window)) {
    const auto& metrics     = m_window->global<Metrics>();
    m_thumb_spacing         = metrics.get_spacing_sm();
    m_sidebar_width_min     = metrics.get_sidebar_width_min();
    m_sidebar_width_max     = metrics.get_sidebar_width_max();
    m_checker_cell_base     = static_cast<int>(metrics.get_checker_cell_base());
    m_thumbstrip_height_min = metrics.get_thumbstrip_height_min();
    m_thumbstrip_height_max = metrics.get_thumbstrip_height_max();

    WindowBounds wb;
    wb.default_w   = metrics.get_window_width_default();
    wb.default_h   = metrics.get_window_height_default();
    wb.min_w       = metrics.get_window_width_min();
    wb.min_h       = metrics.get_window_height_min();
    m_window_state = std::make_unique<WindowStateController>(m_window->window(), wb);

    m_app_config  = load_or_create_app_config();
    m_tile_loader = std::make_unique<net::MapTileLoader>(m_app_config);

    m_gpu = std::make_unique<GpuImageView>(m_window->window(),
        GpuImageView::Hooks{
            .inputs = [this](int pid) -> view::ViewInputs {
                if (const auto* pane = find_pane(pid))
                    return view_inputs_for(*pane);
                return {};
            },
            .show_image = [this](int pid, slint::Image img) {
                if (auto* pane = find_pane(pid)) {
                    pane->ui.current_image = std::move(img);
                    push_pane_ui_after_render(pid);
                }
            },
            .show_tiled = [this](int pid, slint::Image img) {
                if (auto* pane = find_pane(pid)) {
                    butil::log.debug("show_tiled: pane {} image {}x{}", pid, img.size().width, img.size().height);
                    pane->ui.tiled_image = std::move(img);
                    push_pane_ui_after_render(pid);
                }
            },
            .show_panorama = [this](int pid, slint::Image img) {
                if (auto* pane = find_pane(pid)) {
                    pane->ui.panorama_image = std::move(img);
                    push_pane_ui_after_render(pid);
                }
            },
            .availability = [this](bool ok) {
                if (!ok)
                    m_edits_on_cpu = true;
                m_window->set_gpu_view_available(ok);
                update_panorama_availability();
                if (!ok) {
                    m_window->set_tile_image(false);
                    for (auto& pane : m_panes) {
                        pane.pano_cam = {};
                        pane.ui.panorama_mode = PanoramaMode::Disabled;
                        if (pane.doc && !m_video->active()) {
                            const auto& actions = edit_history(pane).actions();
                            const auto preview  = active_edit_preview(pane);
                            if (!pane.edited_pixels && (!actions.empty() || preview)) {
                                pane.edited_pixels = std::make_shared<colors::RgbaBuffer>(
                                    edit::apply_edit_stack(pane.doc->pixels(), actions, preview));
                                pane.shown_pixels = pane.edited_pixels;
                            }
                            if (const auto px = active_pixels(pane))
                                pane.ui.current_image = to_slint_image(*px);
                            push_pane_ui(pane);
                        }
                    }
                    if (m_active_edit_tool == EditTool::Curves || m_active_edit_tool == EditTool::Levels) {
                        if (auto* ep = find_pane(m_edit_pane_id))
                            rebuild_edit_base_cache(*ep);
                    }
                    sync_focused_chrome();
                }
            },
            .rejected = [this](int pid, std::shared_ptr<const colors::RgbaBuffer> pixels) {
                if (auto* pane = find_pane(pid); pane && pixels) {
                    pane->edits_on_cpu = true;
                    m_gpu->set_edits(pid, {}, std::nullopt);
                    auto px = pixels;
                    if (pane->doc && has_gpu_edits(*pane)) {
                        pane->edited_pixels = cpu_edited_pixels(*pane);
                        pane->shown_pixels  = pane->edited_pixels;
                        if (pane->edited_pixels)
                            px = pane->edited_pixels;
                    }
                    pane->ui.current_image = to_slint_image(*px);
                    push_pane_ui(*pane);
                }
            },
            .show_histogram = [this](int pid, const channel::HistogramCounts& counts) {
                if (auto* pane = find_pane(pid)) {
                    pane->histogram_counts    = counts;
                    pane->histogram_max_count = channel::histogram_max_count(counts);
                    pane->ui.histogram_visible = histogram_enabled(*pane);
                    apply_histogram_overlay(*pane, channel::histogram_overlay(counts));
                    update_scope_hover_marker(*pane);
                    push_pane_ui(*pane);
                }
            },
            .show_vectorscope = [this](int pid, slint::Image plot) {
                if (auto* pane = find_pane(pid)) {
                    pane->ui.vectorscope_plot    = std::move(plot);
                    pane->ui.vectorscope_visible = vectorscope_enabled(*pane);
                    update_scope_hover_marker(*pane);
                    push_pane_ui(*pane);
                }
            },
            .scope_unavailable = [this](int pid) {
                if (auto* pane = find_pane(pid)) {
                    pane->scopes_on_cpu = true;
                    update_histogram_overlay(*pane);
                    update_vectorscope_overlay(*pane);
                }
            },
            .cpu_fallback = [this](CpuFallbackReason reason) { report_cpu_fallback(reason); },
            .tile_unavailable = [this] {
                m_window->set_tile_image(false);
                m_window->window().request_redraw();
            },
            .edits_unavailable = [this] {
                m_edits_on_cpu = true;
                for (auto& pane : m_panes) {
                    m_gpu->set_edits(pane.id, {}, std::nullopt);
                    if (pane.doc && !m_video->active())
                        refresh_edited_pixels(pane, false);
                }
                if (m_active_edit_tool == EditTool::Curves || m_active_edit_tool == EditTool::Levels) {
                    if (auto* ep = find_pane(m_edit_pane_id))
                        rebuild_edit_base_cache(*ep);
                }
            },
        });

    m_video = std::make_unique<VideoController>(m_window, [this](std::shared_ptr<const colors::RgbaBuffer> frame) {
        auto& pane = focused_pane();
        note_shown_pixels(pane, frame);
        if (m_gpu->usable())
            m_gpu->set_source(pane.id, std::move(frame));
        else {
            pane.ui.current_image = to_slint_image(*frame);
            push_pane_ui(pane);
        }
    });

    m_store = std::make_unique<SQLiteStore>(default_store_path());
    m_store->load();

    m_pane_model = std::make_shared<slint::VectorModel<PaneState>>();
    m_window->set_panes(m_pane_model);
    create_pane();
    m_focused_pane_id = m_panes.front().id;
    sync_pane_layout();

    apply_persisted_state();

    if (const auto platform_name = platform::always_on_top_unsupported_platform(); !platform_name.empty()) {
        m_window->set_always_on_top_available(false);
        m_window->set_always_on_top_platform(slint::SharedString(platform_name));
    }

    // ---- Drag-and-drop & multi-split callbacks ----
    m_window->on_make_tab_drag_data([](int pane_id, int tab_idx) {
        slint::DataTransfer dt;
        dt.set_user_data(TabDragPayload{pane_id, tab_idx});
        return dt;
    });
    m_window->on_can_drop_tab([](slint::DataTransfer dt) {
        if (!dt.has_user_data())
            return false;
        const auto ud = dt.user_data();
        return std::any_cast<TabDragPayload>(&ud) != nullptr;
    });
    m_window->on_can_drop_viewport([](slint::DataTransfer dt) -> int {
        if (dt.has_user_data()) {
            const auto ud = dt.user_data();
            if (std::any_cast<TabDragPayload>(&ud) != nullptr)
                return 2;
        }
        if (dt.has_file_paths() || dt.has_image())
            return 1;
        return 0;
    });
    m_window->on_request_tab_dropped([this](int target_pane, int target_idx, slint::DataTransfer dt) {
        if (!dt.has_user_data())
            return;
        const auto ud = dt.user_data();
        if (const auto* payload = std::any_cast<TabDragPayload>(&ud))
            move_tab_between_panes(payload->source_pane_id, payload->tab_index, target_pane, target_idx);
    });
    m_window->on_request_viewport_dropped([this](int target_pane, int zone, slint::DataTransfer dt) {
        handle_viewport_drop(target_pane, zone, dt);
    });

    m_window->on_request_pane_focused([this](int pid) { focus_pane(pid); });
    m_window->on_request_pane_view_changed([this](int pid, bool fit, float zoom, float vx, float vy) {
        if (auto* pane = find_pane(pid)) {
            apply_pane_view(*pane, fit, zoom, vx, vy, true);
            m_window->window().request_redraw();
        }
    });
    m_window->on_request_pane_panorama_dragged([this](int pid, float dx, float dy) {
        on_panorama_dragged(pid, dx, dy);
    });
    m_window->on_request_pane_panorama_zoomed([this](int pid, float factor) {
        on_panorama_zoomed(pid, factor);
    });
    m_window->on_request_pane_viewport_resized([this](int pid, float w, float h) {
        if (auto* pane = find_pane(pid)) {
            pane->viewport_w = std::max(w, 1.0f);
            pane->viewport_h = std::max(h, 1.0f);
            m_window->window().request_redraw();
        }
    });
    m_window->on_request_pane_hover_info([this](int pid, bool inside, int x, int y) {
        if (auto* pane = find_pane(pid))
            update_hover_info(*pane, inside, x, y);
    });
    m_window->on_request_pane_status_cursor([this](int pid, bool inside, int x, int y) {
        if (pid == m_focused_pane_id) {
            m_window->set_mouse_in_image(inside);
            m_window->set_mouse_img_x(x);
            m_window->set_mouse_img_y(y);
        }
    });
    m_window->on_request_split_view([this](int src_pid) {
        split_pane(src_pid < 0 ? m_focused_pane_id : src_pid, 1);
    });
    m_window->on_request_close_split([this](int pid) { close_split(pid); });
    m_window->on_request_split_divider_moved([this](int left_idx, float delta) {
        move_split_divider(left_idx, delta);
    });

    // ---- File, tab, navigation, view, and settings callbacks ----
    m_window->on_request_open([this] {
        const auto result = pick_media_files();
        remember_open_directory(result);
        if (result.size() > 1) {
            std::vector<std::filesystem::path> paths;
            paths.reserve(result.size());
            for (const auto& r : result)
                paths.push_back(path_from_utf8(r));
            open_files_in_pane(focused_pane(), paths);
        } else if (!result.empty()) {
            const auto chosen = path_from_utf8(result[0]);
            auto& pane        = focused_pane();
            const int pid     = pane.id;
            confirm_discard_edits(pane, [this, pid, chosen] {
                if (auto* p = find_pane(pid))
                    open_path_in_pane(*p, chosen);
            });
        }
    });
    m_window->on_request_save_as([this] { request_save_as(); });
    m_window->on_request_new_tab([this](int pid) {
        auto* pane = pid < 0 ? &focused_pane() : find_pane(pid);
        if (!pane)
            return;
        focus_pane(pane->id);
        const auto result = pick_media_files();
        remember_open_directory(result);
        for (const auto& r : result)
            add_tab(*pane, path_from_utf8(r));
    });
    m_window->on_request_tab_clicked([this](int pid, int i) {
        if (auto* pane = find_pane(pid)) {
            focus_pane(pid);
            switch_tab(*pane, i);
        }
    });
    m_window->on_request_tab_closed([this](int pid, int i) {
        if (auto* pane = find_pane(pid))
            close_tab(*pane, i);
    });
    m_window->on_request_close_current_tab([this] {
        auto& pane = focused_pane();
        close_tab(pane, pane.active_tab);
    });
    m_window->on_request_restore_closed_tab([this] { restore_closed_tab(); });
    m_window->on_request_cycle_tab([this](int dir) { cycle_tab(dir); });
    m_window->on_request_select_tab([this](int number) { select_tab_number(number); });
    m_window->on_request_move_current_tab([this](int dir) { move_active_tab(dir); });

    m_window->on_request_prev([this] { go_prev(); });
    m_window->on_request_next([this] { go_next(); });
    m_window->on_request_first([this] { go_first(); });
    m_window->on_request_last([this] { go_last(); });
    m_window->on_request_fit([this] { set_fit_mode(true); });
    m_window->on_request_zoom_100([this] { zoom_100(); });
    m_window->on_request_zoom_step([this](int direction) { zoom_step(direction); });
    m_window->on_request_reload([this] { reload_current_image(); });
    m_window->on_request_pan([this](float dx, float dy) { pan_by(dx, dy); });
    m_window->on_request_copy_path([this] { copy_current_path(); });
    m_window->on_request_focus_adjacent_pane([this](int direction) { focus_adjacent_pane(direction); });
    m_window->on_request_rotate_cw([this] {
        auto& p = focused_pane();
        apply_pane_orientation(p, (p.rotation + 90) % 360, p.flip_h, p.flip_v, true);
    });
    m_window->on_request_rotate_ccw([this] {
        auto& p = focused_pane();
        apply_pane_orientation(p, (p.rotation + 270) % 360, p.flip_h, p.flip_v, true);
    });
    m_window->on_request_flip_horz([this] {
        auto& p = focused_pane();
        apply_pane_orientation(p, p.rotation, !p.flip_h, p.flip_v, true);
    });
    m_window->on_request_flip_vert([this] {
        auto& p = focused_pane();
        apply_pane_orientation(p, p.rotation, p.flip_h, !p.flip_v, true);
    });
    m_window->on_request_reset_view([this] {
        auto& p = focused_pane();
        apply_pane_orientation(p, 0, false, false, true);
        if (p.pano_cam.mode != PanoramaProjection::None) {
            p.pano_cam.yaw   = 0.0f;
            p.pano_cam.pitch = 0.0f;
            p.pano_cam.zoom  = 1.0f;
            m_gpu->set_panorama(p.id, p.pano_cam);
        }
    });

    m_window->on_request_channel_changed([this](ChannelMode m) { set_channel_mode(m); });
    m_window->on_request_heatmap_changed([this](bool enabled) { set_heatmap(enabled); });
    m_window->on_request_filter_params_changed([this] { apply_effect(); });
    m_window->on_request_filter_params_committed([this] { persist_state(); });
    m_window->on_request_filter_params_reset([this] { reset_active_filter_params(); });
    m_window->on_request_edit_tool_selected([this](EditTool tool) { select_edit_tool(tool); });
    m_window->on_request_edit_params_changed([this] { on_edit_params_changed(); });
    m_window->on_request_edit_panel_committed([this] { persist_state(); });
    m_window->on_request_edit_reset([this] { reset_active_edit(); });
    m_window->on_request_edit_apply([this] { apply_active_edit(); });
    m_window->on_request_edit_close([this] { close_edit_tool(true); });
    m_window->on_request_resize_open([this] { open_resize_dialog(); });
    m_window->on_request_resize_width_committed([this](float v) { on_resize_edited(v, true); });
    m_window->on_request_resize_height_committed([this](float v) { on_resize_edited(v, false); });
    m_window->on_request_resize_link_toggled([this] { on_resize_link_toggled(); });
    m_window->on_request_resize_method_changed([this](ResizeMethod m) {
        m_resize_method = to_edit_resize_method(m);
        persist_state();
    });
    m_window->on_request_resize_confirmed([this] { confirm_resize(); });
    m_window->on_request_resize_cancelled([this] { close_resize_dialog(); });
    m_window->on_request_crop_changed([this](float x, float y, float w, float h) { on_crop_changed(x, y, w, h); });
    m_window->on_request_curves_space_changed([this](EditColorSpace s) { on_curves_space_changed(s); });
    m_window->on_request_curves_channel_changed([this](int c) { on_curves_channel_changed(c); });
    m_window->on_request_curve_point_down([this](float x, float y) { on_curve_point_down(x, y); });
    m_window->on_request_curve_point_move([this](float x, float y) { on_curve_point_move(x, y); });
    m_window->on_request_curve_point_up([this] { on_curve_point_up(); });
    m_window->on_request_curve_point_remove([this](float x, float y) { on_curve_point_remove(x, y); });
    m_window->on_request_levels_space_changed([this](EditColorSpace s) { on_levels_space_changed(s); });
    m_window->on_request_levels_channel_changed([this](int c) { on_levels_channel_changed(c); });
    m_window->on_request_discard_confirmed([this] { on_discard_confirmed(); });
    m_window->on_request_discard_cancelled([this] { on_discard_cancelled(); });
    m_window->on_request_delete([this] { request_delete_current(); });
    m_window->on_request_delete_confirmed([this] { on_delete_confirmed(); });
    m_window->on_request_delete_cancelled([this] { on_delete_cancelled(); });
    m_window->on_request_tile_toggled([this] {
        m_window->set_tile_image(!m_window->get_tile_image());
        m_window->window().request_redraw();
    });
    m_window->on_request_interpolation_changed([this] {
        const auto cur  = m_window->get_interpolation_mode();
        const auto next = cur == InterpolationMode::Regular            ? InterpolationMode::PixelPerfect
                        : cur == InterpolationMode::PixelPerfect       ? InterpolationMode::PixelPerfectGrid
                                                                       : InterpolationMode::Regular;
        m_window->set_interpolation_mode(next);
        m_window->window().request_redraw();
    });

    m_window->on_request_copy([this] { request_copy_current(); });
    m_window->on_request_paste([this] { paste_clipboard_image(); });
    m_window->on_request_show_hover_info_changed([this](bool) { persist_state(); });
    m_window->on_request_mark_current_color_changed([this](bool) {
        for (auto& pane : m_panes)
            update_scope_hover_marker(pane);
        persist_state();
    });
    m_window->on_request_metadata_link_clicked([this](slint::SharedString value) {
        clip::set_text(to_std(value));
        m_toasts->show(to_std(m_window->global<Strings>().get_copied_location()), ToastKind::Info);
    });
    m_window->on_request_open_map_attribution([] {
        (void)platform::open_with_default_app("https://www.openstreetmap.org/copyright");
    });

    m_window->on_request_thumb_clicked([this](int i) { jump_to(static_cast<std::size_t>(i)); });
    m_window->on_request_thumbstrip_scrolled([this](float vx, float vw) { on_thumbstrip_scrolled(vx, vw); });
    m_window->on_request_video_toggle_pause([this] { m_video->toggle_pause(); });
    m_window->on_request_video_step([this](int d) { m_video->step(d); });
    m_window->on_request_video_seek([this](float s, bool final) { m_video->seek(s, final); });
    m_window->on_request_video_volume([this](float v) { m_video->set_volume(v); });
    m_window->on_request_video_volume_committed([this] { persist_state(); });
    m_window->on_request_video_time_display_toggle([this] { m_video->toggle_time_display(); });

    m_window->on_request_favorite([this] { toggle_favorite(); });
    m_window->on_request_filter_favorites([this](bool on) { set_filter_favorites(on); });
    m_window->on_request_sidebar_toggled([this](bool) { persist_state(); });
    m_window->on_request_sidebar_width_changed([this] { persist_state(); });
    m_window->on_request_thumbstrip_toggled([this](bool visible) {
        if (visible)
            refresh_directory_listing(focused_pane());
        else
            teardown_thumbstrip();
        persist_state();
    });
    m_window->on_request_thumbstrip_height_changed([this] { persist_state(); });
    m_window->on_request_sidebar_tab_changed([this](SidebarTab) { persist_state(); });

    m_toasts = std::make_unique<ToastQueue>(m_window);
    if (m_store->was_recovered()) {
        constexpr int kSettingsResetToastMs = 15000;
        const auto& strings                 = m_window->global<Strings>();
        const auto msg                      = to_std(strings.invoke_settings_reset_message(
            slint::SharedString(path_to_utf8(m_store->recovery_backup_path()))));
        m_toasts->show(msg, ToastKind::Warning, 0, {}, {}, kSettingsResetToastMs);
    }
    if (const auto failure = m_gpu->failure())
        report_cpu_fallback(*failure);
    m_window->on_request_rate([this](int stars) { rate_current(stars); });
    m_window->on_request_undo([this] { handle_undo(); });
    m_window->on_request_redo([this] { handle_redo(); });
    m_window->on_request_remember_zoom_changed([this](bool enabled) {
        m_remember_zoom = enabled;
        persist_state();
    });
    m_window->on_request_find_files_recursively_changed([this](bool enabled) { set_find_files_recursively(enabled); });
    m_window->on_request_only_images_changed([this](bool enabled) { set_only_images(enabled); });
    m_window->on_request_hot_reload_changed([this](bool enabled) { set_hot_reload(enabled); });
    m_window->on_request_load_art_files_changed([this](bool enabled) { set_load_art_files(enabled); });
    m_window->on_request_show_tabs_changed([this](bool enabled) { set_show_tabs(enabled); });
    m_window->on_request_sync_split_view_changed([this](bool enabled) { set_sync_split_view(enabled); });
    m_window->on_request_reverse_panorama_pitch_changed([this](bool enabled) { set_reverse_panorama_pitch(enabled); });
    m_window->on_request_confirm_before_delete_changed([this](bool enabled) { set_confirm_before_delete(enabled); });
    m_window->on_request_panorama_changed([this](PanoramaMode mode) { set_panorama_mode(mode); });
    m_window->on_request_toggle_slideshow([this] { toggle_slideshow(); });
    m_window->on_request_toggle_fullscreen([this] { toggle_fullscreen(); });
    m_window->on_request_escape([this] { handle_escape(); });

    m_window->on_request_dark_mode_changed([this](bool) {
        sync_widget_color_scheme();
        persist_state();
    });
    m_window->on_request_bg_color_changed([this](BgColorMode mode) { set_bg_color_mode(mode); });
    m_window->on_request_sort_changed([this](SortOption opt) { set_sort_mode(to_sort_mode(opt)); });
    m_window->on_request_sort_direction_changed([this](bool descending) { set_sort_descending(descending); });

    m_window->on_request_print([this] {
        const auto& pane = focused_pane();
        if (!pane.doc)
            return;
        if (gpu_edits_enabled(pane) && has_gpu_edits(pane)) {
            auto raw     = pane.doc->pixels_shared();
            auto actions = edit_history(pane).actions();
            auto preview = active_edit_preview(pane);
            m_gpu->read_edited(pane.id, [raw = std::move(raw), actions = std::move(actions),
                                            preview = std::move(preview)](std::shared_ptr<const colors::RgbaBuffer> edited) {
                std::thread([edited = std::move(edited), raw = std::move(raw), actions = std::move(actions),
                                preview = std::move(preview)] {
                    if (edited && edited->valid()) {
                        (void)platform::print_image(*edited);
                    } else {
                        const auto buf = edit::apply_edit_stack(*raw, actions, preview);
                        (void)platform::print_image(buf);
                    }
                }).detach();
            });
            return;
        }
        const auto px = active_pixels(pane);
        if (!px)
            return;
        auto buf = *px;
        std::thread([buf = std::move(buf)] { (void)platform::print_image(buf); }).detach();
    });
    m_window->on_request_open_folder([this] {
        const auto& pane = focused_pane();
        if (!pane.doc)
            return;
        std::visit(
            [](const auto& s) {
                using T = std::decay_t<decltype(s)>;
                if constexpr (std::is_same_v<T, FileSource>)
                    (void)platform::reveal_in_file_manager(s.path);
                else if constexpr (std::is_same_v<T, ArchiveSource>)
                    (void)platform::reveal_in_file_manager(s.archive_path);
            },
            pane.doc->source());
    });
    m_window->on_request_open_data_dir([] { (void)platform::reveal_in_file_manager(default_config_dir()); });

    m_ui_timer.start(
        slint::TimerMode::Repeated, std::chrono::milliseconds(kUI_TIMER_MS), [this] { pump_async_results(); });

    m_folder_model                     = FolderModel::create();
    m_folder_model->on_loading_changed = [this](bool loading) { m_window->set_folder_loading(loading); };
    m_window->set_folder_rows(m_folder_model);
    m_folder_model->set_sort(m_sort_mode, m_sort_descending);
    m_folder_model->set_include_art(m_load_art_files);
    m_window->on_request_folder_row_clicked([this](int row) { on_folder_row_clicked(row); });

    m_loader.set_on_ready([this, alive = m_alive] {
        slint::invoke_from_event_loop([this, alive] {
            if (alive->load(std::memory_order_acquire))
                drain_loader_results();
        });
    });
    m_recursive_scanner.set_on_ready([this, alive = m_alive] {
        slint::invoke_from_event_loop([this, alive] {
            if (alive->load(std::memory_order_acquire))
                drain_recursive_scan();
        });
    });
    m_tile_loader->set_on_ready([this, alive = m_alive] {
        slint::invoke_from_event_loop([this, alive] {
            if (alive->load(std::memory_order_acquire))
                drain_map_tile_results();
        });
    });
}

AppController::~AppController() {
    m_alive->store(false, std::memory_order_release);
    m_loader.set_on_ready({});
    m_recursive_scanner.set_on_ready({});
    if (m_tile_loader)
        m_tile_loader->set_on_ready({});
    m_recursive_scanner.cancel();
    m_ui_timer.stop();
    persist_state();
    m_video.reset();
    m_gpu.reset();
}

// ---- Pane management ----

AppController::SplitPane& AppController::focused_pane() {
    if (auto* p = find_pane(m_focused_pane_id))
        return *p;
    m_focused_pane_id = m_panes.front().id;
    return m_panes.front();
}

const AppController::SplitPane& AppController::focused_pane() const {
    if (const auto* p = find_pane(m_focused_pane_id))
        return *p;
    return m_panes.front();
}

AppController::SplitPane* AppController::find_pane(int pane_id) {
    for (auto& pane : m_panes)
        if (pane.id == pane_id)
            return &pane;
    return nullptr;
}

const AppController::SplitPane* AppController::find_pane(int pane_id) const {
    for (const auto& pane : m_panes)
        if (pane.id == pane_id)
            return &pane;
    return nullptr;
}

std::optional<std::size_t> AppController::pane_index_of(int pane_id) const {
    for (std::size_t i = 0; i < m_panes.size(); ++i)
        if (m_panes[i].id == pane_id)
            return i;
    return std::nullopt;
}

AppController::SplitPane& AppController::create_pane(std::optional<std::size_t> insert_at) {
    SplitPane pane;
    pane.id               = m_next_pane_id++;
    pane.ui.id            = pane.id;
    pane.ui.tabs          = std::make_shared<slint::VectorModel<TabEntry>>();
    pane.ui.panorama_mode = PanoramaMode::Disabled;
    pane.ui.image_loading = false;
    pane.ui.fit_mode      = true;
    pane.ui.zoom_percent  = 100.0f;
    pane.ui.checker_cell  = static_cast<float>(m_checker_cell_base);
    pane.ui.channel_mode  = ChannelMode::Rgb;
    pane.ui.heatmap_enabled = false;
    pane.filter           = new_tab_filter();

    const std::size_t pos = insert_at ? std::min(*insert_at, m_panes.size()) : m_panes.size();
    auto it               = m_panes.insert(m_panes.begin() + static_cast<std::ptrdiff_t>(pos), std::move(pane));
    return *it;
}

void AppController::sync_pane_layout() {
    if (m_panes.empty())
        create_pane();

    float sum = 0.0f;
    for (auto& p : m_panes) {
        p.width_fraction = std::max(p.width_fraction, kMIN_PANE_FRACTION);
        sum += p.width_fraction;
    }
    if (sum <= 0.0f)
        sum = 1.0f;

    float x = 0.0f;
    for (auto& p : m_panes) {
        p.width_fraction    = p.width_fraction / sum;
        p.ui.x_fraction     = x;
        p.ui.width_fraction = p.width_fraction;
        p.ui.focused        = (p.id == m_focused_pane_id);
        x += p.width_fraction;
    }

    std::vector<PaneState> rows;
    rows.reserve(m_panes.size());
    for (const auto& p : m_panes)
        rows.push_back(p.ui);
    m_pane_model = std::make_shared<slint::VectorModel<PaneState>>(std::move(rows));
    m_window->set_panes(m_pane_model);
    m_window->set_can_split(static_cast<int>(m_panes.size()) < kMAX_SPLIT_PANES);
}

void AppController::push_pane_ui(SplitPane& pane) {
    if (const auto idx = pane_index_of(pane.id); idx && m_pane_model && *idx < m_pane_model->row_count())
        m_pane_model->set_row_data(*idx, pane.ui);
}

void AppController::push_pane_ui_after_render(int pane_id) {
    if (std::ranges::find(m_pending_pane_pushes, pane_id) != m_pending_pane_pushes.end())
        return;
    const bool first = m_pending_pane_pushes.empty();
    m_pending_pane_pushes.push_back(pane_id);
    if (!first)
        return;
    slint::invoke_from_event_loop([this, alive = m_alive] {
        if (!alive->load(std::memory_order_acquire))
            return;
        const auto ids = std::exchange(m_pending_pane_pushes, {});
        for (const int id : ids)
            if (auto* pane = find_pane(id)) {
                butil::log.debug("pane {} ui pushed: tiled {}x{}", id, pane->ui.tiled_image.size().width,
                    pane->ui.tiled_image.size().height);
                push_pane_ui(*pane);
            }
        m_window->window().request_redraw();
    });
}

void AppController::split_pane(int source_pane_id, int side) {
    if (static_cast<int>(m_panes.size()) >= kMAX_SPLIT_PANES)
        return;
    const auto src_idx = pane_index_of(source_pane_id);
    if (!src_idx)
        return;

    const float half      = m_panes[*src_idx].width_fraction * 0.5f;
    const auto src_path   = current_open_path(m_panes[*src_idx]);
    const auto src_pixels = (m_panes[*src_idx].doc && std::holds_alternative<MemorySource>(m_panes[*src_idx].doc->source()))
        ? m_panes[*src_idx].doc->pixels_shared()
        : nullptr;
    const std::string src_name = m_panes[*src_idx].doc ? display_name(m_panes[*src_idx].doc->source()) : std::string();
    const FilterState src_filter = filter_state(m_panes[*src_idx]);

    m_panes[*src_idx].width_fraction = half;
    const std::size_t insert_pos     = (side < 0) ? *src_idx : (*src_idx + 1);
    auto& created                    = create_pane(insert_pos);
    created.width_fraction           = half;
    const int new_id                 = created.id;

    m_focused_pane_id = new_id;
    sync_pane_layout();

    if (auto* target = find_pane(new_id)) {
        if (src_path)
            add_tab(*target, *src_path);
        else if (src_pixels)
            add_memory_tab(*target, src_pixels, src_name);
        else
            sync_focused_chrome();
        filter_state(*target) = src_filter;
        apply_pane_filter(*target);
    }
}

void AppController::close_split(int pane_id) {
    if (m_panes.size() <= 1)
        return;
    const auto idx = pane_index_of(pane_id);
    if (!idx)
        return;
    if (m_active_edit_tool != EditTool::None && m_edit_pane_id == pane_id)
        close_edit_tool(false);
    const bool was_focused = (pane_id == m_focused_pane_id);
    const float freed      = m_panes[*idx].width_fraction;
    m_gpu->remove_pane(pane_id);
    m_panes.erase(m_panes.begin() + static_cast<std::ptrdiff_t>(*idx));

    const std::size_t neighbor = (*idx < m_panes.size()) ? *idx : (m_panes.size() - 1);
    m_panes[neighbor].width_fraction += freed;
    if (was_focused)
        m_focused_pane_id = m_panes[neighbor].id;

    sync_pane_layout();
    if (was_focused)
        sync_focused_chrome();
}

void AppController::focus_pane(int pane_id) {
    if (m_focused_pane_id == pane_id || !find_pane(pane_id))
        return;
    if (m_active_edit_tool != EditTool::None && m_edit_pane_id != pane_id)
        close_edit_tool(true);
    const int prev_id = m_focused_pane_id;
    m_focused_pane_id = pane_id;
    if (auto* prev = find_pane(prev_id)) {
        prev->ui.focused = false;
        push_pane_ui(*prev);
    }
    if (auto* cur = find_pane(pane_id)) {
        cur->ui.focused = true;
        push_pane_ui(*cur);
    }
    sync_focused_chrome();
}

void AppController::move_split_divider(int left_index, float delta_fraction) {
    if (left_index < 0 || static_cast<std::size_t>(left_index + 1) >= m_panes.size())
        return;
    auto& left  = m_panes[static_cast<std::size_t>(left_index)];
    auto& right = m_panes[static_cast<std::size_t>(left_index + 1)];

    const float combined = left.width_fraction + right.width_fraction;
    const float new_left = std::clamp(left.width_fraction + delta_fraction, kMIN_PANE_FRACTION, combined - kMIN_PANE_FRACTION);
    left.width_fraction  = new_left;
    right.width_fraction = combined - new_left;

    float x = 0.0f;
    for (auto& p : m_panes) {
        p.ui.x_fraction     = x;
        p.ui.width_fraction = p.width_fraction;
        x += p.width_fraction;
        push_pane_ui(p);
    }
    m_window->window().request_redraw();
}

void AppController::sync_focused_chrome() {
    auto& pane = focused_pane();
    sync_filter_controls();
    m_window->set_fit_mode(pane.fit_mode);
    m_window->set_flip_h(pane.flip_h);
    m_window->set_flip_v(pane.flip_v);
    m_window->set_panorama_mode(pane.ui.panorama_mode);
    m_window->set_current_dirty(has_unsaved_edits(pane));
    m_window->set_can_delete_current(pane.doc && !pane.showing_empty && !pane.current_file_deleted &&
        std::holds_alternative<FileSource>(pane.doc->source()));

    if (pane.doc && !pane.showing_empty) {
        const auto [w, h] = active_dimensions(pane);
        m_window->set_current_filename(slint::SharedString(display_name(pane.doc->source())));
        m_window->set_image_width(w);
        m_window->set_image_height(h);
        if (const auto* f = std::get_if<FileSource>(&pane.doc->source()))
            m_folder_model->show_file(f->path);
    } else {
        m_window->set_current_filename(slint::SharedString());
        m_window->set_image_width(0);
        m_window->set_image_height(0);
        m_window->set_current_file_size(slint::SharedString());
        m_window->set_current_file_encoding(slint::SharedString());
        set_metadata_rows({});
        clear_location_map();
    }

    update_panorama_availability();
    update_favorite_button();
    refresh_metadata();

    m_model_gen = 0;
    if (pane.dir) {
        refresh_thumbstrip(true, std::nullopt);
    } else {
        m_window->set_thumb_entries_total(0);
        m_window->set_thumb_current_index(0);
        teardown_thumbstrip();
    }
}

void AppController::rebuild_tab_model(SplitPane& pane) {
    std::vector<TabEntry> entries;
    entries.reserve(pane.tabs.size());
    for (std::size_t i = 0; i < pane.tabs.size(); ++i) {
        const bool is_cur = static_cast<int>(i) == pane.active_tab;
        const bool dirty  = pane.tabs[i].edits.is_dirty() || (is_cur && has_active_edit_preview(pane));
        std::string label = pane.tabs[i].pixels ? pane.tabs[i].name : path_to_utf8(pane.tabs[i].path.filename());
        if (dirty)
            label.push_back('*');
        TabEntry e;
        e.name       = slint::SharedString(std::move(label));
        e.is_current = is_cur;
        entries.push_back(std::move(e));
    }
    pane.ui.tabs = std::make_shared<slint::VectorModel<TabEntry>>(std::move(entries));
    push_pane_ui(pane);
}

void AppController::sync_active_tab(SplitPane& pane) {
    const auto p = current_open_path(pane);
    if (!p)
        return;
    if (pane.tabs.empty()) {
        pane.tabs.push_back(TabInfo{*p, nullptr, {}, pane.filter, std::move(pane.edits)});
        pane.edits.clear();
        pane.active_tab = 0;
        rebuild_tab_model(pane);
        return;
    }
    if (pane.active_tab < 0 || pane.active_tab >= static_cast<int>(pane.tabs.size()))
        return;
    auto& tab = pane.tabs[static_cast<std::size_t>(pane.active_tab)];
    if (!tab.pixels && *p == tab.path)
        return;
    tab.pixels.reset();
    tab.path = *p;
    rebuild_tab_model(pane);
}

// ---- Settings persistence ----

void AppController::apply_persisted_state() {
    if (!m_store)
        return;
    if (auto v = m_store->get(kSTORE_KEY_LAST_OPEN_DIRECTORY)) {
        std::error_code ec;
        if (std::filesystem::is_directory(path_from_utf8(*v), ec) && !ec)
            m_last_open_directory = path_from_utf8(*v);
    }
    if (auto v = m_store->get(kSTORE_KEY_SIDEBAR_VISIBLE)) {
        if (auto b = butil::str_to<bool>(*v))
            m_window->set_sidebar_visible(*b);
    }
    if (auto v = m_store->get(kSTORE_KEY_SIDEBAR_WIDTH)) {
        if (auto n = butil::str_to<double>(*v))
            m_window->set_sidebar_width(static_cast<float>(
                std::clamp(*n, static_cast<double>(m_sidebar_width_min), static_cast<double>(m_sidebar_width_max))));
    }
    if (auto v = m_store->get(kSTORE_KEY_THUMBSTRIP_VISIBLE)) {
        if (auto b = butil::str_to<bool>(*v))
            m_window->set_thumbstrip_visible(*b);
    }
    if (auto v = m_store->get(kSTORE_KEY_THUMBSTRIP_HEIGHT)) {
        if (auto n = butil::str_to<double>(*v))
            m_window->set_thumbstrip_height(static_cast<float>(std::clamp(
                *n, static_cast<double>(m_thumbstrip_height_min), static_cast<double>(m_thumbstrip_height_max))));
    }
    if (auto v = m_store->get(kSTORE_KEY_SIDEBAR_TAB)) {
        if (auto t = butil::str_to<int>(*v))
            m_window->set_sidebar_active_tab(sidebar_tab_from_int(*t));
    }
    if (auto v = m_store->get(kSTORE_KEY_BG_COLOR_MODE)) {
        if (auto n = butil::str_to<int>(*v)) {
            m_bg_color_mode = bg_color_mode_from_int(*n);
            m_window->set_bg_color_mode(m_bg_color_mode);
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_SORT_OPTION)) {
        if (auto n = butil::str_to<int>(*v)) {
            m_sort_mode = sort_mode_from_int(*n);
            m_window->set_sort_option(to_sort_option(m_sort_mode));
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_SORT_DESCENDING)) {
        if (auto b = butil::str_to<bool>(*v)) {
            m_sort_descending = *b;
            m_window->set_sort_descending(m_sort_descending);
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_DARK_MODE)) {
        if (auto b = butil::str_to<bool>(*v))
            m_window->set_dark_mode(*b);
    }
    if (auto v = m_store->get(kSTORE_KEY_FILTER_PARAMS)) {
        if (auto params = parse_params(*v, m_window->get_filter_params())) {
            m_window->set_filter_params(*params);
            for (auto& pane : m_panes)
                filter_state(pane).params = *params;
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_FILTER_PANEL_POS)) {
        std::istringstream in(*v);
        float fx = 0.0f, fy = 0.0f;
        if (in >> fx >> fy) {
            m_window->set_filter_panel_fx(std::clamp(fx, 0.0f, 1.0f));
            m_window->set_filter_panel_fy(std::clamp(fy, 0.0f, 1.0f));
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_EDIT_PANEL_POS)) {
        std::istringstream in(*v);
        float fx = 1.0f, fy = 0.0f;
        if (in >> fx >> fy) {
            m_window->set_edit_panel_fx(std::clamp(fx, 0.0f, 1.0f));
            m_window->set_edit_panel_fy(std::clamp(fy, 0.0f, 1.0f));
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_REMEMBER_ZOOM)) {
        if (auto b = butil::str_to<bool>(*v)) {
            m_remember_zoom = *b;
            m_window->set_remember_zoom(*b);
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_RECURSIVE)) {
        if (auto b = butil::str_to<bool>(*v)) {
            m_find_files_recursively = *b;
            m_window->set_find_files_recursively(*b);
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_ONLY_IMAGES)) {
        if (auto b = butil::str_to<bool>(*v)) {
            m_only_images = *b;
            m_window->set_only_images(*b);
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_HOT_RELOAD)) {
        if (auto b = butil::str_to<bool>(*v)) {
            m_hot_reload = *b;
            m_window->set_hot_reload(*b);
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_LOAD_ART_FILES)) {
        if (auto b = butil::str_to<bool>(*v)) {
            m_load_art_files = *b;
            m_window->set_load_art_files(*b);
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_SHOW_TABS)) {
        if (auto b = butil::str_to<bool>(*v)) {
            m_show_tabs = *b;
            m_window->set_show_tabs(*b);
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_SYNC_SPLIT_VIEW)) {
        if (auto b = butil::str_to<bool>(*v)) {
            m_sync_split_view = *b;
            m_window->set_sync_split_view(*b);
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_REVERSE_PANORAMA_PITCH)) {
        if (auto b = butil::str_to<bool>(*v)) {
            m_reverse_panorama_pitch = *b;
            m_window->set_reverse_panorama_pitch(*b);
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_CONFIRM_BEFORE_DELETE)) {
        if (auto b = butil::str_to<bool>(*v)) {
            m_confirm_before_delete = *b;
            m_window->set_confirm_before_delete(*b);
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_RESIZE_METHOD)) {
        if (auto n = butil::str_to<int>(*v);
            n && *n >= 0 && *n <= static_cast<int>(edit::ResizeMethod::Nearest)) {
            m_resize_method = static_cast<edit::ResizeMethod>(*n);
            m_window->set_resize_method(to_ui_resize_method(m_resize_method));
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_SHOW_HOVER_INFO)) {
        if (auto b = butil::str_to<bool>(*v))
            m_window->set_show_hover_info(*b);
    }
    if (auto v = m_store->get(kSTORE_KEY_MARK_CURRENT_COLOR)) {
        if (auto b = butil::str_to<bool>(*v))
            m_window->set_mark_current_color(*b);
    }
    if (auto v = m_store->get(kSTORE_KEY_VIDEO_VOLUME)) {
        if (auto n = butil::str_to<double>(*v))
            m_video->set_volume(static_cast<float>(std::clamp(*n, 0.0, 1.0)));
    }
    if (auto v = m_store->get(kSTORE_KEY_VIDEO_TIME_REMAINING)) {
        if (auto b = butil::str_to<bool>(*v))
            m_video->set_time_display_remaining(*b);
    }

    sync_widget_color_scheme();

    m_favorites.clear();
    if (auto v = m_store->get(kSTORE_KEY_FAVORITES)) {
        for (auto& p : decode_list(*v))
            if (!p.empty())
                m_favorites.insert(std::move(p));
    }
    update_favorite_button();

    m_window_state->load_from_store(*m_store);
    m_window->set_restored_width(m_window_state->saved_logical_w());
    m_window->set_restored_height(m_window_state->saved_logical_h());
    m_window_state->apply_initial_restore();
}

void AppController::persist_state() {
    if (!m_store)
        return;
    m_store->set(kSTORE_KEY_SIDEBAR_VISIBLE, bool_str(m_window->get_sidebar_visible()));
    m_store->set(kSTORE_KEY_SIDEBAR_WIDTH, std::to_string(m_window->get_sidebar_width()));
    m_store->set(kSTORE_KEY_THUMBSTRIP_VISIBLE, bool_str(m_window->get_thumbstrip_visible()));
    m_store->set(kSTORE_KEY_THUMBSTRIP_HEIGHT, std::to_string(m_window->get_thumbstrip_height()));
    m_store->set(kSTORE_KEY_SIDEBAR_TAB, std::to_string(static_cast<int>(m_window->get_sidebar_active_tab())));
    m_store->set(kSTORE_KEY_DARK_MODE, bool_str(m_window->get_dark_mode()));
    m_store->set(kSTORE_KEY_BG_COLOR_MODE, std::to_string(static_cast<int>(m_bg_color_mode)));
    m_store->set(kSTORE_KEY_SORT_OPTION, std::to_string(static_cast<int>(m_sort_mode)));
    m_store->set(kSTORE_KEY_SORT_DESCENDING, bool_str(m_sort_descending));
    m_store->set(kSTORE_KEY_FILTER_PARAMS, serialize_params(m_window->get_filter_params()));
    m_store->set(kSTORE_KEY_FILTER_PANEL_POS,
        std::format("{} {}", m_window->get_filter_panel_fx(), m_window->get_filter_panel_fy()));
    m_store->set(kSTORE_KEY_EDIT_PANEL_POS,
        std::format("{} {}", m_window->get_edit_panel_fx(), m_window->get_edit_panel_fy()));
    m_store->set(kSTORE_KEY_REMEMBER_ZOOM, bool_str(m_remember_zoom));
    m_store->set(kSTORE_KEY_RECURSIVE, bool_str(m_find_files_recursively));
    m_store->set(kSTORE_KEY_ONLY_IMAGES, bool_str(m_only_images));
    m_store->set(kSTORE_KEY_HOT_RELOAD, bool_str(m_hot_reload));
    m_store->set(kSTORE_KEY_LOAD_ART_FILES, bool_str(m_load_art_files));
    m_store->set(kSTORE_KEY_SHOW_TABS, bool_str(m_show_tabs));
    m_store->set(kSTORE_KEY_SYNC_SPLIT_VIEW, bool_str(m_sync_split_view));
    m_store->set(kSTORE_KEY_REVERSE_PANORAMA_PITCH, bool_str(m_reverse_panorama_pitch));
    m_store->set(kSTORE_KEY_CONFIRM_BEFORE_DELETE, bool_str(m_confirm_before_delete));
    m_store->set(kSTORE_KEY_RESIZE_METHOD, std::to_string(static_cast<int>(m_resize_method)));
    m_store->set(kSTORE_KEY_SHOW_HOVER_INFO, bool_str(m_window->get_show_hover_info()));
    m_store->set(kSTORE_KEY_MARK_CURRENT_COLOR, bool_str(m_window->get_mark_current_color()));
    m_store->set(kSTORE_KEY_VIDEO_VOLUME, std::to_string(m_video->volume()));
    m_store->set(kSTORE_KEY_VIDEO_TIME_REMAINING, bool_str(m_video->time_display_remaining()));

    std::vector<std::string> favs(m_favorites.begin(), m_favorites.end());
    std::sort(favs.begin(), favs.end());
    m_store->set(kSTORE_KEY_FAVORITES, encode_list(favs));
    m_store->set(kSTORE_KEY_LAST_OPEN_DIRECTORY, path_to_utf8(m_last_open_directory));

    m_window_state->save_to_store(*m_store);
    m_store->save();
}

void AppController::remember_open_directory(const std::vector<std::string>& paths) {
    if (paths.empty())
        return;
    m_last_open_directory = path_from_utf8(paths.front()).parent_path();
    if (m_last_open_directory.empty())
        m_last_open_directory = std::filesystem::current_path();
    persist_state();
}

void AppController::sync_widget_color_scheme() {
    const auto scheme = m_window->get_dark_mode() ? slint::cbindgen_private::ColorScheme::Dark
                                                  : slint::cbindgen_private::ColorScheme::Light;
    m_window->global<WidgetPalette>().set_color_scheme(scheme);
}

void AppController::set_initial_size(float w, float h) {
    m_window->set_restored_width(w);
    m_window->set_restored_height(h);
    m_window_state->set_forced_size(w, h);
}

// ---- Settings toggles ----

void AppController::set_bg_color_mode(BgColorMode mode) {
    m_bg_color_mode = mode;
    for (auto& pane : m_panes) {
        if (pane.has_transparency && mode == BgColorMode::Checkerboard) {
            pane.last_checker_cell = 0;
            if (const auto area = checker_area(pane))
                update_checkerboard(pane, area->first, area->second);
        }
    }
    persist_state();
}

void AppController::sync_folder_sort() {
    if (m_folder_model)
        m_folder_model->set_sort(m_sort_mode, m_sort_descending);
}

void AppController::resort_directories() {
    sync_folder_sort();
    for (auto& pane : m_panes) {
        if (!pane.dir)
            continue;
        pane.dir->resort(m_sort_mode, m_sort_descending, m_load_art_files);
        invalidate_sibling_caches(pane, false);
        rebuild_visible(pane);
        if (pane.id == m_focused_pane_id) {
            if (auto d = display_index_of(pane, pane.dir->current_index()))
                m_window->set_thumb_current_index(static_cast<int>(*d));
            refresh_thumbstrip(true, std::nullopt);
        }
    }
    persist_state();
}

void AppController::set_sort_mode(SortMode mode) {
    m_sort_mode = mode;
    resort_directories();
}

void AppController::set_sort_descending(bool descending) {
    m_sort_descending = descending;
    resort_directories();
}

void AppController::set_filter_favorites(bool enabled) {
    m_filter_favorites = enabled;
    for (auto& pane : m_panes)
        apply_visible_filter(pane);
}

void AppController::set_only_images(bool enabled) {
    m_only_images = enabled;
    for (auto& pane : m_panes)
        refresh_directory_listing(pane);
    persist_state();
}

void AppController::set_find_files_recursively(bool enabled) {
    m_find_files_recursively = enabled;
    if (!enabled) {
        m_recursive_scanner.cancel();
        m_active_scan_id = 0;
    }
    for (auto& pane : m_panes)
        refresh_directory_listing(pane);
    persist_state();
}

void AppController::set_hot_reload(bool enabled) {
    m_hot_reload = enabled;
    persist_state();
}

void AppController::set_load_art_files(bool enabled) {
    m_load_art_files = enabled;
    if (m_folder_model)
        m_folder_model->set_include_art(enabled);
    for (auto& pane : m_panes)
        refresh_directory_listing(pane);
    persist_state();
}

void AppController::set_show_tabs(bool enabled) {
    m_show_tabs = enabled;
    persist_state();
}

void AppController::set_sync_split_view(bool enabled) {
    m_sync_split_view = enabled;
    if (enabled) {
        const auto& src = focused_pane();
        for (auto& pane : m_panes) {
            if (pane.id == src.id)
                continue;
            apply_pane_view(pane, src.fit_mode, src.zoom_percent, src.vp_x, src.vp_y, false);
            apply_pane_orientation(pane, src.rotation, src.flip_h, src.flip_v, false);
        }
    }
    persist_state();
}

void AppController::set_reverse_panorama_pitch(bool enabled) {
    m_reverse_panorama_pitch = enabled;
    persist_state();
}

// ---- Source helpers & visibility ----

std::string AppController::current_source_key(const SplitPane& pane) const {
    if (!pane.dir || pane.dir->siblings().empty())
        return {};
    return source_key(pane.dir->current());
}

bool AppController::is_favorite_source(const ImageSource& src) const {
    return m_favorites.contains(source_key(src));
}

std::optional<std::size_t> AppController::display_index_of(const SplitPane& pane, std::size_t sibling) const {
    auto it = std::lower_bound(pane.visible.begin(), pane.visible.end(), sibling);
    if (it == pane.visible.end() || *it != sibling)
        return std::nullopt;
    return static_cast<std::size_t>(it - pane.visible.begin());
}

std::size_t AppController::sibling_at_display(const SplitPane& pane, std::size_t display) const {
    return pane.visible[display];
}

void AppController::clear_loader(bool clear_main) {
    m_loader.clear(clear_main);
    m_thumb_submitted.reset();
    if (!clear_main)
        return;
    // Image loads of every pane are dropped, not just the focused one's.
    for (auto& pane : m_panes) {
        if (pane.ui.image_loading)
            pane.reload_pending = true;
    }
}

void AppController::rebuild_visible(SplitPane& pane) {
    m_thumb_submitted.reset();
    pane.visible.clear();
    if (!pane.dir)
        return;
    const auto& sibs = pane.dir->siblings();
    pane.visible.reserve(sibs.size());
    for (std::size_t i = 0; i < sibs.size(); ++i)
        if (!m_filter_favorites || is_favorite_source(sibs[i]))
            pane.visible.push_back(i);
}

void AppController::update_favorite_button() {
    const auto& pane = focused_pane();
    if (pane.showing_empty) {
        m_window->set_is_favorited(false);
        return;
    }
    const auto key =
        pane.current_file_deleted && pane.doc ? source_key(pane.doc->source()) : current_source_key(pane);
    m_window->set_is_favorited(!key.empty() && m_favorites.contains(key));
}

void AppController::clear_viewport_image(SplitPane& pane) {
    if (pane.id == m_focused_pane_id)
        m_video->stop();
    if (m_active_edit_tool != EditTool::None && m_edit_pane_id == pane.id)
        close_edit_tool(false);
    pane.doc.reset();
    pane.edited_pixels.reset();
    ++pane.doc_gen;
    pane.loaded_mtime          = 0;
    pane.pano_cam              = {};
    pane.ui.panorama_mode      = PanoramaMode::Disabled;
    pane.ui.panorama_image     = slint::Image();
    pane.ui.image_loading      = false;
    pane.ui.current_image      = slint::Image();
    pane.ui.tiled_image        = slint::Image();
    pane.ui.image_width        = 0;
    pane.ui.image_height       = 0;
    pane.ui.has_transparency   = false;
    pane.ui.checkerboard_image = slint::Image();
    pane.ui.hover_info_text    = slint::SharedString();
    pane.has_transparency      = false;
    pane.last_checker_cell     = 0;
    pane.last_checker_w        = 0;
    pane.last_checker_h        = 0;
    drop_display_pixels(pane);
    update_pane_scopes(pane);
    push_pane_ui(pane);

    if (pane.id == m_focused_pane_id) {
        m_window->set_current_dirty(false);
        m_window->set_can_delete_current(false);
        m_window->set_image_width(0);
        m_window->set_image_height(0);
        m_window->set_current_file_size(slint::SharedString());
        m_window->set_current_file_encoding(slint::SharedString());
        m_window->set_panorama_mode(PanoramaMode::Disabled);
        update_panorama_availability();
        set_metadata_rows({});
        clear_location_map();
    }
}

void AppController::show_empty_state(SplitPane& pane, std::string_view message) {
    pane.showing_empty       = true;
    pane.ui.viewport_message = slint::SharedString(message.empty() ? empty_viewport_message(pane) : std::string(message));
    clear_viewport_image(pane);
    if (pane.id == m_focused_pane_id) {
        m_window->set_current_filename(slint::SharedString());
        m_window->set_thumb_entries_total(0);
        m_window->set_thumb_current_index(0);
        teardown_thumbstrip();
        update_favorite_button();
    }
}

std::string AppController::empty_viewport_message(const SplitPane&) const {
    const auto& strings = m_window->global<Strings>();
    if (m_filter_favorites)
        return to_std(m_favorites.empty() ? strings.get_no_favorites() : strings.get_no_favorites_in_directory());
    return to_std(strings.get_no_images());
}

std::vector<std::string> AppController::pick_media_files() {
    const auto& strings = m_window->global<Strings>();
    std::vector<std::string> exts;
    for (const auto e : kALL_EXTENSIONS)
        exts.push_back("*" + std::string(e));
    if (m_load_art_files) {
        for (const auto e : kART_EXTENSIONS)
            exts.push_back("*" + std::string(e));
    }
    const auto globs = butil::join(exts, " ");
    pfd::open_file dialog(to_std(strings.get_open_dialog_title()), path_to_utf8(m_last_open_directory),
        {to_std(strings.get_media_files()), globs, to_std(strings.get_all_files()), "*"}, pfd::opt::multiselect);
    return dialog.result();
}

void AppController::invalidate_sibling_caches(SplitPane& pane, bool clear_loader_main) {
    ++pane.folder_gen;
    if (pane.id == m_focused_pane_id) {
        clear_loader(clear_loader_main);
        // clear() discards a queued image load, so a load in progress must be reissued.
        pane.reload_pending = pane.ui.image_loading;
        m_thumb_cache.clear();
        m_thumb_lru.clear();
        m_thumb_lru_pos.clear();
        m_thumb_model_total = 0;
        m_pending_thumb_center.reset();
        if (pane.dir)
            m_thumb_cache.resize(pane.dir->siblings().size());
    }
}

void AppController::update_thumb_cache_after_directory_change(SplitPane& pane,
    const std::vector<std::string>& previous_sibling_keys, const std::string& changed_key) {
    m_preload_cache.invalidate(changed_key);

    if (pane.id != m_focused_pane_id || !pane.dir)
        return;

    m_loader.invalidate_thumb(changed_key);
    m_thumb_submitted.reset();

    std::unordered_map<std::string, slint::Image> cached_images;
    for (std::size_t i = 0; i < previous_sibling_keys.size() && i < m_thumb_cache.size(); ++i) {
        if (!previous_sibling_keys[i].empty() && previous_sibling_keys[i] != changed_key && m_thumb_cache[i])
            cached_images.emplace(previous_sibling_keys[i], *m_thumb_cache[i]);
    }

    std::vector<std::string> lru_keys;
    lru_keys.reserve(m_thumb_lru.size());
    for (const auto sibling : m_thumb_lru) {
        if (sibling < previous_sibling_keys.size())
            lru_keys.push_back(previous_sibling_keys[sibling]);
    }

    m_thumb_cache.assign(pane.dir->siblings().size(), std::nullopt);
    std::unordered_map<std::string, std::size_t> new_indices;
    for (std::size_t i = 0; i < pane.dir->siblings().size(); ++i) {
        const auto key = source_key(pane.dir->siblings()[i]);
        new_indices.emplace(key, i);
        if (key == changed_key)
            continue;
        if (const auto it = cached_images.find(key); it != cached_images.end())
            m_thumb_cache[i] = it->second;
    }

    m_thumb_lru.clear();
    m_thumb_lru_pos.clear();
    for (const auto& key : lru_keys) {
        if (key == changed_key)
            continue;
        const auto index = new_indices.find(key);
        if (index == new_indices.end() || !m_thumb_cache[index->second])
            continue;
        const auto pos = m_thumb_lru.insert(m_thumb_lru.end(), index->second);
        m_thumb_lru_pos[index->second] = pos;
    }
}

void AppController::apply_visible_filter(SplitPane& pane, bool force_reload) {
    if (!pane.dir) {
        if (pane.doc && std::holds_alternative<MemorySource>(pane.doc->source()))
            return;
        if (m_filter_favorites)
            show_empty_state(pane);
        else {
            pane.showing_empty       = false;
            pane.ui.viewport_message = slint::SharedString();
            push_pane_ui(pane);
        }
        return;
    }
    const auto prev_sib = pane.dir->current_index();
    rebuild_visible(pane);

    if (pane.current_file_deleted) {
        pane.showing_empty       = false;
        pane.ui.viewport_message = slint::SharedString();
        if (!pane.visible.empty()) {
            if (!display_index_of(pane, pane.dir->current_index())) {
                auto it = std::lower_bound(pane.visible.begin(), pane.visible.end(), pane.dir->current_index());
                if (it == pane.visible.end())
                    --it;
                pane.dir->jump_to(*it);
            }
            if (pane.id == m_focused_pane_id) {
                if (auto d = display_index_of(pane, pane.dir->current_index()))
                    m_window->set_thumb_current_index(static_cast<int>(*d));
            }
            pane.deleted_file_has_successor = pane.dir->current_index() >= pane.deleted_file_position;
        }
        push_pane_ui(pane);
        if (pane.id == m_focused_pane_id) {
            materialize_default_thumb_window();
            refresh_thumbstrip(true, std::nullopt);
            update_favorite_button();
        }
        return;
    }

    if (pane.visible.empty()) {
        show_empty_state(pane);
        return;
    }

    pane.showing_empty       = false;
    pane.ui.viewport_message = slint::SharedString();
    push_pane_ui(pane);

    bool need_reload = force_reload || !pane.doc;
    if (!display_index_of(pane, pane.dir->current_index())) {
        auto it = std::lower_bound(pane.visible.begin(), pane.visible.end(), prev_sib);
        if (it == pane.visible.end())
            --it;
        pane.dir->jump_to(*it);
        need_reload = true;
    }

    if (pane.id == m_focused_pane_id)
        materialize_default_thumb_window();
    if (need_reload) {
        refresh_current_image(pane);
    } else if (pane.id == m_focused_pane_id) {
        if (auto d = display_index_of(pane, pane.dir->current_index()))
            m_window->set_thumb_current_index(static_cast<int>(*d));
        update_favorite_button();
    }
    if (pane.id == m_focused_pane_id)
        refresh_thumbstrip(true, std::nullopt);
}

void AppController::refresh_directory_listing(
    SplitPane& pane, const std::optional<std::filesystem::path>& changed_path) {
    if (!pane.dir)
        return;
    auto dir = DirectoryModel::open(pane.dir->root(), m_sort_mode, m_sort_descending, !m_only_images, m_load_art_files);
    if (!dir)
        return;

    std::vector<std::string> previous_sibling_keys;
    if (changed_path) {
        previous_sibling_keys.reserve(pane.dir->siblings().size());
        for (const auto& sibling : pane.dir->siblings())
            previous_sibling_keys.push_back(source_key(sibling));
    }

    const auto prev_key   = current_source_key(pane);
    const auto prev_index = pane.dir->current_index();
    std::optional<ImageSource> previous_source;
    if (!pane.dir->siblings().empty())
        previous_source = pane.dir->current();

    const auto changed_key = changed_path ? source_key(FileSource{*changed_path}) : std::string();
    const auto& sibs              = dir->siblings();
    const auto new_sibling_count  = sibs.size();
    const bool changed_in_old = changed_path && std::ranges::find(previous_sibling_keys, changed_key) !=
        previous_sibling_keys.end();
    const bool changed_in_new = changed_path && std::ranges::any_of(sibs, [&](const ImageSource& sibling) {
        return source_key(sibling) == changed_key;
    });
    if (changed_path && !changed_in_old && !changed_in_new)
        return;

    auto it = std::ranges::find_if(sibs, [&](const ImageSource& s) { return source_key(s) == prev_key; });
    bool kept = it != sibs.end();
    if (kept)
        dir->jump_to(static_cast<std::size_t>(it - sibs.begin()));
    else if (!sibs.empty())
        dir->jump_to(std::min(prev_index, sibs.size() - 1));

    const bool restored_current = changed_path && pane.current_file_deleted && pane.doc && changed_in_new &&
        source_key(pane.doc->source()) == changed_key;
    if (restored_current) {
        const auto restored = std::ranges::find_if(sibs, [&](const ImageSource& sibling) {
            return source_key(sibling) == changed_key;
        });
        dir->jump_to(static_cast<std::size_t>(restored - sibs.begin()));
        kept = true;
    }

    if (pane.current_file_deleted)
        pane.deleted_file_position = dir->current_index() + (pane.deleted_file_has_successor ? 0 : 1);

    const auto* previous_file = previous_source ? std::get_if<FileSource>(&*previous_source) : nullptr;
    std::error_code ec;
    const bool deleted = !pane.current_file_deleted && previous_file &&
        !std::filesystem::exists(previous_file->path, ec) && !ec && pane.doc &&
        source_key(pane.doc->source()) == prev_key;

    pane.dir = std::move(dir);
    if (changed_path)
        update_thumb_cache_after_directory_change(pane, previous_sibling_keys, changed_key);
    else
        invalidate_sibling_caches(pane);

    if (restored_current) {
        pane.current_file_deleted       = false;
        pane.deleted_file_has_successor = false;
        pane.deleted_file_position      = 0;
    }
    if (deleted) {
        pane.current_file_deleted       = true;
        pane.deleted_file_position      = prev_index;
        pane.deleted_file_has_successor = prev_index < new_sibling_count;
        if (pane.id == m_focused_pane_id)
            m_window->set_can_delete_current(false);
        std::string name                = display_name(*previous_source);
        if (name.size() > 48) {
            name.resize(45);
            while (!name.empty() && (static_cast<unsigned char>(name.back()) & 0xC0) == 0x80)
                name.pop_back();
            if (!name.empty() && (static_cast<unsigned char>(name.back()) & 0xC0) == 0xC0)
                name.pop_back();
            name += "…";
        }
        m_toasts->show(name + " was deleted on disk", ToastKind::Error);
    }

    apply_visible_filter(pane, !kept);
    if (restored_current && pane.id == m_focused_pane_id)
        sync_focused_chrome();
    start_recursive_scan_if_enabled(pane);
}

// ---- Opening, adopting, recursive scanning ----

void AppController::open_path(const std::filesystem::path& path) {
    open_path_in_pane(focused_pane(), path);
}

void AppController::open_files(const std::vector<std::filesystem::path>& paths) {
    open_files_in_pane(focused_pane(), paths);
}

void AppController::apply_explorer_folder_sort(const std::filesystem::path& folder) {
    if (auto detected = platform::detect_explorer_folder_sort(folder);
        detected && (detected->mode != m_sort_mode || detected->descending != m_sort_descending)) {
        m_sort_mode       = detected->mode;
        m_sort_descending = detected->descending;
        m_window->set_sort_option(to_sort_option(m_sort_mode));
        m_window->set_sort_descending(m_sort_descending);
        sync_folder_sort();
        persist_state();
    }
}

void AppController::open_path_in_pane(SplitPane& pane, const std::filesystem::path& path, bool preserve_edits) {
    if (!preserve_edits)
        clear_pane_edits(pane);
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::file_status st = fs::status(path, ec);
    const bool is_dir        = fs::is_directory(st);
    const fs::path folder = is_dir ? path : (path.parent_path().empty() ? fs::path(".") : path.parent_path());

    std::uint64_t early_seq = 0;
    if (!is_dir && fs::is_regular_file(st) && !archive::is_archive_path(path) &&
        has_supported_open_extension(path, !m_only_images, m_load_art_files) &&
        (!m_filter_favorites || is_favorite_source(FileSource{path}))) {
        early_seq = m_loader.request_main(
            0, FileSource{path}, pane.folder_gen + 1, pane.id == m_focused_pane_id && thumbstrip_active(), pane.id);
    }

    apply_explorer_folder_sort(folder);
    auto dir = DirectoryModel::open(path, m_sort_mode, m_sort_descending, !m_only_images, m_load_art_files);
    if (!dir) {
        if (early_seq != 0)
            clear_loader(true);
        butil::log.error("Could not open '{}'", path.string());
        const auto name = open_target_name(path);
        show_empty_state(pane, to_std(m_window->global<Strings>().invoke_file_not_found(slint::SharedString(name))));
        if (pane.id == m_focused_pane_id)
            m_window->set_current_filename(slint::SharedString(name));
        return;
    }

    if (!dir->target_found()) {
        if (early_seq != 0)
            clear_loader(true);
        const auto name = open_target_name(path);
        adopt_directory(pane, std::move(dir),
            to_std(m_window->global<Strings>().invoke_unsupported_file_type(slint::SharedString(name))));
        if (pane.id == m_focused_pane_id)
            m_window->set_current_filename(slint::SharedString(name));
        return;
    }

    adopt_directory(pane, std::move(dir), {}, early_seq);
}

void AppController::open_files_in_pane(SplitPane& pane, const std::vector<std::filesystem::path>& paths) {
    namespace fs    = std::filesystem;
    bool opened_any = false;
    for (const auto& p : paths) {
        if (!fs::exists(p))
            continue;
        if (fs::is_directory(p)) {
            open_path_in_pane(pane, p);
            opened_any = true;
            continue;
        }
        add_tab(pane, p);
        opened_any = true;
    }
    if (!opened_any)
        butil::log.error("No valid image files in selection");
}

void AppController::adopt_directory(
    SplitPane& pane, std::optional<DirectoryModel> dir, std::string_view error, std::uint64_t early_seq) {
    pane.current_file_deleted       = false;
    pane.deleted_file_has_successor = false;
    pane.deleted_file_position      = 0;
    pane.dir                        = std::move(dir);

    bool can_reuse_early = early_seq != 0 && error.empty() && pane.dir && !pane.dir->siblings().empty();
    invalidate_sibling_caches(pane, !can_reuse_early);
    rebuild_visible(pane);

    if (!error.empty()) {
        if (can_reuse_early)
            clear_loader(true);
        show_empty_state(pane, error);
        return;
    }
    if (pane.visible.empty()) {
        if (can_reuse_early)
            clear_loader(true);
        show_empty_state(pane);
        start_recursive_scan_if_enabled(pane);
        return;
    }

    pane.showing_empty       = false;
    pane.ui.viewport_message = slint::SharedString();
    push_pane_ui(pane);

    if (!display_index_of(pane, pane.dir->current_index())) {
        pane.dir->jump_to(pane.visible.front());
        can_reuse_early = false;
    }
    if (!pane.doc && pane.id == m_focused_pane_id)
        m_defer_startup_bg = true;

    refresh_current_image(pane, can_reuse_early ? early_seq : 0);
    if (pane.id == m_focused_pane_id)
        refresh_thumbstrip(true, std::nullopt);
    start_recursive_scan_if_enabled(pane);
}

void AppController::start_recursive_scan_if_enabled(SplitPane& pane) {
    if (!m_find_files_recursively || !pane.dir || std::holds_alternative<ArchiveSource>(pane.dir->current()))
        return;
    if (pane.id != m_focused_pane_id)
        return;
    m_scan_limit_toasted = false;
    m_active_scan_pane_id = pane.id;
    m_active_scan_id = m_recursive_scanner.start(
        pane.dir->root(), pane.dir->siblings().size(), !m_only_images, m_load_art_files);
}

void AppController::drain_recursive_scan() {
    auto batches = m_recursive_scanner.take_batches();
    if (batches.empty())
        return;
    auto* pane = find_pane(m_active_scan_pane_id);
    if (!pane || !pane->dir)
        return;

    bool added_any = false;
    for (auto& batch : batches) {
        if (batch.scan_id != m_active_scan_id)
            continue;
        if (!batch.files.empty()) {
            pane->dir->append_siblings(std::move(batch.files));
            added_any = true;
        }
        if (batch.limit_exceeded && !m_scan_limit_toasted) {
            m_scan_limit_toasted = true;
            m_toasts->show(to_std(m_window->global<Strings>().get_recursive_limit_reached()), ToastKind::Error);
        }
    }

    if (added_any) {
        const bool was_empty = pane->visible.empty();
        rebuild_visible(*pane);
        if (pane->id == m_focused_pane_id) {
            if (m_thumb_cache.size() < pane->dir->siblings().size())
                m_thumb_cache.resize(pane->dir->siblings().size());
            if (was_empty && !pane->visible.empty()) {
                pane->dir->jump_to(pane->visible.front());
                pane->showing_empty       = false;
                pane->ui.viewport_message = slint::SharedString();
                push_pane_ui(*pane);
                refresh_current_image(*pane);
            }
            if (auto d = display_index_of(*pane, pane->dir->current_index()))
                m_window->set_thumb_current_index(static_cast<int>(*d));
            refresh_thumbstrip(false, std::nullopt);
        }
    }
}

// ---- Tabs & Drag-and-Drop ----

std::optional<std::filesystem::path> AppController::current_open_path(const SplitPane& pane) const {
    if (!pane.doc)
        return std::nullopt;
    return std::visit(
        [](const auto& s) -> std::optional<std::filesystem::path> {
            using T = std::decay_t<decltype(s)>;
            if constexpr (std::is_same_v<T, FileSource>)
                return s.path;
            else if constexpr (std::is_same_v<T, ArchiveSource>)
                return s.archive_path;
            else
                return std::nullopt;
        },
        pane.doc->source());
}

void AppController::add_tab(SplitPane& pane, const std::filesystem::path& path) {
    pane.tabs.push_back(TabInfo{path, nullptr, {}, new_tab_filter(), {}});
    pane.active_tab = static_cast<int>(pane.tabs.size()) - 1;
    rebuild_tab_model(pane);
    apply_pane_filter(pane);
    open_path_in_pane(pane, path);
}

void AppController::paste_clipboard_image() {
    auto pixels = read_clipboard_image();
    if (!pixels) {
        m_toasts->show(to_std(m_window->global<Strings>().get_clipboard_no_image()), ToastKind::Info);
        return;
    }
    add_memory_tab(focused_pane(), std::move(pixels));
}

void AppController::add_memory_tab(
    SplitPane& pane, std::shared_ptr<const colors::RgbaBuffer> pixels, std::string name) {
    if (name.empty())
        name = to_std(m_window->global<Strings>().get_clipboard_image_title());
    pane.tabs.push_back(TabInfo{{}, pixels, name, new_tab_filter(), {}});
    pane.active_tab = static_cast<int>(pane.tabs.size()) - 1;
    rebuild_tab_model(pane);
    apply_pane_filter(pane);
    show_memory_image(pane, std::move(name), std::move(pixels));
}

void AppController::show_tab(SplitPane& pane, int index) {
    const auto tab = pane.tabs[static_cast<std::size_t>(index)];
    apply_pane_filter(pane);
    if (tab.pixels)
        show_memory_image(pane, tab.name, tab.pixels);
    else
        open_path_in_pane(pane, tab.path, /*preserve_edits=*/true);
}

void AppController::show_memory_image(
    SplitPane& pane, std::string name, std::shared_ptr<const colors::RgbaBuffer> pixels) {
    if (pane.id == m_focused_pane_id) {
        m_video->stop();
        m_defer_startup_bg = false;
    }
    pane.showing_empty       = false;
    pane.ui.viewport_message = slint::SharedString();
    pane.ui.image_loading    = false;
    pane.dir.reset();
    pane.visible.clear();
    invalidate_sibling_caches(pane);
    if (pane.id == m_focused_pane_id) {
        m_window->set_thumb_entries_total(0);
        m_window->set_thumb_current_index(0);
        teardown_thumbstrip();
    }
    pane.doc = ImageDocument::from_pixels(MemorySource{std::move(name)}, std::move(pixels));
    ++pane.doc_gen;
    pane.loaded_mtime = 0;
    present_document(pane);
}

void AppController::switch_tab(SplitPane& pane, int index) {
    if (index < 0 || index >= static_cast<int>(pane.tabs.size()) || index == pane.active_tab)
        return;
    if (m_active_edit_tool != EditTool::None && m_edit_pane_id == pane.id)
        close_edit_tool(false);
    pane.active_tab = index;
    rebuild_tab_model(pane);
    show_tab(pane, index);
}

void AppController::close_tab(SplitPane& pane, int index, bool confirmed) {
    if (index < 0 || index >= static_cast<int>(pane.tabs.size()))
        return;
    const auto& closing = pane.tabs[static_cast<std::size_t>(index)];
    const bool tab_dirty = closing.edits.is_dirty() || (index == pane.active_tab && has_active_edit_preview(pane));
    if (!confirmed && tab_dirty) {
        const int pid            = pane.id;
        m_pending_discard_action = [this, pid, index] {
            if (auto* p = find_pane(pid))
                close_tab(*p, index, /*confirmed=*/true);
        };
        m_window->set_discard_confirm_open(true);
        return;
    }
    if (index == pane.active_tab && m_active_edit_tool != EditTool::None && m_edit_pane_id == pane.id)
        close_edit_tool(false);
    if (closing.pixels || !closing.path.empty()) {
        TabInfo snapshot = closing;
        snapshot.edits.clear();
        m_closed_tabs.emplace_back(index, std::move(snapshot));
    }
    if (pane.tabs.size() == 1)
        pane.filter = closing.filter;
    pane.tabs.erase(pane.tabs.begin() + index);

    if (pane.tabs.empty()) {
        if (m_panes.size() > 1) {
            close_split(pane.id);
            return;
        }
        pane.active_tab = -1;
        apply_pane_filter(pane);
        pane.dir.reset();
        pane.visible.clear();
        invalidate_sibling_caches(pane);
        pane.showing_empty       = false;
        pane.ui.viewport_message = slint::SharedString();
        clear_viewport_image(pane);
        rebuild_tab_model(pane);
        if (pane.id == m_focused_pane_id) {
            m_window->set_current_filename(slint::SharedString());
            m_window->set_thumb_entries_total(0);
            m_window->set_thumb_current_index(0);
            teardown_thumbstrip();
            update_favorite_button();
        }
        return;
    }

    const bool closing_active = (index == pane.active_tab);
    if (index < pane.active_tab)
        --pane.active_tab;
    else if (pane.active_tab >= static_cast<int>(pane.tabs.size()))
        pane.active_tab = static_cast<int>(pane.tabs.size()) - 1;
    rebuild_tab_model(pane);
    if (closing_active)
        show_tab(pane, pane.active_tab);
}

void AppController::restore_closed_tab() {
    if (m_closed_tabs.empty())
        return;
    auto [pos, info] = std::move(m_closed_tabs.back());
    m_closed_tabs.pop_back();
    auto& pane = focused_pane();
    const int insert_at = std::clamp(pos, 0, static_cast<int>(pane.tabs.size()));
    pane.tabs.insert(pane.tabs.begin() + insert_at, std::move(info));
    pane.active_tab = insert_at;
    rebuild_tab_model(pane);
    show_tab(pane, insert_at);
}

void AppController::cycle_tab(int direction) {
    auto& pane  = focused_pane();
    const int n = static_cast<int>(pane.tabs.size());
    if (n < 2)
        return;
    const int base = pane.active_tab < 0 ? 0 : pane.active_tab;
    switch_tab(pane, (base + direction + n) % n);
}

void AppController::select_tab_number(int number) {
    auto& pane  = focused_pane();
    const int n = static_cast<int>(pane.tabs.size());
    if (n == 0 || number < 1)
        return;
    const int target = (number == 9) ? (n - 1) : (number - 1);
    if (target < n)
        switch_tab(pane, target);
}

void AppController::move_active_tab(int direction) {
    auto& pane = focused_pane();
    const int n = static_cast<int>(pane.tabs.size());
    if (n < 2 || pane.active_tab < 0)
        return;
    const int to = std::clamp(pane.active_tab + direction, 0, n - 1);
    move_tab_between_panes(pane.id, pane.active_tab, pane.id, to);
}

void AppController::move_tab_between_panes(int src_pane_id, int src_idx, int dst_pane_id, int dst_idx) {
    auto* src = find_pane(src_pane_id);
    auto* dst = find_pane(dst_pane_id);
    if (!src || !dst)
        return;
    if (src_idx < 0 || src_idx >= static_cast<int>(src->tabs.size()))
        return;

    if (src_pane_id == dst_pane_id) {
        const int n = static_cast<int>(src->tabs.size());
        int to      = std::clamp(dst_idx, 0, n - 1);
        if (src_idx == to)
            return;
        TabInfo moved = std::move(src->tabs[static_cast<std::size_t>(src_idx)]);
        src->tabs.erase(src->tabs.begin() + src_idx);
        src->tabs.insert(src->tabs.begin() + to, std::move(moved));
        if (src->active_tab == src_idx)
            src->active_tab = to;
        else if (src_idx < src->active_tab && src->active_tab <= to)
            --src->active_tab;
        else if (to <= src->active_tab && src->active_tab < src_idx)
            ++src->active_tab;
        rebuild_tab_model(*src);
        return;
    }

    TabInfo moved             = std::move(src->tabs[static_cast<std::size_t>(src_idx)]);
    const bool src_was_active = (src_idx == src->active_tab);
    src->tabs.erase(src->tabs.begin() + src_idx);

    const int insert_pos = std::clamp(dst_idx, 0, static_cast<int>(dst->tabs.size()));
    dst->tabs.insert(dst->tabs.begin() + insert_pos, std::move(moved));
    dst->active_tab = insert_pos;
    rebuild_tab_model(*dst);

    const bool close_src = src->tabs.empty() && m_panes.size() > 1;
    if (!close_src) {
        if (src_idx < src->active_tab)
            --src->active_tab;
        else if (src->active_tab >= static_cast<int>(src->tabs.size()))
            src->active_tab = static_cast<int>(src->tabs.size()) - 1;
        rebuild_tab_model(*src);
        if (src_was_active && src->active_tab >= 0)
            show_tab(*src, src->active_tab);
    } else {
        close_split(src_pane_id);
    }

    focus_pane(dst_pane_id);
    if (auto* target = find_pane(dst_pane_id))
        show_tab(*target, target->active_tab);
}

void AppController::handle_viewport_drop(int target_pane_id, int zone, const slint::DataTransfer& data) {
    if (data.has_user_data()) {
        const auto ud = data.user_data();
        if (const auto* payload = std::any_cast<TabDragPayload>(&ud)) {
            if (zone != 0 && static_cast<int>(m_panes.size()) < kMAX_SPLIT_PANES) {
                const auto idx = pane_index_of(target_pane_id);
                if (!idx)
                    return;
                const float half            = m_panes[*idx].width_fraction * 0.5f;
                m_panes[*idx].width_fraction = half;
                const std::size_t insert_at  = (zone < 0) ? *idx : (*idx + 1);
                auto& created                = create_pane(insert_at);
                created.width_fraction       = half;
                const int new_id             = created.id;
                sync_pane_layout();
                move_tab_between_panes(payload->source_pane_id, payload->tab_index, new_id, 0);
                return;
            }
            if (auto* target = find_pane(target_pane_id))
                move_tab_between_panes(
                    payload->source_pane_id, payload->tab_index, target_pane_id, static_cast<int>(target->tabs.size()));
            return;
        }
    }

    auto* pane = find_pane(target_pane_id);
    if (!pane)
        return;
    focus_pane(pane->id);

    if (auto paths = data.file_paths(); paths && !paths->empty()) {
        if (paths->size() == 1) {
            const auto target = paths->front();
            const int pid     = pane->id;
            confirm_discard_edits(*pane, [this, pid, target] {
                if (auto* p = find_pane(pid))
                    open_path_in_pane(*p, target);
            });
        } else {
            open_files_in_pane(*pane, *paths);
        }
        return;
    }

    if (auto img = data.image()) {
        if (auto rgba = slint_image_to_rgba(*img))
            add_memory_tab(*pane, std::move(rgba), "Dropped image");
    }
}

// ---- Navigation ----

void AppController::go_next() {
    auto& pane = focused_pane();
    if (!pane.dir || pane.visible.empty())
        return;
    const int pid = pane.id;
    auto perform  = [this, pid] {
        auto* p = find_pane(pid);
        if (!p || !p->dir || p->visible.empty())
            return;
        clear_pane_edits(*p);
        if (p->current_file_deleted) {
            p->current_file_deleted = false;
            if (!p->deleted_file_has_successor)
                p->dir->jump_to(p->visible.front());
            refresh_current_image(*p);
            refresh_thumbstrip(true, std::nullopt);
            return;
        }
        const auto prev = p->dir->current_index();
        const auto cur  = display_index_of(*p, prev).value_or(0);
        const auto next = (cur + 1) % p->visible.size();
        p->dir->jump_to(sibling_at_display(*p, next));
        refresh_current_image(*p);
        refresh_thumbstrip(true, prev);
    };
    if (m_slideshow_active)
        perform();
    else
        confirm_discard_edits(pane, std::move(perform));
}

void AppController::go_prev() {
    auto& pane = focused_pane();
    if (!pane.dir || pane.visible.empty())
        return;
    const int pid = pane.id;
    auto perform  = [this, pid] {
        auto* p = find_pane(pid);
        if (!p || !p->dir || p->visible.empty())
            return;
        clear_pane_edits(*p);
        if (p->current_file_deleted) {
            p->current_file_deleted = false;
            const auto cur          = display_index_of(*p, p->dir->current_index()).value_or(0);
            const auto dest         = (cur == 0) ? (p->visible.size() - 1) : (cur - 1);
            p->dir->jump_to(sibling_at_display(*p, dest));
            refresh_current_image(*p);
            refresh_thumbstrip(true, std::nullopt);
            return;
        }
        const auto prev = p->dir->current_index();
        const auto cur  = display_index_of(*p, prev).value_or(0);
        const auto dest = (cur == 0) ? (p->visible.size() - 1) : (cur - 1);
        p->dir->jump_to(sibling_at_display(*p, dest));
        refresh_current_image(*p);
        refresh_thumbstrip(true, prev);
    };
    if (m_slideshow_active)
        perform();
    else
        confirm_discard_edits(pane, std::move(perform));
}

void AppController::jump_to(std::size_t display_index) {
    auto& pane = focused_pane();
    if (!pane.dir || display_index >= pane.visible.size())
        return;
    const auto target = sibling_at_display(pane, display_index);
    if (!pane.current_file_deleted && target == pane.dir->current_index())
        return;
    const int pid = pane.id;
    confirm_discard_edits(pane, [this, pid, display_index] {
        auto* p = find_pane(pid);
        if (!p || !p->dir || display_index >= p->visible.size())
            return;
        clear_pane_edits(*p);
        const auto dest         = sibling_at_display(*p, display_index);
        p->current_file_deleted = false;
        const auto prev         = p->dir->current_index();
        p->dir->jump_to(dest);
        refresh_current_image(*p);
        refresh_thumbstrip(false, prev);
    });
}

void AppController::go_first() {
    if (!focused_pane().visible.empty())
        jump_to(0);
}

void AppController::go_last() {
    const auto& v = focused_pane().visible;
    if (!v.empty())
        jump_to(v.size() - 1);
}

// ---- View, Panorama, Effects, Copy ----

void AppController::apply_pane_view(SplitPane& pane, bool fit, float zoom, float vx, float vy, bool propagate) {
    pane.fit_mode        = fit;
    pane.zoom_percent    = std::clamp(zoom, 1.0f, 5000.0f);
    pane.vp_x            = vx;
    pane.vp_y            = vy;
    pane.ui.fit_mode     = pane.fit_mode;
    pane.ui.zoom_percent = pane.zoom_percent;
    pane.ui.vp_x         = pane.vp_x;
    pane.ui.vp_y         = pane.vp_y;
    push_pane_ui(pane);

    if (pane.id == m_focused_pane_id)
        m_window->set_fit_mode(pane.fit_mode);

    if (propagate && m_sync_split_view) {
        for (auto& other : m_panes) {
            if (other.id == pane.id)
                continue;
            apply_pane_view(other, fit, zoom, vx, vy, false);
        }
    }
}

void AppController::apply_pane_orientation(SplitPane& pane, int rotation, bool flip_h, bool flip_v, bool propagate) {
    pane.rotation    = ((rotation % 360) + 360) % 360;
    pane.flip_h      = flip_h;
    pane.flip_v      = flip_v;
    pane.ui.rotation = static_cast<float>(pane.rotation);
    pane.ui.flip_h   = pane.flip_h;
    pane.ui.flip_v   = pane.flip_v;
    push_pane_ui(pane);

    if (pane.id == m_focused_pane_id) {
        m_window->set_flip_h(pane.flip_h);
        m_window->set_flip_v(pane.flip_v);
    }

    if (propagate && m_sync_split_view) {
        for (auto& other : m_panes) {
            if (other.id == pane.id)
                continue;
            apply_pane_orientation(other, rotation, flip_h, flip_v, false);
        }
    }
    m_window->window().request_redraw();
}

void AppController::set_fit_mode(bool fit) {
    auto& pane = focused_pane();
    apply_pane_view(pane, fit, fit ? 100.0f : pane.zoom_percent, fit ? 0.0f : pane.vp_x, fit ? 0.0f : pane.vp_y, true);
    m_window->window().request_redraw();
}

void AppController::zoom_100() {
    auto& pane        = focused_pane();
    const auto [w, h] = active_dimensions(pane);
    if (w <= 0 || h <= 0)
        return;
    const float img_w = static_cast<float>(w);
    const float img_h = static_cast<float>(h);
    const float vx    = std::max(0.0f, (img_w - pane.viewport_w) / 2.0f);
    const float vy    = std::max(0.0f, (img_h - pane.viewport_h) / 2.0f);
    apply_pane_view(pane, false, 100.0f, vx, vy, true);
    m_window->window().request_redraw();
}

void AppController::zoom_step(int direction) {
    auto& pane         = focused_pane();
    const float factor = direction > 0 ? kKEY_ZOOM_FACTOR : 1.0f / kKEY_ZOOM_FACTOR;
    if (pane.pano_cam.mode != PanoramaProjection::None) {
        on_panorama_zoomed(pane.id, factor);
        return;
    }

    const auto [w, h] = active_dimensions(pane);
    if (pane.showing_empty || w <= 0 || h <= 0)
        return;
    const float img_w = static_cast<float>(w);
    const float img_h = static_cast<float>(h);
    const float vw    = pane.viewport_w;
    const float vh    = pane.viewport_h;

    const float old_zoom = pane.fit_mode ? std::min(vw / img_w, vh / img_h) * 100.0f : pane.zoom_percent;
    const float new_zoom = std::clamp(old_zoom * factor, 1.0f, 5000.0f);
    if (new_zoom == old_zoom || (direction > 0) != (new_zoom > old_zoom))
        return;

    // Zoom about the viewport center, like the mouse wheel does about the cursor.
    const float old_vx = pane.fit_mode ? (img_w * old_zoom / 100.0f - vw) / 2.0f : pane.vp_x;
    const float old_vy = pane.fit_mode ? (img_h * old_zoom / 100.0f - vh) / 2.0f : pane.vp_y;
    const float k      = new_zoom / std::max(old_zoom, 0.001f);
    const float new_vx = (old_vx + vw / 2.0f) * k - vw / 2.0f;
    const float new_vy = (old_vy + vh / 2.0f) * k - vh / 2.0f;
    apply_pane_view(pane, false, new_zoom, new_vx, new_vy, true);
    m_window->window().request_redraw();
}

void AppController::pan_by(float dx, float dy) {
    auto& pane = focused_pane();
    if (pane.fit_mode || pane.showing_empty || pane.pano_cam.mode != PanoramaProjection::None)
        return;
    const float vx = pane.vp_x + dx * kKEY_PAN_STEP;
    const float vy = pane.vp_y + dy * kKEY_PAN_STEP;
    apply_pane_view(pane, false, pane.zoom_percent, vx, vy, true);
    m_window->window().request_redraw();
}

void AppController::copy_current_path() {
    const auto& pane = focused_pane();
    if (!pane.doc)
        return;
    std::string text;
    if (const auto* file = std::get_if<FileSource>(&pane.doc->source()))
        text = path_to_utf8(file->path);
    else if (const auto* entry = std::get_if<ArchiveSource>(&pane.doc->source()))
        text = path_to_utf8(entry->archive_path) + "/" + entry->entry_name;
    else
        return;
    clip::set_text(text);
    m_toasts->show(to_std(m_window->global<Strings>().get_copied_path()), ToastKind::Info);
}

void AppController::focus_adjacent_pane(int direction) {
    const auto index = pane_index_of(m_focused_pane_id);
    if (!index)
        return;
    const auto target = static_cast<std::ptrdiff_t>(*index) + direction;
    if (target < 0 || target >= static_cast<std::ptrdiff_t>(m_panes.size()))
        return;
    focus_pane(m_panes[static_cast<std::size_t>(target)].id);
}

void AppController::update_panorama_availability() {
    const auto& pane  = focused_pane();
    const auto [w, h] = active_dimensions(pane);
    const bool ok     = m_gpu->usable() && w > 0 && h > 0 && !pane.showing_empty &&
        is_panorama_compatible_aspect(w, h);
    m_window->set_panorama_enabled(ok);
}

void AppController::report_cpu_fallback(CpuFallbackReason reason) {
    if (!m_toasts)
        return;
    const auto& strings = m_window->global<Strings>();
    slint::SharedString text;
    switch (reason) {
        case CpuFallbackReason::NoOpenGL: text = strings.get_cpu_reason_no_opengl(); break;
        case CpuFallbackReason::MissingEntryPoints: text = strings.get_cpu_reason_missing_entry_points(); break;
        case CpuFallbackReason::ShaderBuildFailed: text = strings.get_cpu_reason_shader_build_failed(); break;
    }
    constexpr int kCpuFallbackToastMs = 6000;
    m_toasts->show(to_std(strings.invoke_cpu_fallback(text)), ToastKind::Warning, 0, {}, {}, kCpuFallbackToastMs);
}

void AppController::set_panorama_mode(PanoramaMode mode) {
    auto& pane         = focused_pane();
    const auto [w, h]  = active_dimensions(pane);
    const auto proj    = to_panorama_projection(mode);
    const bool allowed = proj == PanoramaProjection::None ||
        (m_gpu->usable() && w > 0 && h > 0 && is_panorama_compatible_aspect(w, h));
    if (!allowed)
        return;

    pane.pano_cam.mode = proj;
    if (proj != PanoramaProjection::None) {
        pane.pano_cam.yaw   = 0.0f;
        pane.pano_cam.pitch = 0.0f;
        pane.pano_cam.zoom  = 1.0f;
        clamp_panorama_camera(pane.pano_cam);
    }
    pane.ui.panorama_mode = to_panorama_mode(pane.pano_cam.mode);
    m_window->set_panorama_mode(pane.ui.panorama_mode);
    push_pane_ui(pane);
    m_gpu->set_panorama(pane.id, pane.pano_cam);
}

void AppController::on_panorama_dragged(int pane_id, float dx_px, float dy_px) {
    auto* pane = find_pane(pane_id);
    if (!pane || pane->pano_cam.mode == PanoramaProjection::None)
        return;
    const bool globe       = is_globe_projection(pane->pano_cam.mode);
    const float yaw_sign   = globe ? 1.0f : -1.0f;
    const float pitch_sign = globe ? 1.0f : (m_reverse_panorama_pitch ? 1.0f : -1.0f);
    pane->pano_cam.yaw += yaw_sign * dx_px * kPANO_DRAG_SENSITIVITY;
    pane->pano_cam.pitch += pitch_sign * dy_px * kPANO_DRAG_SENSITIVITY;
    clamp_panorama_camera(pane->pano_cam);
    m_gpu->set_panorama(pane->id, pane->pano_cam);
}

void AppController::on_panorama_zoomed(int pane_id, float factor) {
    auto* pane = find_pane(pane_id);
    if (!pane || pane->pano_cam.mode == PanoramaProjection::None)
        return;
    pane->pano_cam.zoom *= factor;
    clamp_panorama_camera(pane->pano_cam);
    m_gpu->set_panorama(pane->id, pane->pano_cam);
}

void AppController::set_channel_mode(ChannelMode mode) {
    auto& pane              = focused_pane();
    filter_state(pane).mode = mode;
    apply_pane_filter(pane, false);
}

void AppController::set_heatmap(bool enabled) {
    auto& pane                 = focused_pane();
    filter_state(pane).heatmap = enabled;
    apply_pane_filter(pane, false);
}

void AppController::apply_effect() {
    auto& pane                = focused_pane();
    filter_state(pane).params = m_window->get_filter_params();
    apply_pane_filter(pane, false);
}

void AppController::reset_active_filter_params() {
    auto& pane            = focused_pane();
    auto& state           = filter_state(pane);
    const channel::Params def{};
    switch (state.mode) {
        case ChannelMode::HighPass: state.params.high_pass_radius = def.high_pass_radius; break;
        case ChannelMode::Dog:
            state.params.dog_fine   = def.dog_fine;
            state.params.dog_coarse = def.dog_coarse;
            break;
        case ChannelMode::SobelEdge: state.params.sobel_smoothing = def.sobel_smoothing; break;
        case ChannelMode::AdaptiveBinary:
            state.params.adaptive_block_percent = def.adaptive_block_percent;
            state.params.adaptive_offset        = def.adaptive_offset;
            break;
        case ChannelMode::Superpixels:
            state.params.superpixel_count       = def.superpixel_count;
            state.params.superpixel_iterations  = def.superpixel_iterations;
            state.params.superpixel_compactness = def.superpixel_compactness;
            break;
        case ChannelMode::Lsb: state.params.lsb_bit = def.lsb_bit; break;
        case ChannelMode::Median: state.params.median_radius = def.median_radius; break;
        case ChannelMode::Clahe:
            state.params.clahe_tile = def.clahe_tile;
            state.params.clahe_clip = def.clahe_clip;
            break;
        case ChannelMode::Threshold:
            state.params.threshold_value = def.threshold_value;
            state.params.threshold_luma  = def.threshold_luma;
            break;
        case ChannelMode::HueSweep:
            state.params.hue_center       = def.hue_center;
            state.params.hue_width        = def.hue_width;
            state.params.hue_hide_outside = def.hue_hide_outside;
            break;
        case ChannelMode::LumSweep:
            state.params.lum_center       = def.lum_center;
            state.params.lum_width        = def.lum_width;
            state.params.lum_hide_outside = def.lum_hide_outside;
            break;
        default: return;
    }
    m_window->set_filter_params(state.params);
    apply_pane_filter(pane, false);
    persist_state();
}

AppController::FilterState& AppController::filter_state(SplitPane& pane) {
    if (pane.active_tab >= 0 && pane.active_tab < static_cast<int>(pane.tabs.size()))
        return pane.tabs[static_cast<std::size_t>(pane.active_tab)].filter;
    return pane.filter;
}

const AppController::FilterState& AppController::filter_state(const SplitPane& pane) const {
    if (pane.active_tab >= 0 && pane.active_tab < static_cast<int>(pane.tabs.size()))
        return pane.tabs[static_cast<std::size_t>(pane.active_tab)].filter;
    return pane.filter;
}

AppController::FilterState AppController::new_tab_filter() const {
    FilterState state;
    state.params = m_window->get_filter_params();
    return state;
}

bool AppController::histogram_enabled(const SplitPane& pane) const {
    return filter_state(pane).mode == ChannelMode::Histogram;
}

bool AppController::vectorscope_enabled(const SplitPane& pane) const {
    return filter_state(pane).mode == ChannelMode::Vectorscope;
}

void AppController::apply_pane_filter(SplitPane& pane, bool sync_controls) {
    const auto& state = filter_state(pane);
    auto scope        = GpuImageView::Scope::None;
    if (state.mode == ChannelMode::Histogram)
        scope = GpuImageView::Scope::Histogram;
    else if (state.mode == ChannelMode::Vectorscope)
        scope = GpuImageView::Scope::Vectorscope;

    pane.ui.channel_mode    = state.mode;
    pane.ui.heatmap_enabled = state.heatmap;

    m_gpu->set_effect(pane.id, to_channel_mode(state.mode, state.params), state.heatmap, to_params(state.params));
    if (m_gpu->usable())
        m_gpu->set_scope(pane.id, scope);
    update_pane_scopes(pane);
    push_pane_ui(pane);

    if (sync_controls && pane.id == m_focused_pane_id)
        sync_filter_controls();
}

void AppController::sync_filter_controls() {
    const auto& state = filter_state(focused_pane());
    m_window->set_channel_mode(state.mode);
    m_window->set_heatmap_enabled(state.heatmap);
    m_window->set_filter_params(state.params);
}

void AppController::request_copy_current() {
    const auto& pane = focused_pane();
    if (!pane.doc)
        return;

    const auto& state = filter_state(pane);

    CopyFingerprint fp;
    fp.source_key = source_key(pane.doc->source());
    fp.doc_gen    = pane.doc_gen;
    fp.mode       = to_channel_mode(state.mode, state.params);
    fp.heatmap    = state.heatmap;
    fp.params     = to_params(state.params);
    fp.rotation   = pane.rotation;
    fp.flip_h     = pane.flip_h;
    fp.flip_v     = pane.flip_v;

    const auto gen = m_clipboard_copy.begin_request(fp);
    if (!gen)
        return;

    auto raw          = pane.doc->pixels_shared();
    auto edited_cache = pane.edited_pixels;
    auto actions      = edit_history(pane).actions();
    auto preview      = active_edit_preview(pane);
    const int rot     = pane.rotation;
    const bool fh     = pane.flip_h;
    const bool fv     = pane.flip_v;

    auto finish = [this, gen = *gen, raw = std::move(raw), edited_cache = std::move(edited_cache),
                      actions = std::move(actions), preview = std::move(preview), rot, fh, fv](
                      std::shared_ptr<const colors::RgbaBuffer> shown) {
        if (shown && shown->valid()) {
            m_clipboard_copy.submit_pixels(gen, std::move(shown), rot, fh, fv);
            return;
        }
        auto fallback = edited_cache;
        if (!fallback && (!actions.empty() || preview))
            fallback = std::make_shared<colors::RgbaBuffer>(edit::apply_edit_stack(*raw, actions, preview));
        else if (!fallback)
            fallback = raw;
        m_clipboard_copy.submit_pixels(gen, std::move(fallback), rot, fh, fv);
    };

    if (m_gpu->usable())
        m_gpu->read_filtered(pane.id, std::move(finish));
    else
        finish(nullptr);
}

void AppController::request_save_as() {
    auto& pane = focused_pane();
    if (!pane.doc || pane.showing_empty || m_video->active())
        return;

    const auto& strings  = m_window->global<Strings>();
    const auto suggested = suggested_save_copy_path(pane.doc->source(), m_last_open_directory);
    pfd::save_file dialog(
        to_std(strings.get_save_dialog_title()), path_to_utf8(suggested), encode::save_dialog_filters());
    const auto dest_utf8 = dialog.result();
    if (dest_utf8.empty())
        return;

    const auto dest = path_from_utf8(dest_utf8);
    if (const auto* f = std::get_if<FileSource>(&pane.doc->source())) {
        if (paths_refer_to_same_file(dest, f->path)) {
            m_toasts->show(to_std(strings.get_save_overwrite_blocked()), ToastKind::Error);
            return;
        }
    }

    const auto ext = butil::lower(path_to_utf8(dest.extension()));
    if (!encode::is_writable_extension(ext)) {
        m_toasts->show(to_std(strings.get_save_unsupported_format()), ToastKind::Error);
        return;
    }

    if (m_active_edit_tool != EditTool::None && m_active_edit_tool != EditTool::Crop && m_edit_pane_id == pane.id) {
        if (auto preview = current_edit_action(/*include_crop=*/false)) {
            edit_history(pane).push(std::move(*preview));
            close_edit_tool(/*restore_pixels=*/false);
            refresh_edited_pixels(pane, false);
        }
    }

    auto raw          = pane.doc->pixels_shared();
    auto edited_cache = pane.edited_pixels;
    auto actions      = edit_history(pane).actions();
    if (!raw || !raw->valid()) {
        m_toasts->show(to_std(strings.get_save_failed()), ToastKind::Error);
        return;
    }

    const int rot      = pane.rotation;
    const bool fh      = pane.flip_h;
    const bool fv      = pane.flip_v;
    const int pane_id  = pane.id;
    const auto doc_gen = pane.doc_gen;
    auto alive         = m_alive;

    auto finish = [this, alive, dest, raw = std::move(raw), edited_cache = std::move(edited_cache),
                      actions = std::move(actions), rot, fh, fv, pane_id, doc_gen](
                      std::shared_ptr<const colors::RgbaBuffer> shown) {
        std::thread([this, alive, dest, shown = std::move(shown), raw = std::move(raw),
                        edited_cache = std::move(edited_cache), actions = std::move(actions), rot, fh, fv, pane_id,
                        doc_gen] {
            std::shared_ptr<const colors::RgbaBuffer> src;
            if (shown && shown->valid())
                src = std::move(shown);
            else if (edited_cache && edited_cache->valid())
                src = std::move(edited_cache);
            else if (!actions.empty())
                src = std::make_shared<colors::RgbaBuffer>(edit::apply_edit_stack(*raw, actions));
            else
                src = std::move(raw);
            const auto oriented = colors::apply_orientation(*src, rot, fh, fv);
            const auto res      = encode::save_image(oriented, dest);
            slint::invoke_from_event_loop([this, alive, dest, res, pane_id, doc_gen] {
                if (!alive->load(std::memory_order_acquire))
                    return;
                const auto& strs = m_window->global<Strings>();
                if (res.ok()) {
                    if (auto* p = find_pane(pane_id); p && p->doc_gen == doc_gen) {
                        edit_history(*p).mark_saved();
                        update_dirty_indicators(*p);
                    }
                    m_toasts->show(
                        to_std(strs.invoke_save_succeeded(slint::SharedString(open_target_name(dest)))),
                        ToastKind::Success);
                } else if (res.error == encode::Error::UnsupportedFormat) {
                    m_toasts->show(to_std(strs.get_save_unsupported_format()), ToastKind::Error);
                } else {
                    m_toasts->show(to_std(strs.get_save_failed()), ToastKind::Error);
                }
            });
        }).detach();
    };

    if (m_gpu->usable())
        m_gpu->read_filtered(pane.id, std::move(finish));
    else
        finish(nullptr);
}

// ---- Non-destructive image editing ----

edit::EditHistory& AppController::edit_history(SplitPane& pane) {
    if (pane.active_tab >= 0 && pane.active_tab < static_cast<int>(pane.tabs.size()))
        return pane.tabs[static_cast<std::size_t>(pane.active_tab)].edits;
    return pane.edits;
}

const edit::EditHistory& AppController::edit_history(const SplitPane& pane) const {
    if (pane.active_tab >= 0 && pane.active_tab < static_cast<int>(pane.tabs.size()))
        return pane.tabs[static_cast<std::size_t>(pane.active_tab)].edits;
    return pane.edits;
}

bool AppController::gpu_edits_enabled(const SplitPane& pane) const noexcept {
    return m_gpu && m_gpu->usable() && !m_edits_on_cpu && !pane.edits_on_cpu;
}

std::optional<edit::EditAction> AppController::active_edit_preview(const SplitPane& pane) const {
    if (m_active_edit_tool == EditTool::None || m_edit_pane_id != pane.id || m_active_edit_tool == EditTool::Crop)
        return std::nullopt;
    return current_edit_action(/*include_crop=*/false);
}

bool AppController::has_gpu_edits(const SplitPane& pane) const {
    return !edit_history(pane).actions().empty() || active_edit_preview(pane).has_value();
}

std::pair<int, int> AppController::active_dimensions(const SplitPane& pane) const {
    if (!pane.doc)
        return {0, 0};
    if (pane.edited_pixels && pane.edited_pixels->valid())
        return {pane.edited_pixels->width, pane.edited_pixels->height};
    return edit::edited_dimensions(
        pane.doc->width(), pane.doc->height(), edit_history(pane).actions(), active_edit_preview(pane));
}

std::pair<int, int> AppController::edit_base_dimensions(const SplitPane& pane) const {
    if (!pane.doc)
        return {0, 0};
    return edit::edited_dimensions(pane.doc->width(), pane.doc->height(), edit_history(pane).actions());
}

std::shared_ptr<const colors::RgbaBuffer> AppController::cpu_edited_pixels(const SplitPane& pane) const {
    if (!pane.doc)
        return nullptr;
    if (pane.edited_pixels && pane.edited_pixels->valid())
        return pane.edited_pixels;
    const auto& actions = edit_history(pane).actions();
    const auto preview  = active_edit_preview(pane);
    if (actions.empty() && !preview)
        return pane.doc->pixels_shared();
    return std::make_shared<colors::RgbaBuffer>(edit::apply_edit_stack(pane.doc->pixels(), actions, preview));
}

std::shared_ptr<const colors::RgbaBuffer> AppController::active_pixels(const SplitPane& pane) const {
    if (pane.edited_pixels && pane.edited_pixels->valid())
        return pane.edited_pixels;
    return pane.doc ? pane.doc->pixels_shared() : nullptr;
}

bool AppController::has_active_edit_preview(const SplitPane& pane) const {
    if (m_active_edit_tool == EditTool::None || m_edit_pane_id != pane.id)
        return false;
    return current_edit_action(/*include_crop=*/true).has_value();
}

bool AppController::has_unsaved_edits(const SplitPane& pane) const {
    return edit_history(pane).is_dirty() || has_active_edit_preview(pane);
}

void AppController::update_dirty_indicators(SplitPane& pane) {
    rebuild_tab_model(pane);
    if (pane.id == m_focused_pane_id)
        m_window->set_current_dirty(has_unsaved_edits(pane));
}

void AppController::clear_pane_edits(SplitPane& pane) {
    if (m_active_edit_tool != EditTool::None && m_edit_pane_id == pane.id)
        close_edit_tool(/*restore_pixels=*/false);
    edit_history(pane).clear();
    pane.edited_pixels.reset();
    pane.gpu_hover_pixels.reset();
    pane.gpu_hover_gen     = 0;
    pane.gpu_hover_pending = false;
    if (m_gpu)
        m_gpu->set_edits(pane.id, {}, std::nullopt);
    update_dirty_indicators(pane);
}

void AppController::rebuild_edit_base_cache(const SplitPane& pane) {
    if (!pane.doc) {
        m_edit_base_pixels.reset();
        return;
    }
    const auto& actions = edit_history(pane).actions();
    if (actions.empty()) {
        m_edit_base_pixels = pane.doc->pixels_shared();
        return;
    }
    if (gpu_edits_enabled(pane)) {
        m_edit_base_pixels.reset();
        if (m_active_edit_tool != EditTool::Curves && m_active_edit_tool != EditTool::Levels)
            return;
        const int pane_id     = pane.id;
        const auto doc_gen    = pane.doc_gen;
        const auto edit_count = actions.size();
        m_gpu->set_edits(pane.id, actions, active_edit_preview(pane));
        m_gpu->read_edit_base(pane.id,
            [this, pane_id, doc_gen, edit_count](std::shared_ptr<const colors::RgbaBuffer> base) {
                auto* p = find_pane(pane_id);
                if (!p || !p->doc || p->doc_gen != doc_gen || edit_history(*p).actions().size() != edit_count)
                    return;
                if (base && base->valid()) {
                    m_edit_base_pixels = std::move(base);
                } else {
                    m_edit_base_pixels = std::make_shared<colors::RgbaBuffer>(
                        edit::apply_edit_stack(p->doc->pixels(), edit_history(*p).actions()));
                }
                if (m_active_edit_tool == EditTool::Curves && m_edit_pane_id == pane_id)
                    sync_edit_curves_ui();
                else if (m_active_edit_tool == EditTool::Levels && m_edit_pane_id == pane_id)
                    sync_edit_levels_ui();
            });
        return;
    }
    m_edit_base_pixels = std::make_shared<colors::RgbaBuffer>(
        edit::apply_edit_stack(pane.doc->pixels(), actions));
}

void AppController::refresh_edited_pixels(SplitPane& pane, bool use_base_cache) {
    if (!pane.doc)
        return;

    const auto& actions = edit_history(pane).actions();
    const auto preview  = active_edit_preview(pane);

    pane.gpu_hover_pixels.reset();
    pane.gpu_hover_gen     = 0;
    pane.gpu_hover_pending = false;
    ++pane.doc_gen;

    if (gpu_edits_enabled(pane)) {
        pane.edited_pixels.reset();
        m_gpu->set_edits(pane.id, actions, preview);
    } else {
        if (m_gpu)
            m_gpu->set_edits(pane.id, {}, std::nullopt);
        if (actions.empty() && !preview) {
            pane.edited_pixels.reset();
        } else if (use_base_cache && m_edit_base_pixels && m_edit_base_pixels->valid()) {
            if (preview) {
                pane.edited_pixels = std::make_shared<colors::RgbaBuffer>(
                    edit::apply_edit_action(*m_edit_base_pixels, *preview));
            } else {
                pane.edited_pixels = m_edit_base_pixels;
            }
        } else {
            pane.edited_pixels = std::make_shared<colors::RgbaBuffer>(
                edit::apply_edit_stack(pane.doc->pixels(), actions, preview));
        }
        show_document_pixels(pane);
    }

    const auto [w, h]      = active_dimensions(pane);
    pane.ui.image_width    = w;
    pane.ui.image_height   = h;
    pane.last_checker_cell = 0;
    pane.last_checker_w    = 0;
    pane.last_checker_h    = 0;

    if (pane.pano_cam.mode != PanoramaProjection::None && !is_panorama_compatible_aspect(w, h)) {
        pane.pano_cam         = {};
        pane.ui.panorama_mode = PanoramaMode::Disabled;
        m_gpu->set_panorama(pane.id, pane.pano_cam);
    }

    update_pane_scopes(pane);
    update_dirty_indicators(pane);
    if (pane.hover_inside && (m_window->get_show_hover_info() || m_window->get_mark_current_color()))
        update_hover_info(pane, pane.hover_inside, pane.hover_x, pane.hover_y);

    if (pane.id == m_focused_pane_id) {
        m_window->set_image_width(w);
        m_window->set_image_height(h);
        m_window->set_panorama_mode(pane.ui.panorama_mode);
        update_panorama_availability();
        refresh_metadata();
    }
    m_window->window().request_redraw();
}

std::optional<edit::EditAction> AppController::current_edit_action(bool include_crop) const {
    const auto p = m_window->get_edit_params();
    switch (m_active_edit_tool) {
        case EditTool::Crop: {
            if (!include_crop)
                return std::nullopt;
            edit::CropEdit c{p.crop_x, p.crop_y, p.crop_w, p.crop_h};
            if (c.is_identity())
                return std::nullopt;
            return c;
        }
        case EditTool::BrightnessContrast: {
            edit::BrightnessContrastEdit bc{p.brightness, p.gamma, p.contrast};
            if (bc.is_identity())
                return std::nullopt;
            return bc;
        }
        case EditTool::Hsv: {
            edit::HsvEdit h{p.hsv_hue, p.hsv_saturation, p.hsv_value};
            if (h.is_identity())
                return std::nullopt;
            return h;
        }
        case EditTool::Curves: {
            if (m_draft_curves.is_identity())
                return std::nullopt;
            return m_draft_curves;
        }
        case EditTool::Levels: {
            if (m_draft_levels.is_identity())
                return std::nullopt;
            return m_draft_levels;
        }
        case EditTool::ColorBalance: {
            edit::ColorBalanceEdit cb{p.cb_red, p.cb_green, p.cb_blue, p.cb_preserve_luma};
            if (cb.is_identity())
                return std::nullopt;
            return cb;
        }
        case EditTool::Vibrance: {
            edit::VibranceEdit v{p.vibrance, p.vibrance_saturation};
            if (v.is_identity())
                return std::nullopt;
            return v;
        }
        case EditTool::None:
        default: return std::nullopt;
    }
}

void AppController::sync_edit_can_apply() {
    m_window->set_edit_can_apply(current_edit_action(/*include_crop=*/true).has_value());
}

void AppController::sync_edit_curves_ui() {
    auto p          = m_window->get_edit_params();
    const auto ch   = static_cast<std::size_t>(std::clamp(p.curves_channel, 0, 3));
    const auto& pts = m_draft_curves.channels[ch];

    m_window->set_edit_curve_path(slint::SharedString(edit::build_curve_svg_path(pts, kCURVE_VIEW_W, kCURVE_VIEW_H)));
    std::vector<CurvePointItem> items;
    items.reserve(pts.size());
    for (const auto& pt : pts)
        items.push_back(CurvePointItem{pt.x, pt.y});
    m_window->set_edit_curve_points(std::make_shared<slint::VectorModel<CurvePointItem>>(std::move(items)));

    if (m_edit_base_pixels && m_edit_base_pixels->valid()) {
        m_window->set_edit_hist_path(slint::SharedString(edit::build_channel_histogram_path(
            *m_edit_base_pixels, m_draft_curves.space, static_cast<int>(ch), kCURVE_VIEW_W, kCURVE_VIEW_H)));
    } else {
        m_window->set_edit_hist_path(slint::SharedString());
    }
    sync_edit_can_apply();
}

void AppController::sync_edit_levels_ui() {
    auto p        = m_window->get_edit_params();
    const auto ch = static_cast<std::size_t>(std::clamp(p.levels_channel, 0, 3));
    const auto& l = m_draft_levels.channels[ch];

    p.levels_in_black  = l.in_black;
    p.levels_gamma     = l.gamma;
    p.levels_in_white  = l.in_white;
    p.levels_out_black = l.out_black;
    p.levels_out_white = l.out_white;
    m_window->set_edit_params(p);

    if (m_edit_base_pixels && m_edit_base_pixels->valid()) {
        m_window->set_edit_hist_path(slint::SharedString(edit::build_channel_histogram_path(
            *m_edit_base_pixels, m_draft_levels.space, static_cast<int>(ch), kLEVELS_HIST_W, kLEVELS_HIST_H)));
    } else {
        m_window->set_edit_hist_path(slint::SharedString());
    }
    sync_edit_can_apply();
}

void AppController::select_edit_tool(EditTool tool) {
    auto& pane = focused_pane();
    if (!pane.doc || pane.showing_empty || m_video->active())
        return;

    if (tool == EditTool::None || (tool == m_active_edit_tool && m_edit_pane_id == pane.id)) {
        close_edit_tool(/*restore_pixels=*/true);
        return;
    }

    if (m_active_edit_tool != EditTool::None)
        close_edit_tool(/*restore_pixels=*/true);

    m_active_edit_tool = tool;
    m_edit_pane_id     = pane.id;
    m_draft_curves     = edit::CurvesEdit{};
    m_draft_levels     = edit::LevelsEdit{};
    m_active_curve_pt  = -1;

    rebuild_edit_base_cache(pane);
    const auto [w, h] = edit_base_dimensions(pane);

    m_window->set_edit_params(default_edit_params(w, h));
    m_window->set_active_edit_tool(tool);
    m_window->set_edit_curve_path(slint::SharedString());
    m_window->set_edit_hist_path(slint::SharedString());
    m_window->set_edit_curve_points(std::make_shared<slint::VectorModel<CurvePointItem>>());

    if (tool == EditTool::Curves)
        sync_edit_curves_ui();
    else if (tool == EditTool::Levels)
        sync_edit_levels_ui();
    else
        sync_edit_can_apply();
}

void AppController::close_edit_tool(bool restore_pixels) {
    if (m_active_edit_tool == EditTool::None)
        return;
    const int prev_pane_id = m_edit_pane_id;
    m_active_edit_tool     = EditTool::None;
    m_edit_pane_id         = 0;
    m_active_curve_pt      = -1;
    m_draft_curves.reset_all();
    m_draft_levels.reset_all();
    m_edit_base_pixels.reset();

    m_window->set_active_edit_tool(EditTool::None);
    m_window->set_edit_can_apply(false);
    m_window->set_edit_curve_path(slint::SharedString());
    m_window->set_edit_hist_path(slint::SharedString());
    m_window->set_edit_curve_points(std::make_shared<slint::VectorModel<CurvePointItem>>());

    if (restore_pixels) {
        if (auto* pane = find_pane(prev_pane_id); pane && pane->doc)
            refresh_edited_pixels(*pane, /*use_base_cache=*/false);
    }
}

void AppController::reset_active_edit() {
    auto* pane = find_pane(m_edit_pane_id);
    if (!pane || !pane->doc || m_active_edit_tool == EditTool::None)
        return;

    const auto [w, h] = edit_base_dimensions(*pane);
    auto p            = default_edit_params(w, h);

    if (m_active_edit_tool == EditTool::Curves) {
        const auto cur = m_window->get_edit_params();
        p.curves_space   = cur.curves_space;
        p.curves_channel = cur.curves_channel;
        m_draft_curves.reset_all();
        m_draft_curves.space = to_edit_color_space(p.curves_space);
        m_active_curve_pt    = -1;
        m_window->set_edit_params(p);
        sync_edit_curves_ui();
    } else if (m_active_edit_tool == EditTool::Levels) {
        const auto cur = m_window->get_edit_params();
        p.levels_space   = cur.levels_space;
        p.levels_channel = cur.levels_channel;
        m_draft_levels.reset_all();
        m_draft_levels.space = to_edit_color_space(p.levels_space);
        m_window->set_edit_params(p);
        sync_edit_levels_ui();
    } else {
        m_window->set_edit_params(p);
        sync_edit_can_apply();
    }

    refresh_edited_pixels(*pane, /*use_base_cache=*/true);
}

void AppController::apply_active_edit() {
    auto* pane = find_pane(m_edit_pane_id);
    if (!pane || !pane->doc || m_active_edit_tool == EditTool::None)
        return;
    auto action = current_edit_action(/*include_crop=*/true);
    if (!action)
        return;

    edit_history(*pane).push(std::move(*action));
    close_edit_tool(/*restore_pixels=*/false);
    refresh_edited_pixels(*pane, /*use_base_cache=*/false);
}

void AppController::open_resize_dialog() {
    auto& pane = focused_pane();
    if (!pane.doc || pane.showing_empty || m_video->active())
        return;
    if (m_active_edit_tool != EditTool::None)
        close_edit_tool(/*restore_pixels=*/true);

    const auto [w, h] = edit_base_dimensions(pane);
    if (w <= 0 || h <= 0)
        return;

    m_resize_pane_id = pane.id;
    m_resize_base_w  = w;
    m_resize_base_h  = h;
    m_resize_w       = w;
    m_resize_h       = h;
    m_resize_linked  = true;
    sync_resize_dialog();
    m_window->set_resize_method(to_ui_resize_method(m_resize_method));
    m_window->set_resize_open(true);
}

void AppController::close_resize_dialog() {
    m_resize_pane_id = 0;
    m_window->set_resize_open(false);
}

void AppController::sync_resize_dialog() {
    m_window->set_resize_width(static_cast<float>(m_resize_w));
    m_window->set_resize_height(static_cast<float>(m_resize_h));
    m_window->set_resize_linked(m_resize_linked);
}

void AppController::on_resize_edited(float value, bool is_width) {
    constexpr float kMAX_TYPED = 1.0e6f;
    const int v                = static_cast<int>(std::lround(std::clamp(value, 0.0f, kMAX_TYPED)));
    std::tie(m_resize_w, m_resize_h) = edit::resize_dimensions(
        m_resize_base_w, m_resize_base_h, v, is_width, is_width ? m_resize_h : m_resize_w, m_resize_linked);
    sync_resize_dialog();
}

void AppController::on_resize_link_toggled() {
    m_resize_linked = !m_resize_linked;
    if (m_resize_linked) {
        std::tie(m_resize_w, m_resize_h) =
            edit::resize_dimensions(m_resize_base_w, m_resize_base_h, m_resize_w, true, m_resize_h, true);
    }
    sync_resize_dialog();
}

void AppController::confirm_resize() {
    auto* pane = find_pane(m_resize_pane_id);
    close_resize_dialog();
    if (!pane || !pane->doc)
        return;
    if (m_resize_w == m_resize_base_w && m_resize_h == m_resize_base_h)
        return;

    edit_history(*pane).push(edit::ResizeEdit{m_resize_w, m_resize_h, m_resize_method});
    refresh_edited_pixels(*pane, /*use_base_cache=*/false);
}

void AppController::on_edit_params_changed() {
    auto* pane = find_pane(m_edit_pane_id);
    if (!pane || !pane->doc || m_active_edit_tool == EditTool::None)
        return;

    if (m_active_edit_tool == EditTool::Levels) {
        const auto p  = m_window->get_edit_params();
        const auto ch = static_cast<std::size_t>(std::clamp(p.levels_channel, 0, 3));
        auto& l       = m_draft_levels.channels[ch];
        l.in_black    = std::clamp(p.levels_in_black, 0.0f, 0.99f);
        l.in_white    = std::clamp(p.levels_in_white, l.in_black + 0.01f, 1.0f);
        l.gamma       = std::clamp(p.levels_gamma, 0.1f, 10.0f);
        l.out_black   = std::clamp(p.levels_out_black, 0.0f, 1.0f);
        l.out_white   = std::clamp(p.levels_out_white, 0.0f, 1.0f);
    }

    sync_edit_can_apply();
    if (m_active_edit_tool != EditTool::Crop)
        refresh_edited_pixels(*pane, /*use_base_cache=*/true);
    else
        update_dirty_indicators(*pane);
}

void AppController::on_crop_changed(float x, float y, float w, float h) {
    auto* pane = find_pane(m_edit_pane_id);
    if (!pane || !pane->doc || m_active_edit_tool != EditTool::Crop)
        return;

    const float cw = std::clamp(w, kMIN_CROP_SIZE, 1.0f);
    const float ch = std::clamp(h, kMIN_CROP_SIZE, 1.0f);
    const float cx = std::clamp(x, 0.0f, 1.0f - cw);
    const float cy = std::clamp(y, 0.0f, 1.0f - ch);

    const auto [img_w, img_h] = edit_base_dimensions(*pane);
    const auto rect           = edit::crop_rect(img_w, img_h, edit::CropEdit{cx, cy, cw, ch});

    auto p      = m_window->get_edit_params();
    p.crop_x    = cx;
    p.crop_y    = cy;
    p.crop_w    = cw;
    p.crop_h    = ch;
    p.crop_px_w = rect.w;
    p.crop_px_h = rect.h;
    m_window->set_edit_params(p);
    sync_edit_can_apply();
    update_dirty_indicators(*pane);
}

void AppController::on_curves_space_changed(EditColorSpace space) {
    auto* pane = find_pane(m_edit_pane_id);
    if (!pane || m_active_edit_tool != EditTool::Curves)
        return;
    auto p           = m_window->get_edit_params();
    p.curves_space   = space;
    p.curves_channel = 0;
    m_window->set_edit_params(p);

    m_draft_curves.reset_all();
    m_draft_curves.space = to_edit_color_space(space);
    m_active_curve_pt    = -1;
    sync_edit_curves_ui();
    refresh_edited_pixels(*pane, /*use_base_cache=*/true);
}

void AppController::on_curves_channel_changed(int channel) {
    if (m_active_edit_tool != EditTool::Curves)
        return;
    auto p           = m_window->get_edit_params();
    p.curves_channel = std::clamp(channel, 0, 3);
    m_window->set_edit_params(p);
    m_active_curve_pt = -1;
    sync_edit_curves_ui();
}

void AppController::on_curve_point_down(float x, float y) {
    auto* pane = find_pane(m_edit_pane_id);
    if (!pane || m_active_edit_tool != EditTool::Curves)
        return;

    const auto p  = m_window->get_edit_params();
    const auto ch = static_cast<std::size_t>(std::clamp(p.curves_channel, 0, 3));
    auto& pts     = m_draft_curves.channels[ch];

    const float nx = std::clamp(x, 0.0f, 1.0f);
    const float ny = std::clamp(y, 0.0f, 1.0f);

    int best_idx    = -1;
    float best_dist = kCURVE_HIT_RADIUS;
    for (std::size_t i = 0; i < pts.size(); ++i) {
        const float d = std::hypot(pts[i].x - nx, pts[i].y - ny);
        if (d < best_dist) {
            best_dist = d;
            best_idx  = static_cast<int>(i);
        }
    }

    if (best_idx >= 0) {
        m_active_curve_pt = best_idx;
    } else if (pts.size() < edit::kMAX_CURVE_POINTS) {
        const float cx = std::clamp(nx, kCURVE_MIN_X_GAP, 1.0f - kCURVE_MIN_X_GAP);
        auto it        = std::ranges::lower_bound(pts, cx, {}, &edit::CurvePoint::x);
        if (it != pts.end() && std::abs(it->x - cx) < kCURVE_MIN_X_GAP) {
            m_active_curve_pt = static_cast<int>(it - pts.begin());
        } else {
            auto inserted     = pts.insert(it, edit::CurvePoint{cx, ny});
            m_active_curve_pt = static_cast<int>(inserted - pts.begin());
        }
    }

    sync_edit_curves_ui();
    refresh_edited_pixels(*pane, /*use_base_cache=*/true);
}

void AppController::on_curve_point_move(float x, float y) {
    auto* pane = find_pane(m_edit_pane_id);
    if (!pane || m_active_edit_tool != EditTool::Curves || m_active_curve_pt < 0)
        return;

    const auto p  = m_window->get_edit_params();
    const auto ch = static_cast<std::size_t>(std::clamp(p.curves_channel, 0, 3));
    auto& pts     = m_draft_curves.channels[ch];
    const auto idx = static_cast<std::size_t>(m_active_curve_pt);
    if (idx >= pts.size())
        return;

    float min_x = 0.0f;
    float max_x = 1.0f;
    if (idx == 0) {
        max_x = pts.size() > 1 ? std::max(0.0f, pts[1].x - kCURVE_MIN_X_GAP) : 0.0f;
    } else if (idx + 1 == pts.size()) {
        min_x = pts.size() > 1 ? std::min(1.0f, pts[idx - 1].x + kCURVE_MIN_X_GAP) : 1.0f;
    } else {
        min_x = pts[idx - 1].x + kCURVE_MIN_X_GAP;
        max_x = pts[idx + 1].x - kCURVE_MIN_X_GAP;
    }

    pts[idx].x = std::clamp(x, min_x, std::max(min_x, max_x));
    pts[idx].y = std::clamp(y, 0.0f, 1.0f);

    sync_edit_curves_ui();
    refresh_edited_pixels(*pane, /*use_base_cache=*/true);
}

void AppController::on_curve_point_up() {
    m_active_curve_pt = -1;
}

void AppController::on_curve_point_remove(float x, float y) {
    auto* pane = find_pane(m_edit_pane_id);
    if (!pane || m_active_edit_tool != EditTool::Curves)
        return;

    const auto p  = m_window->get_edit_params();
    const auto ch = static_cast<std::size_t>(std::clamp(p.curves_channel, 0, 3));
    auto& pts     = m_draft_curves.channels[ch];
    if (pts.size() <= 2)
        return;

    int best_idx    = -1;
    float best_dist = kCURVE_HIT_RADIUS * 1.4f;
    for (std::size_t i = 1; i + 1 < pts.size(); ++i) {
        const float d = std::hypot(pts[i].x - x, pts[i].y - y);
        if (d < best_dist) {
            best_dist = d;
            best_idx  = static_cast<int>(i);
        }
    }
    if (best_idx < 0)
        return;

    pts.erase(pts.begin() + best_idx);
    m_active_curve_pt = -1;
    sync_edit_curves_ui();
    refresh_edited_pixels(*pane, /*use_base_cache=*/true);
}

void AppController::on_levels_space_changed(EditColorSpace space) {
    auto* pane = find_pane(m_edit_pane_id);
    if (!pane || m_active_edit_tool != EditTool::Levels)
        return;
    auto p           = m_window->get_edit_params();
    p.levels_space   = space;
    p.levels_channel = 0;
    m_window->set_edit_params(p);

    m_draft_levels.reset_all();
    m_draft_levels.space = to_edit_color_space(space);
    sync_edit_levels_ui();
    refresh_edited_pixels(*pane, /*use_base_cache=*/true);
}

void AppController::on_levels_channel_changed(int channel) {
    if (m_active_edit_tool != EditTool::Levels)
        return;
    auto p           = m_window->get_edit_params();
    p.levels_channel = std::clamp(channel, 0, 3);
    m_window->set_edit_params(p);
    sync_edit_levels_ui();
}

void AppController::handle_undo() {
    auto& pane = focused_pane();
    if (has_active_edit_preview(pane)) {
        reset_active_edit();
        return;
    }
    if (pane.doc && edit_history(pane).undo()) {
        refresh_edited_pixels(pane, /*use_base_cache=*/false);
        if (m_active_edit_tool != EditTool::None && m_edit_pane_id == pane.id) {
            rebuild_edit_base_cache(pane);
            if (m_active_edit_tool == EditTool::Curves)
                sync_edit_curves_ui();
            else if (m_active_edit_tool == EditTool::Levels)
                sync_edit_levels_ui();
            else if (m_active_edit_tool == EditTool::Crop)
                on_crop_changed(0.0f, 0.0f, 1.0f, 1.0f);
        }
        return;
    }

    const auto rating_order = m_rating_history.empty() ? 0 : m_rating_history.back().order;
    const auto delete_order = m_trash_history.empty() ? 0 : m_trash_history.back().order;
    if (delete_order > rating_order)
        undo_last_delete();
    else
        undo_last_rating();
}

void AppController::handle_redo() {
    auto& pane = focused_pane();
    if (pane.doc && edit_history(pane).redo()) {
        refresh_edited_pixels(pane, /*use_base_cache=*/false);
        if (m_active_edit_tool != EditTool::None && m_edit_pane_id == pane.id) {
            rebuild_edit_base_cache(pane);
            if (m_active_edit_tool == EditTool::Curves)
                sync_edit_curves_ui();
            else if (m_active_edit_tool == EditTool::Levels)
                sync_edit_levels_ui();
            else if (m_active_edit_tool == EditTool::Crop)
                on_crop_changed(0.0f, 0.0f, 1.0f, 1.0f);
        }
    }
}

void AppController::confirm_discard_edits(SplitPane& pane, std::function<void()> action) {
    if (!has_unsaved_edits(pane)) {
        action();
        return;
    }
    m_pending_discard_action = std::move(action);
    m_window->set_discard_confirm_open(true);
}

void AppController::on_discard_confirmed() {
    m_window->set_discard_confirm_open(false);
    auto action = std::move(m_pending_discard_action);
    m_pending_discard_action = {};
    if (action)
        action();
}

void AppController::on_discard_cancelled() {
    m_window->set_discard_confirm_open(false);
    m_pending_discard_action = {};
}

// ---- Slideshow & Fullscreen ----

void AppController::toggle_slideshow() {
    if (m_slideshow_active) {
        stop_slideshow();
        return;
    }
    const auto& pane    = focused_pane();
    auto start_slideshow = [this](std::shared_ptr<const colors::RgbaBuffer> px) {
        if (!px || !px->valid())
            return;
        m_slideshow_active          = true;
        m_slideshow_prev_fullscreen = m_window_state->is_fullscreen();
        m_slideshow_cur_image       = to_slint_image(*px);
        m_slideshow_prev_image      = slint::Image();
        m_slideshow_prev_zoom       = 1.0f;
        m_slideshow_slide_start     = std::chrono::steady_clock::now();

        m_window->set_slideshow_current_image(m_slideshow_cur_image);
        m_window->set_slideshow_prev_image(slint::Image());
        m_window->set_slideshow_fade(1.0f);
        m_window->set_slideshow_zoom(kSLIDESHOW_ZOOM_START);
        m_window->set_slideshow_prev_zoom(1.0f);
        m_window->set_slideshow_active(true);

        m_window_state->set_fullscreen(true);
        m_window->set_is_fullscreen(true);
    };

    if (gpu_edits_enabled(pane) && has_gpu_edits(pane)) {
        const int pid  = pane.id;
        const auto gen = pane.doc_gen;
        m_gpu->read_edited(pid, [this, pid, gen, start_slideshow](std::shared_ptr<const colors::RgbaBuffer> edited) {
            if (m_slideshow_active)
                return;
            auto* p = find_pane(pid);
            if (!p || !p->doc || p->doc_gen != gen || pid != m_focused_pane_id)
                return;
            start_slideshow((edited && edited->valid()) ? std::move(edited) : cpu_edited_pixels(*p));
        });
        return;
    }
    start_slideshow(active_pixels(pane));
}

void AppController::stop_slideshow() {
    if (!m_slideshow_active)
        return;
    m_slideshow_active = false;
    m_window->set_slideshow_active(false);
    m_window->set_slideshow_prev_image(slint::Image());
    m_window->set_slideshow_current_image(slint::Image());
    if (!m_slideshow_prev_fullscreen) {
        m_window_state->set_fullscreen(false);
        m_window->set_is_fullscreen(false);
    }
}

void AppController::tick_slideshow() {
    if (!m_slideshow_active)
        return;
    const auto now     = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - m_slideshow_slide_start).count();

    const float t    = std::clamp(static_cast<float>(elapsed) / static_cast<float>(kSLIDESHOW_DURATION_MS), 0.0f, 1.0f);
    const float zoom = kSLIDESHOW_ZOOM_START + (1.0f - kSLIDESHOW_ZOOM_START) * t;
    const float fade = std::clamp(static_cast<float>(elapsed) / static_cast<float>(kSLIDESHOW_FADE_MS), 0.0f, 1.0f);

    m_window->set_slideshow_zoom(zoom);
    m_window->set_slideshow_fade(fade);

    if (elapsed >= kSLIDESHOW_DURATION_MS) {
        const auto& pane = focused_pane();
        if (pane.visible.size() > 1) {
            m_slideshow_prev_image  = m_slideshow_cur_image;
            m_slideshow_prev_zoom   = zoom;
            m_slideshow_slide_start = now;
            go_next();
        } else {
            m_slideshow_slide_start = now;
        }
    }
}

void AppController::toggle_fullscreen() {
    if (m_slideshow_active) {
        stop_slideshow();
        return;
    }
    m_window_state->toggle_fullscreen();
    m_window->set_is_fullscreen(m_window_state->is_fullscreen());
}

void AppController::handle_escape() {
    if (m_window->get_delete_confirm_open()) {
        on_delete_cancelled();
        return;
    }
    if (m_window->get_discard_confirm_open()) {
        on_discard_cancelled();
        return;
    }
    if (m_window->get_advanced_settings_open()) {
        m_window->set_advanced_settings_open(false);
        return;
    }
    if (m_active_edit_tool != EditTool::None) {
        close_edit_tool(/*restore_pixels=*/true);
        return;
    }
    if (m_slideshow_active) {
        stop_slideshow();
        return;
    }
    if (m_window_state->is_fullscreen()) {
        m_window_state->set_fullscreen(false);
        m_window->set_is_fullscreen(false);
        return;
    }
    set_fit_mode(true);
}

// ---- Loading, Hot Reload, Preloading ----

void AppController::refresh_current_image(SplitPane& pane, std::uint64_t reuse_seq, bool is_hot_reload) {
    if (!pane.dir || pane.dir->siblings().empty() || pane.visible.empty())
        return;

    if (!is_hot_reload)
        pane.reload_pending = false;

    const auto& src   = pane.dir->current();
    const auto key    = source_key(src);
    const auto mtime  = mtime_of_source(src);

    if (!is_hot_reload && reuse_seq == 0) {
        if (auto cached = m_preload_cache.get(key, mtime)) {
            pane.showing_empty       = false;
            pane.ui.viewport_message = slint::SharedString();
            pane.ui.image_loading    = false;
            if (pane.id == m_focused_pane_id)
                m_video->stop();
            pane.doc          = std::move(*cached);
            ++pane.doc_gen;
            pane.loaded_mtime = mtime;
            present_document(pane);
            if (pane.id == m_focused_pane_id) {
                if (auto d = display_index_of(pane, pane.dir->current_index()))
                    m_window->set_thumb_current_index(static_cast<int>(*d));
                m_video->start(pane.doc->source());
                if (const auto* f = std::get_if<FileSource>(&src))
                    m_folder_model->show_file(f->path);
            }
            sync_active_tab(pane);
            schedule_nearby_preloads(pane);
            return;
        }
    }

    pane.showing_empty       = false;
    pane.ui.viewport_message = slint::SharedString();
    if (!is_hot_reload) {
        if (pane.id == m_focused_pane_id)
            m_video->stop();
        pane.ui.image_loading    = true;
        pane.ui.current_image    = slint::Image();
        pane.ui.has_transparency = false;
        pane.has_transparency    = false;
        drop_display_pixels(pane);
        push_pane_ui(pane);
    }

    if (pane.id == m_focused_pane_id)
        update_favorite_button();

    if (reuse_seq != 0) {
        pane.load_seq       = reuse_seq;
        pane.early_load_seq = reuse_seq;
    } else {
        pane.early_load_seq = 0;
        pane.load_seq       = m_loader.request_main(pane.dir->current_index(), src, pane.folder_gen,
            !is_hot_reload && pane.id == m_focused_pane_id && thumbstrip_active(), pane.id, is_hot_reload);
    }

    if (!is_hot_reload && !m_defer_startup_bg && pane.id == m_focused_pane_id) {
        if (const auto* f = std::get_if<FileSource>(&src))
            m_folder_model->show_file(f->path);
    }
}

void AppController::schedule_nearby_preloads(const SplitPane& pane) {
    if (!pane.dir || pane.visible.size() <= 1)
        return;
    const auto cur_d = display_index_of(pane, pane.dir->current_index());
    if (!cur_d)
        return;

    const std::size_t n = pane.visible.size();
    for (int offset = 1; offset <= kPRELOAD_NEIGHBOR_RADIUS; ++offset) {
        for (const int dir : {1, -1}) {
            const std::size_t d   = (*cur_d + n + static_cast<std::size_t>(dir * offset)) % n;
            const auto& candidate = pane.dir->siblings()[pane.visible[d]];
            if (!PreloadCache::should_preload(candidate))
                continue;
            const auto key   = source_key(candidate);
            const auto mtime = mtime_of_source(candidate);
            if (m_preload_cache.contains_fresh(key, mtime))
                continue;
            m_loader.request_preload(candidate, pane.folder_gen, mtime);
        }
    }
}

void AppController::reload_current_image() {
    auto& pane = focused_pane();
    if (!pane.dir || pane.dir->siblings().empty() || pane.visible.empty() || pane.showing_empty ||
        pane.current_file_deleted)
        return;

    const auto& src = pane.dir->current();
    const auto key  = source_key(src);

    if (thumbstrip_active()) {
        std::vector<std::string> sibling_keys;
        sibling_keys.reserve(pane.dir->siblings().size());
        for (const auto& sibling : pane.dir->siblings())
            sibling_keys.push_back(source_key(sibling));
        update_thumb_cache_after_directory_change(pane, sibling_keys, key);
    } else {
        m_preload_cache.invalidate(key);
    }

    // A file that is gone takes the full load path so the failure is shown.
    bool keep_view = true;
    if (const auto* file = std::get_if<FileSource>(&src)) {
        std::error_code ec;
        keep_view = std::filesystem::exists(file->path, ec) && !ec;
    }
    pane.last_hot_reload_at = std::chrono::steady_clock::now();
    refresh_current_image(pane, 0, keep_view);
}

void AppController::poll_hot_reload() {
    if (!m_hot_reload)
        return;
    const auto now = std::chrono::steady_clock::now();
    for (auto& pane : m_panes) {
        if (!pane.doc || pane.showing_empty || !pane.dir)
            continue;
        const auto* f = std::get_if<FileSource>(&pane.doc->source());
        if (!f)
            continue;
        const auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - pane.last_hot_reload_at).count();
        if (elapsed < kHOT_RELOAD_MIN_INTERVAL_MS)
            continue;
        const auto mtime = file_mtime_ticks(f->path);
        if (mtime != 0 && pane.loaded_mtime != 0 && mtime != pane.loaded_mtime) {
            pane.last_hot_reload_at = now;
            m_preload_cache.invalidate(source_key(pane.doc->source()));
            refresh_current_image(pane, 0, /*is_hot_reload=*/true);
        }
    }
}

void AppController::drain_loader_results() {
    m_loader.ack_notify();
    for (auto& res : m_loader.take_main_results()) {
        auto* pane = find_pane(res.pane_id);
        if (!pane || res.seq != pane->load_seq)
            continue;
        if (res.folder_gen != pane->folder_gen) {
            pane->reload_pending = true;  // finished for a listing that has since been replaced
            continue;
        }
        if (!res.source_key.empty() && pane->dir) {
            const auto it = std::ranges::find_if(pane->dir->siblings(), [&](const ImageSource& source) {
                return source_key(source) == res.source_key;
            });
            if (it == pane->dir->siblings().end()) {
                pane->reload_pending = true;
                continue;
            }
            res.index = static_cast<std::size_t>(it - pane->dir->siblings().begin());
        }
        pane->ui.image_loading = false;
        push_pane_ui(*pane);
        apply_main_document(*pane, std::move(res));
    }
    for (auto& pane : m_panes) {
        if (!pane.reload_pending)
            continue;
        pane.reload_pending = false;
        if (pane.visible.empty()) {
            pane.ui.image_loading = false;
            push_pane_ui(pane);
        } else if (pane.ui.image_loading) {
            refresh_current_image(pane);
        }
    }
    for (auto& res : m_loader.take_preload_results()) {
        if (res.doc)
            m_preload_cache.put(std::move(res.key), res.mtime_ticks, std::move(*res.doc));
    }
    auto& focused = focused_pane();
    const bool strip_active = thumbstrip_active();
    for (auto& res : m_loader.take_thumb_results()) {
        if (!strip_active || res.folder_gen != focused.folder_gen || !focused.dir)
            continue;
        const auto& sibs = focused.dir->siblings();
        auto index       = res.index;
        if (index >= sibs.size() || source_key(sibs[index]) != res.source_key) {
            const auto it = std::ranges::find_if(
                sibs, [&](const ImageSource& source) { return source_key(source) == res.source_key; });
            if (it == sibs.end())
                continue;
            index = static_cast<std::size_t>(it - sibs.begin());
        }
        insert_thumb(index, res.pixels ? to_slint_image(std::move(*res.pixels)) : slint::Image());
    }
    for (auto& res : m_loader.take_meta_results()) {
        if (res.seq == m_meta_seq && res.pane_id == m_focused_pane_id && focused.doc && !focused.showing_empty) {
            m_window->set_current_file_size(slint::SharedString(res.meta.size));
            set_metadata_rows(res.meta.rows);
            if (res.meta.gps && !m_app_config.disable_tile_fetch) {
                m_window->set_location_map_visible(true);
                m_window->set_location_map_loading(true);
                m_window->set_location_map_error(slint::SharedString());
                m_window->set_location_map_image(slint::Image());
                m_map_seq = m_tile_loader->request_map(res.meta.gps->latitude, res.meta.gps->longitude);
            } else {
                clear_location_map();
            }
        }
    }
}

void AppController::drain_map_tile_results() {
    if (!m_tile_loader)
        return;
    for (auto& res : m_tile_loader->take_results()) {
        if (res.seq != m_map_seq)
            continue;
        m_window->set_location_map_loading(false);
        if (res.image && res.image->valid()) {
            m_window->set_location_map_image(to_slint_image(std::move(*res.image)));
            m_window->set_location_map_error(slint::SharedString());
        } else {
            m_window->set_location_map_image(slint::Image());
            m_window->set_location_map_error(
                slint::SharedString(res.error.empty() ? "Unable to load map tiles" : res.error));
        }
    }
}

void AppController::pump_async_results() {
    if (m_window_state->tick())
        persist_state();

    if (m_pending_thumb_center) {
        m_window->invoke_center_thumbstrip(static_cast<int>(*m_pending_thumb_center));
        m_pending_thumb_center.reset();
    }

    drain_loader_results();
    drain_recursive_scan();
    drain_map_tile_results();
    poll_hot_reload();
    tick_slideshow();

    if (!m_defer_startup_bg)
        sync_thumb_window();

    for (auto& pane : m_panes) {
        if (pane.has_transparency) {
            if (const auto area = checker_area(pane))
                update_checkerboard(pane, area->first, area->second);
        }
    }
}

void AppController::apply_main_document(SplitPane& pane, MainLoadResult&& res) {
    if (pane.showing_empty || res.folder_gen != pane.folder_gen || !pane.dir)
        return;
    const bool was_startup_defer = (pane.id == m_focused_pane_id) && m_defer_startup_bg;
    if (pane.id == m_focused_pane_id)
        m_defer_startup_bg = false;

    if (res.seq == pane.early_load_seq) {
        pane.early_load_seq = 0;
        res.index           = pane.dir->current_index();
    }

    auto resume_bg = [&] {
        if (!was_startup_defer)
            return;
        if (const auto* f = std::get_if<FileSource>(&pane.dir->current()))
            m_folder_model->show_file(f->path);
        sync_thumb_window();
    };

    if (!res.doc) {
        if (res.is_hot_reload)
            return;
        const auto& source = pane.dir->siblings().at(res.index);
        butil::log.error("Failed to load '{}'", display_name(source));
        clear_viewport_image(pane);
        const auto* file = std::get_if<FileSource>(&source);
        std::error_code ec;
        const bool missing = file && !std::filesystem::exists(file->path, ec) && !ec;
        const auto name    = slint::SharedString(display_name(source));
        pane.ui.viewport_message = missing ? m_window->global<Strings>().invoke_file_no_longer_exists(name)
                                           : m_window->global<Strings>().invoke_failed_to_load(name);
        push_pane_ui(pane);
        if (pane.id == m_focused_pane_id) {
            m_window->set_current_filename(slint::SharedString(display_name(source)));
            if (auto d = display_index_of(pane, res.index))
                m_window->set_thumb_current_index(static_cast<int>(*d));
            update_favorite_button();
        }
        resume_bg();
        return;
    }

    pane.ui.viewport_message = slint::SharedString();
    pane.doc                 = std::move(res.doc);
    ++pane.doc_gen;
    pane.loaded_mtime = mtime_of_source(pane.doc->source());

    present_document(pane, /*preserve_view=*/res.is_hot_reload);

    if (pane.id == m_focused_pane_id) {
        if (auto d = display_index_of(pane, res.index))
            m_window->set_thumb_current_index(static_cast<int>(*d));
        if (!res.is_hot_reload)
            m_video->start(pane.doc->source());
    }
    sync_active_tab(pane);
    schedule_nearby_preloads(pane);
    resume_bg();
}

void AppController::present_document(SplitPane& pane, bool preserve_view) {
    pane.scopes_on_cpu     = false;
    pane.edits_on_cpu      = false;
    pane.gpu_hover_pixels.reset();
    pane.gpu_hover_gen     = 0;
    pane.gpu_hover_pending = false;
    const auto& actions    = edit_history(pane).actions();
    const auto preview     = active_edit_preview(pane);
    if (!gpu_edits_enabled(pane) && (!actions.empty() || preview)) {
        pane.edited_pixels = std::make_shared<colors::RgbaBuffer>(
            edit::apply_edit_stack(pane.doc->pixels(), actions, preview));
    } else {
        pane.edited_pixels.reset();
    }
    const auto [w, h] = active_dimensions(pane);

    show_document_pixels(pane);
    if (m_gpu->usable()) {
        if (gpu_edits_enabled(pane))
            m_gpu->set_edits(pane.id, actions, preview);
        else
            m_gpu->set_edits(pane.id, {}, std::nullopt);
    }
    update_pane_scopes(pane);

    if (!preserve_view) {
        if (m_remember_zoom && !pane.fit_mode) {
            const float zoom = pane.zoom_percent / 100.0f;
            const float vx   = std::max(0.0f, (static_cast<float>(w) * zoom - pane.viewport_w) / 2.0f);
            const float vy   = std::max(0.0f, (static_cast<float>(h) * zoom - pane.viewport_h) / 2.0f);
            apply_pane_view(pane, false, pane.zoom_percent, vx, vy, false);
        } else {
            apply_pane_view(pane, true, 100.0f, 0.0f, 0.0f, false);
        }
        apply_pane_orientation(pane, 0, false, false, false);

        if (pane.doc->downscaled()) {
            constexpr int kDownscaleToastMs = 5000;
            const auto resolution           = std::format("{} x {}", pane.doc->width(), pane.doc->height());
            const auto message              = m_window->global<Strings>().invoke_image_downscaled(
                slint::SharedString(display_name(pane.doc->source())), slint::SharedString(resolution));
            m_toasts->show(to_std(message), ToastKind::Warning, 0, {}, {}, kDownscaleToastMs);
        }
    }

    if (pane.pano_cam.mode != PanoramaProjection::None && !is_panorama_compatible_aspect(w, h)) {
        pane.pano_cam         = {};
        pane.ui.panorama_mode = PanoramaMode::Disabled;
        m_gpu->set_panorama(pane.id, pane.pano_cam);
    }

    pane.ui.image_width   = w;
    pane.ui.image_height  = h;
    const auto px_for_alpha = active_pixels(pane);
    pane.has_transparency   = std::holds_alternative<MemorySource>(pane.doc->source())
        ? has_transparent_pixels(px_for_alpha ? *px_for_alpha : pane.doc->pixels())
        : butil::contains(kTRANSPARENT_EXTENSIONS, source_extension_lower(pane.doc->source()));
    pane.ui.has_transparency = pane.has_transparency;
    pane.last_checker_cell   = 0;
    pane.last_checker_w      = 0;
    pane.last_checker_h      = 0;
    if (!pane.has_transparency)
        pane.ui.checkerboard_image = slint::Image();
    push_pane_ui(pane);
    update_dirty_indicators(pane);

    if (pane.id == m_focused_pane_id) {
        m_window->set_current_filename(slint::SharedString(display_name(pane.doc->source())));
        m_window->set_can_delete_current(!pane.current_file_deleted &&
            std::holds_alternative<FileSource>(pane.doc->source()));
        m_window->set_image_width(w);
        m_window->set_image_height(h);
        m_window->set_panorama_mode(pane.ui.panorama_mode);
        m_window->set_interpolation_mode(
            pane.doc->should_use_nearest_neighbor() ? InterpolationMode::PixelPerfect : InterpolationMode::Regular);
        update_panorama_availability();
        refresh_metadata();
        update_favorite_button();

        if (m_slideshow_active) {
            if (gpu_edits_enabled(pane) && has_gpu_edits(pane)) {
                const int pid  = pane.id;
                const auto gen = pane.doc_gen;
                m_gpu->read_edited(pid, [this, pid, gen](std::shared_ptr<const colors::RgbaBuffer> edited) {
                    if (!m_slideshow_active)
                        return;
                    auto* p = find_pane(pid);
                    if (!p || !p->doc || p->doc_gen != gen || pid != m_focused_pane_id)
                        return;
                    auto px = (edited && edited->valid()) ? std::move(edited) : cpu_edited_pixels(*p);
                    if (!px)
                        return;
                    m_slideshow_cur_image = to_slint_image(*px);
                    m_window->set_slideshow_prev_image(m_slideshow_prev_image);
                    m_window->set_slideshow_prev_zoom(m_slideshow_prev_zoom);
                    m_window->set_slideshow_current_image(m_slideshow_cur_image);
                    m_window->set_slideshow_fade(m_slideshow_prev_image.size().width > 0 ? 0.0f : 1.0f);
                    m_window->set_slideshow_zoom(kSLIDESHOW_ZOOM_START);
                });
            } else if (px_for_alpha) {
                m_slideshow_cur_image = to_slint_image(*px_for_alpha);
                m_window->set_slideshow_prev_image(m_slideshow_prev_image);
                m_window->set_slideshow_prev_zoom(m_slideshow_prev_zoom);
                m_window->set_slideshow_current_image(m_slideshow_cur_image);
                m_window->set_slideshow_fade(m_slideshow_prev_image.size().width > 0 ? 0.0f : 1.0f);
                m_window->set_slideshow_zoom(kSLIDESHOW_ZOOM_START);
            }
        }
    }
}

// ---- Metadata, Rating, Favorites, Folder Tree ----

void AppController::toggle_favorite() {
    auto& pane     = focused_pane();
    const auto key = pane.current_file_deleted && pane.doc ? source_key(pane.doc->source()) : current_source_key(pane);
    if (key.empty() || pane.showing_empty)
        return;
    if (m_favorites.contains(key))
        m_favorites.erase(key);
    else
        m_favorites.insert(key);
    update_favorite_button();
    persist_state();
    if (m_filter_favorites) {
        for (auto& p : m_panes)
            apply_visible_filter(p);
    }
}

void AppController::rate_current(int stars) {
    auto& pane = focused_pane();
    if (pane.current_file_deleted) {
        m_toasts->show("Can't rate a file deleted on disk", ToastKind::Error);
        return;
    }
    if (pane.showing_empty || !pane.dir || pane.dir->siblings().empty())
        return;
    const auto* file = std::get_if<FileSource>(&pane.dir->current());
    if (!file || !rating::supported(file->path)) {
        m_toasts->show(to_std(m_window->global<Strings>().get_rating_unsupported()), ToastKind::Error);
        return;
    }
    const auto before = rating::read(file->path);
    if (!before || !rating::write(file->path, rating::from_stars(stars))) {
        m_toasts->show(to_std(m_window->global<Strings>().get_rating_failed()), ToastKind::Error);
        return;
    }
    constexpr std::size_t kMaxHistory = 100;
    if (m_rating_history.size() >= kMaxHistory)
        m_rating_history.erase(m_rating_history.begin());
    const int id = m_next_rating_id++;
    m_rating_history.push_back(RatingChange{id, m_next_undo_order++, file->path, *before});
    refresh_metadata();

    constexpr int kRatingToastMs = 2500;
    const auto& strings          = m_window->global<Strings>();
    m_toasts->show(to_std(strings.get_rated()), ToastKind::Success, stars, to_std(strings.get_undo()),
        [this, id] { undo_rating_change(id); }, kRatingToastMs);
}

void AppController::undo_rating_change(int id) {
    auto it = std::ranges::find(m_rating_history, id, &RatingChange::id);
    if (it == m_rating_history.end())
        return;
    const auto change = std::move(*it);
    m_rating_history.erase(it);
    if (rating::write(change.path, change.before)) {
        const auto& pane    = focused_pane();
        const auto* current = pane.dir ? std::get_if<FileSource>(&pane.dir->current()) : nullptr;
        if (current && current->path == change.path)
            refresh_metadata();
        m_toasts->show(to_std(m_window->global<Strings>().get_rating_undone()), ToastKind::Info);
    } else {
        m_toasts->show(to_std(m_window->global<Strings>().get_rating_undo_failed()), ToastKind::Error);
    }
}

void AppController::undo_last_rating() {
    if (!m_rating_history.empty())
        undo_rating_change(m_rating_history.back().id);
}

void AppController::undo_last_delete() {
    if (!m_trash_history.empty())
        undo_delete(m_trash_history.back().id);
}

void AppController::request_delete_current() {
    auto& pane = focused_pane();
    if (pane.showing_empty || !pane.doc || pane.current_file_deleted)
        return;
    const auto* file = std::get_if<FileSource>(&pane.doc->source());
    if (!file) {
        m_toasts->show(to_std(m_window->global<Strings>().get_delete_unsupported()), ToastKind::Error);
        return;
    }

    const int pid          = pane.id;
    const auto path        = file->path;
    const std::string name = display_name(pane.doc->source());
    auto perform           = [this, pid, path, name] { delete_file_now(pid, path, name); };
    if (m_confirm_before_delete) {
        m_pending_delete_action = std::move(perform);
        m_window->set_delete_confirm_open(true);
    } else {
        perform();
    }
}

void AppController::delete_file_now(int pane_id, const std::filesystem::path& path, const std::string& name) {
    std::string error;
    auto trashed = platform::trash_file(path, &error);
    if (!trashed) {
        butil::log.error("Failed to delete '{}': {}", path.string(), error);
        m_toasts->show(to_std(m_window->global<Strings>().get_delete_failed()), ToastKind::Error);
        return;
    }

    constexpr std::size_t kMaxHistory = 100;
    if (m_trash_history.size() >= kMaxHistory)
        m_trash_history.erase(m_trash_history.begin());
    const int id = m_next_trash_id++;
    m_trash_history.push_back(TrashChange{id, m_next_undo_order++, std::move(*trashed)});

    auto* pane = find_pane(pane_id);
    if (pane && pane->doc) {
        const auto* current = std::get_if<FileSource>(&pane->doc->source());
        if (current && current->path == path) {
            clear_pane_edits(*pane);
            pane->current_file_deleted       = false;
            pane->deleted_file_has_successor = false;
            pane->deleted_file_position      = 0;
            if (pane->dir) {
                std::vector<std::string> previous_sibling_keys;
                if (pane->id == m_focused_pane_id) {
                    previous_sibling_keys.reserve(pane->dir->siblings().size());
                    for (const auto& sibling : pane->dir->siblings())
                        previous_sibling_keys.push_back(source_key(sibling));
                }
                pane->dir->remove_current_sibling();
                update_thumb_cache_after_directory_change(
                    *pane, previous_sibling_keys, source_key(FileSource{path}));
                apply_visible_filter(*pane, true);
            } else {
                show_empty_state(*pane);
            }
            if (pane->id == m_focused_pane_id) {
                refresh_thumbstrip(true, std::nullopt);
                sync_focused_chrome();
            }
        }
    }

    constexpr int kDeleteToastMs = 6000;
    const auto& strings          = m_window->global<Strings>();
    m_toasts->show(to_std(strings.invoke_file_recycled(slint::SharedString(name))), ToastKind::Success, 0,
        to_std(strings.get_undo()), [this, id] { undo_delete(id); }, kDeleteToastMs);
}

void AppController::undo_delete(int id) {
    auto it = std::ranges::find(m_trash_history, id, &TrashChange::id);
    if (it == m_trash_history.end())
        return;
    auto change = std::move(*it);
    m_trash_history.erase(it);

    std::string error;
    if (!platform::restore_trashed_file(change.file, &error)) {
        butil::log.error("Failed to restore '{}': {}", change.file.original_path.string(), error);
        m_toasts->show(to_std(m_window->global<Strings>().get_file_restore_failed()), ToastKind::Error);
        return;
    }

    for (auto& pane : m_panes)
        refresh_directory_listing(pane, change.file.original_path);
    m_toasts->show(to_std(m_window->global<Strings>().get_file_restored()), ToastKind::Info);
}

void AppController::on_delete_confirmed() {
    m_window->set_delete_confirm_open(false);
    auto action = std::move(m_pending_delete_action);
    m_pending_delete_action = {};
    if (action)
        action();
}

void AppController::on_delete_cancelled() {
    m_window->set_delete_confirm_open(false);
    m_pending_delete_action = {};
}

void AppController::set_confirm_before_delete(bool enabled) {
    m_confirm_before_delete = enabled;
    persist_state();
}

void AppController::clear_location_map() {
    if (m_tile_loader)
        m_tile_loader->cancel_pending();
    ++m_map_seq;
    m_window->set_location_map_visible(false);
    m_window->set_location_map_loading(false);
    m_window->set_location_map_image(slint::Image());
    m_window->set_location_map_error(slint::SharedString());
}

void AppController::refresh_metadata() {
    const auto& pane = focused_pane();
    if (!pane.doc || pane.showing_empty)
        return;
    const auto& src = pane.doc->source();
    const auto name = display_name(src);
    const auto [w, h] = active_dimensions(pane);

    auto basic = sidebar::collect_basic_metadata(src, name, w, h);
    m_window->set_current_file_size(slint::SharedString(basic.size));
    set_metadata_rows(basic.rows);
    clear_location_map();
    m_meta_seq = m_loader.request_metadata(src, name, w, h, pane.id);
}

void AppController::set_metadata_rows(const std::vector<sidebar::MetadataRow>& rows) {
    const auto& strings = m_window->global<Strings>();
    const auto tr       = [&](const std::string& key) {
        return strings.invoke_metadata_text(slint::SharedString(key));
    };

    struct Group {
        slint::SharedString title;
        bool is_location = false;
        std::vector<MetaItem> items;
    };
    std::vector<Group> grouped;
    for (const auto& r : rows) {
        if (r.kind == sidebar::MetadataRow::Kind::Header) {
            grouped.push_back(Group{tr(r.label), r.label == "LOCATION", {}});
            continue;
        }
        if (grouped.empty())
            grouped.push_back({});
        MetaItem item;
        item.kind  = static_cast<int>(r.kind);
        item.label = tr(r.label);
        item.value = r.translate_value ? tr(r.value) : slint::SharedString(r.value);
        item.stars = r.stars;
        item.elide = r.elide;
        grouped.back().items.push_back(std::move(item));
    }

    std::vector<MetaSection> sections;
    sections.reserve(grouped.size());
    for (auto& g : grouped) {
        MetaSection s;
        s.title       = std::move(g.title);
        s.is_location = g.is_location;
        s.rows        = std::make_shared<slint::VectorModel<MetaItem>>(std::move(g.items));
        sections.push_back(std::move(s));
    }
    m_window->set_metadata_sections(std::make_shared<slint::VectorModel<MetaSection>>(std::move(sections)));
}

void AppController::on_folder_row_clicked(int row) {
    if (row < 0)
        return;
    const auto r = static_cast<std::size_t>(row);
    if (m_folder_model->is_dir_row(r)) {
        m_folder_model->toggle(r);
        return;
    }
    if (const auto target = m_folder_model->file_at(r)) {
        auto& pane    = focused_pane();
        const int pid = pane.id;
        confirm_discard_edits(pane, [this, pid, path = *target] {
            if (auto* p = find_pane(pid))
                open_path_in_pane(*p, path);
        });
    }
}

// ---- Thumbstrip (bound to focused pane) ----

bool AppController::thumbstrip_active() const {
    return m_window->get_thumbstrip_visible();
}

void AppController::teardown_thumbstrip() {
    m_window->set_thumbnails(std::make_shared<slint::VectorModel<ThumbEntry>>());
    m_window->set_thumb_entries_offset(0);
    m_thumb_model       = nullptr;
    m_thumb_window_lo   = 0;
    m_thumb_window_hi   = 0;
    m_thumb_model_total = 0;
    m_thumb_cache.clear();
    m_thumb_cache.shrink_to_fit();
    m_thumb_lru.clear();
    m_thumb_lru_pos.clear();
    m_pending_thumb_center.reset();
    m_loader.set_thumb_window(0, 0);
    m_thumb_submitted.reset();
}

void AppController::refresh_thumbstrip(bool center, std::optional<std::size_t> prev_sibling) {
    const auto& pane = focused_pane();
    if (!pane.dir)
        return;
    m_window->set_thumb_entries_total(static_cast<int>(pane.visible.size()));
    if (!thumbstrip_active()) {
        teardown_thumbstrip();
        return;
    }
    if (!m_thumb_model || m_model_gen != pane.folder_gen || m_thumb_model_total != pane.visible.size()) {
        materialize_default_thumb_window();
    } else if (prev_sibling.has_value() && *prev_sibling != pane.dir->current_index()) {
        auto flip = [&](std::size_t sibling, bool cur) {
            auto row_idx = thumb_row_of(sibling);
            if (!row_idx || !m_thumb_model)
                return;
            auto row = m_thumb_model->row_data(*row_idx);
            if (!row)
                return;
            row->is_current = cur;
            m_thumb_model->set_row_data(*row_idx, *row);
        };
        flip(*prev_sibling, false);
        flip(pane.dir->current_index(), true);
    }
    if (center) {
        if (auto d = display_index_of(pane, pane.dir->current_index()))
            m_pending_thumb_center = *d;
    }
    if (!m_defer_startup_bg)
        sync_thumb_window();
}

bool AppController::thumb_model_overlaps(std::size_t lo, std::size_t hi) const {
    const auto& pane = focused_pane();
    return m_thumb_model && pane.dir && m_model_gen == pane.folder_gen && m_thumb_model_total == pane.visible.size() &&
           lo < m_thumb_window_hi && hi > m_thumb_window_lo;
}

void AppController::rebuild_thumb_model(std::size_t lo, std::size_t hi) {
    const auto& pane = focused_pane();
    hi               = std::min(hi, pane.visible.size());
    lo               = std::min(lo, hi);

    auto make_entry = [&](std::size_t d) {
        const auto sib = pane.visible[d];
        ThumbEntry e;
        e.name       = slint::SharedString(display_name(pane.dir->siblings()[sib]));
        e.is_current = (sib == pane.dir->current_index());
        if (sib < m_thumb_cache.size() && m_thumb_cache[sib])
            e.image = *m_thumb_cache[sib];
        return e;
    };

    if (thumb_model_overlaps(lo, hi)) {
        while (m_thumb_window_lo < lo) {
            m_thumb_model->erase(0);
            ++m_thumb_window_lo;
        }
        while (m_thumb_window_hi > hi) {
            m_thumb_model->erase(m_thumb_model->row_count() - 1);
            --m_thumb_window_hi;
        }
        while (m_thumb_window_lo > lo)
            m_thumb_model->insert(0, make_entry(--m_thumb_window_lo));
        while (m_thumb_window_hi < hi)
            m_thumb_model->push_back(make_entry(m_thumb_window_hi++));
    } else {
        std::vector<ThumbEntry> entries;
        if (pane.dir) {
            entries.reserve(hi - lo);
            for (std::size_t d = lo; d < hi; ++d)
                entries.push_back(make_entry(d));
        }
        m_thumb_model = std::make_shared<slint::VectorModel<ThumbEntry>>(std::move(entries));
        m_window->set_thumbnails(m_thumb_model);
    }
    m_window->set_thumb_entries_offset(static_cast<int>(lo));
    m_window->set_thumb_entries_total(static_cast<int>(pane.visible.size()));
    m_thumb_window_lo   = lo;
    m_thumb_window_hi   = hi;
    m_thumb_model_total = pane.visible.size();
    m_model_gen         = pane.folder_gen;
}

void AppController::ensure_thumb_window_materialized(std::size_t want_lo, std::size_t want_hi) {
    const auto& pane = focused_pane();
    if (m_thumb_model && m_thumb_model_total == pane.visible.size() && want_lo >= m_thumb_window_lo &&
        want_hi <= m_thumb_window_hi)
        return;
    const auto total = pane.visible.size();
    auto mat_lo      = want_lo > kTHUMBSTRIP_MATERIALIZE_PAD ? want_lo - kTHUMBSTRIP_MATERIALIZE_PAD : 0;
    auto mat_hi      = std::min(total, want_hi + kTHUMBSTRIP_MATERIALIZE_PAD);
    if (thumb_model_overlaps(want_lo, want_hi)) {
        // Scrolling: grow by a small step on the side being approached and only
        // trim what is beyond the padding, so few entries are created at once.
        const auto step_lo = want_lo > kTHUMBSTRIP_MATERIALIZE_STEP ? want_lo - kTHUMBSTRIP_MATERIALIZE_STEP : 0;
        mat_lo             = want_lo < m_thumb_window_lo ? step_lo : std::max(m_thumb_window_lo, mat_lo);
        mat_hi             = want_hi > m_thumb_window_hi ? std::min(total, want_hi + kTHUMBSTRIP_MATERIALIZE_STEP)
                                                         : std::min(m_thumb_window_hi, mat_hi);
    }
    rebuild_thumb_model(mat_lo, mat_hi);
}

void AppController::materialize_default_thumb_window() {
    if (!thumbstrip_active())
        return;
    const auto& pane = focused_pane();
    const auto total = pane.visible.size();
    const auto cur_d = pane.dir ? display_index_of(pane, pane.dir->current_index()).value_or(0) : 0;
    const auto lo    = cur_d > kTHUMBSTRIP_MATERIALIZE_PAD ? cur_d - kTHUMBSTRIP_MATERIALIZE_PAD : 0;
    const auto hi    = std::min(total, cur_d + kTHUMBSTRIP_MATERIALIZE_PAD + 1);
    rebuild_thumb_model(lo, hi);
}

std::optional<std::size_t> AppController::thumb_row_of(std::size_t sibling) const {
    auto d = display_index_of(focused_pane(), sibling);
    if (!d || *d < m_thumb_window_lo || *d >= m_thumb_window_hi)
        return std::nullopt;
    return *d - m_thumb_window_lo;
}

void AppController::submit_display_range(std::size_t first, std::size_t last, std::int32_t priority) {
    const auto& pane = focused_pane();
    if (!pane.dir)
        return;
    last  = std::min(last, pane.visible.size());
    first = std::min(first, last);
    for (std::size_t d = first; d < last; ++d) {
        const auto sib = pane.visible[d];
        if (sib < m_thumb_cache.size() && m_thumb_cache[sib])
            continue;
        m_loader.request_thumb(sib, pane.dir->siblings()[sib], pane.folder_gen, priority);
    }
}

void AppController::insert_thumb(std::size_t sibling_index, slint::Image image) {
    const auto& pane = focused_pane();
    if (!pane.dir || sibling_index >= pane.dir->siblings().size())
        return;
    if (sibling_index >= m_thumb_cache.size())
        m_thumb_cache.resize(pane.dir->siblings().size());
    if (m_thumb_model) {
        if (auto row_idx = thumb_row_of(sibling_index)) {
            ThumbEntry e;
            e.name       = slint::SharedString(display_name(pane.dir->siblings()[sibling_index]));
            e.image      = image;
            e.is_current = (sibling_index == pane.dir->current_index());
            m_thumb_model->set_row_data(*row_idx, e);
        }
    }
    const bool already_cached    = m_thumb_cache[sibling_index].has_value();
    m_thumb_cache[sibling_index] = std::move(image);
    if (already_cached)
        return;
    if (auto it = m_thumb_lru_pos.find(sibling_index); it != m_thumb_lru_pos.end())
        m_thumb_lru.erase(it->second);
    m_thumb_lru.push_front(sibling_index);
    m_thumb_lru_pos[sibling_index] = m_thumb_lru.begin();
    while (m_thumb_lru.size() > kTHUMB_CACHE_CAP) {
        const auto victim = m_thumb_lru.back();
        m_thumb_lru.pop_back();
        m_thumb_lru_pos.erase(victim);
        if (victim < m_thumb_cache.size())
            m_thumb_cache[victim].reset();
    }
}

void AppController::on_thumbstrip_scrolled(float viewport_x, float viewport_w) {
    const auto& pane = focused_pane();
    if (!pane.dir || pane.visible.empty() || !thumbstrip_active())
        return;
    const auto total   = pane.visible.size();
    const float origin = m_thumb_spacing;
    const float stride = std::max(m_window->get_thumb_entry_width() + m_thumb_spacing, 1.0f);
    auto first         = static_cast<std::size_t>(std::max(0.0f, std::floor((viewport_x - origin) / stride)));
    auto last          = static_cast<std::size_t>(
        std::max(0.0f, std::ceil((viewport_x + std::max(viewport_w, 1.0f) - origin) / stride)));
    last  = std::min(total, last);
    first = std::min(first, last);

    const auto pad    = kTHUMBSTRIP_PREFETCH;
    const auto win_lo = first > pad ? first - pad : 0;
    const auto win_hi = std::min(total, last + pad);

    ensure_thumb_window_materialized(win_lo, win_hi);

    const ThumbSubmitState next{pane.folder_gen, total, first, last, win_lo, win_hi};
    if (m_thumb_submitted == next)
        return;

    if (win_lo < win_hi)
        m_loader.set_thumb_window(pane.visible[win_lo], pane.visible[win_hi - 1] + 1);
    else
        m_loader.set_thumb_window(0, 0);

    if (m_defer_startup_bg)
        return;

    // Entries inside the previously handled window are already queued or cached.
    const auto prev = m_thumb_submitted;
    const bool same = prev && prev->folder_gen == next.folder_gen && prev->total == next.total;
    auto submit_new = [&](std::size_t from, std::size_t to) {
        if (!same) {
            submit_display_range(from, to, kThumbPriorityAdjacent);
            return;
        }
        submit_display_range(from, std::min(to, prev->win_lo), kThumbPriorityAdjacent);
        submit_display_range(std::max(from, prev->win_hi), to, kThumbPriorityAdjacent);
    };
    submit_display_range(first, last, kThumbPriorityVisible);
    submit_new(win_lo, first);
    submit_new(last, win_hi);
    m_thumb_submitted = next;
}

void AppController::sync_thumb_window() {
    const auto& pane = focused_pane();
    if (!pane.dir || pane.visible.empty() || !thumbstrip_active())
        return;
    float vx = m_window->get_thumb_viewport_x();
    float vw = m_window->get_thumb_viewport_w();
    if (vw < 1.0f)
        vw = std::max(pane.viewport_w, 1.0f);
    on_thumbstrip_scrolled(vx, vw);
}

// ---- Per-pane hover info, scopes, GPU pixels, checkerboard ----

void AppController::update_hover_info(SplitPane& pane, bool inside, int x, int y) {
    pane.hover_inside = inside;
    pane.hover_x      = x;
    pane.hover_y      = y;
    const auto* pixels = scope_pixels(pane);
    if (inside && !pixels && gpu_edits_enabled(pane) && has_gpu_edits(pane) &&
        (m_window->get_show_hover_info() || m_window->get_mark_current_color())) {
        request_gpu_edited_pixels(pane);
    }
    if (!inside || !pixels || x < 0 || y < 0 || x >= pixels->width || y >= pixels->height) {
        pane.ui.hover_info_text = slint::SharedString();
    } else if (m_window->get_show_hover_info()) {
        const auto off =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(pixels->width) + static_cast<std::size_t>(x)) *
            kBYTES_PER_PIXEL;
        const auto* px          = pixels->pixels.data() + off;
        pane.ui.hover_info_text = slint::SharedString(hover::format_pixel_info(x, y, pixels->width, pixels->height, px[0], px[1], px[2], px[3]));
    } else {
        pane.ui.hover_info_text = slint::SharedString();
    }
    update_scope_hover_marker(pane);
    push_pane_ui(pane);
}

void AppController::update_scope_hover_marker(SplitPane& pane) {
    const auto* pixels = scope_pixels(pane);
    if (m_window->get_mark_current_color() && pane.hover_inside && !pixels && gpu_edits_enabled(pane) &&
        has_gpu_edits(pane)) {
        request_gpu_edited_pixels(pane);
    }
    const bool valid = m_window->get_mark_current_color() && pane.hover_inside && pixels && pane.hover_x >= 0 &&
        pane.hover_y >= 0 && pane.hover_x < pixels->width && pane.hover_y < pixels->height;
    if (!valid) {
        pane.ui.histogram_marker_visible   = false;
        pane.ui.vectorscope_marker_visible = false;
        push_pane_ui(pane);
        return;
    }
    const auto off = (static_cast<std::size_t>(pane.hover_y) * static_cast<std::size_t>(pixels->width) +
                         static_cast<std::size_t>(pane.hover_x)) *
        kBYTES_PER_PIXEL;
    const auto* px = pixels->pixels.data() + off;

    if (histogram_enabled(pane) && pane.histogram_counts) {
        const auto pos =
            channel::histogram_marker_pos(*pane.histogram_counts, pane.histogram_max_count, px[0], px[1], px[2]);
        pane.ui.histogram_marker_x       = pos.x;
        pane.ui.histogram_marker_y       = pos.y;
        pane.ui.histogram_marker_visible = true;
    } else {
        pane.ui.histogram_marker_visible = false;
    }
    if (vectorscope_enabled(pane)) {
        const auto pos                     = channel::vectorscope_marker_pos(px[0], px[1], px[2]);
        pane.ui.vectorscope_marker_x       = pos.x;
        pane.ui.vectorscope_marker_y       = pos.y;
        pane.ui.vectorscope_marker_visible = true;
    } else {
        pane.ui.vectorscope_marker_visible = false;
    }
    push_pane_ui(pane);
}

void AppController::show_document_pixels(SplitPane& pane) {
    auto pixels = active_pixels(pane);
    if (!pixels)
        return;
    pane.shown_pixels = pixels;
    if (m_gpu->usable()) {
        m_gpu->set_source(pane.id, std::move(pixels));
    } else {
        pane.ui.current_image = to_slint_image(*pixels);
        push_pane_ui(pane);
    }
}

view::ViewInputs AppController::view_inputs_for(const SplitPane& pane) const {
    view::ViewInputs in;
    in.image_w     = pane.ui.image_width;
    in.image_h     = pane.ui.image_height;
    in.view_w      = pane.viewport_w;
    in.view_h      = pane.viewport_h;
    in.pixel_ratio = m_window->window().scale_factor();
    in.fit         = pane.fit_mode;
    in.zoom        = pane.zoom_percent / 100.0;
    in.pan_x       = pane.vp_x;
    in.pan_y       = pane.vp_y;
    in.rotation    = pane.rotation;
    in.flip_h      = pane.flip_h;
    in.flip_v      = pane.flip_v;
    const double s = view::draw_scale(in);
    const auto interp = m_window->get_interpolation_mode();
    in.nearest     = interp != InterpolationMode::Regular && s >= 1.0;
    in.grid        = interp == InterpolationMode::PixelPerfectGrid && s >= 4.0;
    in.tiled       = m_window->get_tile_image() && pane.pano_cam.mode == PanoramaProjection::None;
    return in;
}

std::optional<std::pair<int, int>> AppController::checker_area(const SplitPane& pane) const {
    const auto [iw, ih] = active_dimensions(pane);
    if (iw <= 0 || ih <= 0)
        return std::nullopt;
    const float vw = pane.viewport_w;
    const float vh = pane.viewport_h;
    if (m_window->get_tile_image()) {
        if (vw <= 0.0f || vh <= 0.0f)
            return std::nullopt;
        return std::pair{static_cast<int>(std::ceil(vw)), static_cast<int>(std::ceil(vh))};
    }
    float zoom_frac = pane.zoom_percent / 100.0f;
    if (pane.fit_mode && vw > 0.0f && vh > 0.0f)
        zoom_frac = std::min(vw / static_cast<float>(iw), vh / static_cast<float>(ih));
    return std::pair{std::max(1, static_cast<int>(std::lround(static_cast<float>(iw) * zoom_frac))),
        std::max(1, static_cast<int>(std::lround(static_cast<float>(ih) * zoom_frac)))};
}

bool AppController::scopes_on_cpu(const SplitPane& pane) const {
    return pane.scopes_on_cpu || !m_gpu->usable();
}

const colors::RgbaBuffer* AppController::scope_pixels(const SplitPane& pane) const {
    if (pane.doc && gpu_edits_enabled(pane) && has_gpu_edits(pane)) {
        if (pane.gpu_hover_pixels && pane.gpu_hover_pixels->valid() && pane.gpu_hover_gen == pane.doc_gen)
            return pane.gpu_hover_pixels.get();
        return nullptr;
    }
    if (pane.shown_pixels)
        return pane.shown_pixels.get();
    if (pane.edited_pixels)
        return pane.edited_pixels.get();
    return pane.doc ? &pane.doc->pixels() : nullptr;
}

void AppController::request_gpu_edited_pixels(SplitPane& pane) {
    if (!pane.doc || !gpu_edits_enabled(pane) || !has_gpu_edits(pane))
        return;
    if (pane.gpu_hover_pixels && pane.gpu_hover_pixels->valid() && pane.gpu_hover_gen == pane.doc_gen)
        return;
    if (pane.gpu_hover_pending)
        return;
    pane.gpu_hover_pending = true;
    const int pid          = pane.id;
    const auto gen         = pane.doc_gen;
    m_gpu->read_edited(pid, [this, pid, gen](std::shared_ptr<const colors::RgbaBuffer> edited) {
        auto* p = find_pane(pid);
        if (!p)
            return;
        p->gpu_hover_pending = false;
        if (!p->doc || p->doc_gen != gen)
            return;
        if (edited && edited->valid()) {
            p->gpu_hover_pixels = std::move(edited);
            p->gpu_hover_gen    = gen;
        } else {
            p->gpu_hover_pixels = cpu_edited_pixels(*p);
            p->gpu_hover_gen    = gen;
        }
        if (scopes_on_cpu(*p)) {
            update_histogram_overlay(*p);
            update_vectorscope_overlay(*p);
        }
        if (p->hover_inside)
            update_hover_info(*p, p->hover_inside, p->hover_x, p->hover_y);
        else
            update_scope_hover_marker(*p);
    });
}

void AppController::note_shown_pixels(SplitPane& pane, std::shared_ptr<const colors::RgbaBuffer> pixels) {
    pane.shown_pixels = std::move(pixels);
    if (scopes_on_cpu(pane)) {
        update_histogram_overlay(pane);
        update_vectorscope_overlay(pane);
    } else {
        update_scope_hover_marker(pane);
    }
}

void AppController::update_pane_scopes(SplitPane& pane) {
    if (scopes_on_cpu(pane)) {
        if (gpu_edits_enabled(pane) && has_gpu_edits(pane) && !scope_pixels(pane))
            request_gpu_edited_pixels(pane);
        update_histogram_overlay(pane);
        update_vectorscope_overlay(pane);
        return;
    }
    pane.ui.histogram_visible   = pane.doc && histogram_enabled(pane);
    pane.ui.vectorscope_visible = pane.doc && vectorscope_enabled(pane);
    update_scope_hover_marker(pane);
    push_pane_ui(pane);
}

void AppController::update_vectorscope_overlay(SplitPane& pane) {
    const auto* pixels = scope_pixels(pane);
    if (!vectorscope_enabled(pane) || !pixels) {
        pane.ui.vectorscope_visible = false;
        update_scope_hover_marker(pane);
        push_pane_ui(pane);
        return;
    }
    pane.ui.vectorscope_plot    = to_slint_image(channel::compute_vectorscope(*pixels));
    pane.ui.vectorscope_visible = true;
    update_scope_hover_marker(pane);
    push_pane_ui(pane);
}

void AppController::update_histogram_overlay(SplitPane& pane) {
    const auto* pixels = scope_pixels(pane);
    if (!histogram_enabled(pane) || !pixels) {
        pane.ui.histogram_visible = false;
        pane.histogram_counts.reset();
        pane.histogram_max_count = 0;
        update_scope_hover_marker(pane);
        push_pane_ui(pane);
        return;
    }
    const auto counts        = channel::count_histogram(*pixels);
    pane.histogram_counts    = counts;
    pane.histogram_max_count = channel::histogram_max_count(counts);
    pane.ui.histogram_visible = true;
    apply_histogram_overlay(pane, channel::histogram_overlay(counts));
    update_scope_hover_marker(pane);
    push_pane_ui(pane);
}

void AppController::apply_histogram_overlay(SplitPane& pane, const channel::HistogramOverlay& overlay) {
    pane.ui.histogram_path_r       = slint::SharedString(overlay.path_r);
    pane.ui.histogram_path_g       = slint::SharedString(overlay.path_g);
    pane.ui.histogram_path_b       = slint::SharedString(overlay.path_b);
    pane.ui.histogram_path_k       = slint::SharedString(overlay.path_k);
    pane.ui.histogram_label_r_text = slint::SharedString(overlay.label_r_text);
    pane.ui.histogram_label_g_text = slint::SharedString(overlay.label_g_text);
    pane.ui.histogram_label_b_text = slint::SharedString(overlay.label_b_text);
    pane.ui.histogram_label_k_text = slint::SharedString(overlay.label_k_text);
}

void AppController::drop_display_pixels(SplitPane& pane) {
    pane.shown_pixels.reset();
    pane.gpu_hover_pixels.reset();
    pane.gpu_hover_gen     = 0;
    pane.gpu_hover_pending = false;
    pane.histogram_counts.reset();
    pane.histogram_max_count = 0;
    m_gpu->set_edits(pane.id, {}, std::nullopt);
    m_gpu->set_source(pane.id, nullptr);
    update_scope_hover_marker(pane);
}

void AppController::update_checkerboard(SplitPane& pane, int displayed_w, int displayed_h) {
    if (!pane.has_transparency || !pane.doc || displayed_w <= 0 || displayed_h <= 0) {
        if (pane.last_checker_cell != 0) {
            pane.ui.checkerboard_image = slint::Image();
            pane.last_checker_cell     = 0;
            pane.last_checker_w        = 0;
            pane.last_checker_h        = 0;
            push_pane_ui(pane);
        }
        return;
    }
    int cell          = std::clamp(m_checker_cell_base, kCHECKER_MIN_CELL, kCHECKER_MAX_CELL);
    const int longest = std::max(displayed_w, displayed_h);
    while (cell < (1 << 24) && (longest + cell - 1) / cell > kCHECKER_MAX_CELLS_PER_SIDE)
        cell *= 2;
    const int cols = std::max(1, (displayed_w + cell - 1) / cell);
    const int rows = std::max(1, (displayed_h + cell - 1) / cell);
    if (cell == pane.last_checker_cell && cols == pane.last_checker_w && rows == pane.last_checker_h)
        return;
    pane.last_checker_cell = cell;
    pane.last_checker_w    = cols;
    pane.last_checker_h    = rows;

    slint::SharedPixelBuffer<slint::Rgba8Pixel> pixels(
        static_cast<std::uint32_t>(cols), static_cast<std::uint32_t>(rows));
    slint::Rgba8Pixel* p = pixels.begin();
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < cols; ++x) {
            const bool white = ((x + y) & 1) == 0;
            auto& pix        = p[y * cols + x];
            pix.r            = kCHECKER_WHITE;
            pix.g            = kCHECKER_WHITE;
            pix.b            = kCHECKER_WHITE;
            pix.a            = white ? kCHECKER_WHITE_ALPHA : kCHECKER_CLEAR_ALPHA;
        }
    }
    pane.ui.checker_cell       = static_cast<float>(cell);
    pane.ui.checkerboard_image = slint::Image(std::move(pixels));
    push_pane_ui(pane);
}

}  // namespace biv
