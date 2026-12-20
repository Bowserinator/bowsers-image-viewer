#pragma once

// Background decode, preload, and metadata worker pool for the UI thread.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/source.hpp"
#include "image/image_document.hpp"
#include "ui/sidebar/metadata.hpp"
#include "util/color.hpp"

namespace biv {

struct MainLoadResult {
    std::uint64_t seq        = 0;
    std::uint64_t folder_gen = 0;
    std::size_t index        = 0;
    std::string source_key;
    int pane_id              = 0;
    bool is_hot_reload       = false;
    std::optional<ImageDocument> doc;
};

struct PreloadResult {
    std::uint64_t folder_gen = 0;
    std::string key;
    std::int64_t mtime_ticks = 0;
    std::optional<ImageDocument> doc;
};

struct ThumbResult {
    std::uint64_t folder_gen = 0;
    // Sibling index the thumbnail was requested for.
    std::size_t index = 0;
    std::string source_key;
    std::optional<colors::RgbaBuffer> pixels;
};

struct MetaResult {
    std::uint64_t seq = 0;
    int pane_id       = 0;
    sidebar::FileMetadata meta;
};

class ImageLoader {
public:
    ImageLoader();
    ~ImageLoader();

    void set_on_ready(std::function<void()> cb);
    void ack_notify() noexcept;

    // Queues the main image for a pane. Any earlier request for the same pane
    // is cancelled, including one that is already decoding: its result is
    // dropped and it no longer holds up this request. With `want_thumb`, the
    // image's thumbnail follows as a separate thumb result once the image has
    // been delivered. Thumbnail decoding yields to main loads for a short time.
    [[nodiscard]] std::uint64_t request_main(std::size_t index, const ImageSource& src,
        std::uint64_t folder_gen, bool want_thumb = true, int pane_id = 0, bool is_hot_reload = false);

    bool request_thumb(std::size_t index, const ImageSource& src, std::uint64_t folder_gen, std::int32_t priority);
    void invalidate_thumb(const std::string& source_key);

    void request_preload(const ImageSource& src, std::uint64_t folder_gen, std::int64_t mtime_ticks);
    void clear_preloads();

    [[nodiscard]] std::uint64_t request_metadata(
        const ImageSource& src, std::string filename, int width, int height, int pane_id = 0);

    void set_thumb_window(std::size_t first, std::size_t last);
    void clear(bool clear_main = true);

    std::vector<MainLoadResult> take_main_results();
    std::vector<PreloadResult> take_preload_results();
    std::vector<ThumbResult> take_thumb_results();
    std::vector<MetaResult> take_meta_results();

private:
    struct MainRequest {
        std::uint64_t seq = 0;
        std::size_t index = 0;
        ImageSource source;
        std::uint64_t folder_gen = 0;
        bool want_thumb          = true;
        int pane_id              = 0;
        bool is_hot_reload       = false;
        std::shared_ptr<std::atomic<bool>> cancelled;
    };

    struct PreloadJob {
        ImageSource source;
        std::string key;
        std::uint64_t folder_gen = 0;
        std::int64_t mtime_ticks = 0;
    };

    struct ThumbJob {
        std::int32_t priority = 0;
        std::size_t index     = 0;
        ImageSource source;
        std::string source_key;
        std::uint64_t source_version = 0;
        std::uint64_t folder_gen = 0;
    };

    struct MetaRequest {
        std::uint64_t seq = 0;
        ImageSource source;
        std::string filename;
        int width   = 0;
        int height  = 0;
        int pane_id = 0;
    };

    void main_loop(std::stop_token stop);
    void preload_loop(std::stop_token stop);
    void thumb_loop(std::stop_token stop);
    void meta_loop(std::stop_token stop);
    void notify_ready();
    [[nodiscard]] bool main_load_active_locked() const noexcept;

    std::mutex m_mutex;
    std::condition_variable m_main_cv;
    std::condition_variable m_preload_cv;
    std::condition_variable m_thumb_cv;
    std::condition_variable m_meta_cv;

    // At most one pending main request per pane (latest supersedes older).
    std::unordered_map<int, MainRequest> m_main_requests;
    // Cancel flag of each pane's latest main request.
    std::unordered_map<int, std::shared_ptr<std::atomic<bool>>> m_main_cancel;
    std::uint64_t m_last_main_seq = 0;
    std::size_t m_main_busy       = 0;
    // When the current stretch of main loading began; only meaningful while one is active.
    std::chrono::steady_clock::time_point m_main_active_since{};

    std::deque<PreloadJob> m_preload_jobs;
    std::set<std::string> m_pending_preloads;

    std::deque<ThumbJob> m_thumb_jobs;
    std::unordered_map<std::string, std::uint64_t> m_pending_thumbs;
    std::unordered_map<std::string, std::uint64_t> m_thumb_versions;
    std::size_t m_thumb_win_lo = 0;
    std::size_t m_thumb_win_hi = 0;

    std::optional<MetaRequest> m_meta_request;
    std::uint64_t m_last_meta_seq = 0;

    std::deque<MainLoadResult> m_main_done;
    std::deque<PreloadResult> m_preload_done;
    std::deque<ThumbResult> m_thumb_done;
    std::deque<MetaResult> m_meta_done;

    std::mutex m_notify_mutex;
    std::function<void()> m_on_ready;
    std::atomic<bool> m_notify_pending{false};

    // Must stay last so workers join before state is destroyed.
    std::vector<std::jthread> m_main_workers;
    std::jthread m_preload_worker;
    std::jthread m_meta_worker;
    std::vector<std::jthread> m_thumb_workers;
};

}  // namespace biv
