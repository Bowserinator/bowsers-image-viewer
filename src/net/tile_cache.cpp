#include "net/tile_cache.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <system_error>

#include "butil/log.hpp"
#include "config.hpp"
#include "image/decode.hpp"
#include "net/http_client.hpp"
#include "util/file.hpp"

namespace biv::net {
namespace {

constexpr int kMAP_TILE_ZOOM               = 14;
constexpr int kTILE_PIXELS                 = 256;
constexpr std::int64_t kMIN_CACHE_SECONDS  = 7LL * 24LL * 3600LL;   // OSM policy minimum: 7 days
constexpr std::int64_t kMAX_CACHE_SECONDS  = 30LL * 24LL * 3600LL;  // cap at 30 days
constexpr double kMAX_MERCATOR_LAT         = 85.05112878;

std::int64_t now_unix_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string build_user_agent() {
    return std::string("BowsersImageViewer/") + std::string(kAPP_VERSION)
        + " (+https://github.com/Bowserinator/bowsers-image-viewer)";
}

std::pair<double, double> lat_lon_to_tile(double lat, double lon, int zoom) {
    lat            = std::clamp(lat, -kMAX_MERCATOR_LAT, kMAX_MERCATOR_LAT);
    const double n = static_cast<double>(1 << zoom);
    const double x = (lon + 180.0) / 360.0 * n;
    const double rad = lat * std::numbers::pi / 180.0;
    const double y   = (1.0 - std::log(std::tan(rad) + 1.0 / std::cos(rad)) / std::numbers::pi) * 0.5 * n;
    return {x, y};
}

void draw_location_marker(colors::RgbaBuffer& img, int cx, int cy) {
    constexpr int kOUTER_R = 7;
    constexpr int kINNER_R = 4;
    for (int dy = -kOUTER_R; dy <= kOUTER_R; ++dy) {
        const int y = cy + dy;
        if (y < 0 || y >= img.height)
            continue;
        for (int dx = -kOUTER_R; dx <= kOUTER_R; ++dx) {
            const int x = cx + dx;
            if (x < 0 || x >= img.width)
                continue;
            const int d2 = dx * dx + dy * dy;
            if (d2 > kOUTER_R * kOUTER_R)
                continue;
            std::uint8_t* p = img.pixels.data() + (static_cast<std::size_t>(y) * img.width + x) * kBYTES_PER_PIXEL;
            if (d2 <= kINNER_R * kINNER_R) {
                p[0] = 229;
                p[1] = 57;
                p[2] = 53;
                p[3] = 255;
            } else {
                p[0] = 255;
                p[1] = 255;
                p[2] = 255;
                p[3] = 255;
            }
        }
    }
}

std::optional<std::int64_t> read_expiry_file(const std::filesystem::path& path) {
    const auto raw = read_file_bytes(path, 64);
    if (!raw || raw->empty())
        return std::nullopt;
    const std::string_view sv(reinterpret_cast<const char*>(raw->data()), raw->size());
    std::int64_t val = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
    if (ec != std::errc{} || ptr == sv.data())
        return std::nullopt;
    return val;
}

void write_bytes_file(const std::filesystem::path& path, const void* data, std::size_t size) {
    std::error_code ec;
    const auto parent = path.parent_path();
    if (!parent.empty())
        std::filesystem::create_directories(parent, ec);
    auto tmp = path;
    tmp += ".tmp";
    std::FILE* f = fopen_path(tmp, "wb");
    if (!f)
        return;
    const bool ok = std::fwrite(data, 1, size, f) == size;
    std::fclose(f);
    if (ok) {
        std::filesystem::rename(tmp, path, ec);
        if (ec)
            std::filesystem::remove(tmp, ec);
    } else {
        std::filesystem::remove(tmp, ec);
    }
}

}  // namespace

TileCache::TileCache(AppConfig config, std::filesystem::path cache_dir)
    : m_config(std::move(config)), m_cache_dir(std::move(cache_dir)) {}

std::filesystem::path TileCache::tile_path(int zoom, int tile_x, int tile_y) const {
    return m_cache_dir / (std::to_string(zoom) + "_" + std::to_string(tile_x) + "_" + std::to_string(tile_y) + ".png");
}

std::filesystem::path TileCache::expiry_path(int zoom, int tile_x, int tile_y) const {
    return m_cache_dir / (std::to_string(zoom) + "_" + std::to_string(tile_x) + "_" + std::to_string(tile_y) + ".exp");
}

bool TileCache::is_tile_fresh(const std::filesystem::path& png_path, const std::filesystem::path& exp_path) const {
    std::error_code ec;
    if (!std::filesystem::exists(png_path, ec) || ec)
        return false;
    const std::int64_t now = now_unix_seconds();
    if (auto exp = read_expiry_file(exp_path))
        return now < *exp;
    const auto ft = std::filesystem::last_write_time(png_path, ec);
    if (ec)
        return false;
    const auto mtime_sec = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::clock_cast<std::chrono::system_clock>(ft).time_since_epoch())
                               .count();
    return (now - mtime_sec) < kMIN_CACHE_SECONDS;
}

void TileCache::cleanup_expired_and_enforce_limit() {
    std::lock_guard lk(m_io_mutex);
    std::error_code ec;
    if (!std::filesystem::exists(m_cache_dir, ec) || ec) {
        std::filesystem::create_directories(m_cache_dir, ec);
        return;
    }

    for (const auto& entry : std::filesystem::directory_iterator(m_cache_dir, ec)) {
        if (ec)
            break;
        std::error_code te;
        if (!entry.is_regular_file(te) || te)
            continue;
        const auto ext = entry.path().extension().string();
        if (ext == ".tmp") {
            std::filesystem::remove(entry.path(), te);
            continue;
        }
        if (ext != ".png")
            continue;
        auto exp = entry.path();
        exp.replace_extension(".exp");
        if (!is_tile_fresh(entry.path(), exp)) {
            std::filesystem::remove(entry.path(), te);
            std::filesystem::remove(exp, te);
        }
    }

    enforce_size_limit();
}

void TileCache::enforce_size_limit() {
    std::error_code ec;
    if (!std::filesystem::exists(m_cache_dir, ec) || ec)
        return;

    std::vector<TileFile> files;
    std::uint64_t total_size = 0;
    for (const auto& entry : std::filesystem::directory_iterator(m_cache_dir, ec)) {
        if (ec)
            break;
        std::error_code fe;
        if (!entry.is_regular_file(fe) || fe)
            continue;
        const auto sz = entry.file_size(fe);
        if (fe)
            continue;
        total_size += sz;
        if (entry.path().extension() == ".png") {
            const auto mt = entry.last_write_time(fe);
            files.push_back(TileFile{
                .path        = entry.path(),
                .size        = sz,
                .mtime_ticks = fe ? 0 : mt.time_since_epoch().count(),
            });
        }
    }

    if (total_size <= m_config.max_tile_cache_dir)
        return;

    std::ranges::sort(files, [](const TileFile& a, const TileFile& b) { return a.mtime_ticks < b.mtime_ticks; });
    for (const auto& f : files) {
        if (total_size <= m_config.max_tile_cache_dir)
            break;
        std::error_code re;
        auto exp = f.path;
        exp.replace_extension(".exp");
        const auto exp_sz = file_size_of(exp);
        std::filesystem::remove(f.path, re);
        std::filesystem::remove(exp, re);
        total_size = total_size > (f.size + exp_sz) ? total_size - (f.size + exp_sz) : 0;
    }
}

std::optional<colors::RgbaBuffer> TileCache::load_or_fetch_tile(
    int zoom, int tile_x, int tile_y, double latitude, double longitude, std::string& out_error) {
    const int n = 1 << zoom;
    tile_x      = ((tile_x % n) + n) % n;
    tile_y      = std::clamp(tile_y, 0, n - 1);

    const auto png_p = tile_path(zoom, tile_x, tile_y);
    const auto exp_p = expiry_path(zoom, tile_x, tile_y);

    {
        std::lock_guard lk(m_io_mutex);
        if (is_tile_fresh(png_p, exp_p)) {
            if (auto cached = read_file_bytes(png_p, 8 * 1024 * 1024)) {
                if (auto decoded = decode_image_memory(*cached, 0))
                    return decoded;
            }
        }
    }

    const std::string url = format_tile_url(m_config.tile_url, zoom, tile_x, tile_y, latitude, longitude);
    const auto resp       = http_get(url, build_user_agent());
    if (!resp.ok() || resp.body.empty()) {
        out_error = resp.error.empty() ? "Failed to fetch map tile" : resp.error;
        return std::nullopt;
    }

    auto decoded = decode_image_memory(resp.body, 0);
    if (!decoded) {
        out_error = "Invalid map tile image";
        return std::nullopt;
    }

    if (m_config.max_tile_cache_dir > 0) {
        std::lock_guard lk(m_io_mutex);
        write_bytes_file(png_p, resp.body.data(), resp.body.size());
        const std::int64_t ttl =
            std::clamp(resp.max_age_seconds.value_or(kMIN_CACHE_SECONDS), kMIN_CACHE_SECONDS, kMAX_CACHE_SECONDS);
        const std::string exp_text = std::to_string(now_unix_seconds() + ttl);
        write_bytes_file(exp_p, exp_text.data(), exp_text.size());
        enforce_size_limit();
    }
    return decoded;
}

MapTileResult TileCache::render_location_map(
    std::uint64_t seq, double latitude, double longitude, int out_w, int out_h) {
    MapTileResult res;
    res.seq = seq;

    if (m_config.disable_tile_fetch) {
        res.error = "Map preview disabled in config.yml";
        return res;
    }
    if (!std::isfinite(latitude) || !std::isfinite(longitude) || latitude < -90.0 || latitude > 90.0
        || longitude < -180.0 || longitude > 180.0) {
        res.error = "Invalid GPS coordinates";
        return res;
    }

    const auto [fx, fy]   = lat_lon_to_tile(latitude, longitude, kMAP_TILE_ZOOM);
    const double center_x = fx * kTILE_PIXELS;
    const double center_y = fy * kTILE_PIXELS;
    const double origin_x = center_x - static_cast<double>(out_w) * 0.5;
    const double origin_y = center_y - static_cast<double>(out_h) * 0.5;

    const int tx0 = static_cast<int>(std::floor(origin_x / kTILE_PIXELS));
    const int ty0 = static_cast<int>(std::floor(origin_y / kTILE_PIXELS));
    const int tx1 = static_cast<int>(std::floor((origin_x + out_w - 1) / kTILE_PIXELS));
    const int ty1 = static_cast<int>(std::floor((origin_y + out_h - 1) / kTILE_PIXELS));

    colors::RgbaBuffer canvas;
    canvas.width  = out_w;
    canvas.height = out_h;
    canvas.pixels.assign(static_cast<std::size_t>(out_w) * out_h * kBYTES_PER_PIXEL, 0);

    bool any_loaded = false;
    std::string last_error;
    for (int ty = ty0; ty <= ty1; ++ty) {
        for (int tx = tx0; tx <= tx1; ++tx) {
            std::string err;
            auto tile = load_or_fetch_tile(kMAP_TILE_ZOOM, tx, ty, latitude, longitude, err);
            if (!tile) {
                if (last_error.empty())
                    last_error = err;
                continue;
            }
            any_loaded = true;
            const int dst_x0 = static_cast<int>(std::lround(tx * kTILE_PIXELS - origin_x));
            const int dst_y0 = static_cast<int>(std::lround(ty * kTILE_PIXELS - origin_y));
            for (int sy = 0; sy < tile->height; ++sy) {
                const int dy = dst_y0 + sy;
                if (dy < 0 || dy >= out_h)
                    continue;
                for (int sx = 0; sx < tile->width; ++sx) {
                    const int dx = dst_x0 + sx;
                    if (dx < 0 || dx >= out_w)
                        continue;
                    const std::uint8_t* s =
                        tile->pixels.data() + (static_cast<std::size_t>(sy) * tile->width + sx) * kBYTES_PER_PIXEL;
                    std::uint8_t* d =
                        canvas.pixels.data() + (static_cast<std::size_t>(dy) * out_w + dx) * kBYTES_PER_PIXEL;
                    std::memcpy(d, s, kBYTES_PER_PIXEL);
                }
            }
        }
    }

    if (!any_loaded) {
        res.error = last_error.empty() ? "Could not load map tiles" : last_error;
        return res;
    }

    draw_location_marker(canvas, out_w / 2, out_h / 2);
    res.image = std::move(canvas);
    return res;
}

MapTileLoader::MapTileLoader(AppConfig config, std::filesystem::path cache_dir)
    : m_cache(std::move(config), std::move(cache_dir)),
      m_worker([this](std::stop_token st) { worker_loop(st); }) {}

MapTileLoader::~MapTileLoader() {
    set_on_ready({});
    m_worker.request_stop();
    m_cv.notify_all();
}

void MapTileLoader::set_on_ready(std::function<void()> cb) {
    std::lock_guard lk(m_mutex);
    m_on_ready = std::move(cb);
}

std::uint64_t MapTileLoader::request_map(double latitude, double longitude) {
    std::lock_guard lk(m_mutex);
    const auto seq = ++m_last_seq;
    m_pending      = Request{seq, latitude, longitude};
    m_cv.notify_one();
    return seq;
}

void MapTileLoader::cancel_pending() {
    std::lock_guard lk(m_mutex);
    ++m_last_seq;
    m_pending.reset();
}

std::vector<MapTileResult> MapTileLoader::take_results() {
    std::lock_guard lk(m_mutex);
    std::vector<MapTileResult> out;
    out.reserve(m_done.size());
    for (auto& r : m_done)
        out.push_back(std::move(r));
    m_done.clear();
    return out;
}

void MapTileLoader::worker_loop(std::stop_token stop) {
    m_cache.cleanup_expired_and_enforce_limit();

    while (!stop.stop_requested()) {
        std::optional<Request> req;
        {
            std::unique_lock lk(m_mutex);
            m_cv.wait(lk, [&] { return stop.stop_requested() || m_pending.has_value(); });
            if (stop.stop_requested())
                break;
            req = std::move(m_pending);
            m_pending.reset();
        }
        if (!req)
            continue;

        auto res = m_cache.render_location_map(req->seq, req->lat, req->lon);
        std::function<void()> cb;
        {
            std::lock_guard lk(m_mutex);
            m_done.push_back(std::move(res));
            cb = m_on_ready;
        }
        if (cb)
            cb();
    }
}

}  // namespace biv::net
