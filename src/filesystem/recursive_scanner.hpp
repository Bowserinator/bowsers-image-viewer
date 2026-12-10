#pragma once

// Background BFS directory scanner that discovers images in subdirectories
// up to a file cap without blocking the UI thread.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include "core/source.hpp"

namespace biv {

struct RecursiveScanBatch {
    std::uint64_t scan_id = 0;
    std::vector<ImageSource> files;
    bool limit_exceeded = false;
    bool finished       = false;
};

class RecursiveScanner {
public:
    RecursiveScanner() = default;
    ~RecursiveScanner();

    RecursiveScanner(const RecursiveScanner&)            = delete;
    RecursiveScanner& operator=(const RecursiveScanner&) = delete;

    void set_on_ready(std::function<void()> cb);

    // Starts a new BFS scan under `root`, cancelling any previous scan.
    // `initial_count` accounts for files already listed in `root` itself.
    [[nodiscard]] std::uint64_t start(const std::filesystem::path& root, std::size_t initial_count,
        bool include_videos, bool include_art);

    void cancel();
    [[nodiscard]] std::vector<RecursiveScanBatch> take_batches();

private:
    void run_scan(std::stop_token stop, std::uint64_t scan_id, std::filesystem::path root,
        std::size_t initial_count, bool include_videos, bool include_art);
    void emit(RecursiveScanBatch batch);

    std::mutex m_mutex;
    std::deque<RecursiveScanBatch> m_batches;
    std::function<void()> m_on_ready;
    std::uint64_t m_next_id = 0;

    std::jthread m_worker;
};

}  // namespace biv
