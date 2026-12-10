#include "util/app_config.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <system_error>

#include "butil/log.hpp"
#include "fkyaml/node.hpp"
#include "util/file.hpp"
#include "util/store.hpp"

namespace biv {
namespace {

constexpr std::uint64_t kKIB = 1024ULL;
constexpr std::uint64_t kMIB = 1024ULL * 1024ULL;
constexpr std::uint64_t kGIB = 1024ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kTIB = 1024ULL * 1024ULL * 1024ULL * 1024ULL;

std::string_view trim_view(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.remove_suffix(1);
    return s;
}

void replace_all(std::string& target, std::string_view needle, std::string_view value) {
    if (needle.empty())
        return;
    std::size_t pos = 0;
    while ((pos = target.find(needle, pos)) != std::string::npos) {
        target.replace(pos, needle.size(), value);
        pos += value.size();
    }
}

void write_default_config(const std::filesystem::path& path) {
    std::error_code ec;
    const auto parent = path.parent_path();
    if (!parent.empty())
        std::filesystem::create_directories(parent, ec);

    std::FILE* f = fopen_path(path, "wb");
    if (!f) {
        butil::log.warn("AppConfig: failed to create '{}'", path_to_utf8(path));
        return;
    }

    const std::string body =
        "# Bowser's Image Viewer configuration\n"
        "# Map tile URL template. Placeholders: {z}, {x}, {y}, {lat}/{latitude}, {lon}/{longitude}\n"
        "tile_url: \"" + std::string(kDEFAULT_TILE_URL) + "\"\n"
        "disable_tile_fetch: false\n"
        "# Maximum size of tile_cache directory (e.g. 10k, 50M, 1G, or plain bytes)\n"
        "max_tile_cache_dir: \"50M\"\n";

    std::fwrite(body.data(), 1, body.size(), f);
    std::fclose(f);
}

}  // namespace

std::optional<std::uint64_t> parse_byte_size(std::string_view text) {
    text = trim_view(text);
    if (text.empty())
        return std::nullopt;

    std::uint64_t mult = 1;
    std::string_view num_part = text;
    if (!num_part.empty() && std::isalpha(static_cast<unsigned char>(num_part.back()))) {
        if (num_part.size() >= 2 && (num_part.back() == 'b' || num_part.back() == 'B')
            && std::isalpha(static_cast<unsigned char>(num_part[num_part.size() - 2]))) {
            num_part.remove_suffix(1);
        }
        const char unit = static_cast<char>(std::tolower(static_cast<unsigned char>(num_part.back())));
        switch (unit) {
            case 'k': mult = kKIB; num_part.remove_suffix(1); break;
            case 'm': mult = kMIB; num_part.remove_suffix(1); break;
            case 'g': mult = kGIB; num_part.remove_suffix(1); break;
            case 't': mult = kTIB; num_part.remove_suffix(1); break;
            case 'b': mult = 1; num_part.remove_suffix(1); break;
            default: return std::nullopt;
        }
    }

    num_part = trim_view(num_part);
    if (num_part.empty())
        return std::nullopt;

    std::uint64_t integer_val = 0;
    const auto [ptr, ec]      = std::from_chars(num_part.data(), num_part.data() + num_part.size(), integer_val);
    if (ec == std::errc{} && ptr == num_part.data() + num_part.size()) {
        if (mult > 1 && integer_val > UINT64_MAX / mult)
            return UINT64_MAX;
        return integer_val * mult;
    }

    // Allow decimal values like "1.5G".
    double fp_val = 0.0;
    const auto [fptr, fec] = std::from_chars(num_part.data(), num_part.data() + num_part.size(), fp_val);
    if (fec != std::errc{} || fptr != num_part.data() + num_part.size() || !std::isfinite(fp_val) || fp_val < 0.0)
        return std::nullopt;
    const double scaled = fp_val * static_cast<double>(mult);
    if (scaled >= static_cast<double>(UINT64_MAX))
        return UINT64_MAX;
    return static_cast<std::uint64_t>(std::llround(scaled));
}

std::string format_tile_url(
    std::string_view url_template, int zoom, int tile_x, int tile_y, double latitude, double longitude) {
    std::string url(url_template);
    char lat_buf[32];
    char lon_buf[32];
    std::snprintf(lat_buf, sizeof(lat_buf), "%.6f", latitude);
    std::snprintf(lon_buf, sizeof(lon_buf), "%.6f", longitude);

    replace_all(url, "{z}", std::to_string(zoom));
    replace_all(url, "{x}", std::to_string(tile_x));
    replace_all(url, "{y}", std::to_string(tile_y));
    replace_all(url, "{lat}", lat_buf);
    replace_all(url, "{latitude}", lat_buf);
    replace_all(url, "{lon}", lon_buf);
    replace_all(url, "{longitude}", lon_buf);
    return url;
}

std::filesystem::path default_config_yaml_path() {
    return default_config_dir() / kCONFIG_YAML_FILENAME;
}

std::filesystem::path default_tile_cache_dir() {
    return default_config_dir() / kTILE_CACHE_DIRNAME;
}

AppConfig load_or_create_app_config(const std::filesystem::path& path) {
    AppConfig cfg;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) {
        write_default_config(path);
        return cfg;
    }

    const auto raw = read_file_bytes(path, 1024 * 1024);
    if (!raw || raw->empty())
        return cfg;

    try {
        const std::string text(reinterpret_cast<const char*>(raw->data()), raw->size());
        const fkyaml::node root = fkyaml::node::deserialize(text);
        if (!root.is_mapping())
            return cfg;

        if (root.contains("tile_url") && root["tile_url"].is_string()) {
            const auto url = root["tile_url"].get_value<std::string>();
            if (!url.empty())
                cfg.tile_url = url;
        }
        if (root.contains("disable_tile_fetch") && root["disable_tile_fetch"].is_boolean()) {
            cfg.disable_tile_fetch = root["disable_tile_fetch"].get_value<bool>();
        }
        if (root.contains("max_tile_cache_dir")) {
            const auto& node = root["max_tile_cache_dir"];
            if (node.is_string()) {
                if (auto sz = parse_byte_size(node.get_value<std::string>()))
                    cfg.max_tile_cache_dir = *sz;
            } else if (node.is_integer()) {
                const auto v = node.get_value<std::int64_t>();
                if (v >= 0)
                    cfg.max_tile_cache_dir = static_cast<std::uint64_t>(v);
            }
        }
    } catch (const std::exception& e) {
        butil::log.warn("AppConfig: failed to parse '{}': {}", path_to_utf8(path), e.what());
    }

    return cfg;
}

}  // namespace biv
