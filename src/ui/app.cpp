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
#include <vector>

#include "butil/log.hpp"
#include "butil/str.hpp"
#include "butil/util.hpp"
#include "config.hpp"
#include "filesystem/archive_source.hpp"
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

channel::Mode to_channel_mode(ChannelMode m) {
    switch (m) {
        case ChannelMode::Invert: return channel::Mode::Invert;
        case ChannelMode::Histogram: return channel::Mode::RGB;
        case ChannelMode::Red: return channel::Mode::ChannelR;
        case ChannelMode::Green: return channel::Mode::ChannelG;
        case ChannelMode::Blue: return channel::Mode::ChannelB;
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
    return out;
}

std::string serialize_params(const FilterParams& p) {
    return std::format("{} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}", p.high_pass_radius, p.dog_fine,
        p.dog_coarse, p.sobel_smoothing, p.adaptive_block_percent, p.adaptive_offset, p.superpixel_count,
        p.superpixel_iterations, p.superpixel_compactness, p.lsb_bit, p.median_radius, p.clahe_tile, p.clahe_clip,
        p.threshold_value, p.threshold_luma ? 1 : 0, p.hue_center, p.hue_width, p.hue_hide_outside ? 1 : 0,
        p.lum_center, p.lum_width, p.lum_hide_outside ? 1 : 0);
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
                m_window->set_gpu_view_available(ok);
                update_panorama_availability();
                if (!ok) {
                    m_window->set_tile_image(false);
                    for (auto& pane : m_panes) {
                        pane.pano_cam = {};
                        pane.ui.panorama_mode = PanoramaMode::Disabled;
                        if (pane.doc && !m_video->active()) {
                            pane.ui.current_image = to_slint_image(pane.doc->pixels());
                            push_pane_ui(pane);
                        }
                    }
                    sync_focused_chrome();
                }
            },
            .rejected = [this](int pid, std::shared_ptr<const colors::RgbaBuffer> pixels) {
                if (auto* pane = find_pane(pid); pane && pixels) {
                    pane->ui.current_image = to_slint_image(*pixels);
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
    if (m_store->was_recovered()) {
        const auto& strings = m_window->global<Strings>();
        const auto msg      = to_std(strings.invoke_settings_reset_message(
            slint::SharedString(path_to_utf8(m_store->recovery_backup_path()))));
        pfd::message(to_std(strings.get_settings_reset_title()), msg, pfd::choice::ok, pfd::icon::warning);
    }

    m_pane_model = std::make_shared<slint::VectorModel<PaneState>>();
    m_window->set_panes(m_pane_model);
    create_pane();
    m_focused_pane_id = m_panes.front().id;
    sync_pane_layout();

    apply_persisted_state();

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
            open_path_in_pane(focused_pane(), path_from_utf8(result[0]));
        }
    });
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
    if (const auto failure = m_gpu->failure())
        report_cpu_fallback(*failure);
    m_window->on_request_rate([this](int stars) { rate_current(stars); });
    m_window->on_request_undo([this] { undo_last_rating(); });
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
        auto buf = pane.doc->pixels();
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

    if (pane.doc && !pane.showing_empty) {
        m_window->set_current_filename(slint::SharedString(display_name(pane.doc->source())));
        m_window->set_image_width(pane.doc->width());
        m_window->set_image_height(pane.doc->height());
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
        TabEntry e;
        e.name       = slint::SharedString(pane.tabs[i].pixels ? pane.tabs[i].name : path_to_utf8(pane.tabs[i].path.filename()));
        e.is_current = (static_cast<int>(i) == pane.active_tab);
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
        pane.tabs.push_back(TabInfo{*p, nullptr, {}, pane.filter});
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
    m_store->set(kSTORE_KEY_REMEMBER_ZOOM, bool_str(m_remember_zoom));
    m_store->set(kSTORE_KEY_RECURSIVE, bool_str(m_find_files_recursively));
    m_store->set(kSTORE_KEY_ONLY_IMAGES, bool_str(m_only_images));
    m_store->set(kSTORE_KEY_HOT_RELOAD, bool_str(m_hot_reload));
    m_store->set(kSTORE_KEY_LOAD_ART_FILES, bool_str(m_load_art_files));
    m_store->set(kSTORE_KEY_SHOW_TABS, bool_str(m_show_tabs));
    m_store->set(kSTORE_KEY_SYNC_SPLIT_VIEW, bool_str(m_sync_split_view));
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

void AppController::rebuild_visible(SplitPane& pane) {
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
    pane.doc.reset();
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
        m_loader.clear(clear_loader_main);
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

void AppController::refresh_directory_listing(SplitPane& pane) {
    if (!pane.dir)
        return;
    auto dir = DirectoryModel::open(pane.dir->root(), m_sort_mode, m_sort_descending, !m_only_images, m_load_art_files);
    if (!dir)
        return;

    const auto prev_key   = current_source_key(pane);
    const auto prev_index = pane.dir->current_index();
    std::optional<ImageSource> previous_source;
    if (!pane.dir->siblings().empty())
        previous_source = pane.dir->current();

    const auto& sibs              = dir->siblings();
    const auto new_sibling_count  = sibs.size();
    auto it = std::ranges::find_if(sibs, [&](const ImageSource& s) { return source_key(s) == prev_key; });
    const bool kept = it != sibs.end();
    if (kept)
        dir->jump_to(static_cast<std::size_t>(it - sibs.begin()));
    else if (!sibs.empty())
        dir->jump_to(std::min(prev_index, sibs.size() - 1));

    if (pane.current_file_deleted)
        pane.deleted_file_position = dir->current_index() + (pane.deleted_file_has_successor ? 0 : 1);

    const auto* previous_file = previous_source ? std::get_if<FileSource>(&*previous_source) : nullptr;
    std::error_code ec;
    const bool deleted = !pane.current_file_deleted && previous_file &&
        !std::filesystem::exists(previous_file->path, ec) && !ec && pane.doc &&
        source_key(pane.doc->source()) == prev_key;

    pane.dir = std::move(dir);
    invalidate_sibling_caches(pane);
    if (deleted) {
        pane.current_file_deleted       = true;
        pane.deleted_file_position      = prev_index;
        pane.deleted_file_has_successor = prev_index < new_sibling_count;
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

void AppController::open_path_in_pane(SplitPane& pane, const std::filesystem::path& path) {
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
            m_loader.clear(true);
        butil::log.error("Could not open '{}'", path.string());
        const auto name = open_target_name(path);
        show_empty_state(pane, to_std(m_window->global<Strings>().invoke_file_not_found(slint::SharedString(name))));
        if (pane.id == m_focused_pane_id)
            m_window->set_current_filename(slint::SharedString(name));
        return;
    }

    if (!dir->target_found()) {
        if (early_seq != 0)
            m_loader.clear(true);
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
            m_loader.clear(true);
        show_empty_state(pane, error);
        return;
    }
    if (pane.visible.empty()) {
        if (can_reuse_early)
            m_loader.clear(true);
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
    pane.tabs.push_back(TabInfo{path, nullptr, {}, new_tab_filter()});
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
    pane.tabs.push_back(TabInfo{{}, pixels, name, new_tab_filter()});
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
        open_path_in_pane(pane, tab.path);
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
    pane.active_tab = index;
    rebuild_tab_model(pane);
    show_tab(pane, index);
}

void AppController::close_tab(SplitPane& pane, int index) {
    if (index < 0 || index >= static_cast<int>(pane.tabs.size()))
        return;
    const auto& closing = pane.tabs[static_cast<std::size_t>(index)];
    if (closing.pixels || !closing.path.empty())
        m_closed_tabs.emplace_back(index, closing);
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
        if (paths->size() == 1)
            open_path_in_pane(*pane, paths->front());
        else
            open_files_in_pane(*pane, *paths);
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
    if (pane.current_file_deleted) {
        pane.current_file_deleted = false;
        if (!pane.deleted_file_has_successor)
            pane.dir->jump_to(pane.visible.front());
        refresh_current_image(pane);
        refresh_thumbstrip(true, std::nullopt);
        return;
    }
    const auto prev = pane.dir->current_index();
    const auto cur  = display_index_of(pane, prev).value_or(0);
    const auto next = (cur + 1) % pane.visible.size();
    pane.dir->jump_to(sibling_at_display(pane, next));
    refresh_current_image(pane);
    refresh_thumbstrip(true, prev);
}

void AppController::go_prev() {
    auto& pane = focused_pane();
    if (!pane.dir || pane.visible.empty())
        return;
    if (pane.current_file_deleted) {
        pane.current_file_deleted = false;
        const auto cur  = display_index_of(pane, pane.dir->current_index()).value_or(0);
        const auto dest = (cur == 0) ? (pane.visible.size() - 1) : (cur - 1);
        pane.dir->jump_to(sibling_at_display(pane, dest));
        refresh_current_image(pane);
        refresh_thumbstrip(true, std::nullopt);
        return;
    }
    const auto prev = pane.dir->current_index();
    const auto cur  = display_index_of(pane, prev).value_or(0);
    const auto dest = (cur == 0) ? (pane.visible.size() - 1) : (cur - 1);
    pane.dir->jump_to(sibling_at_display(pane, dest));
    refresh_current_image(pane);
    refresh_thumbstrip(true, prev);
}

void AppController::jump_to(std::size_t display_index) {
    auto& pane = focused_pane();
    if (!pane.dir || display_index >= pane.visible.size())
        return;
    const auto target = sibling_at_display(pane, display_index);
    if (!pane.current_file_deleted && target == pane.dir->current_index())
        return;
    pane.current_file_deleted = false;
    const auto prev           = pane.dir->current_index();
    pane.dir->jump_to(target);
    refresh_current_image(pane);
    refresh_thumbstrip(false, prev);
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
    auto& pane = focused_pane();
    if (!pane.doc)
        return;
    const float img_w = static_cast<float>(pane.doc->width());
    const float img_h = static_cast<float>(pane.doc->height());
    const float vx    = std::max(0.0f, (img_w - pane.viewport_w) / 2.0f);
    const float vy    = std::max(0.0f, (img_h - pane.viewport_h) / 2.0f);
    apply_pane_view(pane, false, 100.0f, vx, vy, true);
    m_window->window().request_redraw();
}

void AppController::update_panorama_availability() {
    const auto& pane = focused_pane();
    const bool ok    = m_gpu->usable() && pane.doc && !pane.showing_empty &&
        is_panorama_compatible_aspect(pane.doc->width(), pane.doc->height());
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
    auto& pane          = focused_pane();
    const auto proj     = to_panorama_projection(mode);
    const bool allowed  = proj == PanoramaProjection::None ||
        (m_gpu->usable() && pane.doc && is_panorama_compatible_aspect(pane.doc->width(), pane.doc->height()));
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
    const float sign = is_globe_projection(pane->pano_cam.mode) ? 1.0f : -1.0f;
    pane->pano_cam.yaw += sign * dx_px * kPANO_DRAG_SENSITIVITY;
    pane->pano_cam.pitch += sign * dy_px * kPANO_DRAG_SENSITIVITY;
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

    m_gpu->set_effect(pane.id, to_channel_mode(state.mode), state.heatmap, to_params(state.params));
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
    fp.mode       = to_channel_mode(state.mode);
    fp.heatmap    = state.heatmap;
    fp.params     = to_params(state.params);
    fp.rotation   = pane.rotation;
    fp.flip_h     = pane.flip_h;
    fp.flip_v     = pane.flip_v;

    const auto gen = m_clipboard_copy.begin_request(fp);
    if (!gen)
        return;

    const auto doc_pixels = pane.doc->pixels_shared();
    const int rot         = pane.rotation;
    const bool fh         = pane.flip_h;
    const bool fv         = pane.flip_v;

    auto finish = [this, gen = *gen, doc_pixels, rot, fh, fv](std::shared_ptr<const colors::RgbaBuffer> shown) {
        m_clipboard_copy.submit_pixels(gen, shown ? std::move(shown) : doc_pixels, rot, fh, fv);
    };

    if (m_gpu->usable())
        m_gpu->read_filtered(pane.id, std::move(finish));
    else
        finish(nullptr);
}

// ---- Slideshow & Fullscreen ----

void AppController::toggle_slideshow() {
    if (m_slideshow_active) {
        stop_slideshow();
        return;
    }
    const auto& pane = focused_pane();
    if (!pane.doc)
        return;

    m_slideshow_active          = true;
    m_slideshow_prev_fullscreen = m_window_state->is_fullscreen();
    m_slideshow_cur_image       = to_slint_image(pane.doc->pixels());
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
    for (auto& res : m_loader.take_thumb_results()) {
        if (res.folder_gen != focused.folder_gen || !focused.dir)
            continue;
        if (res.index >= focused.dir->siblings().size())
            continue;
        if (!thumbstrip_active())
            continue;
        insert_thumb(res.index, res.pixels ? to_slint_image(std::move(*res.pixels)) : slint::Image());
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

    if (res.thumb && pane.id == m_focused_pane_id && thumbstrip_active())
        insert_thumb(res.index, to_slint_image(std::move(*res.thumb)));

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
    pane.scopes_on_cpu = false;
    show_document_pixels(pane);
    update_pane_scopes(pane);

    if (!preserve_view) {
        if (m_remember_zoom && !pane.fit_mode) {
            const float zoom = pane.zoom_percent / 100.0f;
            const float vx   = std::max(0.0f, (static_cast<float>(pane.doc->width()) * zoom - pane.viewport_w) / 2.0f);
            const float vy   = std::max(0.0f, (static_cast<float>(pane.doc->height()) * zoom - pane.viewport_h) / 2.0f);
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

    if (pane.pano_cam.mode != PanoramaProjection::None &&
        !is_panorama_compatible_aspect(pane.doc->width(), pane.doc->height())) {
        pane.pano_cam         = {};
        pane.ui.panorama_mode = PanoramaMode::Disabled;
        m_gpu->set_panorama(pane.id, pane.pano_cam);
    }

    pane.ui.image_width  = pane.doc->width();
    pane.ui.image_height = pane.doc->height();
    pane.has_transparency = std::holds_alternative<MemorySource>(pane.doc->source())
        ? has_transparent_pixels(pane.doc->pixels())
        : butil::contains(kTRANSPARENT_EXTENSIONS, source_extension_lower(pane.doc->source()));
    pane.ui.has_transparency = pane.has_transparency;
    pane.last_checker_cell   = 0;
    pane.last_checker_w      = 0;
    pane.last_checker_h      = 0;
    if (!pane.has_transparency)
        pane.ui.checkerboard_image = slint::Image();
    push_pane_ui(pane);

    if (pane.id == m_focused_pane_id) {
        m_window->set_current_filename(slint::SharedString(display_name(pane.doc->source())));
        m_window->set_image_width(pane.doc->width());
        m_window->set_image_height(pane.doc->height());
        m_window->set_panorama_mode(pane.ui.panorama_mode);
        m_window->set_interpolation_mode(
            pane.doc->should_use_nearest_neighbor() ? InterpolationMode::PixelPerfect : InterpolationMode::Regular);
        update_panorama_availability();
        refresh_metadata();
        update_favorite_button();

        if (m_slideshow_active) {
            m_slideshow_cur_image = to_slint_image(pane.doc->pixels());
            m_window->set_slideshow_prev_image(m_slideshow_prev_image);
            m_window->set_slideshow_prev_zoom(m_slideshow_prev_zoom);
            m_window->set_slideshow_current_image(m_slideshow_cur_image);
            m_window->set_slideshow_fade(m_slideshow_prev_image.size().width > 0 ? 0.0f : 1.0f);
            m_window->set_slideshow_zoom(kSLIDESHOW_ZOOM_START);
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
    m_rating_history.push_back(RatingChange{id, file->path, *before});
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
    const int w     = pane.doc->width();
    const int h     = pane.doc->height();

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
    if (const auto p = m_folder_model->file_at(r))
        open_path_in_pane(focused_pane(), *p);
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

void AppController::rebuild_thumb_model(std::size_t lo, std::size_t hi) {
    const auto& pane = focused_pane();
    hi               = std::min(hi, pane.visible.size());
    lo               = std::min(lo, hi);

    std::vector<ThumbEntry> entries;
    if (pane.dir) {
        entries.reserve(hi - lo);
        const auto cur = pane.dir->current_index();
        for (std::size_t d = lo; d < hi; ++d) {
            const auto sib = pane.visible[d];
            ThumbEntry e;
            e.name       = slint::SharedString(display_name(pane.dir->siblings()[sib]));
            e.is_current = (sib == cur);
            if (sib < m_thumb_cache.size() && m_thumb_cache[sib])
                e.image = *m_thumb_cache[sib];
            entries.push_back(std::move(e));
        }
    }
    m_thumb_model = std::make_shared<slint::VectorModel<ThumbEntry>>(std::move(entries));
    m_window->set_thumbnails(m_thumb_model);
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
    const auto total  = pane.visible.size();
    const auto mat_lo = want_lo > kTHUMBSTRIP_MATERIALIZE_PAD ? want_lo - kTHUMBSTRIP_MATERIALIZE_PAD : 0;
    const auto mat_hi = std::min(total, want_hi + kTHUMBSTRIP_MATERIALIZE_PAD);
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
    if (win_lo < win_hi)
        m_loader.set_thumb_window(pane.visible[win_lo], pane.visible[win_hi - 1] + 1);
    else
        m_loader.set_thumb_window(0, 0);

    ensure_thumb_window_materialized(win_lo, win_hi);
    if (m_defer_startup_bg)
        return;
    submit_display_range(first, last, kThumbPriorityVisible);
    submit_display_range(win_lo, first, kThumbPriorityAdjacent);
    submit_display_range(last, win_hi, kThumbPriorityAdjacent);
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
    const bool valid   = m_window->get_mark_current_color() && pane.hover_inside && pixels && pane.hover_x >= 0 &&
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
    if (!pane.doc)
        return;
    auto pixels       = pane.doc->pixels_shared();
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
    if (!pane.doc)
        return std::nullopt;
    const float vw = pane.viewport_w;
    const float vh = pane.viewport_h;
    if (m_window->get_tile_image()) {
        if (vw <= 0.0f || vh <= 0.0f)
            return std::nullopt;
        return std::pair{static_cast<int>(std::ceil(vw)), static_cast<int>(std::ceil(vh))};
    }
    const int iw = pane.doc->width();
    const int ih = pane.doc->height();
    if (iw <= 0 || ih <= 0)
        return std::nullopt;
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
    if (!pane.doc)
        return nullptr;
    return pane.shown_pixels ? pane.shown_pixels.get() : &pane.doc->pixels();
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
    pane.histogram_counts.reset();
    pane.histogram_max_count = 0;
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
