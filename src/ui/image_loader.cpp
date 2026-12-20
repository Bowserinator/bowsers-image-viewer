#include "image_loader.hpp"

#include "butil/log.hpp"

#include <algorithm>
#include <exception>

#include "config.hpp"
#include "image/decode.hpp"
#include "image/thumbnail.hpp"

namespace biv {
namespace {

std::size_t thumb_worker_count() {
    return std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2, 2, kMAX_THUMB_WORKERS);
}

std::size_t max_main_workers() {
    return std::clamp<std::size_t>(std::thread::hardware_concurrency() / 2, 2, kMAX_MAIN_WORKERS);
}

}  // namespace

ImageLoader::ImageLoader() {
    m_main_workers.emplace_back([this](std::stop_token st) { main_loop(st); });
}

ImageLoader::~ImageLoader() {
    set_on_ready({});
    if (m_preload_worker.joinable())
        m_preload_worker.request_stop();
    if (m_meta_worker.joinable())
        m_meta_worker.request_stop();
    {
        std::lock_guard lk(m_mutex);
        for (auto& w : m_main_workers)
            w.request_stop();
        for (auto& w : m_thumb_workers)
            w.request_stop();
    }
    m_main_cv.notify_all();
    m_preload_cv.notify_all();
    m_thumb_cv.notify_all();
    m_meta_cv.notify_all();
}

void ImageLoader::set_on_ready(std::function<void()> cb) {
    std::lock_guard lk(m_notify_mutex);
    m_on_ready = std::move(cb);
    m_notify_pending.store(false, std::memory_order_release);
}

void ImageLoader::ack_notify() noexcept {
    m_notify_pending.store(false, std::memory_order_release);
}

void ImageLoader::notify_ready() {
    if (m_notify_pending.exchange(true, std::memory_order_acq_rel))
        return;
    std::function<void()> cb;
    {
        std::lock_guard lk(m_notify_mutex);
        cb = m_on_ready;
    }
    if (cb)
        cb();
}

std::uint64_t ImageLoader::request_main(std::size_t index, const ImageSource& src,
    std::uint64_t folder_gen, bool want_thumb, int pane_id, bool is_hot_reload) {
    std::lock_guard lk(m_mutex);
    if (!main_load_active_locked())
        m_main_active_since = std::chrono::steady_clock::now();
    const auto seq = ++m_last_main_seq;
    auto& latest   = m_main_cancel[pane_id];
    if (latest)
        latest->store(true, std::memory_order_relaxed);
    latest = std::make_shared<std::atomic<bool>>(false);
    m_main_requests[pane_id] = MainRequest{seq, index, src, folder_gen, want_thumb, pane_id, is_hot_reload, latest};

    // A decode that was just cancelled cannot be interrupted, so give the new
    // request its own worker rather than queueing it behind that decode.
    const auto idle = m_main_workers.size() - m_main_busy;
    if (m_main_requests.size() > idle && m_main_workers.size() < max_main_workers())
        m_main_workers.emplace_back([this](std::stop_token st) { main_loop(st); });
    m_main_cv.notify_one();
    return seq;
}

bool ImageLoader::request_thumb(
    std::size_t index, const ImageSource& src, std::uint64_t folder_gen, std::int32_t priority) {
    const auto key = source_key(src);
    if (key.empty())
        return false;

    std::lock_guard lk(m_mutex);
    if (index < m_thumb_win_lo || index >= m_thumb_win_hi)
        return false;
    if (m_thumb_workers.empty()) {
        const auto n = thumb_worker_count();
        m_thumb_workers.reserve(n);
        for (std::size_t i = 0; i < n; ++i)
            m_thumb_workers.emplace_back([this](std::stop_token st) { thumb_loop(st); });
    }
    const auto version_it = m_thumb_versions.find(key);
    const auto version = version_it == m_thumb_versions.end() ? 0 : version_it->second;
    if (m_pending_thumbs.contains(key)) {
        for (auto& job : m_thumb_jobs) {
            if (job.source_key == key && job.source_version == version) {
                if (priority > job.priority)
                    job.priority = priority;
                break;
            }
        }
        return false;
    }
    m_pending_thumbs[key] = version;
    m_thumb_jobs.push_back(ThumbJob{priority, index, src, key, version, folder_gen});
    m_thumb_cv.notify_one();
    return true;
}

void ImageLoader::invalidate_thumb(const std::string& key) {
    if (key.empty())
        return;

    std::lock_guard lk(m_mutex);
    ++m_thumb_versions[key];
    std::erase_if(m_thumb_jobs, [&](const ThumbJob& job) { return job.source_key == key; });
    m_pending_thumbs.erase(key);
    std::erase_if(m_thumb_done, [&](const ThumbResult& result) { return result.source_key == key; });
}

void ImageLoader::request_preload(const ImageSource& src, std::uint64_t folder_gen, std::int64_t mtime_ticks) {
    std::lock_guard lk(m_mutex);
    const std::string key = source_key(src);
    if (key.empty() || m_pending_preloads.count(key))
        return;
    if (!m_preload_worker.joinable())
        m_preload_worker = std::jthread([this](std::stop_token st) { preload_loop(st); });
    m_pending_preloads.insert(key);
    m_preload_jobs.push_back(PreloadJob{src, key, folder_gen, mtime_ticks});
    while (m_preload_jobs.size() > kPRELOAD_CACHE_CAPACITY * 2) {
        m_pending_preloads.erase(m_preload_jobs.front().key);
        m_preload_jobs.pop_front();
    }
    m_preload_cv.notify_one();
}

void ImageLoader::clear_preloads() {
    std::lock_guard lk(m_mutex);
    m_preload_jobs.clear();
    m_pending_preloads.clear();
}

std::uint64_t ImageLoader::request_metadata(
    const ImageSource& src, std::string filename, int width, int height, int pane_id) {
    std::lock_guard lk(m_mutex);
    if (!m_meta_worker.joinable())
        m_meta_worker = std::jthread([this](std::stop_token st) { meta_loop(st); });
    const auto seq = ++m_last_meta_seq;
    m_meta_request = MetaRequest{seq, src, std::move(filename), width, height, pane_id};
    m_meta_cv.notify_one();
    return seq;
}

void ImageLoader::set_thumb_window(std::size_t first, std::size_t last) {
    std::lock_guard lk(m_mutex);
    m_thumb_win_lo = first;
    m_thumb_win_hi = last;
    std::erase_if(m_thumb_jobs, [&](const ThumbJob& j) {
        if (j.index >= first && j.index < last)
            return false;
        if (const auto it = m_pending_thumbs.find(j.source_key);
            it != m_pending_thumbs.end() && it->second == j.source_version)
            m_pending_thumbs.erase(it);
        return true;
    });
}

void ImageLoader::clear(bool clear_main) {
    std::lock_guard lk(m_mutex);
    if (clear_main) {
        m_main_requests.clear();
        for (auto& [pane_id, cancelled] : m_main_cancel)
            cancelled->store(true, std::memory_order_relaxed);
        m_main_cancel.clear();
    }
    m_thumb_jobs.clear();
    m_pending_thumbs.clear();
    m_preload_jobs.clear();
    m_pending_preloads.clear();
    m_thumb_win_lo = 0;
    m_thumb_win_hi = 0;
}

bool ImageLoader::main_load_active_locked() const noexcept {
    return m_main_busy > 0 || !m_main_requests.empty();
}

std::vector<MainLoadResult> ImageLoader::take_main_results() {
    std::lock_guard lk(m_mutex);
    std::vector<MainLoadResult> out;
    out.reserve(m_main_done.size());
    for (auto& r : m_main_done)
        out.push_back(std::move(r));
    m_main_done.clear();
    return out;
}

std::vector<PreloadResult> ImageLoader::take_preload_results() {
    std::lock_guard lk(m_mutex);
    std::vector<PreloadResult> out;
    out.reserve(m_preload_done.size());
    for (auto& r : m_preload_done)
        out.push_back(std::move(r));
    m_preload_done.clear();
    return out;
}

std::vector<ThumbResult> ImageLoader::take_thumb_results() {
    std::lock_guard lk(m_mutex);
    std::vector<ThumbResult> out;
    out.reserve(m_thumb_done.size());
    for (auto& r : m_thumb_done)
        out.push_back(std::move(r));
    m_thumb_done.clear();
    return out;
}

std::vector<MetaResult> ImageLoader::take_meta_results() {
    std::lock_guard lk(m_mutex);
    std::vector<MetaResult> out;
    out.reserve(m_meta_done.size());
    for (auto& r : m_meta_done)
        out.push_back(std::move(r));
    m_meta_done.clear();
    return out;
}

void ImageLoader::main_loop(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::optional<MainRequest> req;
        {
            std::unique_lock lk(m_mutex);
            m_main_cv.wait(lk, [&] { return stop.stop_requested() || !m_main_requests.empty(); });
            if (stop.stop_requested())
                break;
            auto it = m_main_requests.begin();
            req     = std::move(it->second);
            m_main_requests.erase(it);
            ++m_main_busy;
        }
        const auto key = source_key(req->source);
        std::uint64_t thumb_version = 0;
        if (req->want_thumb) {
            std::lock_guard lk(m_mutex);
            if (const auto v = m_thumb_versions.find(key); v != m_thumb_versions.end())
                thumb_version = v->second;
        }
        const auto is_cancelled = [&] { return req->cancelled->load(std::memory_order_relaxed); };

        std::optional<MainLoadResult> out;
        std::shared_ptr<const colors::RgbaBuffer> thumb_source;
        if (!is_cancelled()) {
            out.emplace();
            out->seq           = req->seq;
            out->folder_gen    = req->folder_gen;
            out->index         = req->index;
            out->source_key    = key;
            out->pane_id       = req->pane_id;
            out->is_hot_reload = req->is_hot_reload;
            try {
                auto decoded = ImageDocument::load(req->source);
                if (decoded) {
                    if (req->want_thumb)
                        thumb_source = decoded->pixels_shared();
                    out->doc = std::move(decoded);
                } else {
                    butil::log.error("Async load failed for '{}'", display_name(req->source));
                }
            } catch (const std::exception& e) {
                out->doc.reset();
                butil::log.error("Async load of '{}' threw: {}", display_name(req->source), e.what());
            }
            if (is_cancelled())
                out.reset();
        }
        const bool deliver = out.has_value();
        if (deliver) {
            {
                std::lock_guard lk(m_mutex);
                m_main_done.push_back(std::move(*out));
            }
            notify_ready();
        }

        // The image is already on its way to the screen, so the thumbnail must not hold it up.
        if (deliver && thumb_source && !is_cancelled()) {
            ThumbResult thumb;
            thumb.folder_gen = req->folder_gen;
            thumb.index      = req->index;
            thumb.source_key = key;
            try {
                thumb.pixels = channel::make_thumbnail(*thumb_source);
            } catch (const std::exception& e) {
                butil::log.error("Thumbnail for '{}' threw: {}", display_name(req->source), e.what());
            }
            thumb_source.reset();
            if (thumb.pixels) {
                {
                    std::lock_guard lk(m_mutex);
                    const auto v = m_thumb_versions.find(thumb.source_key);
                    if ((v == m_thumb_versions.end() ? 0 : v->second) == thumb_version)
                        m_thumb_done.push_back(std::move(thumb));
                }
                notify_ready();
            }
        }

        bool wake_thumbs = false;
        {
            std::lock_guard lk(m_mutex);
            --m_main_busy;
            wake_thumbs = !main_load_active_locked() && !m_thumb_jobs.empty();
        }
        if (wake_thumbs)
            m_thumb_cv.notify_all();
    }
}

void ImageLoader::preload_loop(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::optional<PreloadJob> job;
        {
            std::unique_lock lk(m_mutex);
            m_preload_cv.wait(lk, [&] { return stop.stop_requested() || !m_preload_jobs.empty(); });
            if (stop.stop_requested())
                break;
            job = std::move(m_preload_jobs.front());
            m_preload_jobs.pop_front();
        }
        if (!job)
            continue;
        PreloadResult out;
        out.folder_gen  = job->folder_gen;
        out.key         = job->key;
        out.mtime_ticks = job->mtime_ticks;
        try {
            out.doc = ImageDocument::load(job->source);
        } catch (const std::exception&) {
            out.doc.reset();
        }
        {
            std::lock_guard lk(m_mutex);
            m_pending_preloads.erase(job->key);
            if (out.doc)
                m_preload_done.push_back(std::move(out));
        }
        notify_ready();
    }
}

void ImageLoader::thumb_loop(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::optional<ThumbJob> job;
        {
            std::unique_lock lk(m_mutex);
            for (;;) {
                m_thumb_cv.wait(lk, [&] { return stop.stop_requested() || !m_thumb_jobs.empty(); });
                if (stop.stop_requested())
                    break;
                const auto deadline = m_main_active_since + std::chrono::milliseconds(kTHUMB_YIELD_MAX_MS);
                if (!main_load_active_locked() || std::chrono::steady_clock::now() >= deadline)
                    break;
                m_thumb_cv.wait_until(lk, deadline, [&] {
                    return stop.stop_requested() || m_thumb_jobs.empty() || !main_load_active_locked();
                });
            }
            if (stop.stop_requested())
                break;
            auto best = m_thumb_jobs.begin();
            for (auto it = m_thumb_jobs.begin(); it != m_thumb_jobs.end(); ++it)
                if (it->priority > best->priority)
                    best = it;
            job = std::move(*best);
            m_thumb_jobs.erase(best);
        }
        ThumbResult out;
        out.folder_gen = job->folder_gen;
        out.index      = job->index;
        out.source_key = job->source_key;
        try {
            out.pixels = decode_thumbnail(job->source, kDEFAULT_THUMBNAIL_MAX_DIM);
        } catch (const std::exception& e) {
            butil::log.error("Thumbnail for '{}' threw: {}", display_name(job->source), e.what());
        }
        if (!out.pixels)
            out.pixels = channel::make_black_thumbnail();
        bool deliver = false;
        {
            std::lock_guard lk(m_mutex);
            if (const auto it = m_pending_thumbs.find(job->source_key);
                it != m_pending_thumbs.end() && it->second == job->source_version)
                m_pending_thumbs.erase(it);
            const auto version = m_thumb_versions.find(job->source_key);
            const auto current_version = version == m_thumb_versions.end() ? 0 : version->second;
            if (current_version == job->source_version) {
                m_thumb_done.push_back(std::move(out));
                deliver = true;
            }
        }
        if (deliver)
            notify_ready();
    }
}

void ImageLoader::meta_loop(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::optional<MetaRequest> req;
        {
            std::unique_lock lk(m_mutex);
            m_meta_cv.wait(lk, [&] { return stop.stop_requested() || m_meta_request.has_value(); });
            if (stop.stop_requested())
                break;
            req = std::move(m_meta_request);
            m_meta_request.reset();
        }
        if (!req.has_value())
            continue;
        MetaResult out;
        out.seq     = req->seq;
        out.pane_id = req->pane_id;
        try {
            out.meta = sidebar::collect_metadata(req->source, req->filename, req->width, req->height);
        } catch (const std::exception& e) {
            butil::log.error("Metadata load of '{}' threw: {}", req->filename, e.what());
        }
        {
            std::lock_guard lk(m_mutex);
            m_meta_done.push_back(std::move(out));
        }
        notify_ready();
    }
}

}  // namespace biv
