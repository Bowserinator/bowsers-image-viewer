#include "platform/trash.hpp"

#include <system_error>

#if defined(_WIN32)

    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0601
        #undef _WIN32_WINNT
        #define _WIN32_WINNT 0x0601
    #endif
    #if !defined(_WIN32_IE) || _WIN32_IE < 0x0700
        #undef _WIN32_IE
        #define _WIN32_IE 0x0700
    #endif
    #include <windows.h>
    #include <atomic>
    #include <cstring>
    #include <iterator>
    #include <new>
    #include <knownfolders.h>
    #include <shellapi.h>
    #include <shlobj.h>
    #include <shlwapi.h>
    #include <shobjidl.h>

namespace {

// FMTID_Displaced / PID_DISPLACED_FROM: the folder the item was deleted from.
constexpr PROPERTYKEY kPkeyRecycleBinDeletedFrom = {
    {0x9b174b33, 0x40ff, 0x11d2, {0xa2, 0x7e, 0x00, 0xc0, 0x4f, 0xc3, 0x08, 0x71}}, 2};

std::wstring variant_to_wstring(const VARIANT& value) {
    // GetDetailsEx returns strings as either VT_BSTR or VT_LPWSTR. Both store
    // the pointer in the same union slot as bstrVal.
    if ((value.vt == VT_BSTR || value.vt == VT_LPWSTR) && value.bstrVal)
        return value.bstrVal;
    return {};
}

std::wstring normalize_for_compare(const std::filesystem::path& path) {
    std::wstring text = path.lexically_normal().wstring();
    // Strip the extended-length prefix so shell-provided and stored paths can
    // be compared regardless of which form each uses.
    if (text.rfind(L"\\\\?\\UNC\\", 0) == 0)
        text = L"\\\\" + text.substr(8);
    else if (text.rfind(L"\\\\?\\", 0) == 0)
        text = text.substr(4);
    // The shell reports "Deleted From" folders with a trailing separator while
    // our stored paths do not, so strip trailing separators before comparing.
    while (text.size() > 1 && (text.back() == L'\\' || text.back() == L'/')) {
        const bool drive_root =
            text.size() == 3 && text[1] == L':' && (text[2] == L'\\' || text[2] == L'/');
        if (drive_root)
            break;
        text.pop_back();
    }
    return text;
}

bool same_path(const std::filesystem::path& a, const std::filesystem::path& b) {
    const auto na = normalize_for_compare(a);
    const auto nb = normalize_for_compare(b);
    return _wcsicmp(na.c_str(), nb.c_str()) == 0;
}

// Returns the canonical verb for a menu item. Some shell handlers only
// implement the Unicode form (GCS_VERBW), so try that first.
bool command_verb(IContextMenu* menu, UINT offset, std::wstring* verb) {
    wchar_t wide[128]{};
    if (SUCCEEDED(menu->GetCommandString(offset, GCS_VERBW, nullptr, reinterpret_cast<LPSTR>(wide),
            static_cast<UINT>(std::size(wide))))) {
        *verb = wide;
        return true;
    }
    char ansi[128]{};
    if (SUCCEEDED(menu->GetCommandString(
            offset, GCS_VERBA, nullptr, ansi, static_cast<UINT>(sizeof(ansi))))) {
        // Canonical verbs are ASCII, so a byte-wise widening is sufficient.
        verb->assign(ansi, ansi + std::strlen(ansi));
        return true;
    }
    return false;
}

// Finds the recycle-bin item for `original` and invokes its canonical
// "undelete" shell verb. The shell owns the recycle-bin storage format, so
// this is more robust than poking at $Recycle.Bin directly.
bool restore_recycle_bin_item(const std::filesystem::path& original, std::string* error) {
    const HRESULT ole = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool uninit = SUCCEEDED(ole);

    bool restored             = false;
    PWSTR bin_path            = nullptr;
    PIDLIST_ABSOLUTE bin_pidl = nullptr;
    IShellFolder* desktop     = nullptr;
    IShellFolder* bin         = nullptr;
    IEnumIDList* items        = nullptr;

    auto fail = [&](const char* message) {
        if (error)
            *error = message;
    };

    do {
        if (FAILED(SHGetKnownFolderPath(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, &bin_path))) {
            fail("Could not locate the Recycle Bin");
            break;
        }
        if (FAILED(SHParseDisplayName(bin_path, nullptr, &bin_pidl, 0, nullptr))) {
            fail("Could not open the Recycle Bin");
            break;
        }
        if (FAILED(SHGetDesktopFolder(&desktop))) {
            fail("Could not open the shell namespace");
            break;
        }
        if (FAILED(desktop->BindToObject(bin_pidl, nullptr, IID_IShellFolder, reinterpret_cast<void**>(&bin)))) {
            fail("Could not open the Recycle Bin");
            break;
        }
        if (FAILED(bin->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &items))) {
            fail("Could not enumerate the Recycle Bin");
            break;
        }

        const std::wstring wanted_name         = original.filename().wstring();
        const std::filesystem::path wanted_dir = original.parent_path();

        LPITEMIDLIST child = nullptr;
        while (!restored && items->Next(1, &child, nullptr) == S_OK) {
            std::wstring display_name;
            std::wstring folder_name;
            STRRET strret{};
            if (SUCCEEDED(bin->GetDisplayNameOf(child, SHGDN_NORMAL, &strret))) {
                wchar_t buffer[MAX_PATH]{};
                if (SUCCEEDED(StrRetToBufW(&strret, child, buffer, MAX_PATH)))
                    display_name = buffer;
            }
            if (SUCCEEDED(bin->GetDisplayNameOf(child, SHGDN_INFOLDER, &strret))) {
                wchar_t buffer[MAX_PATH]{};
                if (SUCCEEDED(StrRetToBufW(&strret, child, buffer, MAX_PATH)))
                    folder_name = buffer;
            }

            IShellFolder2* folder2 = nullptr;
            std::wstring deleted_from;
            if (SUCCEEDED(bin->QueryInterface(IID_IShellFolder2, reinterpret_cast<void**>(&folder2))) && folder2) {
                VARIANT value;
                VariantInit(&value);
                if (SUCCEEDED(folder2->GetDetailsEx(child, &kPkeyRecycleBinDeletedFrom, &value)))
                    deleted_from = variant_to_wstring(value);
                VariantClear(&value);
                folder2->Release();
            }

            const std::filesystem::path deleted_from_path(deleted_from);
            const bool location_matches = deleted_from.empty() || same_path(deleted_from_path, wanted_dir) ||
                                          same_path(deleted_from_path, original);
            const std::filesystem::path display_path(display_name);
            const bool name_matches = !wanted_name.empty() &&
                                      (_wcsicmp(display_name.c_str(), wanted_name.c_str()) == 0 ||
                                          _wcsicmp(folder_name.c_str(), wanted_name.c_str()) == 0 ||
                                          same_path(display_path, original));
            if (name_matches && location_matches) {
                IContextMenu* menu          = nullptr;
                PCUITEMID_CHILD child_const = child;
                if (SUCCEEDED(bin->GetUIObjectOf(
                        nullptr, 1, &child_const, IID_IContextMenu, nullptr, reinterpret_cast<void**>(&menu))) &&
                    menu) {
                    HMENU popup = CreatePopupMenu();
                    if (popup) {
                        constexpr UINT kFirst = 1;
                        constexpr UINT kLast  = 0x7fff;
                        if (SUCCEEDED(menu->QueryContextMenu(popup, 0, kFirst, kLast, CMF_NORMAL))) {
                            const int count = GetMenuItemCount(popup);
                            for (int i = 0; i < count; ++i) {
                                const UINT id = GetMenuItemID(popup, i);
                                if (id < kFirst || id > kLast)
                                    continue;
                                const UINT offset = id - kFirst;
                                std::wstring verb;
                                if (command_verb(menu, offset, &verb) &&
                                    (_wcsicmp(verb.c_str(), L"undelete") == 0 ||
                                        _wcsicmp(verb.c_str(), L"restore") == 0)) {
                                    CMINVOKECOMMANDINFOEX info{};
                                    info.cbSize  = sizeof(info);
                                    info.fMask   = CMIC_MASK_UNICODE | CMIC_MASK_FLAG_NO_UI;
                                    info.lpVerb  = MAKEINTRESOURCEA(offset);
                                    info.lpVerbW = MAKEINTRESOURCEW(offset);
                                    info.nShow   = SW_SHOWNORMAL;
                                    restored =
                                        SUCCEEDED(menu->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&info)));
                                    break;
                                }
                            }
                        }
                        DestroyMenu(popup);
                    }
                    menu->Release();
                }
            }

            CoTaskMemFree(child);
            child = nullptr;
        }
        if (!restored)
            fail("Could not restore the file from the Recycle Bin");
    } while (false);

    if (items)
        items->Release();
    if (bin)
        bin->Release();
    if (desktop)
        desktop->Release();
    if (bin_pidl)
        CoTaskMemFree(bin_pidl);
    if (bin_path)
        CoTaskMemFree(bin_path);
    if (uninit)
        CoUninitialize();
    return restored;
}

}  // namespace

namespace biv::platform {

// Records the recycle-bin path ($R...) that the shell creates for a deleted
// item. `IFileOperationProgressSink::PostDeleteItem` is the only reliable way
// to learn that path; it cannot be derived from the original path because the
// shell generates the $R name.
class RecycleDeleteSink final : public IFileOperationProgressSink {
public:
    explicit RecycleDeleteSink(std::filesystem::path expected) : m_expected(std::move(expected)) {}

    std::wstring trashed_path;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (!object)
            return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IFileOperationProgressSink) {
            *object = static_cast<IFileOperationProgressSink*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG refs = --m_ref;
        if (refs == 0)
            delete this;
        return refs;
    }

    HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(
        DWORD, IShellItem* item, HRESULT result, IShellItem* created) override {
        if (FAILED(result) || !item || !created)
            return S_OK;
        PWSTR original = nullptr;
        PWSTR recycled = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &original)) && original &&
            same_path(std::filesystem::path(original), m_expected) &&
            SUCCEEDED(created->GetDisplayName(SIGDN_FILESYSPATH, &recycled)) && recycled) {
            trashed_path = recycled;
        }
        if (original)
            CoTaskMemFree(original);
        if (recycled)
            CoTaskMemFree(recycled);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostNewItem(
        DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }

private:
    std::atomic<ULONG> m_ref{1};
    std::filesystem::path m_expected;
};

void delete_recycle_bin_metadata(const std::filesystem::path& trashed_path) {
    std::wstring name = trashed_path.filename().wstring();
    if (name.size() < 2 || name[0] != L'$' || (name[1] != L'R' && name[1] != L'r'))
        return;
    name[1] = L'I';
    const std::filesystem::path info_path = trashed_path.parent_path() / name;
    SetFileAttributesW(info_path.c_str(), FILE_ATTRIBUTE_NORMAL);
    DeleteFileW(info_path.c_str());
}

std::optional<TrashedFile> trash_file(const std::filesystem::path& path, std::string* error) {
    std::error_code ec;
    auto absolute = std::filesystem::absolute(path, ec);
    if (ec)
        absolute = path;
    absolute = absolute.lexically_normal();

    const HRESULT ole = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool uninit = SUCCEEDED(ole);

    IFileOperation* operation = nullptr;
    IShellItem* item            = nullptr;
    RecycleDeleteSink* sink     = nullptr;
    DWORD cookie                = 0;
    bool deleted                = false;
    std::wstring recycled_path;

    auto fail = [&](const char* message) {
        if (error)
            *error = message;
    };

    do {
        if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_IFileOperation,
                reinterpret_cast<void**>(&operation))) ||
            !operation) {
            fail("Could not create the shell file operation");
            break;
        }
        operation->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI);
        if (FAILED(SHCreateItemFromParsingName(
                absolute.c_str(), nullptr, IID_IShellItem, reinterpret_cast<void**>(&item))) ||
            !item) {
            fail("Could not open the file");
            break;
        }
        if (FAILED(operation->DeleteItem(item, nullptr))) {
            fail("Could not move the file to the Recycle Bin");
            break;
        }
        sink = new (std::nothrow) RecycleDeleteSink(absolute);
        if (!sink) {
            fail("Could not move the file to the Recycle Bin");
            break;
        }
        if (FAILED(operation->Advise(sink, &cookie))) {
            fail("Could not move the file to the Recycle Bin");
            break;
        }
        if (FAILED(operation->PerformOperations())) {
            fail("Could not move the file to the Recycle Bin");
            break;
        }
        BOOL aborted = FALSE;
        operation->GetAnyOperationsAborted(&aborted);
        if (aborted) {
            fail("Could not move the file to the Recycle Bin");
            break;
        }
        deleted       = true;
        recycled_path = sink->trashed_path;
    } while (false);

    if (operation && cookie)
        operation->Unadvise(cookie);
    if (sink)
        sink->Release();
    if (item)
        item->Release();
    if (operation)
        operation->Release();
    if (uninit)
        CoUninitialize();

    if (!deleted)
        return std::nullopt;

    TrashedFile trashed;
    trashed.original_path = absolute;
    if (!recycled_path.empty())
        trashed.trashed_path = recycled_path;
    return trashed;
}

bool restore_trashed_file(const TrashedFile& file, std::string* error) {
    std::error_code ec;
    if (std::filesystem::exists(file.original_path, ec)) {
        if (error)
            *error = "A file already exists at the original location";
        return false;
    }

    if (!file.trashed_path.empty() && std::filesystem::exists(file.trashed_path, ec)) {
        std::filesystem::create_directories(file.original_path.parent_path(), ec);
        if (ec) {
            if (error)
                *error = "Could not recreate the original folder";
            return false;
        }

        const bool is_directory = std::filesystem::is_directory(file.trashed_path, ec);
        bool restored           = false;
        if (is_directory) {
            restored =
                MoveFileExW(file.trashed_path.c_str(), file.original_path.c_str(), MOVEFILE_COPY_ALLOWED) != 0;
        } else {
            // Undelete files by hard-linking the recycle-bin $R file back to the
            // original path and then dropping the $R link, as Explorer does.
            if (CreateHardLinkW(file.original_path.c_str(), file.trashed_path.c_str(), nullptr)) {
                if (!DeleteFileW(file.trashed_path.c_str())) {
                    // A recycled read-only file cannot be removed; the link and
                    // the $R file share attributes, so clearing it is safe.
                    const DWORD attributes = GetFileAttributesW(file.trashed_path.c_str());
                    if (attributes != INVALID_FILE_ATTRIBUTES) {
                        SetFileAttributesW(file.trashed_path.c_str(), attributes & ~FILE_ATTRIBUTE_READONLY);
                        DeleteFileW(file.trashed_path.c_str());
                    }
                }
                restored = !std::filesystem::exists(file.trashed_path, ec);
                if (!restored)
                    DeleteFileW(file.original_path.c_str());
            }
            if (!restored) {
                restored =
                    MoveFileExW(file.trashed_path.c_str(), file.original_path.c_str(), MOVEFILE_COPY_ALLOWED) != 0;
            }
        }

        if (restored) {
            delete_recycle_bin_metadata(file.trashed_path);
            return true;
        }
        if (error)
            *error = "Could not restore the file";
        return false;
    }

    return restore_recycle_bin_item(file.original_path, error);
}

}  // namespace biv::platform

#else

    #include <cstdlib>
    #include <ctime>
    #include <fstream>
    #include <string_view>
    #include <sys/stat.h>
    #include <unistd.h>

namespace {

namespace fs = std::filesystem;

std::string percent_encode(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size());
    for (const unsigned char c : text) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                                c == '-' || c == '.' || c == '_' || c == '~' || c == '/';
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0f]);
        }
    }
    return out;
}

bool private_directory(const fs::path& dir) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        return false;
    fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace, ec);
    return !ec;
}

fs::path find_mount_topdir(const fs::path& file) {
    struct stat file_stat{};
    if (::stat(file.c_str(), &file_stat) != 0)
        return {};

    fs::path current = file.parent_path();
    if (current.empty())
        current = fs::path(".");
    std::error_code ec;
    current = fs::absolute(current, ec).lexically_normal();
    if (ec)
        return {};

    while (true) {
        const fs::path parent = current.parent_path();
        if (parent.empty() || parent == current)
            break;
        struct stat parent_stat{};
        if (::stat(parent.c_str(), &parent_stat) != 0 || parent_stat.st_dev != file_stat.st_dev)
            break;
        current = parent;
    }
    return current;
}

fs::path home_trash_dir() {
    const char* xdg = std::getenv("XDG_DATA_HOME");
    if (xdg && *xdg)
        return fs::path(xdg) / "Trash";
    if (const char* home = std::getenv("HOME"); home && *home)
        return fs::path(home) / ".local" / "share" / "Trash";
    return {};
}

fs::path trash_dir_for(const fs::path& file) {
    const fs::path home_trash = home_trash_dir();
    struct stat file_stat{};
    struct stat home_stat{};
    const fs::path home  = std::getenv("HOME") ? fs::path(std::getenv("HOME")) : fs::path();
    const bool have_file = ::stat(file.c_str(), &file_stat) == 0;
    const bool have_home = !home.empty() && ::stat(home.c_str(), &home_stat) == 0;

    if (have_file && have_home && file_stat.st_dev == home_stat.st_dev && !home_trash.empty())
        return home_trash;

    const fs::path topdir = find_mount_topdir(file);
    if (!topdir.empty()) {
        const fs::path shared = topdir / ".Trash";
        struct stat shared_stat{};
        if (::lstat(shared.c_str(), &shared_stat) == 0 && S_ISDIR(shared_stat.st_mode) &&
            (shared_stat.st_mode & S_ISVTX)) {
            return shared / std::to_string(static_cast<long long>(::getuid()));
        }
        return topdir / (".Trash-" + std::to_string(static_cast<long long>(::getuid())));
    }

    return home_trash;
}

std::string current_timestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    char buffer[32]{};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S", &local);
    return buffer;
}

void set_error(std::string* error, const std::string& message) {
    if (error)
        *error = message;
}

}  // namespace

namespace biv::platform {

std::optional<TrashedFile> trash_file(const std::filesystem::path& path, std::string* error) {
    std::error_code ec;
    fs::path absolute = fs::absolute(path, ec);
    if (ec)
        absolute = path;
    absolute = absolute.lexically_normal();

    const fs::path trash_dir = trash_dir_for(absolute);
    if (trash_dir.empty()) {
        set_error(error, "Could not locate the trash folder");
        return std::nullopt;
    }

    const fs::path files_dir = trash_dir / "files";
    const fs::path info_dir  = trash_dir / "info";
    if (!private_directory(files_dir) || !private_directory(info_dir)) {
        set_error(error, "Could not create the trash folder");
        return std::nullopt;
    }

    const std::string base_name =
        absolute.filename().string().empty() ? std::string("file") : absolute.filename().string();
    fs::path trashed = files_dir / base_name;
    for (int n = 1; fs::exists(trashed) || fs::exists(info_dir / (trashed.filename().string() + ".trashinfo")); ++n)
        trashed = files_dir / (base_name + "." + std::to_string(n));

    const fs::path info_path = info_dir / (trashed.filename().string() + ".trashinfo");
    const fs::path temp_info = info_path.string() + ".tmp";

    {
        std::ofstream out(temp_info, std::ios::binary | std::ios::trunc);
        if (!out) {
            set_error(error, "Could not write the trash metadata");
            return std::nullopt;
        }
        out << "[Trash Info]\n";
        out << "Path=" << percent_encode(absolute.generic_string()) << "\n";
        out << "DeletionDate=" << current_timestamp() << "\n";
        out.close();
        if (!out) {
            fs::remove(temp_info, ec);
            set_error(error, "Could not write the trash metadata");
            return std::nullopt;
        }
    }

    if (fs::rename(temp_info, info_path, ec); ec) {
        fs::remove(temp_info, ec);
        set_error(error, "Could not write the trash metadata");
        return std::nullopt;
    }

    bool moved = false;
    fs::rename(absolute, trashed, ec);
    if (!ec) {
        moved = true;
    } else {
        // Different filesystem (or a rename limitation): copy, then delete.
        std::error_code copy_ec;
        fs::copy(absolute, trashed, fs::copy_options::recursive | fs::copy_options::copy_symlinks, copy_ec);
        if (!copy_ec) {
            std::error_code remove_ec;
            fs::remove_all(absolute, remove_ec);
            if (!remove_ec)
                moved = true;
            else
                fs::remove_all(trashed, remove_ec);
        }
    }

    if (!moved) {
        fs::remove(info_path, ec);
        set_error(error, "Could not move the file to the trash");
        return std::nullopt;
    }

    TrashedFile result;
    result.original_path = absolute;
    result.trashed_path  = trashed;
    result.info_path     = info_path;
    return result;
}

bool restore_trashed_file(const TrashedFile& file, std::string* error) {
    std::error_code ec;
    if (file.trashed_path.empty() || !fs::exists(file.trashed_path)) {
        set_error(error, "The trashed file no longer exists");
        return false;
    }
    if (fs::exists(file.original_path)) {
        set_error(error, "A file already exists at the original location");
        return false;
    }

    fs::create_directories(file.original_path.parent_path(), ec);
    if (ec) {
        set_error(error, "Could not recreate the original folder");
        return false;
    }

    bool restored = false;
    fs::rename(file.trashed_path, file.original_path, ec);
    if (!ec) {
        restored = true;
    } else {
        std::error_code copy_ec;
        fs::copy(file.trashed_path,
            file.original_path,
            fs::copy_options::recursive | fs::copy_options::copy_symlinks,
            copy_ec);
        if (!copy_ec) {
            std::error_code remove_ec;
            fs::remove_all(file.trashed_path, remove_ec);
            restored = !remove_ec;
        }
    }

    if (!restored) {
        set_error(error, "Could not restore the file");
        return false;
    }

    if (!file.info_path.empty())
        fs::remove(file.info_path, ec);
    return true;
}

}  // namespace biv::platform

#endif
