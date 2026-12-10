#include "archive_source.hpp"

#include "butil/log.hpp"
#include "butil/str.hpp"

#include <string_view>

#include "config.hpp"

#ifdef BIV_ENABLE_ARCHIVES
    #include <archive.h>
    #include <archive_entry.h>
#endif

namespace biv::archive {
namespace {

bool has_image_extension(std::string_view name, bool include_art) {
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos)
        return false;
    const auto ext = butil::lower(name.substr(dot));
    return is_supported_extension(ext, /*include_videos=*/false, include_art);
}

#ifdef BIV_ENABLE_ARCHIVES

struct ArchiveReadHandle {
    struct archive* a = nullptr;
    ArchiveReadHandle() : a(archive_read_new()) {
        archive_read_support_format_zip(a);
        archive_read_support_format_rar5(a);
        archive_read_support_format_rar(a);
    }
    ~ArchiveReadHandle() {
        if (a) {
            archive_read_close(a);
            archive_read_free(a);
        }
    }
    ArchiveReadHandle(const ArchiveReadHandle&)            = delete;
    ArchiveReadHandle& operator=(const ArchiveReadHandle&) = delete;
};

int open_archive_file(struct archive* a, const std::filesystem::path& path, std::size_t block_size) {
#if defined(_WIN32)
    return archive_read_open_filename_w(a, path.c_str(), block_size);
#else
    return archive_read_open_filename(a, path.c_str(), block_size);
#endif
}

std::optional<std::vector<std::byte>> read_named_entry(
    struct archive* a, std::string_view entry_name, std::string_view source_label) {
    struct archive_entry* entry = nullptr;
    while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
        const char* name = archive_entry_pathname(entry);
        if (!name || std::string_view(name) != entry_name) {
            archive_read_data_skip(a);
            continue;
        }
        const auto size = archive_entry_size(entry);
        if (size < 0 || static_cast<std::uintmax_t>(size) > kMAX_IMAGE_FILE_BYTES) {
            butil::log.error("Entry '{}' in '{}' claims an unreasonable size ({} bytes)", entry_name, source_label, size);
            return std::nullopt;
        }
        if (size > 0) {
            std::vector<std::byte> data(static_cast<std::size_t>(size));
            const auto got = archive_read_data(a, data.data(), data.size());
            if (got < 0 || static_cast<std::size_t>(got) != data.size()) {
                butil::log.error("Short read on '{}' in '{}'", entry_name, source_label);
                return std::nullopt;
            }
            return data;
        }
        // Size unknown (streamed ZIP entry): read in chunks up to limit.
        std::vector<std::byte> data;
        std::byte chunk[kARCHIVE_BLOCK_SIZE];
        while (true) {
            const auto got = archive_read_data(a, chunk, sizeof(chunk));
            if (got < 0)
                return std::nullopt;
            if (got == 0)
                break;
            if (data.size() + static_cast<std::size_t>(got) > kMAX_IMAGE_FILE_BYTES)
                return std::nullopt;
            data.insert(data.end(), chunk, chunk + got);
        }
        return data;
    }
    return std::nullopt;
}

#endif

}  // namespace

bool is_archive_path(const std::filesystem::path& path) {
    const auto ext = butil::lower(path.extension().string());
    return ext == ".zip" || ext == ".rar" || ext == ".cbz" || ext == ".cbr";
}

std::vector<Entry> list_image_entries(const std::filesystem::path& archive_path, bool include_art) {
    std::vector<Entry> out;
#ifndef BIV_ENABLE_ARCHIVES
    (void)archive_path;
    (void)include_art;
    butil::log.warn("Archive support disabled at build time; cannot list '{}'", archive_path.string());
    return out;
#else
    ArchiveReadHandle handle;
    if (open_archive_file(handle.a, archive_path, kARCHIVE_BLOCK_SIZE) != ARCHIVE_OK) {
        butil::log.error("Failed to open archive '{}': {}", archive_path.string(), archive_error_string(handle.a));
        return out;
    }
    struct archive_entry* entry = nullptr;
    while (archive_read_next_header(handle.a, &entry) == ARCHIVE_OK) {
        const char* name = archive_entry_pathname(entry);
        if (name && has_image_extension(name, include_art))
            out.push_back(Entry{
                .name  = name,
                .size  = static_cast<std::size_t>(archive_entry_size(entry)),
                .mtime = static_cast<std::int64_t>(archive_entry_mtime(entry)),
            });
        archive_read_data_skip(handle.a);
    }
    return out;
#endif
}

std::optional<std::vector<std::byte>> read_entry(
    const std::filesystem::path& archive_path, const std::string& entry_name) {
#ifndef BIV_ENABLE_ARCHIVES
    (void)archive_path;
    (void)entry_name;
    butil::log.warn("Archive support disabled at build time; cannot read entries");
    return std::nullopt;
#else
    ArchiveReadHandle handle;
    if (open_archive_file(handle.a, archive_path, kARCHIVE_BLOCK_SIZE) != ARCHIVE_OK) {
        butil::log.error("Failed to open archive '{}': {}", archive_path.string(), archive_error_string(handle.a));
        return std::nullopt;
    }
    return read_named_entry(handle.a, entry_name, archive_path.string());
#endif
}

std::optional<std::vector<std::byte>> read_entry_from_memory(
    std::span<const std::byte> archive_bytes, std::string_view entry_name) {
#ifndef BIV_ENABLE_ARCHIVES
    (void)archive_bytes;
    (void)entry_name;
    return std::nullopt;
#else
    if (archive_bytes.empty())
        return std::nullopt;
    ArchiveReadHandle handle;
    if (archive_read_open_memory(handle.a, archive_bytes.data(), archive_bytes.size()) != ARCHIVE_OK)
        return std::nullopt;
    return read_named_entry(handle.a, entry_name, "<memory>");
#endif
}

}  // namespace biv::archive
