#pragma once

// YAML configuration (config.yml) and tile cache directory helpers in the
// per-user app data directory.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace biv {

inline constexpr std::string_view kCONFIG_YAML_FILENAME     = "config.yml";
inline constexpr std::string_view kTILE_CACHE_DIRNAME       = "tile_cache";
inline constexpr std::string_view kDEFAULT_TILE_URL         = "https://tile.openstreetmap.org/{z}/{x}/{y}.png";
inline constexpr std::uint64_t kDEFAULT_MAX_TILE_CACHE_SIZE = 50ULL * 1024ULL * 1024ULL;

struct AppConfig {
    std::string tile_url             = std::string(kDEFAULT_TILE_URL);
    bool disable_tile_fetch          = false;
    std::uint64_t max_tile_cache_dir = kDEFAULT_MAX_TILE_CACHE_SIZE;
};

// Parses a byte size from a number or suffixed string (e.g. "10k", "50M", "1G").
[[nodiscard]] std::optional<std::uint64_t> parse_byte_size(std::string_view text);

// Replaces {z}, {x}, {y}, {lat}, {latitude}, {lon}, {longitude} templates in a tile URL.
[[nodiscard]] std::string format_tile_url(
    std::string_view url_template, int zoom, int tile_x, int tile_y, double latitude, double longitude);

[[nodiscard]] std::filesystem::path default_config_yaml_path();
[[nodiscard]] std::filesystem::path default_tile_cache_dir();

// Loads config.yml from `path`, creating a default file when missing.
[[nodiscard]] AppConfig load_or_create_app_config(const std::filesystem::path& path = default_config_yaml_path());

}  // namespace biv
