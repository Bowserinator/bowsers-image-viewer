#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <list>
#include <memory>
#include <optional>
#include <private/slint_timer.h>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "app.h"  // generated from ui/app.slint by slint_target_sources()
#include "config.hpp"
#include "filesystem/directory_model.hpp"
#include "image/image_document.hpp"
#include "image/rating.hpp"
#include "ui/folder_model.hpp"
#include "ui/gpu_image.hpp"
#include "ui/image_loader.hpp"
#include "processing/channel_mode.hpp"
#include "processing/histogram.hpp"
#include "ui/sidebar/metadata.hpp"
#include "ui/toast.hpp"
#include "ui/video_controller.hpp"

namespace biv {

class Store;

// One rating change, kept so it can be undone.
struct RatingChange {
    int id = 0;
    std::filesystem::path path;
    rating::RatingSnapshot before;
};

// One open tab. A file tab keeps only the path -- its folder is re-derived
// from it (same as open_path()) whenever the tab becomes active. A tab
// holding `pixels` is an image that has no file behind it.
struct TabInfo {
    std::filesystem::path path;
    std::shared_ptr<const colors::RgbaBuffer> pixels;
    std::string name;
};

class AppController {
public:
    explicit AppController(slint::ComponentHandle<AppWindow> window);
    ~AppController();

    void open_path(const std::filesystem::path& path);
    // Opens each of `paths` in its own new tab (see add_tab()) rather than
    // merging them into a single directory listing restricted to just this
    // selection.
    void open_files(const std::vector<std::filesystem::path>& paths);
    void set_initial_size(float w, float h);

    void go_next();
    void go_prev();
    void go_first();
    void go_last();
    void jump_to(std::size_t display_index);
    void set_channel_mode(ChannelMode mode);
    void set_fit_mode(bool fit);
    void set_heatmap(bool enabled);
    void on_thumbstrip_scrolled(float viewport_x, float viewport_w);

private:
    void adopt_directory(
        std::optional<DirectoryModel> dir, std::string_view error = {}, std::uint64_t early_seq = 0);
    void apply_explorer_folder_sort(const std::filesystem::path& folder);
    void refresh_current_image(std::uint64_t reuse_seq = 0);
    void on_folder_row_clicked(int row);

    // ---- Tabs ----
    // The image currently on screen, in a form open_path() accepts (the
    // archive file itself for an archive entry, since that's the unit tabs
    // switch between).
    [[nodiscard]] std::optional<std::filesystem::path> current_open_path() const;
    void add_tab(const std::filesystem::path& path);
    void paste_clipboard_image();
    void add_memory_tab(std::shared_ptr<const colors::RgbaBuffer> pixels);
    void show_memory_image(std::string name, std::shared_ptr<const colors::RgbaBuffer> pixels);
    void show_tab(int index);
    void switch_tab(int index);
    void close_tab(int index);
    void restore_closed_tab();
    void cycle_tab(int direction);
    void select_tab_number(int number);
    void move_active_tab(int direction);
    void reorder_tab(int from, int to);
    // Keeps the active tab's path following whatever image ends up on
    // screen (prev/next, thumbnail clicks, the main Open button, ...) so
    // switching away and back lands where the user left off.
    void sync_active_tab();
    void rebuild_tab_model();

    void refresh_thumbstrip(bool center, std::optional<std::size_t> prev_sibling);
    void teardown_thumbstrip();
    [[nodiscard]] bool thumbstrip_active() const;
    void pump_async_results();
    void drain_loader_results();
    void apply_main_document(MainLoadResult&& res);
    void rebuild_thumb_model(std::size_t lo, std::size_t hi);
    void materialize_default_thumb_window();
    void ensure_thumb_window_materialized(std::size_t want_lo, std::size_t want_hi);
    [[nodiscard]] std::optional<std::size_t> thumb_row_of(std::size_t sibling) const;
    void insert_thumb(std::size_t sibling_index, slint::Image image);
    void submit_display_range(std::size_t first, std::size_t last, std::int32_t priority);
    void sync_thumb_window();
    void update_checkerboard(int displayed_w, int displayed_h);

    void update_hover_info(bool inside, int x, int y);
    void update_scope_hover_marker();
    void show_document_pixels();  // channel/heatmap view of m_doc -> viewport
    // Resets the view state and labels for a freshly set m_doc.
    void present_document();
    // Points the histogram and vectorscope at what is on screen: the GPU
    // keeps them in step with the shown image, a video's current frame
    // included, falling back to the CPU where it cannot.
    void update_scopes();
    void update_vectorscope_overlay();
    void update_histogram_overlay();  // pushes histogram chart data to the viewport overlay
    void apply_histogram_overlay(const channel::HistogramOverlay& overlay);
    // Records the pixels now on screen, which the CPU scopes describe.
    void note_shown_pixels(std::shared_ptr<const colors::RgbaBuffer> pixels);
    [[nodiscard]] bool scopes_on_cpu() const;
    [[nodiscard]] const colors::RgbaBuffer* scope_pixels() const;
    void drop_display_pixels();
    [[nodiscard]] view::ViewInputs current_view_inputs() const;
    // Logical size of the area the transparency checkerboard has to cover.
    [[nodiscard]] std::optional<std::pair<int, int>> checker_area() const;

    void apply_persisted_state();
    void remember_open_directory(const std::vector<std::string>& paths);
    void persist_state();
    void sync_widget_color_scheme();
    void set_bg_color_mode(BgColorMode mode);
    void set_sort_mode(SortMode mode);
    void set_sort_descending(bool descending);
    void resort_directory();  // shared by set_sort_mode()/set_sort_descending()
    void sync_folder_sort();  // pushes m_sort_mode/m_sort_descending to the sidebar folder tree
    void toggle_favorite();
    void set_only_images(bool enabled);
    // Pushes the selected view, its settings and the heatmap to the GPU.
    void apply_effect();
    void set_metadata_rows(const std::vector<sidebar::MetadataRow>& rows);
    void refresh_metadata();
    void rate_current(int stars);
    void undo_rating_change(int id);
    void undo_last_rating();
    void set_filter_favorites(bool enabled);
    void rebuild_visible();
    // Re-applies m_visible to what is on screen. `force_reload` reloads the
    // current image even if it is still visible.
    void apply_visible_filter(bool force_reload = false);
    // Re-lists the current folder/archive from disk, keeping the current
    // image selected when it still exists.
    void refresh_directory_listing();
    // Drops everything keyed by sibling index (loader jobs, thumbnails).
    void invalidate_sibling_caches(bool clear_loader_main = true);
    // Shows the "nothing on screen" viewport label. With `message`, shows that
    // error text instead of the empty-state label (see adopt_directory()).
    void show_empty_state(std::string_view message = {});
    void clear_viewport_image();
    void update_favorite_button();
    [[nodiscard]] std::string empty_viewport_message() const;
    // Native file picker for opening media; returns the chosen paths.
    std::vector<std::string> pick_media_files();
    void restore_window_size();
    void set_window_size_clamped(float w, float h);
    void note_live_window_size();
    [[nodiscard]] std::optional<slint::LogicalSize> monitor_logical_size() const;
    [[nodiscard]] std::string current_source_key() const;
    [[nodiscard]] bool is_favorite_source(const ImageSource& src) const;
    [[nodiscard]] std::optional<std::size_t> display_index_of(std::size_t sibling) const;
    [[nodiscard]] std::size_t sibling_at_display(std::size_t display) const;

    slint::ComponentHandle<AppWindow> m_window;
    std::unique_ptr<VideoController> m_video;  // videos + animated GIFs/WebPs
    std::unique_ptr<GpuImageView> m_gpu;       // shows the open still image or animation
    std::optional<DirectoryModel> m_dir;
    std::optional<ImageDocument> m_doc;
    channel::Mode m_channel_mode = channel::Mode::RGB;
    bool m_heatmap_enabled       = false;
    bool m_histogram_enabled     = false;
    bool m_vectorscope_enabled   = false;
    bool m_scopes_on_cpu         = false;  // the GPU could not draw the scope of the current image
    std::shared_ptr<const colors::RgbaBuffer> m_shown_pixels;
    std::optional<channel::HistogramCounts> m_histogram_counts;
    std::uint64_t m_histogram_max_count = 0;
    bool m_hover_inside                 = false;
    int m_hover_x                       = 0;
    int m_hover_y                       = 0;

    BgColorMode m_bg_color_mode = BgColorMode::Black;
    SortMode m_sort_mode        = SortMode::Name;
    bool m_sort_descending      = false;

    // Cached at construction from ui/theme.slint's `Metrics` global, which is
    // the single source of truth for these values (see config.hpp).
    // The thumbstrip entry width is not cached: it follows the strip's
    // (user-resizable) height, so on_thumbstrip_scrolled() reads it from the
    // window each time.
    float m_thumb_spacing     = 0.0f;  // == Metrics.spacing-sm
    float m_min_window_w      = 0.0f;
    float m_min_window_h      = 0.0f;
    float m_default_window_w  = 0.0f;
    float m_default_window_h  = 0.0f;
    float m_sidebar_width_min = 0.0f;
    float m_sidebar_width_max = 0.0f;
    int m_checker_cell_base   = 0;

    float m_thumbstrip_height_min = 0.0f;
    float m_thumbstrip_height_max = 0.0f;

    std::uint64_t m_folder_gen     = 0;
    std::uint64_t m_load_seq       = 0;
    std::uint64_t m_early_load_seq = 0;
    std::uint64_t m_meta_seq       = 0;
    std::uint64_t m_model_gen      = 0;
    bool m_defer_startup_bg        = false;
    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
    ImageLoader m_loader;

    // Display index to center the thumbstrip on, applied on the next
    // pump_async_results() tick rather than immediately -- see the comment
    // in refresh_thumbstrip() for why.
    std::optional<std::size_t> m_pending_thumb_center;
    slint::Timer m_ui_timer;
    std::shared_ptr<FolderModel> m_folder_model;

    // Persistent thumbnail model updated per-row as results arrive.
    std::shared_ptr<slint::VectorModel<ThumbEntry>> m_thumb_model;
    std::size_t m_thumb_window_lo    = 0;
    std::size_t m_thumb_window_hi    = 0;
    std::size_t m_thumb_model_total  = 0;

    // LRU thumbnail image cache (small downscales), keyed by sibling index.
    std::vector<std::optional<slint::Image>> m_thumb_cache;
    std::list<std::size_t> m_thumb_lru;
    std::unordered_map<std::size_t, std::list<std::size_t>::iterator> m_thumb_lru_pos;

    // Checkerboard transparency grid state.
    bool m_has_transparency = false;
    int m_last_checker_cell = 0;
    int m_last_checker_w    = 0;
    int m_last_checker_h    = 0;

    std::unique_ptr<ToastQueue> m_toasts;
    std::vector<RatingChange> m_rating_history;
    int m_next_rating_id = 1;

    std::unique_ptr<Store> m_store;
    std::filesystem::path m_last_open_directory;
    std::unordered_set<std::string> m_favorites;

    bool m_remember_zoom              = false;
    bool m_only_images                = false;
    bool m_filter_favorites           = false;
    bool m_showing_empty              = false;
    bool m_current_file_deleted       = false;
    bool m_deleted_file_has_successor = false;
    std::size_t m_deleted_file_position = 0;
    bool m_window_size_ready  = false;
    int m_restore_frames_left = 8;
    float m_saved_window_w    = 0.0f;
    float m_saved_window_h    = 0.0f;
    int m_saved_window_x      = 0;
    int m_saved_window_y      = 0;
    bool m_saved_window_pos   = false;
    float m_saved_window_scale = 1.0f;
    bool m_saved_window_maximized = false;
    bool m_last_live_maximized    = false;
    // Ticks left in which a requested maximize may still be pending; the
    // window system reports the new state asynchronously.
    int m_maximize_grace_ticks = 0;
    std::vector<std::size_t> m_visible;  // sibling indices currently shown in the strip

    // Open tabs; empty means the tab bar is hidden and the app behaves as a
    // single-image viewer. m_active_tab indexes m_tabs, or -1 when empty.
    std::vector<TabInfo> m_tabs;
    int m_active_tab = -1;

    // Recently closed tabs, most recent last, with the position each had.
    std::vector<std::pair<int, TabInfo>> m_closed_tabs;
};

}  // namespace biv