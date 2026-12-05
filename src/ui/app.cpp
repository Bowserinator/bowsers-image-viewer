#include "app.hpp"

#include "butil/log.hpp"
#include "butil/str.hpp"
#include "butil/util.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <clip.h>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <portable-file-dialogs.h>
#include <optional>
#include <ranges>
#include <sstream>
#include <string>
#include <system_error>
#include <string_view>
#include <thread>
#include <vector>

#include "config.hpp"
#include "filesystem/archive_source.hpp"
#include "platform/windows_folder_sort.hpp"
#include "ui/sidebar/metadata.hpp"
#include "processing/histogram.hpp"
#include "processing/hover_info.hpp"
#include "processing/vectorscope.hpp"
#include "ui/slint_image.hpp"
#include "util/cross_platform_dialog.hpp"
#include "util/file.hpp"
#include "util/screen.hpp"
#include "util/store.hpp"
#include "util/store_sqlite.hpp"

namespace biv {

namespace {

// Slint's generated ChannelMode enum <-> our pure channel::Mode enum.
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

channel::Params to_params(const FilterParams& p) {
    channel::Params out;
    out.high_pass_radius        = std::clamp(p.high_pass_radius, 0.5f, 20.0f);
    out.dog_fine                = std::clamp(p.dog_fine, 0.2f, 5.0f);
    out.dog_coarse              = std::clamp(p.dog_coarse, 1.0f, 20.0f);
    out.sobel_smoothing         = std::clamp(p.sobel_smoothing, 0.3f, 5.0f);
    out.adaptive_block_percent  = std::clamp(p.adaptive_block_percent, 0.5f, 25.0f);
    out.adaptive_offset         = std::clamp(p.adaptive_offset, 0.0f, 40.0f);
    out.superpixel_count        = std::clamp(p.superpixel_count, 4, 400);
    out.superpixel_iterations   = std::clamp(p.superpixel_iterations, 1, 30);
    out.superpixel_compactness  = std::clamp(p.superpixel_compactness, 0.02f, 0.6f);
    out.lsb_bit                 = std::clamp(p.lsb_bit, 0, 1);
    out.median_radius           = std::clamp(p.median_radius, 1, 5);
    out.clahe_tile              = std::clamp(p.clahe_tile, 16, 256);
    out.clahe_clip              = std::clamp(p.clahe_clip, 1.0f, 10.0f);
    out.threshold_value         = std::clamp(p.threshold_value, 0, 255);
    out.threshold_luma          = p.threshold_luma;
    out.hue_center              = std::clamp(p.hue_center, 0.0f, 360.0f);
    out.hue_width               = std::clamp(p.hue_width, 0.0f, 360.0f);
    out.hue_hide_outside        = p.hue_hide_outside;
    out.lum_center              = std::clamp(p.lum_center, 0.0f, 255.0f);
    out.lum_width               = std::clamp(p.lum_width, 0.0f, 255.0f);
    out.lum_hide_outside        = p.lum_hide_outside;
    return out;
}

// One line, fixed field order, for the settings store.
std::string serialize_params(const FilterParams& p) {
    return std::format("{} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {} {}", p.high_pass_radius, p.dog_fine, p.dog_coarse,
        p.sobel_smoothing, p.adaptive_block_percent, p.adaptive_offset, p.superpixel_count, p.superpixel_iterations,
        p.superpixel_compactness, p.lsb_bit, p.median_radius, p.clahe_tile, p.clahe_clip, p.threshold_value,
        p.threshold_luma ? 1 : 0, p.hue_center, p.hue_width, p.hue_hide_outside ? 1 : 0, p.lum_center, p.lum_width,
        p.lum_hide_outside ? 1 : 0);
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

    // Settings saved before the sweep views existed stop here.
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

// Background thumbnail job priorities.
constexpr std::int32_t kThumbPriorityAdjacent = 5;
constexpr std::int32_t kThumbPriorityVisible  = 10;

// Label for the file open_path() failed on: just its filename, falling back
// to the whole path when it has no filename component (e.g. "/").
std::string open_target_name(const std::filesystem::path& path) {
    return path_to_utf8(path.filename().empty() ? path : path.filename());
}

// Persisted-int <-> Slint enum. sqlite only stores plain text, so these two
// enums (defined once in ui/theme.slint) still cross an int boundary at the
// store; an unrecognized/out-of-range int falls back to a sane default
// instead of relying on a separately hardcoded max to clamp against.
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
        default: return SortMode::Name;
    }
}

// Slint's generated SortOption enum <-> our plain-C++ filesystem::SortMode
// (kept separate so directory_model.hpp/.cpp don't need to include Slint
// headers -- same reasoning as to_channel_mode() above).
SortMode to_sort_mode(SortOption o) {
    switch (o) {
        case SortOption::Size: return SortMode::Size;
        case SortOption::Mtime: return SortMode::MTime;
        case SortOption::Name:
        default: return SortMode::Name;
    }
}

SortOption to_sort_option(SortMode m) {
    switch (m) {
        case SortMode::Size: return SortOption::Size;
        case SortMode::MTime: return SortOption::Mtime;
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
        const auto* row = reinterpret_cast<const std::uint8_t*>(img.data()) + y * spec.bytes_per_row;
        std::uint8_t* dst       = out->pixels.data() + y * spec.width * kBYTES_PER_PIXEL;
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

bool has_supported_open_extension(const std::filesystem::path& path, bool include_videos) {
    const auto ext = butil::lower(path_to_utf8(path.extension()));
    return include_videos ? butil::contains(kALL_EXTENSIONS, ext) : butil::contains(kIMAGE_EXTENSIONS, ext);
}

}  // namespace

AppController::AppController(slint::ComponentHandle<AppWindow> window) : m_window(std::move(window)) {
    // ui/theme.slint's `Metrics` global is the single source of truth for
    // these layout constants; read them back once instead of keeping a
    // second, hand-synced copy in config.hpp. (Window min/default size and
    // checker-cell-base are already the *default* value of their Slint
    // properties, so they don't need to be pushed back into the UI here.)
    const auto& metrics = m_window->global<Metrics>();
    m_thumb_spacing     = metrics.get_spacing_sm();
    m_min_window_w      = metrics.get_window_width_min();
    m_min_window_h      = metrics.get_window_height_min();
    m_default_window_w  = metrics.get_window_width_default();
    m_default_window_h  = metrics.get_window_height_default();
    m_sidebar_width_min = metrics.get_sidebar_width_min();
    m_sidebar_width_max = metrics.get_sidebar_width_max();
    m_checker_cell_base = static_cast<int>(std::lround(metrics.get_checker_cell_base()));

    m_thumbstrip_height_min = metrics.get_thumbstrip_height_min();
    m_thumbstrip_height_max = metrics.get_thumbstrip_height_max();

    m_video = std::make_unique<VideoController>(m_window, [this](std::shared_ptr<const colors::RgbaBuffer> frame) {
        note_shown_pixels(frame);
        if (m_gpu->usable())
            m_gpu->set_source(std::move(frame));
        else
            m_window->set_current_image(to_slint_image(*frame));
    });

    GpuImageView::Hooks gpu_hooks;
    gpu_hooks.inputs       = [this] { return current_view_inputs(); };
    gpu_hooks.show_image   = [this](slint::Image image) { m_window->set_current_image(std::move(image)); };
    gpu_hooks.show_tiled   = [this](slint::Image image) { m_window->set_tiled_image(std::move(image)); };
    gpu_hooks.availability = [this](bool available) { m_window->set_gpu_view_available(available); };
    gpu_hooks.rejected     = [this](std::shared_ptr<const colors::RgbaBuffer> pixels) {
        if (!pixels)
            return;
        m_window->set_current_image(to_slint_image(*pixels));
        note_shown_pixels(std::move(pixels));
    };
    gpu_hooks.show_histogram   = [this](const channel::HistogramCounts& counts) {
        m_histogram_counts    = counts;
        m_histogram_max_count = channel::histogram_max_count(counts);
        apply_histogram_overlay(channel::histogram_overlay(counts));
        update_scope_hover_marker();
    };
    gpu_hooks.show_vectorscope = [this](slint::Image image) {
        m_window->set_vectorscope_plot(std::move(image));
        update_scope_hover_marker();
    };
    gpu_hooks.scope_unavailable = [this] {
        m_scopes_on_cpu = true;
        update_histogram_overlay();
        update_vectorscope_overlay();
    };
    m_gpu = std::make_unique<GpuImageView>(m_window->window(), std::move(gpu_hooks));
    m_store = std::make_unique<SQLiteStore>(default_store_path());
    if (m_store->was_recovered()) {
        // Non-blocking OS notification rather than a modal: this shouldn't
        // stop the user from getting into the app, just tell them why their
        // settings just reset.
        const auto& strings = m_window->global<Strings>();
        pfd::notify(to_std(strings.get_settings_reset_title()),
            to_std(strings.invoke_settings_reset_message(
                slint::SharedString(path_to_utf8(m_store->recovery_backup_path())))),
            pfd::icon::warning);
    }
    apply_persisted_state();

    m_window->on_request_open([this] {
        auto result = pick_media_files();
        remember_open_directory(result);
        if (result.size() > 1) {
            std::vector<std::filesystem::path> paths;
            paths.reserve(result.size());
            for (const auto& r : result)
                paths.push_back(path_from_utf8(r));
            open_files(paths);
        } else if (!result.empty())
            open_path(path_from_utf8(result[0]));
    });
    m_window->on_request_new_tab([this] {
        // Whatever's already on screen always has a tab by this point (see
        // apply_main_document()), so there's nothing to seed here -- just
        // add the newly picked file(s) as additional tabs.
        const auto result = pick_media_files();
        remember_open_directory(result);
        for (const auto& r : result)
            add_tab(path_from_utf8(r));
    });
    m_window->on_request_show_hover_info_changed([this](bool) { persist_state(); });
    m_window->on_request_mark_current_color_changed([this](bool) {
        update_scope_hover_marker();
        persist_state();
    });
    m_window->on_request_hover_info([this](bool inside, int x, int y) { update_hover_info(inside, x, y); });
    m_window->on_request_paste([this] { paste_clipboard_image(); });
    m_window->on_request_tab_clicked([this](int i) { switch_tab(i); });
    m_window->on_request_tab_closed([this](int i) { close_tab(i); });
    m_window->on_request_tab_moved([this](int from, int to) { reorder_tab(from, to); });
    m_window->on_request_close_current_tab([this] { close_tab(m_active_tab); });
    m_window->on_request_restore_closed_tab([this] { restore_closed_tab(); });
    m_window->on_request_cycle_tab([this](int direction) { cycle_tab(direction); });
    m_window->on_request_select_tab([this](int number) { select_tab_number(number); });
    m_window->on_request_move_current_tab([this](int direction) { move_active_tab(direction); });
    m_window->on_request_prev([this] { go_prev(); });
    m_window->on_request_next([this] { go_next(); });
    m_window->on_request_first([this] { go_first(); });
    m_window->on_request_last([this] { go_last(); });
    m_window->on_request_fit([this] { set_fit_mode(true); });
    m_window->on_request_zoom_100([this] {
        if (!m_doc)
            return;
        m_window->set_fit_mode(false);
        m_window->set_zoom_percent(100.0f);
        float img_w = static_cast<float>(m_doc->width());
        float img_h = static_cast<float>(m_doc->height());
        float vw    = m_window->get_viewport_w();
        float vh    = m_window->get_viewport_h();
        m_window->set_vp_x(std::max(0.0f, (img_w - vw) / 2.0f));
        m_window->set_vp_y(std::max(0.0f, (img_h - vh) / 2.0f));
    });
    m_window->on_request_channel_changed([this](ChannelMode m) { set_channel_mode(m); });
    m_window->on_request_thumb_clicked([this](int i) { jump_to(static_cast<std::size_t>(i)); });
    m_window->on_request_heatmap_changed([this](bool enabled) { set_heatmap(enabled); });
    m_window->on_request_thumbstrip_scrolled([this](float vx, float vw) { on_thumbstrip_scrolled(vx, vw); });
    m_window->on_request_copy([this] {
        if (!m_doc)
            return;
        // The picture on screen is what gets copied: with an analysis view or
        // heatmap active that only exists on the GPU, so ask for it back.
        auto copy = [this](std::shared_ptr<const colors::RgbaBuffer> shown) {
            const auto& base = shown ? *shown : m_doc->pixels();
            auto buf         = colors::apply_orientation(
                base, m_window->get_rotation(), m_window->get_flip_h(), m_window->get_flip_v());
            std::thread([buf = std::move(buf)] {
                clip::image_spec spec;
                spec.width          = buf.width;
                spec.height         = buf.height;
                spec.bits_per_pixel = 32;
                spec.bytes_per_row  = buf.width * 4;
                spec.red_mask       = 0x000000FF;
                spec.green_mask     = 0x0000FF00;
                spec.blue_mask      = 0x00FF0000;
                spec.alpha_mask     = 0xFF000000;
                spec.red_shift      = 0;
                spec.green_shift    = 8;
                spec.blue_shift     = 16;
                spec.alpha_shift    = 24;
                clip::image img(buf.pixels.data(), spec);
                clip::set_image(img);
            }).detach();
        };
        if (m_gpu->usable())
            m_gpu->read_filtered(std::move(copy));
        else
            copy(nullptr);
    });
    m_window->on_request_video_toggle_pause([this] { m_video->toggle_pause(); });
    m_window->on_request_video_step([this](int direction) { m_video->step(direction); });
    m_window->on_request_video_seek([this](float seconds, bool final) { m_video->seek(seconds, final); });
    m_window->on_request_video_volume([this](float volume) { m_video->set_volume(volume); });
    m_window->on_request_video_volume_committed([this] { persist_state(); });
    m_window->on_request_video_time_display_toggle([this] { m_video->toggle_time_display(); });
    m_window->on_request_favorite([this] { toggle_favorite(); });
    m_window->on_request_filter_favorites([this](bool on) { set_filter_favorites(on); });
    m_window->on_request_sidebar_toggled([this](bool) { persist_state(); });
    m_window->on_request_sidebar_width_changed([this] { persist_state(); });
    m_window->on_request_thumbstrip_toggled([this](bool visible) {
        if (visible)
            refresh_directory_listing();
        else
            teardown_thumbstrip();
        persist_state();
    });
    m_window->on_request_thumbstrip_height_changed([this] { persist_state(); });
    m_window->on_request_sidebar_tab_changed([this](SidebarTab) { persist_state(); });
    m_toasts = std::make_unique<ToastQueue>(m_window);
    m_window->on_request_rate([this](int stars) { rate_current(stars); });
    m_window->on_request_undo([this] { undo_last_rating(); });
    m_window->on_request_filter_params_changed([this] { apply_effect(); });
    m_window->on_request_filter_params_committed([this] { persist_state(); });
    m_window->on_request_remember_zoom_changed([this](bool enabled) {
        m_remember_zoom = enabled;
        persist_state();
    });
    m_window->on_request_only_images_changed([this](bool enabled) { set_only_images(enabled); });
    m_window->on_request_dark_mode_changed([this](bool) {
        sync_widget_color_scheme();
        persist_state();
    });
    m_window->on_request_bg_color_changed([this](BgColorMode mode) { set_bg_color_mode(mode); });
    m_window->on_request_sort_changed([this](SortOption opt) { set_sort_mode(to_sort_mode(opt)); });
    m_window->on_request_sort_direction_changed([this](bool descending) { set_sort_descending(descending); });
    m_window->on_request_print([this] {
        if (!m_doc)
            return;
        auto buf = m_doc->pixels();
        std::thread([buf = std::move(buf)] { (void)platform::print_image(buf); }).detach();
    });
    m_window->on_request_open_folder([this] {
        if (!m_doc)
            return;
        std::visit(
            [](const auto& s) {
                using T = std::decay_t<decltype(s)>;
                if constexpr (std::is_same_v<T, FileSource>)
                    (void)platform::reveal_in_file_manager(s.path);
                else if constexpr (std::is_same_v<T, ArchiveSource>)
                    (void)platform::reveal_in_file_manager(s.archive_path);
            },
            m_doc->source());
    });
    m_ui_timer.start(
        slint::TimerMode::Repeated, std::chrono::milliseconds(kUI_TIMER_MS), [this] { pump_async_results(); });

    m_folder_model                     = FolderModel::create();
    m_folder_model->on_loading_changed = [this](bool loading) {
        m_window->set_folder_loading(loading);
    };
    m_window->set_folder_rows(m_folder_model);
    m_folder_model->set_sort(m_sort_mode, m_sort_descending);  // sort loaded from the store before the model existed
    m_window->on_request_folder_row_clicked([this](int row) { on_folder_row_clicked(row); });
    m_loader.set_on_ready([this, alive = m_alive] {
        slint::invoke_from_event_loop([this, alive] {
            if (alive->load(std::memory_order_acquire))
                drain_loader_results();
        });
    });
}

AppController::~AppController() {
    m_alive->store(false, std::memory_order_release);
    m_loader.set_on_ready({});
    m_folder_model->on_loading_changed = nullptr;
    persist_state();
}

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
            m_window->set_sidebar_width(static_cast<float>(std::clamp(
                *n, static_cast<double>(m_sidebar_width_min), static_cast<double>(m_sidebar_width_max))));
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
        if (auto params = parse_params(*v, m_window->get_filter_params()))
            m_window->set_filter_params(*params);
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
    if (auto v = m_store->get(kSTORE_KEY_ONLY_IMAGES)) {
        if (auto b = butil::str_to<bool>(*v)) {
            m_only_images = *b;
            m_window->set_only_images(*b);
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
    restore_window_size();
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
    auto scheme = m_window->get_dark_mode() ? slint::cbindgen_private::ColorScheme::Dark
                                            : slint::cbindgen_private::ColorScheme::Light;
    m_window->global<WidgetPalette>().set_color_scheme(scheme);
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
    m_store->set(kSTORE_KEY_ONLY_IMAGES, bool_str(m_only_images));
    m_store->set(kSTORE_KEY_SHOW_HOVER_INFO, bool_str(m_window->get_show_hover_info()));
    m_store->set(kSTORE_KEY_MARK_CURRENT_COLOR, bool_str(m_window->get_mark_current_color()));
    m_store->set(kSTORE_KEY_VIDEO_VOLUME, std::to_string(m_video->volume()));
    m_store->set(kSTORE_KEY_VIDEO_TIME_REMAINING, bool_str(m_video->time_display_remaining()));

    std::vector<std::string> favs(m_favorites.begin(), m_favorites.end());
    std::sort(favs.begin(), favs.end());
    m_store->set(kSTORE_KEY_FAVORITES, encode_list(favs));
    m_store->set(kSTORE_KEY_LAST_OPEN_DIRECTORY, path_to_utf8(m_last_open_directory));

    // Use the last size observed while the window was alive. After run()
    // returns, Window::size() is often the initial default (or 0), which
    // would persist a narrower window than the user just had.
    if (m_saved_window_w >= m_min_window_w && m_saved_window_h >= m_min_window_h) {
        m_store->set(kSTORE_KEY_WINDOW_WIDTH, std::to_string(static_cast<int>(std::lround(m_saved_window_w))));
        m_store->set(kSTORE_KEY_WINDOW_HEIGHT, std::to_string(static_cast<int>(std::lround(m_saved_window_h))));
        m_store->set(kSTORE_KEY_WINDOW_SCALE, std::to_string(m_saved_window_scale));
    }
    m_store->set(kSTORE_KEY_WINDOW_MAXIMIZED, bool_str(m_saved_window_maximized));
    if (m_saved_window_pos) {
        m_store->set(kSTORE_KEY_WINDOW_X, std::to_string(m_saved_window_x));
        m_store->set(kSTORE_KEY_WINDOW_Y, std::to_string(m_saved_window_y));
    }
    m_store->save();
}

std::string AppController::current_source_key() const {
    if (!m_dir || m_dir->siblings().empty())
        return {};
    return source_key(m_dir->current());
}

void AppController::update_favorite_button() {
    if (m_showing_empty) {
        m_window->set_is_favorited(false);
        return;
    }
    const auto key = m_current_file_deleted && m_doc ? source_key(m_doc->source()) : current_source_key();
    m_window->set_is_favorited(!key.empty() && m_favorites.contains(key));
}

bool AppController::is_favorite_source(const ImageSource& src) const {
    return m_favorites.contains(source_key(src));
}

std::optional<std::size_t> AppController::display_index_of(std::size_t sibling) const {
    auto it = std::lower_bound(m_visible.begin(), m_visible.end(), sibling);
    if (it == m_visible.end() || *it != sibling)
        return std::nullopt;
    return static_cast<std::size_t>(it - m_visible.begin());
}

std::size_t AppController::sibling_at_display(std::size_t display) const {
    return m_visible.at(display);
}

void AppController::rebuild_visible() {
    m_visible.clear();
    if (!m_dir)
        return;
    const auto& sibs = m_dir->siblings();
    m_visible.reserve(sibs.size());
    for (std::size_t i = 0; i < sibs.size(); ++i)
        if (!m_filter_favorites || is_favorite_source(sibs[i]))
            m_visible.push_back(i);
}

void AppController::clear_viewport_image() {
    m_current_file_deleted = false;
    m_deleted_file_has_successor = false;
    m_deleted_file_position = 0;
    m_video->stop();
    m_doc.reset();
    m_has_transparency = false;
    drop_display_pixels();
    update_scopes();
    m_window->set_current_image(slint::Image());
    m_window->set_has_transparency(false);
    m_window->set_checkerboard_image(slint::Image());
    m_window->set_current_filename(slint::SharedString());
    m_window->set_image_width(0);
    m_window->set_image_height(0);
    m_window->set_source_label(slint::SharedString());
    ++m_meta_seq;
    m_window->set_current_file_size(slint::SharedString());
    set_metadata_rows({});
    m_window->set_is_favorited(false);
    m_window->set_thumb_current_index(0);
}

void AppController::show_empty_state(std::string_view message) {
    m_showing_empty    = true;
    m_defer_startup_bg = false;
    m_early_load_seq   = 0;
    ++m_load_seq;
    m_window->set_image_loading(false);
    clear_viewport_image();
    if (message.empty())
        m_window->set_viewport_message(slint::SharedString(empty_viewport_message()));
    else
        m_window->set_viewport_message(slint::SharedString(std::string(message)));
    m_window->set_thumb_entries_total(static_cast<int>(m_visible.size()));
    materialize_default_thumb_window();
}

std::vector<std::string> AppController::pick_media_files() {
    const auto& strings = m_window->global<Strings>();
    // "*.png *.jpg ..." straight from the extension list (images + videos).
    const auto globs = butil::join(
        kALL_EXTENSIONS | std::views::transform([](std::string_view e) { return "*" + std::string(e); }), " ");
    pfd::open_file dialog(to_std(strings.get_open_dialog_title()), path_to_utf8(m_last_open_directory),
        {to_std(strings.get_media_files()), globs, to_std(strings.get_all_files()), "*"}, pfd::opt::multiselect);
    return dialog.result();
}

std::string AppController::empty_viewport_message() const {
    const auto& strings = m_window->global<Strings>();
    // Favorites-filter empty label takes precedence over "no images in folder".
    if (m_filter_favorites)
        return to_std(m_favorites.empty() ? strings.get_no_favorites() : strings.get_no_favorites_in_directory());
    return to_std(strings.get_no_images());
}

std::optional<slint::LogicalSize> AppController::monitor_logical_size() const {
    platform::ScreenSize px;
#if defined(_WIN32)
    const auto pos = m_window->window().position();
    px = platform::work_area_at_px(pos.x, pos.y);
    if (!px.valid)
        px = platform::primary_work_area_px();
#else
    px = platform::primary_work_area_px();
#endif

    if (!px.valid || px.width < 1.0f || px.height < 1.0f)
        return std::nullopt;

    float scale = m_window->window().scale_factor();
    if (!(scale > 0.0f))
        scale = 1.0f;
    return slint::LogicalSize({px.width / scale, px.height / scale});
}

void AppController::set_window_size_clamped(float w, float h) {
    if (const auto mon = monitor_logical_size()) {
        w = std::min(w, static_cast<float>(mon->width));
        h = std::min(h, static_cast<float>(mon->height));
    }
    w              = std::max(w, m_min_window_w);
    h              = std::max(h, m_min_window_h);
    const auto cur = m_window->window().size();
    if (std::abs(w - static_cast<float>(cur.width)) > 0.5f || std::abs(h - static_cast<float>(cur.height)) > 0.5f)
        m_window->window().set_size(slint::LogicalSize({w, h}));
}

void AppController::restore_window_size() {
    int x = 0;
    int y = 0;
    bool have_x = false;
    bool have_y = false;
    if (auto v = m_store->get(kSTORE_KEY_WINDOW_X)) {
        if (auto n = butil::str_to<int>(*v)) {
            x = *n;
            have_x = true;
        }
    }
    if (auto v = m_store->get(kSTORE_KEY_WINDOW_Y)) {
        if (auto n = butil::str_to<int>(*v)) {
            y = *n;
            have_y = true;
        }
    }
    if (have_x && have_y && !m_saved_window_maximized && !m_window->window().is_maximized())
        m_window->window().set_position(slint::PhysicalPosition({x, y}));

    float w = m_default_window_w;
    float h = m_default_window_h;
    float saved_scale = 0.0f;
    if (auto v = m_store->get(kSTORE_KEY_WINDOW_WIDTH)) {
        if (auto n = butil::str_to<double>(*v); n && *n > 0.0)
            w = static_cast<float>(*n);
    }
    if (auto v = m_store->get(kSTORE_KEY_WINDOW_HEIGHT)) {
        if (auto n = butil::str_to<double>(*v); n && *n > 0.0)
            h = static_cast<float>(*n);
    }
    if (auto v = m_store->get(kSTORE_KEY_WINDOW_SCALE)) {
        if (auto n = butil::str_to<double>(*v); n && *n > 0.0)
            saved_scale = static_cast<float>(*n);
    }

    const float current_scale = m_window->window().scale_factor();
    if (saved_scale > 0.0f && current_scale > 0.0f) {
        w *= current_scale / saved_scale;
        h *= current_scale / saved_scale;
    }

    if (auto v = m_store->get(kSTORE_KEY_WINDOW_MAXIMIZED)) {
        if (auto b = butil::str_to<bool>(*v))
            m_saved_window_maximized = *b;
    }

    m_saved_window_w = w;
    m_saved_window_h = h;
    m_saved_window_scale = current_scale > 0.0f ? current_scale : 1.0f;
    m_window->set_restored_width(w);
    m_window->set_restored_height(h);
    if (!m_window->window().is_maximized())
        set_window_size_clamped(w, h);
    if (m_saved_window_maximized) {
        m_window->window().set_maximized(true);
        m_maximize_grace_ticks = kMAXIMIZE_GRACE_TICKS;
    }
    m_last_live_maximized = m_window->window().is_maximized();
}

void AppController::note_live_window_size() {
    if (!m_window_size_ready)
        return;
    // Right after a restore, is_maximized() can still read false until the
    // window system has applied it; don't let that overwrite the saved state.
    if (m_maximize_grace_ticks > 0) {
        --m_maximize_grace_ticks;
        if (!m_window->window().is_maximized())
            return;
        m_maximize_grace_ticks = 0;
    }
    const bool maximized = m_window->window().is_maximized();
    if (maximized != m_last_live_maximized) {
        m_last_live_maximized = maximized;
        m_window->invoke_close_settings_popup();
    }
    m_saved_window_maximized = maximized;
    // While maximized, the live size/position are the maximized ones; keep
    // the last normal ones so un-maximizing restores them.
    if (m_saved_window_maximized)
        return;
    const auto sz = m_window->window().size();
    const float w = static_cast<float>(sz.width);
    const float h = static_cast<float>(sz.height);
    if (w >= m_min_window_w && h >= m_min_window_h) {
        m_saved_window_w = w;
        m_saved_window_h = h;
        const float scale = m_window->window().scale_factor();
        if (scale > 0.0f)
            m_saved_window_scale = scale;
    }
    const auto pos = m_window->window().position();
    m_saved_window_x = pos.x;
    m_saved_window_y = pos.y;
    m_saved_window_pos = true;
}

void AppController::set_bg_color_mode(BgColorMode mode) {
    if (m_bg_color_mode == mode)
        return;
    m_bg_color_mode = mode;
    m_window->set_bg_color_mode(mode);
    const auto area = checker_area();
    if (mode == BgColorMode::Checkerboard && m_has_transparency && area) {
        update_checkerboard(area->first, area->second);
    } else {
        m_window->set_checkerboard_image(slint::Image());
        m_last_checker_cell = 0;
        m_last_checker_w = 0;
        m_last_checker_h = 0;
    }
    persist_state();
}

void AppController::invalidate_sibling_caches(bool clear_loader_main) {
    ++m_folder_gen;
    m_loader.clear(clear_loader_main);
    if (clear_loader_main)
        m_early_load_seq = 0;
    m_thumb_cache.assign(m_dir ? m_dir->siblings().size() : 0, std::nullopt);
    m_thumb_lru.clear();
    m_thumb_lru_pos.clear();
}

// Shared by set_sort_mode()/set_sort_descending(): re-sorts m_dir per the
// current m_sort_mode/m_sort_descending and refreshes everything keyed off
// sibling index. Sibling indices just changed meaning; the sibling-indexed
// thumbnail cache and any in-flight decode jobs from before the resort
// would now label the wrong image, so drop them the same way opening a
// fresh folder does (adopt_directory()) and let the strip repopulate.
void AppController::resort_directory() {
    if (!m_dir)
        return;
    m_dir->resort(m_sort_mode, m_sort_descending);
    invalidate_sibling_caches();
    if (m_current_file_deleted) {
        m_deleted_file_position = m_dir->current_index() + (m_deleted_file_has_successor ? 0 : 1);
        apply_visible_filter();
        return;
    }
    rebuild_visible();
    if (auto d = display_index_of(m_dir->current_index()))
        m_window->set_thumb_current_index(static_cast<int>(*d));
    refresh_thumbstrip(true, std::nullopt);
}

void AppController::set_sort_mode(SortMode mode) {
    if (m_sort_mode == mode)
        return;
    m_sort_mode = mode;
    m_window->set_sort_option(to_sort_option(mode));
    m_folder_model->set_sort(m_sort_mode, m_sort_descending);
    resort_directory();
    persist_state();
}

void AppController::set_sort_descending(bool descending) {
    if (m_sort_descending == descending)
        return;
    m_sort_descending = descending;
    m_window->set_sort_descending(descending);
    m_folder_model->set_sort(m_sort_mode, m_sort_descending);
    resort_directory();
    persist_state();
}

void AppController::set_filter_favorites(bool enabled) {
    if (m_filter_favorites == enabled)
        return;
    m_filter_favorites = enabled;
    m_window->set_filter_favorites(enabled);
    apply_visible_filter();
}

void AppController::apply_visible_filter(bool force_reload) {
    if (!m_dir) {
        if (m_doc && std::holds_alternative<MemorySource>(m_doc->source()))
            return;
        if (m_filter_favorites)
            show_empty_state();
        else {
            m_showing_empty = false;
            m_window->set_viewport_message(slint::SharedString());
        }
        return;
    }

    const auto prev_sib = m_dir->current_index();
    rebuild_visible();
    if (m_current_file_deleted) {
        m_showing_empty = false;
        m_window->set_viewport_message(slint::SharedString());
        if (!m_visible.empty()) {
            if (!display_index_of(m_dir->current_index())) {
                auto it = std::lower_bound(m_visible.begin(), m_visible.end(), m_dir->current_index());
                if (it == m_visible.end())
                    --it;
                m_dir->jump_to(*it);
            }
            if (auto d = display_index_of(m_dir->current_index()))
                m_window->set_thumb_current_index(static_cast<int>(*d));
            m_deleted_file_has_successor = m_dir->current_index() >= m_deleted_file_position;
        }
        materialize_default_thumb_window();
        refresh_thumbstrip(true, std::nullopt);
        update_favorite_button();
        return;
    }
    if (m_visible.empty()) {
        show_empty_state();
        return;
    }

    m_showing_empty = false;
    m_window->set_viewport_message(slint::SharedString());

    bool need_reload = force_reload || !m_doc;
    if (!display_index_of(m_dir->current_index())) {
        auto it = std::lower_bound(m_visible.begin(), m_visible.end(), prev_sib);
        if (it == m_visible.end())
            --it;
        m_dir->jump_to(*it);
        need_reload = true;
    }

    materialize_default_thumb_window();
    if (need_reload)
        refresh_current_image();
    else {
        if (auto d = display_index_of(m_dir->current_index()))
            m_window->set_thumb_current_index(static_cast<int>(*d));
        update_favorite_button();
    }
    refresh_thumbstrip(true, std::nullopt);
}

void AppController::refresh_directory_listing() {
    if (!m_dir)
        return;
    auto dir = DirectoryModel::open(m_dir->root(), m_sort_mode, m_sort_descending, !m_only_images);
    if (!dir)
        return;  // folder is gone; keep showing what we have

    const auto prev_key = current_source_key();
    const auto prev_index = m_dir->current_index();
    std::optional<ImageSource> previous_source;
    if (!m_dir->siblings().empty())
        previous_source = m_dir->current();

    const auto& sibs = dir->siblings();
    const auto new_sibling_count = sibs.size();
    auto it = std::ranges::find_if(sibs, [&](const ImageSource& s) { return source_key(s) == prev_key; });
    const bool kept = it != sibs.end();
    if (kept)
        dir->jump_to(static_cast<std::size_t>(it - sibs.begin()));
    else if (!sibs.empty())
        dir->jump_to(std::min(prev_index, sibs.size() - 1));
    if (m_current_file_deleted)
        m_deleted_file_position = dir->current_index() + (m_deleted_file_has_successor ? 0 : 1);

    const auto* previous_file = previous_source ? std::get_if<FileSource>(&*previous_source) : nullptr;
    std::error_code ec;
    const bool deleted = !m_current_file_deleted && previous_file
        && !std::filesystem::exists(previous_file->path, ec) && !ec && m_doc
        && source_key(m_doc->source()) == prev_key;

    m_dir = std::move(dir);
    invalidate_sibling_caches();
    if (deleted) {
        m_current_file_deleted = true;
        m_deleted_file_position = prev_index;
        m_deleted_file_has_successor = prev_index < new_sibling_count;
        std::string name = display_name(*previous_source);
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
    apply_visible_filter(!kept);
}

void AppController::set_only_images(bool enabled) {
    m_only_images = enabled;
    refresh_directory_listing();
    persist_state();
}

void AppController::rate_current(int stars) {
    if (m_current_file_deleted) {
        m_toasts->show("Can't rate a file deleted on disk", ToastKind::Error);
        return;
    }
    if (m_showing_empty || !m_dir || m_dir->siblings().empty())
        return;
    const auto* file = std::get_if<FileSource>(&m_dir->current());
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
    const auto& strings = m_window->global<Strings>();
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
        const auto* current = m_dir ? std::get_if<FileSource>(&m_dir->current()) : nullptr;
        if (current && current->path == change.path)
            refresh_metadata();
        m_toasts->show(to_std(m_window->global<Strings>().get_rating_undone()), ToastKind::Info);
    } else
        m_toasts->show(to_std(m_window->global<Strings>().get_rating_undo_failed()), ToastKind::Error);
}

void AppController::undo_last_rating() {
    if (!m_rating_history.empty())
        undo_rating_change(m_rating_history.back().id);
}

void AppController::refresh_metadata() {
    if (!m_doc)
        return;
    const auto& src  = m_doc->source();
    const auto name  = display_name(src);
    const int w      = m_doc->width();
    const int h      = m_doc->height();
    const auto basic = sidebar::collect_basic_metadata(src, name, w, h);
    m_window->set_current_file_size(slint::SharedString(basic.size));
    set_metadata_rows(basic.rows);
    if (sidebar::needs_async_metadata(src))
        m_meta_seq = m_loader.request_metadata(src, name, w, h);
    else
        ++m_meta_seq;
}

void AppController::set_metadata_rows(const std::vector<sidebar::MetadataRow>& rows) {
    struct SectionBuf {
        slint::SharedString title;
        std::vector<MetaItem> items;
    };
    std::vector<SectionBuf> grouped;
    const auto& strings = m_window->global<Strings>();
    const auto tr       = [&](const std::string& key) { return strings.invoke_metadata_text(slint::SharedString(key)); };
    for (const auto& r : rows) {
        if (r.kind == sidebar::MetadataRow::Kind::Header) {
            grouped.push_back({tr(r.label), {}});
            continue;
        }
        if (grouped.empty())
            grouped.push_back({});
        MetaItem item;
        item.kind  = static_cast<int>(r.kind);
        item.label = tr(r.label);
        item.value = r.translate_value ? tr(r.value) : slint::SharedString(r.value);
        item.stars = r.stars;
        grouped.back().items.push_back(std::move(item));
    }
    std::vector<MetaSection> sections;
    sections.reserve(grouped.size());
    for (auto& g : grouped) {
        MetaSection s;
        s.title = std::move(g.title);
        s.rows  = std::make_shared<slint::VectorModel<MetaItem>>(std::move(g.items));
        sections.push_back(std::move(s));
    }
    m_window->set_metadata_sections(std::make_shared<slint::VectorModel<MetaSection>>(std::move(sections)));
}

void AppController::toggle_favorite() {
    const auto key = m_current_file_deleted && m_doc ? source_key(m_doc->source()) : current_source_key();
    if (key.empty() || m_showing_empty)
        return;
    if (m_favorites.contains(key))
        m_favorites.erase(key);
    else
        m_favorites.insert(key);
    update_favorite_button();
    persist_state();
    if (m_filter_favorites)
        apply_visible_filter();
}

// Shared by open_path() (and, via that, add_tab()): resets loader/thumb state for a freshly
// opened DirectoryModel and shows its first visible entry (or the empty state).
// `error` non-empty means the file the user asked for could NOT be opened (e.g.
// unsupported extension): keep the folder's thumbstrip/sidebar context but show
// the error overlay instead of jumping to some other image in the folder.
void AppController::adopt_directory(
    std::optional<DirectoryModel> dir, std::string_view error, std::uint64_t early_seq) {
    m_current_file_deleted       = false;
    m_deleted_file_has_successor = false;
    m_deleted_file_position      = 0;
    m_dir                        = std::move(dir);

    bool can_reuse_early = early_seq != 0 && error.empty() && m_dir && !m_dir->siblings().empty();
    invalidate_sibling_caches(!can_reuse_early);
    rebuild_visible();
    if (!error.empty()) {
        if (can_reuse_early)
            m_loader.clear(true);
        show_empty_state(error);
        return;
    }
    if (m_visible.empty()) {
        if (can_reuse_early)
            m_loader.clear(true);
        show_empty_state();
        return;
    }
    m_showing_empty = false;
    m_window->set_viewport_message(slint::SharedString());
    if (!display_index_of(m_dir->current_index())) {
        m_dir->jump_to(m_visible.front());
        can_reuse_early = false;
    }
    if (!m_doc)
        m_defer_startup_bg = true;
    refresh_current_image(can_reuse_early ? early_seq : 0);
    refresh_thumbstrip(true, std::nullopt);
}

// Windows only: if Explorer already has a sort (column and direction) on
// file for `folder`, prefer that over whatever the app last had saved --
// otherwise (non-Windows, or nothing on file for this folder)
// m_sort_mode/m_sort_descending are left as-is, i.e. whatever was loaded
// from the store.
void AppController::apply_explorer_folder_sort(const std::filesystem::path& folder) {
    if (auto detected = platform::detect_explorer_folder_sort(folder);
        detected && (detected->mode != m_sort_mode || detected->descending != m_sort_descending)) {
        m_sort_mode       = detected->mode;
        m_sort_descending = detected->descending;
        m_window->set_sort_option(to_sort_option(m_sort_mode));
        m_window->set_sort_descending(m_sort_descending);
        m_folder_model->set_sort(m_sort_mode, m_sort_descending);
        persist_state();
    }
}

void AppController::open_path(const std::filesystem::path& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::file_status st = fs::status(path, ec);
    const bool is_dir        = fs::is_directory(st);
    const fs::path folder    = is_dir                       ? path
                             : path.parent_path().empty() ? fs::path(".")
                                                          : path.parent_path();

    std::uint64_t early_seq = 0;
    if (!is_dir && fs::is_regular_file(st) && !archive::is_archive_path(path) &&
        has_supported_open_extension(path, !m_only_images) &&
        (!m_filter_favorites || is_favorite_source(FileSource{path}))) {
        early_seq = m_loader.request_main(0, FileSource{path}, m_folder_gen + 1, thumbstrip_active());
    }

    apply_explorer_folder_sort(folder);

    auto dir = DirectoryModel::open(path, m_sort_mode, m_sort_descending, !m_only_images);
    if (!dir) {
        if (early_seq != 0)
            m_loader.clear(true);
        butil::log.error("Could not open '{}'", path.string());
        const auto name = open_target_name(path);
        show_empty_state(to_std(m_window->global<Strings>().invoke_file_not_found(slint::SharedString(name))));
        m_window->set_current_filename(slint::SharedString(name));
        return;
    }
    if (!dir->target_found()) {
        if (early_seq != 0)
            m_loader.clear(true);
        const auto name = open_target_name(path);
        adopt_directory(std::move(dir),
            to_std(m_window->global<Strings>().invoke_unsupported_file_type(slint::SharedString(name))));
        m_window->set_current_filename(slint::SharedString(name));
        return;
    }
    adopt_directory(std::move(dir), {}, early_seq);
}

void AppController::open_files(const std::vector<std::filesystem::path>& paths) {
    // A multi-file selection (multi-select "Open with", or several paths
    // passed on the command line) used to be collapsed into one DirectoryModel restricted to
    // just those files, which left the thumbstrip showing only the
    // selection instead of the folder it came from. Open each file as its
    // own tab instead (same as on_request_new_tab()'s handling of a
    // multi-select "Open" dialog) -- add_tab() -> open_path() re-derives
    // each file's folder and applies that folder's remembered Explorer
    // sort individually, so this also does the right thing for a selection
    // spanning more than one folder.
    namespace fs      = std::filesystem;
    bool opened_any   = false;
    for (const auto& p : paths) {
        if (!fs::exists(p) || fs::is_directory(p))
            continue;
        add_tab(p);
        opened_any = true;
    }
    if (!opened_any)
        butil::log.error("No valid image files in selection");
}

std::optional<std::filesystem::path> AppController::current_open_path() const {
    if (!m_doc)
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
        m_doc->source());
}

void AppController::rebuild_tab_model() {
    std::vector<TabEntry> entries;
    entries.reserve(m_tabs.size());
    for (std::size_t i = 0; i < m_tabs.size(); ++i) {
        TabEntry e;
        e.name       = slint::SharedString(m_tabs[i].pixels ? m_tabs[i].name : path_to_utf8(m_tabs[i].path.filename()));
        e.path       = slint::SharedString(path_to_utf8(m_tabs[i].path));
        e.is_current = (static_cast<int>(i) == m_active_tab);
        entries.push_back(std::move(e));
    }
    m_window->set_tabs(std::make_shared<slint::VectorModel<TabEntry>>(std::move(entries)));
}

void AppController::sync_active_tab() {
    auto p = current_open_path();
    if (!p)
        return;

    // Whatever image is on screen always gets a tab -- even the very first
    // one, opened before the user ever touches the tab bar -- so the bar
    // never shows a blank strip while an image is displayed.
    if (m_tabs.empty()) {
        m_tabs.push_back(TabInfo{*p, nullptr, {}});
        m_active_tab = 0;
        rebuild_tab_model();
        return;
    }

    if (m_active_tab < 0 || m_active_tab >= static_cast<int>(m_tabs.size()))
        return;
    auto& tab = m_tabs[static_cast<std::size_t>(m_active_tab)];
    if (!tab.pixels && *p == tab.path)
        return;
    tab.pixels.reset();
    tab.path = *p;
    rebuild_tab_model();
}

void AppController::add_tab(const std::filesystem::path& path) {
    m_tabs.push_back(TabInfo{path, nullptr, {}});
    m_active_tab = static_cast<int>(m_tabs.size()) - 1;
    open_path(path);
    rebuild_tab_model();
}

void AppController::paste_clipboard_image() {
    auto pixels = read_clipboard_image();
    if (!pixels) {
        m_toasts->show(to_std(m_window->global<Strings>().get_clipboard_no_image()), ToastKind::Error);
        return;
    }
    add_memory_tab(std::move(pixels));
}

void AppController::add_memory_tab(std::shared_ptr<const colors::RgbaBuffer> pixels) {
    TabInfo tab;
    tab.pixels = std::move(pixels);
    tab.name   = to_std(m_window->global<Strings>().get_clipboard_image_title());
    m_tabs.push_back(std::move(tab));
    m_active_tab = static_cast<int>(m_tabs.size()) - 1;
    show_tab(m_active_tab);
    rebuild_tab_model();
}

void AppController::show_tab(int index) {
    const auto& tab = m_tabs[static_cast<std::size_t>(index)];
    if (tab.pixels)
        show_memory_image(tab.name, tab.pixels);
    else
        open_path(tab.path);
}

void AppController::show_memory_image(std::string name, std::shared_ptr<const colors::RgbaBuffer> pixels) {
    m_defer_startup_bg = false;
    m_early_load_seq   = 0;
    ++m_load_seq;
    m_window->set_image_loading(false);
    m_video->stop();
    m_current_file_deleted       = false;
    m_deleted_file_has_successor = false;
    m_deleted_file_position      = 0;
    m_dir.reset();
    invalidate_sibling_caches();
    rebuild_visible();
    m_showing_empty = false;
    m_window->set_viewport_message(slint::SharedString());
    m_window->set_thumb_entries_total(0);
    materialize_default_thumb_window();
    m_window->set_thumb_current_index(0);

    m_doc = ImageDocument::from_pixels(MemorySource{std::move(name)}, std::move(pixels));
    present_document();
}

void AppController::switch_tab(int index) {
    if (index < 0 || index >= static_cast<int>(m_tabs.size()) || index == m_active_tab)
        return;
    m_active_tab = index;
    show_tab(index);
    rebuild_tab_model();
}

void AppController::close_tab(int index) {
    if (index < 0 || index >= static_cast<int>(m_tabs.size()))
        return;
    const bool was_active = (index == m_active_tab);
    constexpr std::size_t max_closed_tabs = 25;
    m_closed_tabs.emplace_back(index, std::move(m_tabs[static_cast<std::size_t>(index)]));
    if (m_closed_tabs.size() > max_closed_tabs)
        m_closed_tabs.erase(m_closed_tabs.begin());
    m_tabs.erase(m_tabs.begin() + index);

    if (m_tabs.empty()) {
        m_active_tab = -1;
        rebuild_tab_model();
        show_empty_state();
        return;
    }
    if (was_active) {
        m_active_tab = std::min(index, static_cast<int>(m_tabs.size()) - 1);
        show_tab(m_active_tab);
    } else if (index < m_active_tab) {
        --m_active_tab;
    }
    rebuild_tab_model();
}

void AppController::restore_closed_tab() {
    if (m_closed_tabs.empty())
        return;
    auto [index, tab] = std::move(m_closed_tabs.back());
    m_closed_tabs.pop_back();

    index = std::clamp(index, 0, static_cast<int>(m_tabs.size()));
    m_tabs.insert(m_tabs.begin() + index, std::move(tab));
    m_active_tab = index;
    show_tab(index);
    rebuild_tab_model();
}

void AppController::cycle_tab(int direction) {
    const auto n = static_cast<int>(m_tabs.size());
    if (n < 2)
        return;
    switch_tab((m_active_tab + direction + n) % n);
}

void AppController::select_tab_number(int number) {
    const auto n = static_cast<int>(m_tabs.size());
    if (n == 0)
        return;
    // As in browsers, 9 always means the last tab.
    switch_tab(number >= 9 ? n - 1 : number - 1);
}

void AppController::move_active_tab(int direction) {
    const auto n = static_cast<int>(m_tabs.size());
    if (n < 2 || m_active_tab < 0)
        return;
    reorder_tab(m_active_tab, (m_active_tab + direction + n) % n);
}

void AppController::reorder_tab(int from, int to) {
    const auto n = static_cast<int>(m_tabs.size());
    if (from < 0 || from >= n || to < 0 || to >= n || from == to)
        return;
    TabInfo moved = m_tabs[static_cast<std::size_t>(from)];
    m_tabs.erase(m_tabs.begin() + from);
    m_tabs.insert(m_tabs.begin() + to, std::move(moved));

    if (m_active_tab == from) {
        m_active_tab = to;
    } else if (from < m_active_tab && m_active_tab <= to) {
        --m_active_tab;
    } else if (to <= m_active_tab && m_active_tab < from) {
        ++m_active_tab;
    }
    rebuild_tab_model();
}

void AppController::set_initial_size(float w, float h) {
    w                = std::clamp(w, m_min_window_w, 3840.0f);
    h                = std::clamp(h, m_min_window_h, 2160.0f);
    m_saved_window_w = w;
    m_saved_window_h = h;
    const float scale = m_window->window().scale_factor();
    if (scale > 0.0f)
        m_saved_window_scale = scale;
    m_window->set_restored_width(w);
    m_window->set_restored_height(h);
    set_window_size_clamped(w, h);
}

void AppController::go_next() {
    if (!m_dir || m_visible.empty() || (m_visible.size() < 2 && !m_current_file_deleted))
        return;
    if (m_current_file_deleted && m_deleted_file_has_successor) {
        m_current_file_deleted = false;
        m_deleted_file_has_successor = false;
        m_deleted_file_position = 0;
        const auto prev = m_dir->current_index();
        refresh_current_image();
        refresh_thumbstrip(true, prev);
        return;
    }
    auto d = display_index_of(m_dir->current_index());
    if (!d)
        return;
    const auto prev = m_dir->current_index();
    m_current_file_deleted = false;
    m_deleted_file_has_successor = false;
    m_deleted_file_position = 0;
    m_dir->jump_to(m_visible[(*d + 1) % m_visible.size()]);
    refresh_current_image();
    refresh_thumbstrip(true, prev);
}

void AppController::go_prev() {
    if (!m_dir || m_visible.empty() || (m_visible.size() < 2 && !m_current_file_deleted))
        return;
    if (m_current_file_deleted && !m_deleted_file_has_successor) {
        m_current_file_deleted = false;
        m_deleted_file_has_successor = false;
        m_deleted_file_position = 0;
        const auto prev = m_dir->current_index();
        refresh_current_image();
        refresh_thumbstrip(true, prev);
        return;
    }
    auto d = display_index_of(m_dir->current_index());
    if (!d)
        return;
    const auto prev = m_dir->current_index();
    m_current_file_deleted = false;
    m_deleted_file_has_successor = false;
    m_deleted_file_position = 0;
    m_dir->jump_to(m_visible[(*d == 0 ? m_visible.size() : *d) - 1]);
    refresh_current_image();
    refresh_thumbstrip(true, prev);
}

void AppController::jump_to(std::size_t display_index) {
    if (!m_dir || display_index >= m_visible.size())
        return;
    const auto prev = m_dir->current_index();
    m_current_file_deleted = false;
    m_deleted_file_has_successor = false;
    m_deleted_file_position = 0;
    m_dir->jump_to(m_visible[display_index]);
    refresh_current_image();
    refresh_thumbstrip(false, prev);
}

void AppController::go_first() {
    if (!m_dir || m_visible.empty())
        return;
    jump_to(0);
}

void AppController::go_last() {
    if (!m_dir || m_visible.empty())
        return;
    jump_to(m_visible.size() - 1);
}

void AppController::set_channel_mode(ChannelMode mode) {
    m_channel_mode       = to_channel_mode(mode);
    m_histogram_enabled  = mode == ChannelMode::Histogram;
    m_vectorscope_enabled = mode == ChannelMode::Vectorscope;
    update_scopes();
    apply_effect();
    if (!m_gpu->usable())
        show_document_pixels();
}

void AppController::apply_effect() {
    m_gpu->set_effect(m_channel_mode, m_heatmap_enabled, to_params(m_window->get_filter_params()));
}

void AppController::set_fit_mode(bool fit) {
    m_window->set_fit_mode(fit);
    if (fit) {
        m_window->set_zoom_percent(100.0f);
        m_window->set_vp_x(0.0);
        m_window->set_vp_y(0.0);
    }
}

void AppController::set_heatmap(bool enabled) {
    m_heatmap_enabled = enabled;
    apply_effect();
    if (!m_gpu->usable())
        show_document_pixels();
}

void AppController::refresh_current_image(std::uint64_t reuse_seq) {
    if (!m_dir || m_dir->siblings().empty() || m_visible.empty())
        return;
    m_showing_empty = false;
    m_window->set_viewport_message(slint::SharedString());
    m_video->stop();
    m_window->set_image_loading(true);
    drop_display_pixels();
    m_window->set_current_image(slint::Image());
    m_window->set_has_transparency(false);
    m_has_transparency = false;
    update_favorite_button();
    if (reuse_seq != 0) {
        m_load_seq       = reuse_seq;
        m_early_load_seq = reuse_seq;
    } else {
        m_early_load_seq = 0;
        m_load_seq = m_loader.request_main(m_dir->current_index(), m_dir->current(), m_folder_gen, thumbstrip_active());
    }

    if (!m_defer_startup_bg) {
        if (const auto* f = std::get_if<FileSource>(&m_dir->current()))
            m_folder_model->show_file(f->path);
    }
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
        open_path(*p);
}

void AppController::drain_loader_results() {
    m_loader.ack_notify();
    for (auto& res : m_loader.take_main_results()) {
        if (res.seq == m_load_seq) {
            m_window->set_image_loading(false);
            apply_main_document(std::move(res));
        }
    }
    for (auto& res : m_loader.take_thumb_results()) {
        if (res.folder_gen != m_folder_gen || !m_dir)
            continue;
        if (res.index >= m_dir->siblings().size())
            continue;
        if (!thumbstrip_active())
            continue;
        insert_thumb(res.index, res.pixels ? to_slint_image(std::move(*res.pixels)) : slint::Image());
    }
    for (auto& res : m_loader.take_meta_results()) {
        if (res.seq == m_meta_seq && m_doc && !m_showing_empty) {
            m_window->set_current_file_size(slint::SharedString(res.meta.size));
            set_metadata_rows(res.meta.rows);
        }
    }
}

void AppController::pump_async_results() {
    if (!m_window_size_ready) {
        if (m_restore_frames_left > 0) {
            --m_restore_frames_left;
        } else {
            restore_window_size();
            m_window_size_ready = true;
        }
    } else {
        note_live_window_size();
    }

    if (m_pending_thumb_center) {
        m_window->invoke_center_thumbstrip(static_cast<int>(*m_pending_thumb_center));
        m_pending_thumb_center.reset();
    }

    drain_loader_results();

    if (!m_defer_startup_bg)
        sync_thumb_window();

    if (m_has_transparency) {
        if (const auto area = checker_area())
            update_checkerboard(area->first, area->second);
    }
}

void AppController::apply_main_document(MainLoadResult&& res) {
    if (m_showing_empty || res.folder_gen != m_folder_gen || !m_dir)
        return;

    const bool was_startup_defer = m_defer_startup_bg;
    m_defer_startup_bg           = false;
    if (res.seq == m_early_load_seq) {
        m_early_load_seq = 0;
        res.index        = m_dir->current_index();
    }

    auto resume_bg = [&] {
        if (!was_startup_defer)
            return;
        if (const auto* f = std::get_if<FileSource>(&m_dir->current()))
            m_folder_model->show_file(f->path);
        sync_thumb_window();
    };

    if (!res.doc) {
        const auto& source = m_dir->siblings().at(res.index);
        butil::log.error("Failed to load '{}'", display_name(source));
        clear_viewport_image();
        m_window->set_viewport_message(
            m_window->global<Strings>().invoke_failed_to_load(slint::SharedString(display_name(source))));
        m_window->set_current_filename(slint::SharedString(display_name(source)));
        if (auto d = display_index_of(res.index))
            m_window->set_thumb_current_index(static_cast<int>(*d));
        update_favorite_button();
        resume_bg();
        return;
    }
    m_window->set_viewport_message(slint::SharedString());
    m_doc = std::move(res.doc);

    if (res.thumb && thumbstrip_active())
        insert_thumb(res.index, to_slint_image(std::move(*res.thumb)));
    present_document();
    if (auto d = display_index_of(res.index))
        m_window->set_thumb_current_index(static_cast<int>(*d));

    m_video->start(m_doc->source());

    sync_active_tab();
    resume_bg();
}

void AppController::present_document() {
    m_scopes_on_cpu = false;
    show_document_pixels();
    update_scopes();

    if (m_remember_zoom && !m_window->get_fit_mode()) {
        // Keep the zoom level, but centre the new image at it: the old pan
        // belongs to the previous image's size.
        const float zoom = m_window->get_zoom_percent() / 100.0f;
        const float vw   = m_window->get_viewport_w();
        const float vh   = m_window->get_viewport_h();
        m_window->set_vp_x(std::max(0.0f, (static_cast<float>(m_doc->width()) * zoom - vw) / 2.0f));
        m_window->set_vp_y(std::max(0.0f, (static_cast<float>(m_doc->height()) * zoom - vh) / 2.0f));
    } else {
        m_window->set_fit_mode(true);
        m_window->set_zoom_percent(100.0f);
        m_window->set_vp_x(0.0);
        m_window->set_vp_y(0.0);
    }
    m_window->set_rotation(0);
    m_window->set_flip_h(false);
    m_window->set_flip_v(false);
    m_window->set_current_filename(slint::SharedString(display_name(m_doc->source())));
    m_window->set_image_width(m_doc->width());
    m_window->set_image_height(m_doc->height());
    m_window->set_interpolation_mode(
        m_doc->should_use_nearest_neighbor() ? InterpolationMode::PixelPerfect : InterpolationMode::Regular);
    m_window->set_source_label(
        is_archive_entry(m_doc->source())
            ? slint::SharedString(
                  "archive: " + path_to_utf8(std::get<ArchiveSource>(m_doc->source()).archive_path.filename()))
            : slint::SharedString(""));

    m_has_transparency = std::holds_alternative<MemorySource>(m_doc->source())
        ? has_transparent_pixels(m_doc->pixels())
        : butil::contains(kTRANSPARENT_EXTENSIONS, source_extension_lower(m_doc->source()));
    m_window->set_has_transparency(m_has_transparency);
    m_last_checker_cell = 0;
    m_last_checker_w    = 0;
    m_last_checker_h    = 0;
    if (!m_has_transparency)
        m_window->set_checkerboard_image(slint::Image());

    refresh_metadata();
    update_favorite_button();
}

bool AppController::thumbstrip_active() const {
    return m_window->get_thumbstrip_visible();
}

void AppController::teardown_thumbstrip() {
    m_window->set_thumbnails(std::make_shared<slint::VectorModel<ThumbEntry>>());
    m_window->set_thumb_entries_offset(0);
    m_thumb_model = nullptr;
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
    if (!m_dir)
        return;
    m_window->set_thumb_entries_total(static_cast<int>(m_visible.size()));
    if (!thumbstrip_active()) {
        teardown_thumbstrip();
        return;
    }
    if (!m_thumb_model || m_model_gen != m_folder_gen || m_thumb_model_total != m_visible.size()) {
        materialize_default_thumb_window();
    } else if (prev_sibling.has_value() && *prev_sibling != m_dir->current_index()) {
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
        flip(m_dir->current_index(), true);
    }

    if (center) {
        // Don't center synchronously: when materialize_default_thumb_window() just above
        // swapped in a freshly (re)built model -- e.g. the empty state's
        // 0-row model giving way to the first real directory, which is the
        // biggest jump this ever does -- the Thumbstrip's Flickable hasn't
        // laid out the new rows yet, so its viewport-width still reflects
        // the old (often empty/narrow) content. center-on-index() would
        // compute against that stale width and land in the wrong place, or
        // not move at all. Defer to the next pump_async_results() tick,
        // after Slint has had a chance to lay the new rows out.
        if (auto d = display_index_of(m_dir->current_index()))
            m_pending_thumb_center = *d;
    }
    if (!m_defer_startup_bg)
        sync_thumb_window();
}

void AppController::rebuild_thumb_model(std::size_t lo, std::size_t hi) {
    hi = std::min(hi, m_visible.size());
    lo = std::min(lo, hi);
    std::vector<ThumbEntry> entries;
    if (m_dir) {
        entries.reserve(hi - lo);
        const auto cur = m_dir->current_index();
        for (std::size_t d = lo; d < hi; ++d) {
            const auto sib = m_visible[d];
            ThumbEntry e;
            e.name       = slint::SharedString(display_name(m_dir->siblings()[sib]));
            e.is_current = (sib == cur);
            if (sib < m_thumb_cache.size() && m_thumb_cache[sib])
                e.image = *m_thumb_cache[sib];
            entries.push_back(std::move(e));
        }
    }
    m_thumb_model = std::make_shared<slint::VectorModel<ThumbEntry>>(std::move(entries));
    m_window->set_thumbnails(m_thumb_model);
    m_window->set_thumb_entries_offset(static_cast<int>(lo));
    m_window->set_thumb_entries_total(static_cast<int>(m_visible.size()));
    m_thumb_window_lo    = lo;
    m_thumb_window_hi    = hi;
    m_thumb_model_total  = m_visible.size();
    m_model_gen = m_folder_gen;
}

void AppController::ensure_thumb_window_materialized(std::size_t want_lo, std::size_t want_hi) {
    if (m_thumb_model && m_thumb_model_total == m_visible.size() && want_lo >= m_thumb_window_lo
        && want_hi <= m_thumb_window_hi)
        return;
    const auto total  = m_visible.size();
    const auto mat_lo = want_lo > kTHUMBSTRIP_MATERIALIZE_PAD ? want_lo - kTHUMBSTRIP_MATERIALIZE_PAD : 0;
    const auto mat_hi = std::min(total, want_hi + kTHUMBSTRIP_MATERIALIZE_PAD);
    rebuild_thumb_model(mat_lo, mat_hi);
}

void AppController::materialize_default_thumb_window() {
    if (!thumbstrip_active())
        return;
    const auto total = m_visible.size();
    const auto cur_d  = m_dir ? display_index_of(m_dir->current_index()).value_or(0) : 0;
    const auto lo = cur_d > kTHUMBSTRIP_MATERIALIZE_PAD ? cur_d - kTHUMBSTRIP_MATERIALIZE_PAD : 0;
    const auto hi = std::min(total, cur_d + kTHUMBSTRIP_MATERIALIZE_PAD + 1);
    rebuild_thumb_model(lo, hi);
}

std::optional<std::size_t> AppController::thumb_row_of(std::size_t sibling) const {
    auto d = display_index_of(sibling);
    if (!d || *d < m_thumb_window_lo || *d >= m_thumb_window_hi)
        return std::nullopt;
    return *d - m_thumb_window_lo;
}

void AppController::submit_display_range(std::size_t first, std::size_t last, std::int32_t priority) {
    if (!m_dir)
        return;
    last  = std::min(last, m_visible.size());
    first = std::min(first, last);
    for (std::size_t d = first; d < last; ++d) {
        const auto sib = m_visible[d];
        if (sib < m_thumb_cache.size() && m_thumb_cache[sib])
            continue;
        m_loader.request_thumb(sib, m_dir->siblings()[sib], m_folder_gen, priority);
    }
}

void AppController::insert_thumb(std::size_t sibling_index, slint::Image image) {
    if (!m_dir || sibling_index >= m_dir->siblings().size())
        return;
    if (sibling_index >= m_thumb_cache.size())
        m_thumb_cache.resize(m_dir->siblings().size());

    if (m_thumb_model) {
        if (auto row_idx = thumb_row_of(sibling_index)) {
            ThumbEntry e;
            e.name       = slint::SharedString(display_name(m_dir->siblings()[sibling_index]));
            e.image      = image;
            e.is_current = (sibling_index == m_dir->current_index());
            m_thumb_model->set_row_data(*row_idx, e);
        }
    }

    const bool already_cached    = m_thumb_cache[sibling_index].has_value();
    m_thumb_cache[sibling_index] = std::move(image);
    if (already_cached)
        return;  // LRU position unchanged; just refreshed the cached pixels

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
    if (!m_dir || m_visible.empty() || !thumbstrip_active())
        return;

    const auto total   = m_visible.size();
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

    if (win_lo < win_hi) {
        const auto sib_lo = m_visible[win_lo];
        const auto sib_hi = m_visible[win_hi - 1] + 1;
        m_loader.set_thumb_window(sib_lo, sib_hi);
    } else {
        m_loader.set_thumb_window(0, 0);
    }

    ensure_thumb_window_materialized(win_lo, win_hi);
    if (m_defer_startup_bg)
        return;

    submit_display_range(first, last, kThumbPriorityVisible);
    submit_display_range(win_lo, first, kThumbPriorityAdjacent);
    submit_display_range(last, win_hi, kThumbPriorityAdjacent);
}

void AppController::sync_thumb_window() {
    if (!m_dir || m_visible.empty() || !thumbstrip_active())
        return;

    float vx = m_window->get_thumb_viewport_x();
    float vw = m_window->get_thumb_viewport_w();
    if (vw < 1.0f)
        vw = std::max(m_window->get_viewport_w(), 1.0f);

    on_thumbstrip_scrolled(vx, vw);
}

void AppController::update_hover_info(bool inside, int x, int y) {
    m_hover_inside = inside;
    m_hover_x      = x;
    m_hover_y      = y;
    const auto* buf = scope_pixels();
    const bool valid = inside && buf && buf->valid() && x >= 0 && y >= 0 && x < buf->width && y < buf->height;
    if (!valid || !m_window->get_show_hover_info()) {
        m_window->set_hover_info_text(slint::SharedString());
    } else {
        const auto* px = buf->pixels.data()
            + (static_cast<std::size_t>(y) * static_cast<std::size_t>(buf->width) + static_cast<std::size_t>(x))
                * kBYTES_PER_PIXEL;
        m_window->set_hover_info_text(slint::SharedString(
            hover::format_pixel_info(x, y, buf->width, buf->height, px[0], px[1], px[2], px[3])));
    }
    update_scope_hover_marker();
}

void AppController::update_scope_hover_marker() {
    const auto* buf   = scope_pixels();
    const bool active = m_window->get_mark_current_color() && m_hover_inside && buf && buf->valid()
        && m_hover_x >= 0 && m_hover_y >= 0 && m_hover_x < buf->width && m_hover_y < buf->height;
    if (!active) {
        m_window->set_histogram_marker_visible(false);
        m_window->set_vectorscope_marker_visible(false);
        return;
    }
    const auto* px = buf->pixels.data()
        + (static_cast<std::size_t>(m_hover_y) * static_cast<std::size_t>(buf->width)
              + static_cast<std::size_t>(m_hover_x))
            * kBYTES_PER_PIXEL;
    if (m_histogram_enabled && m_histogram_counts) {
        const auto pos =
            channel::histogram_marker_pos(*m_histogram_counts, m_histogram_max_count, px[0], px[1], px[2]);
        m_window->set_histogram_marker_x(pos.x);
        m_window->set_histogram_marker_y(pos.y);
        m_window->set_histogram_marker_visible(true);
    } else {
        m_window->set_histogram_marker_visible(false);
    }
    if (m_vectorscope_enabled) {
        const auto pos = channel::vectorscope_marker_pos(px[0], px[1], px[2]);
        m_window->set_vectorscope_marker_x(pos.x);
        m_window->set_vectorscope_marker_y(pos.y);
        m_window->set_vectorscope_marker_visible(true);
    } else {
        m_window->set_vectorscope_marker_visible(false);
    }
}

void AppController::show_document_pixels() {
    if (!m_doc)
        return;
    auto pixels    = m_doc->pixels_shared();
    m_shown_pixels = pixels;
    if (m_gpu->usable())
        m_gpu->set_source(std::move(pixels));
    else
        m_window->set_current_image(to_slint_image(*pixels));
}

view::ViewInputs AppController::current_view_inputs() const {
    view::ViewInputs in;
    in.image_w     = m_window->get_image_width();
    in.image_h     = m_window->get_image_height();
    in.view_w      = m_window->get_viewport_w();
    in.view_h      = m_window->get_viewport_h();
    in.pixel_ratio = m_window->window().scale_factor();
    in.fit         = m_window->get_fit_mode();
    in.zoom        = m_window->get_zoom_percent() / 100.0;
    in.pan_x       = m_window->get_vp_x();
    in.pan_y       = m_window->get_vp_y();
    in.rotation    = m_window->get_rotation();
    in.flip_h      = m_window->get_flip_h();
    in.flip_v      = m_window->get_flip_v();
    in.nearest     = m_window->get_pixelated_view();
    in.grid        = m_window->get_pixel_grid_view();
    in.tiled       = m_window->get_tile_image() && !m_window->get_video_active();
    return in;
}

std::optional<std::pair<int, int>> AppController::checker_area() const {
    if (!m_doc)
        return std::nullopt;
    const float vw = m_window->get_viewport_w();
    const float vh = m_window->get_viewport_h();
    if (m_window->get_tile_image()) {
        if (vw <= 0.0f || vh <= 0.0f)
            return std::nullopt;
        return std::pair{static_cast<int>(std::ceil(vw)), static_cast<int>(std::ceil(vh))};
    }
    const int iw = m_doc->width();
    const int ih = m_doc->height();
    if (iw <= 0 || ih <= 0)
        return std::nullopt;
    float zoom_frac = m_window->get_zoom_percent() / 100.0f;
    if (m_window->get_fit_mode() && vw > 0.0f && vh > 0.0f)
        zoom_frac = std::min(vw / static_cast<float>(iw), vh / static_cast<float>(ih));
    return std::pair{std::max(1, static_cast<int>(std::lround(static_cast<float>(iw) * zoom_frac))),
        std::max(1, static_cast<int>(std::lround(static_cast<float>(ih) * zoom_frac)))};
}

bool AppController::scopes_on_cpu() const {
    return m_scopes_on_cpu || !m_gpu->usable();
}

const colors::RgbaBuffer* AppController::scope_pixels() const {
    if (!m_doc)
        return nullptr;
    return m_shown_pixels ? m_shown_pixels.get() : &m_doc->pixels();
}

void AppController::note_shown_pixels(std::shared_ptr<const colors::RgbaBuffer> pixels) {
    m_shown_pixels = std::move(pixels);
    if (scopes_on_cpu()) {
        update_histogram_overlay();
        update_vectorscope_overlay();
    } else {
        update_scope_hover_marker();
    }
}

void AppController::update_scopes() {
    if (scopes_on_cpu()) {
        m_gpu->set_scope(GpuImageView::Scope::None);
        update_histogram_overlay();
        update_vectorscope_overlay();
        return;
    }
    auto scope = GpuImageView::Scope::None;
    if (m_doc && m_histogram_enabled)
        scope = GpuImageView::Scope::Histogram;
    else if (m_doc && m_vectorscope_enabled)
        scope = GpuImageView::Scope::Vectorscope;
    m_gpu->set_scope(scope);
    m_window->set_histogram_visible(scope == GpuImageView::Scope::Histogram);
    m_window->set_vectorscope_visible(scope == GpuImageView::Scope::Vectorscope);
    update_scope_hover_marker();
}

void AppController::update_vectorscope_overlay() {
    const auto* pixels = scope_pixels();
    if (!m_vectorscope_enabled || !pixels) {
        m_window->set_vectorscope_visible(false);
        update_scope_hover_marker();
        return;
    }
    m_window->set_vectorscope_plot(to_slint_image(channel::compute_vectorscope(*pixels)));
    m_window->set_vectorscope_visible(true);
    update_scope_hover_marker();
}

void AppController::update_histogram_overlay() {
    const auto* pixels = scope_pixels();
    if (!m_histogram_enabled || !pixels) {
        m_window->set_histogram_visible(false);
        m_histogram_counts.reset();
        m_histogram_max_count = 0;
        update_scope_hover_marker();
        return;
    }
    const auto counts     = channel::count_histogram(*pixels);
    m_histogram_counts    = counts;
    m_histogram_max_count = channel::histogram_max_count(counts);
    m_window->set_histogram_visible(true);
    apply_histogram_overlay(channel::histogram_overlay(counts));
    update_scope_hover_marker();
}

void AppController::apply_histogram_overlay(const channel::HistogramOverlay& overlay) {
    m_window->set_histogram_path_r(slint::SharedString(overlay.path_r));
    m_window->set_histogram_path_g(slint::SharedString(overlay.path_g));
    m_window->set_histogram_path_b(slint::SharedString(overlay.path_b));
    m_window->set_histogram_path_k(slint::SharedString(overlay.path_k));
    m_window->set_histogram_label_r_text(slint::SharedString(overlay.label_r_text));
    m_window->set_histogram_label_g_text(slint::SharedString(overlay.label_g_text));
    m_window->set_histogram_label_b_text(slint::SharedString(overlay.label_b_text));
    m_window->set_histogram_label_k_text(slint::SharedString(overlay.label_k_text));
}

void AppController::drop_display_pixels() {
    m_shown_pixels.reset();
    m_histogram_counts.reset();
    m_histogram_max_count = 0;
    m_gpu->set_source(nullptr);
    update_scope_hover_marker();
}

void AppController::update_checkerboard(int displayed_w, int displayed_h) {
    if (!m_has_transparency || !m_doc || displayed_w <= 0 || displayed_h <= 0) {
        if (m_last_checker_cell != 0) {
            m_window->set_checkerboard_image(slint::Image());
            m_last_checker_cell = 0;
            m_last_checker_w    = 0;
            m_last_checker_h    = 0;
        }
        return;
    }

    // Screen-space cells stay a fixed power-of-two size, so zooming in
    // grows the on-screen image and tiles more squares across it.
    int cell = std::clamp(m_checker_cell_base, kCHECKER_MIN_CELL, kCHECKER_MAX_CELL);

    // The buffer is one pixel per cell, so at high zoom (e.g. 5000% on a 4000x3000
    // image) a fixed screen-space cell would mean tens of thousands of cells per
    // side: gigabytes of pixels, rebuilt on every wheel tick. Past the cap, grow
    // the cell (staying a power of two) so the buffer never exceeds
    // kCHECKER_MAX_CELLS_PER_SIDE in either direction.
    const int longest = std::max(displayed_w, displayed_h);
    while (cell < (1 << 24) && (longest + cell - 1) / cell > kCHECKER_MAX_CELLS_PER_SIDE)
        cell *= 2;

    int cols = (displayed_w + cell - 1) / cell;
    int rows = (displayed_h + cell - 1) / cell;
    cols     = std::max(cols, 1);
    rows     = std::max(rows, 1);

    // The pattern depends only on cell/cols/rows, so compare those rather than the
    // displayed size (which changes on every zoom tick).
    if (cell == m_last_checker_cell && cols == m_last_checker_w && rows == m_last_checker_h)
        return;

    m_last_checker_cell = cell;
    m_last_checker_w    = cols;
    m_last_checker_h    = rows;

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

    m_window->set_checker_cell(cell);
    m_window->set_checkerboard_image(slint::Image(std::move(pixels)));
}

}  // namespace biv