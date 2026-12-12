#pragma once

// Moving files to the OS trash / recycle bin, with enough information to
// restore them for the undo action.

#include <filesystem>
#include <optional>
#include <string>

namespace biv::platform {

struct TrashedFile {
    std::filesystem::path original_path;
    // Where the data now lives. On Windows this is the recycle-bin $R path
    // captured when the item was deleted (empty only if it could not be
    // captured).
    std::filesystem::path trashed_path;
    std::filesystem::path info_path;
};

// Atomically moves `path` into the platform trash. Falls back to copy +
// delete when the file and the trash live on different filesystems.
std::optional<TrashedFile> trash_file(const std::filesystem::path& path, std::string* error = nullptr);

// Restores a file previously moved by trash_file(). Fails if the original
// path is already occupied or the trashed data no longer exists.
bool restore_trashed_file(const TrashedFile& file, std::string* error = nullptr);

}  // namespace biv::platform
