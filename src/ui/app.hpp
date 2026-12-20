#pragma once

// Coordinates the Slint UI, multi-split panes, async image/metadata/tile loaders,
// GPU rendering, slideshow playback, and settings persistence.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "app.h"
#include "filesystem/directory_model.hpp"
#include "filesystem/recursive_scanner.hpp"
#include "image/encode.hpp"
#include "image/image_document.hpp"
#include "image/preload_cache.hpp"
#include "image/rating.hpp"
#include "image/view_transform.hpp"
#include "net/tile_cache.hpp"
#include "platform/trash.hpp"
#include "processing/channel_mode.hpp"
#include "processing/edit_stack.hpp"
#include "processing/histogram.hpp"
#include "ui/clipboard_copy.hpp"
#include "ui/folder_model.hpp"
#include "ui/gpu_image.hpp"
#include "ui/gpu_panorama.hpp"
#include "ui/image_loader.hpp"
#include "ui/sidebar/metadata.hpp"
#include "ui/toast.hpp"
#include "ui/video_controller.hpp"
#include "ui/window_state.hpp"
#include "util/app_config.hpp"
#include "util/store.hpp"

namespace biv {

class AppController {
public:
    explicit AppController(slint::ComponentHandle<AppWindow> window);
    ~AppController();

    void open_path(const std::filesystem::path& path);
    void open_files(const std::vector<std::filesystem::path>& paths);
    void set_initial_size(float w, float h);

private:
    // Image analysis view (channel mode, heatmap, tuning) chosen for one tab.
    struct FilterState {
        ChannelMode mode = ChannelMode::Rgb;
        bool heatmap     = false;
        FilterParams params{};
    };

    struct TabInfo {
        std::filesystem::path path;
        std::shared_ptr<const colors::RgbaBuffer> pixels;
        std::string name;
        FilterState filter;
        edit::EditHistory edits;
    };

    struct RatingChange {
        int id = 0;
        std::uint64_t order = 0;
        std::filesystem::path path;
        rating::RatingSnapshot before;
    };

    struct TrashChange {
        int id = 0;
        std::uint64_t order = 0;
        platform::TrashedFile file;
    };

    struct SplitPane {
        int id                                  = 0;
        float width_fraction                    = 1.0f;
        float viewport_w                        = 800.0f;
        float viewport_h                        = 600.0f;
        std::vector<TabInfo> tabs;
        int active_tab                          = -1;
        FilterState filter;        // Used while the pane has no tabs.
        edit::EditHistory edits;   // Used while the pane has no tabs.
        std::shared_ptr<const colors::RgbaBuffer> edited_pixels;
        std::optional<DirectoryModel> dir;
        std::vector<std::size_t> visible;
        std::uint64_t folder_gen                = 0;
        std::optional<ImageDocument> doc;
        std::uint64_t doc_gen                   = 0;
        std::uint64_t load_seq                  = 0;
        std::uint64_t early_load_seq            = 0;
        bool reload_pending                     = false;
        bool showing_empty                      = false;
        bool current_file_deleted               = false;
        bool deleted_file_has_successor         = false;
        std::size_t deleted_file_position       = 0;
        bool fit_mode                           = true;
        float zoom_percent                      = 100.0f;
        float vp_x                              = 0.0f;
        float vp_y                              = 0.0f;
        int rotation                            = 0;
        bool flip_h                             = false;
        bool flip_v                             = false;
        PanoramaCamera pano_cam;
        std::int64_t loaded_mtime               = 0;
        std::chrono::steady_clock::time_point last_hot_reload_at{};
        bool has_transparency                   = false;
        int last_checker_cell                   = 0;
        int last_checker_w                      = 0;
        int last_checker_h                      = 0;
        bool scopes_on_cpu                      = false;
        bool edits_on_cpu                       = false;
        std::shared_ptr<const colors::RgbaBuffer> shown_pixels;
        std::shared_ptr<const colors::RgbaBuffer> gpu_hover_pixels;
        std::uint64_t gpu_hover_gen             = 0;
        bool gpu_hover_pending                  = false;
        std::optional<channel::HistogramCounts> histogram_counts;
        std::uint64_t histogram_max_count       = 0;
        bool hover_inside                       = false;
        int hover_x                             = 0;
        int hover_y                             = 0;
        PaneState ui;
    };

    struct TabDragPayload {
        int source_pane_id = 0;
        int tab_index      = -1;
    };

    // ---- Pane management ----
    [[nodiscard]] SplitPane& focused_pane();
    [[nodiscard]] const SplitPane& focused_pane() const;
    [[nodiscard]] SplitPane* find_pane(int pane_id);
    [[nodiscard]] const SplitPane* find_pane(int pane_id) const;
    [[nodiscard]] std::optional<std::size_t> pane_index_of(int pane_id) const;

    SplitPane& create_pane(std::optional<std::size_t> insert_at = std::nullopt);
    void split_pane(int source_pane_id, int side = 1);
    void close_split(int pane_id);
    void focus_pane(int pane_id);
    void move_split_divider(int left_index, float delta_fraction);
    void sync_pane_layout();
    void push_pane_ui(SplitPane& pane);
    void push_pane_ui_after_render(int pane_id);
    void sync_focused_chrome();
    void rebuild_tab_model(SplitPane& pane);
    void sync_active_tab(SplitPane& pane);

    // ---- Opening, navigation, tabs, drag-and-drop ----
    void open_path_in_pane(SplitPane& pane, const std::filesystem::path& path, bool preserve_edits = false);
    void open_files_in_pane(SplitPane& pane, const std::vector<std::filesystem::path>& paths);
    void adopt_directory(
        SplitPane& pane, std::optional<DirectoryModel> dir, std::string_view error = {}, std::uint64_t early_seq = 0);
    void apply_explorer_folder_sort(const std::filesystem::path& folder);

    void add_tab(SplitPane& pane, const std::filesystem::path& path);
    void add_memory_tab(SplitPane& pane, std::shared_ptr<const colors::RgbaBuffer> pixels, std::string name = "Pasted image");
    void paste_clipboard_image();
    void show_tab(SplitPane& pane, int index);
    void show_memory_image(SplitPane& pane, std::string name, std::shared_ptr<const colors::RgbaBuffer> pixels);
    void switch_tab(SplitPane& pane, int index);
    void close_tab(SplitPane& pane, int index, bool confirmed = false);
    void restore_closed_tab();
    void cycle_tab(int direction);
    void select_tab_number(int number);
    void move_active_tab(int direction);
    void move_tab_between_panes(int src_pane_id, int src_idx, int dst_pane_id, int dst_idx);
    void handle_viewport_drop(int target_pane_id, int zone, const slint::DataTransfer& data);

    void go_next();
    void go_prev();
    void jump_to(std::size_t display_index);
    void go_first();
    void go_last();

    // ---- View transform, panorama, effects, scopes ----
    void apply_pane_view(SplitPane& pane, bool fit, float zoom, float vx, float vy, bool propagate = true);
    void apply_pane_orientation(SplitPane& pane, int rotation, bool flip_h, bool flip_v, bool propagate = true);
    void set_fit_mode(bool fit);
    void zoom_100();
    void zoom_step(int direction);
    void pan_by(float dx, float dy);
    void copy_current_path();
    void focus_adjacent_pane(int direction);
    void set_panorama_mode(PanoramaMode mode);
    void on_panorama_dragged(int pane_id, float dx_px, float dy_px);
    void on_panorama_zoomed(int pane_id, float factor);
    void update_panorama_availability();
    void report_cpu_fallback(CpuFallbackReason reason);

    void set_channel_mode(ChannelMode mode);
    void set_heatmap(bool enabled);
    void apply_effect();
    void reset_active_filter_params();
    [[nodiscard]] FilterState& filter_state(SplitPane& pane);
    [[nodiscard]] const FilterState& filter_state(const SplitPane& pane) const;
    [[nodiscard]] FilterState new_tab_filter() const;
    void apply_pane_filter(SplitPane& pane, bool sync_controls = true);
    void sync_filter_controls();
    [[nodiscard]] bool histogram_enabled(const SplitPane& pane) const;
    [[nodiscard]] bool vectorscope_enabled(const SplitPane& pane) const;
    void request_copy_current();
    void request_save_as();

    // ---- Non-destructive image editing ----
    [[nodiscard]] edit::EditHistory& edit_history(SplitPane& pane);
    [[nodiscard]] const edit::EditHistory& edit_history(const SplitPane& pane) const;
    [[nodiscard]] bool gpu_edits_enabled(const SplitPane& pane) const noexcept;
    [[nodiscard]] std::optional<edit::EditAction> active_edit_preview(const SplitPane& pane) const;
    [[nodiscard]] bool has_gpu_edits(const SplitPane& pane) const;
    [[nodiscard]] std::pair<int, int> active_dimensions(const SplitPane& pane) const;
    [[nodiscard]] std::pair<int, int> edit_base_dimensions(const SplitPane& pane) const;
    [[nodiscard]] std::shared_ptr<const colors::RgbaBuffer> cpu_edited_pixels(const SplitPane& pane) const;
    [[nodiscard]] std::shared_ptr<const colors::RgbaBuffer> active_pixels(const SplitPane& pane) const;
    [[nodiscard]] bool has_active_edit_preview(const SplitPane& pane) const;
    [[nodiscard]] bool has_unsaved_edits(const SplitPane& pane) const;
    void update_dirty_indicators(SplitPane& pane);
    void clear_pane_edits(SplitPane& pane);
    void refresh_edited_pixels(SplitPane& pane, bool use_base_cache = false);
    void rebuild_edit_base_cache(const SplitPane& pane);
    void select_edit_tool(EditTool tool);
    void close_edit_tool(bool restore_pixels = true);
    void reset_active_edit();
    void apply_active_edit();
    void open_resize_dialog();
    void close_resize_dialog();
    void sync_resize_dialog();
    void on_resize_edited(float value, bool is_width);
    void on_resize_link_toggled();
    void confirm_resize();
    void on_edit_params_changed();
    void on_crop_changed(float x, float y, float w, float h);
    void on_curves_space_changed(EditColorSpace space);
    void on_curves_channel_changed(int channel);
    void on_curve_point_down(float x, float y);
    void on_curve_point_move(float x, float y);
    void on_curve_point_up();
    void on_curve_point_remove(float x, float y);
    void on_levels_space_changed(EditColorSpace space);
    void on_levels_channel_changed(int channel);
    void sync_edit_curves_ui();
    void sync_edit_levels_ui();
    void sync_edit_can_apply();
    [[nodiscard]] std::optional<edit::EditAction> current_edit_action(bool include_crop = false) const;
    void handle_undo();
    void handle_redo();
    void confirm_discard_edits(SplitPane& pane, std::function<void()> action);
    void on_discard_confirmed();
    void on_discard_cancelled();

    void update_hover_info(SplitPane& pane, bool inside, int x, int y);
    void update_scope_hover_marker(SplitPane& pane);
    void show_document_pixels(SplitPane& pane);
    void present_document(SplitPane& pane, bool preserve_view = false);
    void update_pane_scopes(SplitPane& pane);
    void update_vectorscope_overlay(SplitPane& pane);
    void update_histogram_overlay(SplitPane& pane);
    void apply_histogram_overlay(SplitPane& pane, const channel::HistogramOverlay& overlay);
    void note_shown_pixels(SplitPane& pane, std::shared_ptr<const colors::RgbaBuffer> pixels);
    [[nodiscard]] bool scopes_on_cpu(const SplitPane& pane) const;
    [[nodiscard]] const colors::RgbaBuffer* scope_pixels(const SplitPane& pane) const;
    void request_gpu_edited_pixels(SplitPane& pane);
    void drop_display_pixels(SplitPane& pane);
    [[nodiscard]] view::ViewInputs view_inputs_for(const SplitPane& pane) const;
    [[nodiscard]] std::optional<std::pair<int, int>> checker_area(const SplitPane& pane) const;
    void update_checkerboard(SplitPane& pane, int displayed_w, int displayed_h);

    // ---- Loading, hot reload, preloading, recursive scan ----
    void refresh_current_image(SplitPane& pane, std::uint64_t reuse_seq = 0, bool is_hot_reload = false);
    void apply_main_document(SplitPane& pane, MainLoadResult&& res);
    void drain_loader_results();
    void drain_recursive_scan();
    void drain_map_tile_results();
    void poll_hot_reload();
    void schedule_nearby_preloads(const SplitPane& pane);
    void start_recursive_scan_if_enabled(SplitPane& pane);
    void pump_async_results();

    // ---- Slideshow & fullscreen ----
    void toggle_slideshow();
    void stop_slideshow();
    void tick_slideshow();
    void toggle_fullscreen();
    void handle_escape();

    // ---- Directory, thumbnails, sidebar, metadata, settings ----
    void apply_persisted_state();
    void persist_state();
    void remember_open_directory(const std::vector<std::string>& paths);
    void sync_widget_color_scheme();
    void set_bg_color_mode(BgColorMode mode);
    void set_sort_mode(SortMode mode);
    void set_sort_descending(bool descending);
    void resort_directories();
    void sync_folder_sort();
    void toggle_favorite();
    void set_only_images(bool enabled);
    void set_find_files_recursively(bool enabled);
    void set_hot_reload(bool enabled);
    void reload_current_image();
    void set_load_art_files(bool enabled);
    void set_show_tabs(bool enabled);
    void set_sync_split_view(bool enabled);
    void set_reverse_panorama_pitch(bool enabled);

    void set_metadata_rows(const std::vector<sidebar::MetadataRow>& rows);
    void refresh_metadata();
    void clear_location_map();
    void rate_current(int stars);
    void undo_rating_change(int id);
    void undo_last_rating();
    void undo_last_delete();
    void request_delete_current();
    void delete_file_now(int pane_id, const std::filesystem::path& path, const std::string& name);
    void on_delete_confirmed();
    void on_delete_cancelled();
    void undo_delete(int id);
    void set_confirm_before_delete(bool enabled);
    void set_filter_favorites(bool enabled);
    void rebuild_visible(SplitPane& pane);
    void apply_visible_filter(SplitPane& pane, bool force_reload = false);
    void refresh_directory_listing(
        SplitPane& pane, const std::optional<std::filesystem::path>& changed_path = std::nullopt);
    void update_thumb_cache_after_directory_change(SplitPane& pane,
        const std::vector<std::string>& previous_sibling_keys, const std::string& changed_key);
    void invalidate_sibling_caches(SplitPane& pane, bool clear_loader_main = true);
    void show_empty_state(SplitPane& pane, std::string_view message = {});
    void clear_viewport_image(SplitPane& pane);
    void update_favorite_button();
    [[nodiscard]] std::string empty_viewport_message(const SplitPane& pane) const;
    std::vector<std::string> pick_media_files();
    void on_folder_row_clicked(int row);

    [[nodiscard]] bool thumbstrip_active() const;
    void teardown_thumbstrip();
    void refresh_thumbstrip(bool center = true, std::optional<std::size_t> prev_sibling = std::nullopt);
    void rebuild_thumb_model(std::size_t lo, std::size_t hi);
    [[nodiscard]] bool thumb_model_overlaps(std::size_t lo, std::size_t hi) const;
    void clear_loader(bool clear_main);
    void ensure_thumb_window_materialized(std::size_t want_lo, std::size_t want_hi);
    void materialize_default_thumb_window();
    [[nodiscard]] std::optional<std::size_t> thumb_row_of(std::size_t sibling) const;
    void submit_display_range(std::size_t first, std::size_t last, std::int32_t priority);
    void insert_thumb(std::size_t sibling_index, slint::Image image);
    void on_thumbstrip_scrolled(float viewport_x, float viewport_w);
    void sync_thumb_window();

    [[nodiscard]] std::optional<std::filesystem::path> current_open_path(const SplitPane& pane) const;
    [[nodiscard]] std::string current_source_key(const SplitPane& pane) const;
    [[nodiscard]] bool is_favorite_source(const ImageSource& src) const;
    [[nodiscard]] std::optional<std::size_t> display_index_of(const SplitPane& pane, std::size_t sibling) const;
    [[nodiscard]] std::size_t sibling_at_display(const SplitPane& pane, std::size_t display) const;

    slint::ComponentHandle<AppWindow> m_window;
    AppConfig m_app_config;
    std::unique_ptr<WindowStateController> m_window_state;
    std::unique_ptr<VideoController> m_video;
    std::unique_ptr<GpuImageView> m_gpu;
    std::unique_ptr<net::MapTileLoader> m_tile_loader;
    ClipboardCopyManager m_clipboard_copy;
    RecursiveScanner m_recursive_scanner;
    PreloadCache m_preload_cache;

    std::vector<SplitPane> m_panes;
    int m_focused_pane_id = 1;
    int m_next_pane_id    = 1;
    std::shared_ptr<slint::VectorModel<PaneState>> m_pane_model;
    std::vector<std::pair<int, TabInfo>> m_closed_tabs;

    BgColorMode m_bg_color_mode = BgColorMode::Black;
    SortMode m_sort_mode        = SortMode::Name;
    bool m_sort_descending      = false;

    float m_thumb_spacing         = 0.0f;
    float m_sidebar_width_min     = 0.0f;
    float m_sidebar_width_max     = 0.0f;
    int m_checker_cell_base       = 0;
    float m_thumbstrip_height_min = 0.0f;
    float m_thumbstrip_height_max = 0.0f;

    std::uint64_t m_meta_seq         = 0;
    std::uint64_t m_map_seq          = 0;
    std::uint64_t m_model_gen        = 0;
    std::uint64_t m_active_scan_id   = 0;
    int m_active_scan_pane_id        = 0;
    bool m_scan_limit_toasted        = false;
    bool m_defer_startup_bg          = false;

    std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
    std::vector<int> m_pending_pane_pushes;
    ImageLoader m_loader;
    std::optional<std::size_t> m_pending_thumb_center;
    slint::Timer m_ui_timer;

    std::shared_ptr<FolderModel> m_folder_model;
    std::shared_ptr<slint::VectorModel<ThumbEntry>> m_thumb_model;
    std::size_t m_thumb_window_lo   = 0;
    std::size_t m_thumb_window_hi   = 0;
    std::size_t m_thumb_model_total = 0;

    struct ThumbSubmitState {
        std::uint64_t folder_gen = 0;
        std::size_t total        = 0;
        std::size_t first        = 0;
        std::size_t last         = 0;
        std::size_t win_lo       = 0;
        std::size_t win_hi       = 0;
        bool operator==(const ThumbSubmitState&) const = default;
    };
    // Range last handed to the loader; unset when nothing is known to be queued.
    std::optional<ThumbSubmitState> m_thumb_submitted;
    std::vector<std::optional<slint::Image>> m_thumb_cache;
    std::list<std::size_t> m_thumb_lru;
    std::unordered_map<std::size_t, std::list<std::size_t>::iterator> m_thumb_lru_pos;

    std::unique_ptr<ToastQueue> m_toasts;
    std::vector<RatingChange> m_rating_history;
    int m_next_rating_id = 1;
    std::vector<TrashChange> m_trash_history;
    int m_next_trash_id = 1;
    std::uint64_t m_next_undo_order = 1;

    std::unique_ptr<Store> m_store;
    std::filesystem::path m_last_open_directory;
    std::unordered_set<std::string> m_favorites;

    bool m_remember_zoom          = false;
    bool m_find_files_recursively = false;
    bool m_only_images            = false;
    bool m_hot_reload             = true;
    bool m_load_art_files         = true;
    bool m_show_tabs              = true;
    bool m_sync_split_view        = false;
    bool m_reverse_panorama_pitch = true;
    bool m_filter_favorites       = false;
    bool m_confirm_before_delete  = true;

    edit::ResizeMethod m_resize_method = edit::ResizeMethod::BicubicSmoother;
    bool m_resize_linked               = true;
    int m_resize_pane_id               = 0;
    int m_resize_base_w                = 0;
    int m_resize_base_h                = 0;
    int m_resize_w                     = 0;
    int m_resize_h                     = 0;

    bool m_edits_on_cpu = false;

    // Active edit tool draft state.
    EditTool m_active_edit_tool = EditTool::None;
    int m_edit_pane_id          = 0;
    edit::CurvesEdit m_draft_curves;
    edit::LevelsEdit m_draft_levels;
    int m_active_curve_pt = -1;
    std::shared_ptr<const colors::RgbaBuffer> m_edit_base_pixels;
    std::function<void()> m_pending_discard_action;
    std::function<void()> m_pending_delete_action;

    // Slideshow animation state.
    bool m_slideshow_active           = false;
    bool m_slideshow_prev_fullscreen  = false;
    std::chrono::steady_clock::time_point m_slideshow_slide_start{};
    slint::Image m_slideshow_prev_image;
    slint::Image m_slideshow_cur_image;
    float m_slideshow_prev_zoom = 1.0f;
};

}  // namespace biv
