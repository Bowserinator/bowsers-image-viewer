#include "filesystem/recursive_scanner.hpp"

#include <algorithm>
#include <queue>
#include <system_error>

#include "butil/str.hpp"
#include "config.hpp"
#include "filesystem/directory_model.hpp"
#include "util/file.hpp"

namespace biv {
namespace {

constexpr std::size_t kBATCH_FLUSH_SIZE = 256;

}  // namespace

RecursiveScanner::~RecursiveScanner() {
    cancel();
}

void RecursiveScanner::set_on_ready(std::function<void()> cb) {
    std::lock_guard lk(m_mutex);
    m_on_ready = std::move(cb);
}

void RecursiveScanner::cancel() {
    if (m_worker.joinable()) {
        m_worker.request_stop();
        m_worker.join();
    }
    std::lock_guard lk(m_mutex);
    m_batches.clear();
}

std::uint64_t RecursiveScanner::start(
    const std::filesystem::path& root, std::size_t initial_count, bool include_videos, bool include_art) {
    cancel();
    std::uint64_t id = 0;
    {
        std::lock_guard lk(m_mutex);
        id = ++m_next_id;
    }
    m_worker = std::jthread([this, id, root, initial_count, include_videos, include_art](std::stop_token st) {
        run_scan(st, id, root, initial_count, include_videos, include_art);
    });
    return id;
}

std::vector<RecursiveScanBatch> RecursiveScanner::take_batches() {
    std::lock_guard lk(m_mutex);
    std::vector<RecursiveScanBatch> out;
    out.reserve(m_batches.size());
    for (auto& b : m_batches)
        out.push_back(std::move(b));
    m_batches.clear();
    return out;
}

void RecursiveScanner::emit(RecursiveScanBatch batch) {
    std::function<void()> cb;
    {
        std::lock_guard lk(m_mutex);
        m_batches.push_back(std::move(batch));
        cb = m_on_ready;
    }
    if (cb)
        cb();
}

void RecursiveScanner::run_scan(std::stop_token stop, std::uint64_t scan_id, std::filesystem::path root,
    std::size_t initial_count, bool include_videos, bool include_art) {
    namespace fs = std::filesystem;

    std::size_t total_count = initial_count;
    bool limit_exceeded     = total_count >= kMAX_RECURSIVE_FILES;

    std::queue<fs::path> dirs;
    std::error_code ec;
    if (!limit_exceeded) {
        std::vector<fs::path> root_subdirs;
        for (const auto& entry : fs::directory_iterator(root, fs::directory_options::skip_permission_denied, ec)) {
            if (stop.stop_requested())
                return;
            std::error_code te;
            if (entry.is_directory(te) && !te && !entry.is_symlink(te))
                root_subdirs.push_back(entry.path());
        }
        std::ranges::sort(root_subdirs, [](const fs::path& a, const fs::path& b) {
            return natural_less(path_to_utf8(a.filename()), path_to_utf8(b.filename()));
        });
        for (auto& d : root_subdirs)
            dirs.push(std::move(d));
    }

    std::vector<ImageSource> pending;
    pending.reserve(kBATCH_FLUSH_SIZE);

    while (!dirs.empty() && !stop.stop_requested() && !limit_exceeded) {
        const fs::path cur = std::move(dirs.front());
        dirs.pop();

        std::vector<fs::path> subdirs;
        std::vector<fs::path> files;
        std::error_code iter_ec;
        for (const auto& entry : fs::directory_iterator(cur, fs::directory_options::skip_permission_denied, iter_ec)) {
            if (stop.stop_requested())
                return;
            std::error_code te;
            if (entry.is_symlink(te) || te)
                continue;
            if (entry.is_directory(te) && !te) {
                subdirs.push_back(entry.path());
            } else if (entry.is_regular_file(te) && !te) {
                const auto ext = butil::lower(path_to_utf8(entry.path().extension()));
                if (is_supported_extension(ext, include_videos, include_art))
                    files.push_back(entry.path());
            }
        }

        std::ranges::sort(subdirs, [](const fs::path& a, const fs::path& b) {
            return natural_less(path_to_utf8(a.filename()), path_to_utf8(b.filename()));
        });
        for (auto& d : subdirs)
            dirs.push(std::move(d));

        std::ranges::sort(files, [](const fs::path& a, const fs::path& b) {
            return natural_less(path_to_utf8(a.filename()), path_to_utf8(b.filename()));
        });

        for (auto& f : files) {
            if (total_count >= kMAX_RECURSIVE_FILES) {
                limit_exceeded = true;
                break;
            }
            ++total_count;
            pending.push_back(FileSource{std::move(f)});
            if (pending.size() >= kBATCH_FLUSH_SIZE) {
                emit(RecursiveScanBatch{scan_id, std::move(pending), false, false});
                pending.clear();
                pending.reserve(kBATCH_FLUSH_SIZE);
            }
        }
    }

    if (stop.stop_requested())
        return;

    emit(RecursiveScanBatch{scan_id, std::move(pending), limit_exceeded, true});
}

}  // namespace biv
