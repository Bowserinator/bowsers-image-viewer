#pragma once

// Disk-backed map tile cache and asynchronous 4:3 location map renderer
// following OpenStreetMap tile usage caching policies.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "util/app_config.hpp"
#include "util/color.hpp"

namespace biv::net {

struct MapTileResult {
    std::uint64_t seq = 0;
    std::optional<colors::RgbaBuffer> image;
    std::string error;
};

class TileCache {
public:
    TileCache(AppConfig config, std::filesystem::path cache_dir = default_tile_cache_dir());

    // Removes expired tiles and enforces max_tile_cache_dir by oldest mtime.
    void cleanup_expired_and_enforce_limit();

    // Renders a 4:3 map centered on (latitude, longitude) using cached or fetched tiles.
    [[nodiscard]] MapTileResult render_location_map(
        std::uint64_t seq, double latitude, double longitude, int out_w = 320, int out_h = 240);

private:
    struct TileFile {
        std::filesystem::path path;
        std::uintmax_t size      = 0;
        std::int64_t mtime_ticks = 0;
    };

    [[nodiscard]] std::filesystem::path tile_path(int zoom, int tile_x, int tile_y) const;
    [[nodiscard]] std::filesystem::path expiry_path(int zoom, int tile_x, int tile_y) const;
    [[nodiscard]] bool is_tile_fresh(const std::filesystem::path& png_path, const std::filesystem::path& exp_path) const;
    [[nodiscard]] std::optional<colors::RgbaBuffer> load_or_fetch_tile(
        int zoom, int tile_x, int tile_y, double latitude, double longitude, std::string& out_error);
    void enforce_size_limit();

    AppConfig m_config;
    std::filesystem::path m_cache_dir;
    std::mutex m_io_mutex;
};

class MapTileLoader {
public:
    explicit MapTileLoader(AppConfig config, std::filesystem::path cache_dir = default_tile_cache_dir());
    ~MapTileLoader();

    MapTileLoader(const MapTileLoader&)            = delete;
    MapTileLoader& operator=(const MapTileLoader&) = delete;

    void set_on_ready(std::function<void()> cb);

    [[nodiscard]] std::uint64_t request_map(double latitude, double longitude);
    void cancel_pending();
    [[nodiscard]] std::vector<MapTileResult> take_results();

private:
    struct Request {
        std::uint64_t seq = 0;
        double lat        = 0.0;
        double lon        = 0.0;
    };

    void worker_loop(std::stop_token stop);

    TileCache m_cache;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::optional<Request> m_pending;
    std::uint64_t m_last_seq = 0;
    std::deque<MapTileResult> m_done;
    std::function<void()> m_on_ready;

    std::jthread m_worker;
};

}  // namespace biv::net
