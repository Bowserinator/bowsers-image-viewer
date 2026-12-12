#pragma once

// Sibling enumeration and sorting for filesystem folders and archives.

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

#include "core/source.hpp"

namespace biv {

enum class SortMode { Name, Size, MTime, Random };

class DirectoryModel {
public:
    static std::optional<DirectoryModel> open(const std::filesystem::path& path, SortMode sort = SortMode::Name,
        bool descending = false, bool include_videos = true, bool include_art = true);

    [[nodiscard]] bool target_found() const noexcept { return m_target_found; }
    [[nodiscard]] const std::vector<ImageSource>& siblings() const noexcept { return m_siblings; }
    [[nodiscard]] std::size_t current_index() const noexcept { return m_index; }
    [[nodiscard]] const std::filesystem::path& root() const noexcept { return m_root; }
    [[nodiscard]] const ImageSource& current() const { return m_siblings.at(m_index); }

    const ImageSource& next();
    const ImageSource& prev();
    void jump_to(std::size_t index);

    void resort(SortMode mode, bool descending = false, bool include_art = true);
    void append_siblings(std::vector<ImageSource>&& extra);
    bool delete_current();
    void remove_current_sibling();

private:
    DirectoryModel() = default;

    std::filesystem::path m_root;
    std::vector<ImageSource> m_siblings;
    std::size_t m_index = 0;
    bool m_target_found = true;
};

bool natural_less(std::string_view a, std::string_view b);

}  // namespace biv
