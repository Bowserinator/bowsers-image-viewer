#include "directory_model.hpp"

#include "butil/log.hpp"
#include "butil/str.hpp"
#include "butil/util.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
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
    #include <windows.h>
    #include <cwchar>
#endif

#include "archive_source.hpp"
#include "config.hpp"

namespace biv {

namespace {

bool has_listed_extension_sv(std::string_view name, bool include_videos) {
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos || dot == 0 || name.size() - dot > 8)
        return false;
    const auto ext = butil::lower(name.substr(dot));
    return include_videos ? butil::contains(kALL_EXTENSIONS, ext) : butil::contains(kIMAGE_EXTENSIONS, ext);
}

#if defined(_WIN32)
bool has_listed_extension_w(std::wstring_view name, bool include_videos) {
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
    const std::string_view ext(buf, n);
    return include_videos ? butil::contains(kALL_EXTENSIONS, ext) : butil::contains(kIMAGE_EXTENSIONS, ext);
}
#endif

// A sibling paired with what sort_siblings() needs to order it by Size/MTime.
// mtime_ticks is a raw clock tick count, not a calendar time: it is only
// ever compared against other ticks from the same clock within one sort
// call, never persisted or shown to the user, so no epoch conversion is
// needed.
struct SortableSibling {
    ImageSource source;
    std::uintmax_t size      = 0;
    std::int64_t mtime_ticks = 0;
};

// Primary key per `mode`; ties (and Name mode itself) fall back to
// natural_less on the display name, so the result is always fully
// deterministic regardless of mode. Always sorted ascending first, then
// reversed as a whole when `descending` is set -- including the name
// tie-break -- so descending is a mirror image of ascending rather than
// leaving ties in their original (name-ascending) order.
void sort_siblings(std::vector<SortableSibling>& items, SortMode mode, bool descending) {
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
    const std::filesystem::path& folder, SortMode sort, bool descending, bool include_videos) {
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
            if (!has_listed_extension_w(fn, include_videos))
                continue;

            std::filesystem::path full = folder / fn;
            std::uintmax_t size        = 0;
            std::int64_t mtime_ticks   = 0;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                std::error_code ec;
                if (!std::filesystem::is_regular_file(full, ec))
                    continue;
                if (sort == SortMode::Size) {
                    const auto s = std::filesystem::file_size(full, ec);
                    size         = ec ? 0 : s;
                } else if (sort == SortMode::MTime) {
                    FILETIME ft = fd.ftLastWriteTime;
                    HANDLE fh   = CreateFileW(full.c_str(), FILE_READ_ATTRIBUTES,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
                    if (fh != INVALID_HANDLE_VALUE) {
                        BY_HANDLE_FILE_INFORMATION info{};
                        if (GetFileInformationByHandle(fh, &info))
                            ft = info.ftLastWriteTime;
                        CloseHandle(fh);
                    }
                    mtime_ticks = static_cast<std::int64_t>(
                        (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
                }
            } else {
                if (sort == SortMode::Size)
                    size = (static_cast<std::uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                else if (sort == SortMode::MTime)
                    mtime_ticks = static_cast<std::int64_t>(
                        (static_cast<std::uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                        fd.ftLastWriteTime.dwLowDateTime);
            }
            items.push_back(SortableSibling{
                .source      = FileSource{std::move(full)},
                .size        = size,
                .mtime_ticks = mtime_ticks,
            });
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
#else
    std::error_code ec;
    for (auto& entry : std::filesystem::directory_iterator(
             folder, std::filesystem::directory_options::skip_permission_denied, ec)) {
        if (!has_listed_extension_sv(entry.path().filename().native(), include_videos))
            continue;
        std::error_code rc;
        if (!entry.is_regular_file(rc))
            continue;
        std::uintmax_t size      = 0;
        std::int64_t mtime_ticks = 0;
        if (sort == SortMode::Size) {
            std::error_code sec;
            const auto v = entry.file_size(sec);
            size         = sec ? 0 : v;
        } else if (sort == SortMode::MTime) {
            std::error_code mec;
            const auto v = entry.last_write_time(mec);
            mtime_ticks  = mec ? 0 : v.time_since_epoch().count();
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

// Sorts a freshly-listed archive's entries per `sort` and converts them to
// ArchiveSource siblings.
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

// Splits a name into alternating alpha/digit runs and compares digit runs
// numerically, so "file2.png" sorts before "file10.png".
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

            // butil::str only specializes str_converter for int/double/bool/
            // string(_view); digit runs here can exceed int range in theory,
            // so parse with std::from_chars directly rather than butil::str_to.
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

std::optional<DirectoryModel> DirectoryModel::open(
    const std::filesystem::path& path, SortMode sort, bool descending, bool include_videos) {
    DirectoryModel model;
    namespace fs = std::filesystem;

    // "archive.zip/entry.png" style path: split at the archive extension.
    // NOTE: don't rely on has_parent_path() to terminate this loop -- on
    // some libstdc++ versions parent_path() of the root ("/") returns "/"
    // itself while has_parent_path() still reports true, which spins
    // forever. Detect the fixed point explicitly instead.
    for (fs::path probe = path;; probe = probe.parent_path()) {
        if (archive::is_archive_path(probe) && fs::exists(probe) && !fs::is_directory(probe)) {
            model.m_root       = probe;
            const auto entries = archive::list_image_entries(probe);
            model.m_siblings   = sorted_archive_siblings(probe, entries, sort, descending);

            const auto wanted = path.lexically_relative(probe).generic_string();
            auto it           = std::ranges::find_if(
                model.m_siblings, [&](const ImageSource& s) { return display_name(s) == wanted || wanted.empty(); });
            model.m_index = it != model.m_siblings.end() ? static_cast<std::size_t>(it - model.m_siblings.begin()) : 0;
            // lexically_relative() yields "." (or "" on failure) when the
            // archive itself was opened rather than an entry inside it: the
            // first entry is then the intended target, not a failed lookup.
            model.m_target_found =
                it != model.m_siblings.end() || wanted.empty() || wanted == ".";

            if (model.m_siblings.empty())
                butil::log.warn("No image entries found in archive '{}'", probe.string());
            return model;
        }

        const fs::path parent = probe.parent_path();
        if (parent.empty() || parent == probe)
            break;  // reached the filesystem root
    }

    std::error_code status_ec;
    const fs::file_status st = fs::status(path, status_ec);
    const bool target_is_dir = fs::is_directory(st);
    if (target_is_dir) {
        model.m_root     = path;
        model.m_siblings = list_folder_images(path, sort, descending, include_videos);
        model.m_index        = 0;
        model.m_target_found = true;
    } else if (fs::exists(st)) {
        const auto folder = path.parent_path().empty() ? fs::path(".") : path.parent_path();
        model.m_root      = folder;
        model.m_siblings  = list_folder_images(folder, sort, descending, include_videos);

        const fs::path want_name = path.filename();
        auto it = std::ranges::find_if(model.m_siblings, [&](const ImageSource& s) {
            return std::holds_alternative<FileSource>(s) && std::get<FileSource>(s).path.filename() == want_name;
        });
#if defined(_WIN32)
        if (it == model.m_siblings.end()) {
            it = std::ranges::find_if(model.m_siblings, [&](const ImageSource& s) {
                return std::holds_alternative<FileSource>(s) &&
                       _wcsicmp(std::get<FileSource>(s).path.filename().c_str(), want_name.c_str()) == 0;
            });
        }
#endif
        model.m_index        = it != model.m_siblings.end() ? static_cast<std::size_t>(it - model.m_siblings.begin()) : 0;
        model.m_target_found = it != model.m_siblings.end();
    } else {
        butil::log.error("Path does not exist: '{}'", path.string());
        return std::nullopt;
    }

    if (model.m_siblings.empty()) {
        butil::log.warn("No images found alongside '{}'", path.string());
        return model;
    }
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

void DirectoryModel::resort(SortMode mode, bool descending) {
    if (m_siblings.empty())
        return;

    // Identity (not index) of the currently-shown image, so it can be
    // relocated afterward regardless of where the new order puts it.
    const auto current_key = source_key(current());

    if (is_archive_entry(m_siblings.front())) {
        // No per-entry size/mtime is cached on ArchiveSource itself, so this
        // re-lists the archive once (the list_image_entries() call itself,
        // same as open() already pays on first opening it).
        const auto& archive_path = std::get<ArchiveSource>(m_siblings.front()).archive_path;
        m_siblings =
            sorted_archive_siblings(archive_path, archive::list_image_entries(archive_path), mode, descending);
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

bool DirectoryModel::delete_current() {
    if (m_siblings.empty() || is_archive_entry(current()))
        return false;  // archives are read-only in this viewer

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

}  // namespace biv