#pragma once

#include <atomic>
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
    std::optional<ImageDocument> doc;
    std::optional<colors::RgbaBuffer> thumb;
};

struct ThumbResult {
    std::uint64_t folder_gen = 0;
    std::size_t index        = 0;
    std::optional<colors::RgbaBuffer> pixels;
};

struct MetaResult {
    std::uint64_t seq = 0;
    sidebar::FileMetadata meta;
};

// Background decode/metadata worker pool producing plain buffers for the UI thread.
class ImageLoader {
public:
    ImageLoader();
    ~ImageLoader();

    void set_on_ready(std::function<void()> cb);
    void ack_notify() noexcept;

    [[nodiscard]] std::uint64_t request_main(
        std::size_t index, const ImageSource& src, std::uint64_t folder_gen, bool want_thumb = true);

    bool request_thumb(std::size_t index, const ImageSource& src, std::uint64_t folder_gen, std::int32_t priority);

    [[nodiscard]] std::uint64_t request_metadata(
        const ImageSource& src, std::string filename, int width, int height);

    void set_thumb_window(std::size_t first, std::size_t last);

    void clear(bool clear_main = true);

    std::vector<MainLoadResult> take_main_results();
    std::vector<ThumbResult> take_thumb_results();
    std::vector<MetaResult> take_meta_results();

private:
    struct MainRequest {
        std::uint64_t seq = 0;
        std::size_t index = 0;
        ImageSource source;
        std::uint64_t folder_gen = 0;
        bool want_thumb          = true;
    };

    struct ThumbJob {
        std::int32_t priority = 0;
        std::size_t index     = 0;
        ImageSource source;
        std::uint64_t folder_gen = 0;
    };

    struct MetaRequest {
        std::uint64_t seq = 0;
        ImageSource source;
        std::string filename;
        int width  = 0;
        int height = 0;
    };

    void main_loop(std::stop_token stop);
    void thumb_loop(std::stop_token stop);
    void meta_loop(std::stop_token stop);
    void notify_ready();

    std::mutex m_mutex;
    std::condition_variable m_main_cv;
    std::condition_variable m_thumb_cv;
    std::condition_variable m_meta_cv;

    std::optional<MainRequest> m_main_request;
    std::uint64_t m_last_main_seq = 0;
    std::deque<ThumbJob> m_thumb_jobs;
    std::set<std::size_t> m_pending_thumbs;
    std::size_t m_thumb_win_lo = 0;
    std::size_t m_thumb_win_hi = 0;
    std::optional<MetaRequest> m_meta_request;
    std::uint64_t m_last_meta_seq = 0;

    std::deque<MainLoadResult> m_main_done;
    std::deque<ThumbResult> m_thumb_done;
    std::deque<MetaResult> m_meta_done;

    std::mutex m_notify_mutex;
    std::function<void()> m_on_ready;
    std::atomic<bool> m_notify_pending{false};

    // Must stay LAST so worker threads stop and join before state is destroyed.
    std::jthread m_main_worker;
    std::jthread m_meta_worker;
    std::vector<std::jthread> m_thumb_workers;
};

}  // namespace biv
