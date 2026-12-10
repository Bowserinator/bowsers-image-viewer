#include "ui/clipboard_copy.hpp"

#include <clip.h>

#include "butil/log.hpp"
#include "config.hpp"

namespace biv {

ClipboardCopyManager::ClipboardCopyManager()
    : m_worker([this](std::stop_token st) { worker_loop(st); }) {}

ClipboardCopyManager::~ClipboardCopyManager() {
    {
        std::lock_guard lk(m_mutex);
        ++m_active_gen;
        m_pending.reset();
        m_in_flight = false;
    }
    m_worker.request_stop();
    m_cv.notify_all();
}

std::optional<std::uint64_t> ClipboardCopyManager::begin_request(const CopyFingerprint& fp) {
    std::lock_guard lk(m_mutex);
    if (m_in_flight && m_active_fp && *m_active_fp == fp)
        return std::nullopt;
    ++m_active_gen;
    m_active_fp = fp;
    m_in_flight = true;
    m_pending.reset();
    return m_active_gen;
}

void ClipboardCopyManager::submit_pixels(std::uint64_t generation,
    std::shared_ptr<const colors::RgbaBuffer> pixels, int rotation, bool flip_h, bool flip_v) {
    if (!pixels) {
        cancel(generation);
        return;
    }
    std::lock_guard lk(m_mutex);
    if (generation != m_active_gen)
        return;
    m_pending = PendingJob{generation, std::move(pixels), rotation, flip_h, flip_v};
    m_cv.notify_one();
}

void ClipboardCopyManager::cancel(std::uint64_t generation) {
    std::lock_guard lk(m_mutex);
    if (generation != m_active_gen)
        return;
    m_in_flight = false;
    m_active_fp.reset();
    m_pending.reset();
}

void ClipboardCopyManager::worker_loop(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::optional<PendingJob> job;
        {
            std::unique_lock lk(m_mutex);
            m_cv.wait(lk, [&] { return stop.stop_requested() || m_pending.has_value(); });
            if (stop.stop_requested())
                break;
            job = std::move(m_pending);
            m_pending.reset();
        }
        if (!job || !job->pixels)
            continue;

        const auto still_current = [&] {
            std::lock_guard lk(m_mutex);
            return job->generation == m_active_gen && !stop.stop_requested();
        };
        if (!still_current())
            continue;

        try {
            auto buf = colors::apply_orientation(*job->pixels, job->rotation, job->flip_h, job->flip_v);
            if (!still_current())
                continue;

            clip::image_spec spec;
            spec.width          = static_cast<unsigned long>(buf.width);
            spec.height         = static_cast<unsigned long>(buf.height);
            spec.bits_per_pixel = 32;
            spec.bytes_per_row  = static_cast<unsigned long>(buf.width) * kBYTES_PER_PIXEL;
            spec.red_mask       = 0x000000FF;
            spec.green_mask     = 0x0000FF00;
            spec.blue_mask      = 0x00FF0000;
            spec.alpha_mask     = 0xFF000000;
            spec.red_shift      = 0;
            spec.green_shift    = 8;
            spec.blue_shift     = 16;
            spec.alpha_shift    = 24;
            clip::image img(buf.pixels.data(), spec);
            if (still_current())
                clip::set_image(img);
        } catch (const std::exception& e) {
            butil::log.error("Clipboard copy failed: {}", e.what());
        }

        std::lock_guard lk(m_mutex);
        if (job->generation == m_active_gen && !m_pending.has_value()) {
            m_in_flight = false;
            m_active_fp.reset();
        }
    }
}

}  // namespace biv
