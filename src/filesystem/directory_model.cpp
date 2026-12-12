#include "directory_model.hpp"

#include "butil/log.hpp"
#include "butil/str.hpp"
#include "butil/util.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <random>
#include <string_view>
#include <system_error>

#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0601
        #undef _WIN32_WINNT
        #define _WIN32_WINNT 0x0601
    #endif
    #include <cwchar>
    #include <windows.h>
#endif

#include "archive_source.hpp"
#include "config.hpp"

namespace biv {
namespace {

#if !defined(_WIN32)
bool has_listed_extension_sv(std::string_view name, bool include_videos, bool include_art) {
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || name.size() - dot > 8)
        return false;
    const auto ext = butil::lower(name.substr(dot));
    return is_supported_extension(ext, include_videos, include_art);
}
#else
bool has_listed_extension_w(std::wstring_view name, bool include_videos, bool include_art) {
    const auto dot = name.rfind(L'.');
    if (dot == std::wstring_view::npos || dot == 0 || name.size() - dot > 8)
        return false;
    char buf[8];
    const std::size_t n = name.size() - dot;
    for (std::size_t i = 0; i < n; ++i) {
        const wchar_t ch = name[dot + i];
        if (ch > 0x7f)
            return false;
        buf[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return is_supported_extension(std::string_view(buf, n), include_videos, include_art);
}
#endif

struct SortableSibling {
    ImageSource source;
    std::uintmax_t size      = 0;
    std::int64_t mtime_ticks = 0;
};

void sort_siblings(std::vector<SortableSibling>& items, SortMode mode, bool descending) {
    if (mode == SortMode::Random) {
        std::random_device rd;
        std::mt19937_64 rng(rd());
        std::ranges::shuffle(items, rng);
        return;
    }
    std::ranges::sort(items, [mode](const SortableSibling& a, const SortableSibling& b) {
        switch (mode) {
            case SortMode::Size:
                if (a.size != b.size)
                    return a.size < b.size;
                break;
            case SortMode::MTime:
                if (a.mtime_ticks != b.mtime_ticks)
                    return a.mtime_ticks < b.mtime_ticks;
                break;
            case SortMode::Name:
            case SortMode::Random:
                break;
        }
        return natural_less(display_name(a.source), display_name(b.source));
    });
    if (descending)
        std::ranges::reverse(items);
}

std::vector<ImageSource> extract_sources(std::vector<SortableSibling>&& items) {
    std::vector<ImageSource> out;
    out.reserve(items.size());
    for (auto& it : items)
        out.push_back(std::move(it.source));
    return out;
}

std::vector<ImageSource> list_folder_images(
    const std::filesystem::path& folder, SortMode sort, bool descending, bool include_videos, bool include_art) {
    std::vector<SortableSibling> items;
#if defined(_WIN32)
    const std::filesystem::path pattern = folder / L"*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(
        pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const wchar_t* fn = fd.cFileName;
            if (fn[0] == L'.' && (fn[1] == L'\0' || (fn[1] == L'.' && fn[2] == L'\0')))
                continue;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                continue;
            if (!has_listed_extension_w(fn, include_videos, include_art))
                continue;
            const auto size = (static_cast<std::uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            const auto mt   = (static_cast<std::int64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32)
                            | fd.ftLastWriteTime.dwLowDateTime;
            items.push_back(SortableSibling{
                .source      = FileSource{folder / fn},
                .size        = size,
                .mtime_ticks = mt,
            });
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
#else
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
        std::error_code type_ec;
        if (!entry.is_regular_file(type_ec) || type_ec)
            continue;
        const auto name = entry.path().filename().string();
        if (!has_listed_extension_sv(name, include_videos, include_art))
            continue;
        std::uintmax_t size      = 0;
        std::int64_t mtime_ticks = 0;
        if (sort == SortMode::Size) {
            std::error_code sec;
            const auto s = entry.file_size(sec);
            if (!sec)
                size = s;
        } else if (sort == SortMode::MTime) {
            std::error_code mec;
            const auto mt = entry.last_write_time(mec);
            if (!mec)
                mtime_ticks = mt.time_since_epoch().count();
        }
        items.push_back(SortableSibling{
            .source      = FileSource{entry.path()},
            .size        = size,
            .mtime_ticks = mtime_ticks,
        });
    }
#endif
    sort_siblings(items, sort, descending);
    return extract_sources(std::move(items));
}

std::vector<ImageSource> sorted_archive_siblings(const std::filesystem::path& archive_path,
    const std::vector<archive::Entry>& entries, SortMode sort, bool descending) {
    std::vector<SortableSibling> items;
    items.reserve(entries.size());
    for (const auto& e : entries)
        items.push_back(SortableSibling{
            .source      = ArchiveSource{.archive_path = archive_path, .entry_name = e.name},
            .size        = e.size,
            .mtime_ticks = e.mtime,
        });
    sort_siblings(items, sort, descending);
    return extract_sources(std::move(items));
}

}  // namespace

bool natural_less(std::string_view a, std::string_view b) {
    std::size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[j]);
        if (std::isdigit(ca) && std::isdigit(cb)) {
            std::size_t si = i, sj = j;
            while (i < a.size() && std::isdigit(static_cast<unsigned char>(a[i])))
                ++i;
            while (j < b.size() && std::isdigit(static_cast<unsigned char>(b[j])))
                ++j;
            const auto run_a = a.substr(si, i - si);
            const auto run_b = b.substr(sj, j - sj);
            long long num_a = 0, num_b = 0;
            const auto [pa, ea] = std::from_chars(run_a.data(), run_a.data() + run_a.size(), num_a);
            const auto [pb, eb] = std::from_chars(run_b.data(), run_b.data() + run_b.size(), num_b);
            if (ea != std::errc{} || eb != std::errc{}) {
                if (run_a != run_b)
                    return run_a < run_b;
                continue;
            }
            if (num_a != num_b)
                return num_a < num_b;
            continue;
        }
        if (ca != cb)
            return ca < cb;
        ++i;
        ++j;
    }
    return a.size() < b.size();
}

std::optional<DirectoryModel> DirectoryModel::open(const std::filesystem::path& path, SortMode sort,
    bool descending, bool include_videos, bool include_art) {
    DirectoryModel model;
    namespace fs = std::filesystem;

    for (fs::path probe = path;; probe = probe.parent_path()) {
        if (archive::is_archive_path(probe) && fs::exists(probe) && !fs::is_directory(probe)) {
            model.m_root       = probe;
            const auto entries = archive::list_image_entries(probe, include_art);
            model.m_siblings   = sorted_archive_siblings(probe, entries, sort, descending);
            const auto wanted  = path.lexically_relative(probe).generic_string();
            auto it            = std::ranges::find_if(
                model.m_siblings, [&](const ImageSource& s) { return display_name(s) == wanted || wanted.empty(); });
            model.m_index        = it != model.m_siblings.end() ? static_cast<std::size_t>(it - model.m_siblings.begin()) : 0;
            model.m_target_found = it != model.m_siblings.end() || wanted.empty() || wanted == ".";
            if (model.m_siblings.empty())
                butil::log.warn("No image entries found in archive '{}'", probe.string());
            return model;
        }
        const fs::path parent = probe.parent_path();
        if (parent.empty() || parent == probe)
            break;
    }

    std::error_code status_ec;
    const fs::file_status st = fs::status(path, status_ec);
    const bool target_is_dir = fs::is_directory(st);
    if (target_is_dir) {
        model.m_root         = path;
        model.m_siblings     = list_folder_images(path, sort, descending, include_videos, include_art);
        model.m_index        = 0;
        model.m_target_found = true;
    } else if (fs::exists(st)) {
        const auto folder = path.parent_path().empty() ? fs::path(".") : path.parent_path();
        model.m_root      = folder;
        model.m_siblings  = list_folder_images(folder, sort, descending, include_videos, include_art);
        const fs::path want_name = path.filename();
        auto it = std::ranges::find_if(model.m_siblings, [&](const ImageSource& s) {
            return std::holds_alternative<FileSource>(s) && std::get<FileSource>(s).path.filename() == want_name;
        });
#if defined(_WIN32)
        if (it == model.m_siblings.end()) {
            it = std::ranges::find_if(model.m_siblings, [&](const ImageSource& s) {
                return std::holds_alternative<FileSource>(s)
                    && _wcsicmp(std::get<FileSource>(s).path.filename().c_str(), want_name.c_str()) == 0;
            });
        }
#endif
        model.m_index        = it != model.m_siblings.end() ? static_cast<std::size_t>(it - model.m_siblings.begin()) : 0;
        model.m_target_found = it != model.m_siblings.end();
    } else {
        butil::log.error("Path does not exist: '{}'", path.string());
        return std::nullopt;
    }
    if (model.m_siblings.empty())
        butil::log.warn("No images found alongside '{}'", path.string());
    return model;
}

const ImageSource& DirectoryModel::next() {
    if (m_siblings.empty())
        return current();
    m_index = (m_index + 1) % m_siblings.size();
    return current();
}

const ImageSource& DirectoryModel::prev() {
    if (m_siblings.empty())
        return current();
    m_index = (m_index == 0 ? m_siblings.size() : m_index) - 1;
    return current();
}

void DirectoryModel::jump_to(std::size_t index) {
    if (index < m_siblings.size())
        m_index = index;
}

void DirectoryModel::resort(SortMode mode, bool descending, bool include_art) {
    if (m_siblings.empty())
        return;
    const auto current_key = source_key(current());
    if (is_archive_entry(m_siblings.front())) {
        const auto& archive_path = std::get<ArchiveSource>(m_siblings.front()).archive_path;
        m_siblings =
            sorted_archive_siblings(archive_path, archive::list_image_entries(archive_path, include_art), mode, descending);
    } else {
        std::vector<SortableSibling> items;
        items.reserve(m_siblings.size());
        for (auto& s : m_siblings) {
            const auto& path = std::get<FileSource>(s).path;
            std::error_code sec, mec;
            const auto size  = std::filesystem::file_size(path, sec);
            const auto mtime = std::filesystem::last_write_time(path, mec);
            items.push_back(SortableSibling{
                .source      = std::move(s),
                .size        = sec ? 0 : size,
                .mtime_ticks = mec ? 0 : mtime.time_since_epoch().count(),
            });
        }
        sort_siblings(items, mode, descending);
        m_siblings = extract_sources(std::move(items));
    }
    auto it = std::ranges::find_if(m_siblings, [&](const ImageSource& s) { return source_key(s) == current_key; });
    m_index = it != m_siblings.end() ? static_cast<std::size_t>(it - m_siblings.begin()) : 0;
}

void DirectoryModel::append_siblings(std::vector<ImageSource>&& extra) {
    if (extra.empty())
        return;
    m_siblings.reserve(m_siblings.size() + extra.size());
    for (auto& s : extra)
        m_siblings.push_back(std::move(s));
}

bool DirectoryModel::delete_current() {
    if (m_siblings.empty() || is_archive_entry(current()))
        return false;
    const auto& path = std::get<FileSource>(current()).path;
    std::error_code ec;
    std::filesystem::remove(path, ec);
    if (ec) {
        butil::log.error("Failed to delete '{}': {}", path.string(), ec.message());
        return false;
    }
    m_siblings.erase(m_siblings.begin() + static_cast<long>(m_index));
    if (m_index >= m_siblings.size() && !m_siblings.empty())
        m_index = m_siblings.size() - 1;
    return true;
}

void DirectoryModel::remove_current_sibling() {
    if (m_siblings.empty())
        return;
    m_siblings.erase(m_siblings.begin() + static_cast<long>(m_index));
    if (m_index >= m_siblings.size() && !m_siblings.empty())
        m_index = m_siblings.size() - 1;
}

}  // namespace biv
