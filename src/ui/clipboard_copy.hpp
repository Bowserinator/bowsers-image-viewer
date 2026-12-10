#pragma once

// Deduplicated, cancellable background clipboard image copy worker.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "processing/channel_mode.hpp"
#include "util/color.hpp"

namespace biv {

struct CopyFingerprint {
    std::string source_key;
    std::uint64_t doc_gen   = 0;
    channel::Mode mode      = channel::Mode::RGB;
    bool heatmap            = false;
    channel::Params params;
    int rotation            = 0;
    bool flip_h             = false;
    bool flip_v             = false;

    bool operator==(const CopyFingerprint&) const = default;
};

class ClipboardCopyManager {
public:
    ClipboardCopyManager();
    ~ClipboardCopyManager();

    ClipboardCopyManager(const ClipboardCopyManager&)            = delete;
    ClipboardCopyManager& operator=(const ClipboardCopyManager&) = delete;

    // Begins a copy request for `fp`. Returns nullopt if an identical copy is
    // already pending or in flight; otherwise cancels any older request and
    // returns the generation token to pass to submit_pixels().
    [[nodiscard]] std::optional<std::uint64_t> begin_request(const CopyFingerprint& fp);

    // Enqueues pixels for the given request generation if still active.
    void submit_pixels(
        std::uint64_t generation, std::shared_ptr<const colors::RgbaBuffer> pixels, int rotation, bool flip_h, bool flip_v);

    // Cancels any pending request (e.g. if readback failed).
    void cancel(std::uint64_t generation);

private:
    struct PendingJob {
        std::uint64_t generation = 0;
        std::shared_ptr<const colors::RgbaBuffer> pixels;
        int rotation = 0;
        bool flip_h  = false;
        bool flip_v  = false;
    };

    void worker_loop(std::stop_token stop);

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::uint64_t m_active_gen = 0;
    bool m_in_flight           = false;
    std::optional<CopyFingerprint> m_active_fp;
    std::optional<PendingJob> m_pending;

    std::jthread m_worker;
};

}  // namespace biv
