#pragma once

// Listing and extracting image entries from archive files (.zip, .rar, .cbz, .cbr).

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace biv::archive {

struct Entry {
    std::string name;
    std::size_t size   = 0;
    std::int64_t mtime = 0;
};

[[nodiscard]] bool is_archive_path(const std::filesystem::path& path);

[[nodiscard]] std::vector<Entry> list_image_entries(
    const std::filesystem::path& archive_path, bool include_art = true);

[[nodiscard]] std::optional<std::vector<std::byte>> read_entry(
    const std::filesystem::path& archive_path, const std::string& entry_name);

[[nodiscard]] std::optional<std::vector<std::byte>> read_entry_from_memory(
    std::span<const std::byte> archive_bytes, std::string_view entry_name);

}  // namespace biv::archive
