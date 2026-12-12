#include "platform/windows_folder_sort.hpp"

#if defined(_WIN32)

    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
// clang-format off
#include <windows.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <propkey.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>
#include <optional>
#include <filesystem>
// clang-format on

namespace {

constexpr DWORD kMaxDepth            = 64;    
constexpr DWORD kMaxChildrenPerLevel = 4096;  

std::optional<DWORD> read_dword(HKEY key, const wchar_t* name) {
    DWORD value = 0, size = sizeof(value), type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size) != ERROR_SUCCESS ||
        type != REG_DWORD)
        return std::nullopt;
    return value;
}

bool build_single_item_idlist(const std::vector<BYTE>& raw, DWORD raw_size, std::vector<BYTE>& out) {
    if (raw_size < sizeof(USHORT))
        return false;
    USHORT cb = 0;
    std::memcpy(&cb, raw.data(), sizeof(USHORT));
    if (cb < sizeof(USHORT) || cb > raw_size)
        return false;
    out.resize(raw_size + sizeof(USHORT));
    std::memcpy(out.data(), raw.data(), raw_size);
    std::memset(out.data() + raw_size, 0, sizeof(USHORT));
    return true;
}

bool read_binary_value_into(HKEY key, const wchar_t* value_name, std::vector<BYTE>& buffer, DWORD& out_size) {
    if (buffer.empty())
        buffer.resize(256);
    DWORD type = 0;
    DWORD data_size = static_cast<DWORD>(buffer.size());
    LSTATUS rc = RegQueryValueExW(key, value_name, nullptr, &type, buffer.data(), &data_size);
    if (rc == ERROR_MORE_DATA && data_size > 0) {
        buffer.resize(data_size);
        rc = RegQueryValueExW(key, value_name, nullptr, &type, buffer.data(), &data_size);
    }
    if (rc != ERROR_SUCCESS || type != REG_BINARY || data_size == 0)
        return false;
    out_size = data_size;
    return true;
}

bool get_pidl_name(IShellFolder* folder, LPCITEMIDLIST pidl, DWORD flags, wchar_t* buf, UINT cap) {
    if (!folder || !pidl)
        return false;
    STRRET sr{};
    return SUCCEEDED(folder->GetDisplayNameOf(pidl, flags, &sr)) &&
           SUCCEEDED(StrRetToBufW(&sr, pidl, buf, cap));
}

struct TargetNames {
    IShellFolder* folder = nullptr;
    IShellFolder* desktop = nullptr;
    LPCITEMIDLIST pidl = nullptr;
    bool parsing_checked = false;
    bool has_parsing = false;
    wchar_t parsing[MAX_PATH] = {};
    bool display_checked = false;
    bool has_display = false;
    wchar_t display[MAX_PATH] = {};

    const wchar_t* get_parsing() {
        if (!parsing_checked) {
            parsing_checked = true;
            has_parsing = get_pidl_name(folder, pidl, SHGDN_INFOLDER | SHGDN_FORPARSING, parsing, MAX_PATH);
        }
        return has_parsing ? parsing : nullptr;
    }

    const wchar_t* get_display() {
        if (!display_checked) {
            display_checked = true;
            IShellFolder* src = folder ? folder : desktop;
            has_display = get_pidl_name(src, pidl, SHGDN_INFOLDER, display, MAX_PATH);
            if (!has_display && desktop && folder != desktop)
                has_display = get_pidl_name(desktop, pidl, SHGDN_INFOLDER, display, MAX_PATH);
        }
        return has_display ? display : nullptr;
    }
};

bool is_shellbag_node_match(
    LPCITEMIDLIST candidate_pidl, USHORT cand_cb, LPCITEMIDLIST target_node, USHORT target_cb, TargetNames& target) {
    if (!candidate_pidl || !target_node)
        return false;

    if (cand_cb == target_cb && std::memcmp(candidate_pidl, target_node, target_cb) == 0)
        return true;

    if (target.folder) {
        const HRESULT hr = target.folder->CompareIDs(SHCIDS_CANONICALONLY, candidate_pidl, target_node);
        if (SUCCEEDED(hr) && static_cast<short>(HRESULT_CODE(hr)) == 0)
            return true;
    }

    if (const wchar_t* target_parsing = target.get_parsing()) {
        wchar_t cand_parsing[MAX_PATH]{};
        if (get_pidl_name(target.folder, candidate_pidl, SHGDN_INFOLDER | SHGDN_FORPARSING, cand_parsing, MAX_PATH))
            return _wcsicmp(cand_parsing, target_parsing) == 0;
    }

    if (const wchar_t* target_display = target.get_display()) {
        wchar_t cand_display[MAX_PATH]{};
        if (get_pidl_name(target.folder ? target.folder : target.desktop, candidate_pidl, SHGDN_INFOLDER, cand_display, MAX_PATH) ||
            (target.desktop && target.folder != target.desktop &&
             get_pidl_name(target.desktop, candidate_pidl, SHGDN_INFOLDER, cand_display, MAX_PATH))) {
            return _wcsicmp(cand_display, target_display) == 0;
        }
    }

    return false;
}

std::optional<DWORD> walk_bagmru(IShellFolder* folder, IShellFolder* desktop, HKEY parent, LPCITEMIDLIST remaining,
    DWORD depth, std::vector<BYTE>& scratch_raw, std::vector<BYTE>& scratch_idlist) {
    if (!remaining || ILIsEmpty(remaining) || depth >= kMaxDepth)
        return std::nullopt;

    DWORD child_count = 0;
    if (RegQueryInfoKeyW(parent, nullptr, nullptr, nullptr, &child_count, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
        return std::nullopt;

    child_count = std::min(child_count, kMaxChildrenPerLevel);

    LPITEMIDLIST this_node = ILCloneFirst(remaining);
    if (!this_node)
        return std::nullopt;

    const USHORT this_cb = this_node->mkid.cb;
    LPCITEMIDLIST next = ILGetNext(remaining);
    const bool is_terminal = (!next || ILIsEmpty(next));

    TargetNames target;
    target.folder = folder;
    target.desktop = desktop;
    target.pidl = this_node;

    for (DWORD i = 0; i < child_count; ++i) {
        wchar_t name[64];
        DWORD name_len = std::size(name);
        if (RegEnumKeyExW(parent, i, name, &name_len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
            continue;

        DWORD raw_size = 0;
        if (!read_binary_value_into(parent, name, scratch_raw, raw_size))
            continue;

        if (!build_single_item_idlist(scratch_raw, raw_size, scratch_idlist))
            continue;

        const auto* candidate_pidl = reinterpret_cast<LPCITEMIDLIST>(scratch_idlist.data());
        const USHORT cand_cb = candidate_pidl->mkid.cb;

        if (is_shellbag_node_match(candidate_pidl, cand_cb, this_node, this_cb, target)) {
            HKEY child = nullptr;
            if (RegOpenKeyExW(parent, name, 0, KEY_READ, &child) == ERROR_SUCCESS) {
                if (is_terminal) {
                    auto slot = read_dword(child, L"NodeSlot");
                    RegCloseKey(child);
                    ILFree(this_node);
                    return slot;
                }
                IShellFolder* child_folder = nullptr;
                if (folder &&
                    FAILED(folder->BindToObject(
                        this_node, nullptr, IID_IShellFolder, reinterpret_cast<void**>(&child_folder)))) {
                    child_folder = nullptr;
                }
                auto deeper = walk_bagmru(
                    child_folder ? child_folder : folder, desktop, child, next, depth + 1, scratch_raw, scratch_idlist);
                if (child_folder)
                    child_folder->Release();
                RegCloseKey(child);
                if (deeper) {
                    ILFree(this_node);
                    return deeper;
                }
            }
        }
    }

    ILFree(this_node);
    return std::nullopt;
}

}  // namespace

namespace biv::platform {

std::vector<uint8_t> read_sort_blob(HKEY key) {
    static const wchar_t* value_names[] = {L"SortColumns", L"Sort"};
    constexpr size_t kSortHeaderSize = 0x14;

    for (const auto* name : value_names) {
        DWORD type      = 0;
        DWORD data_size = 0;

        if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &data_size) == ERROR_SUCCESS && 
            type == REG_BINARY && data_size >= (kSortHeaderSize + sizeof(SORTCOLUMN))) {

            std::vector<uint8_t> buffer(data_size);
            if (RegQueryValueExW(key, name, nullptr, nullptr, buffer.data(), &data_size) == ERROR_SUCCESS)
                return buffer;
        }
    }
    return {};
}

bool is_date_sort_key(const PROPERTYKEY& key) {
    static const PROPERTYKEY* const kDateKeys[] = {
        &PKEY_DateModified,
        &PKEY_DateCreated,
        &PKEY_DateAccessed,
        &PKEY_ItemDate,
        &PKEY_Photo_DateTaken,
        &PKEY_Media_DateEncoded,
        &PKEY_Media_DateReleased,
        &PKEY_DateImported,
        &PKEY_Document_DateCreated,
        &PKEY_Document_DateSaved,
    };

    for (const PROPERTYKEY* k : kDateKeys)
        if (IsEqualPropertyKey(key, *k))
            return true;

    if (IsEqualGUID(key.fmtid, PKEY_DateModified.fmtid) && key.pid >= 14 && key.pid <= 16)
        return true;

    return false;
}

std::optional<ExplorerFolderSort> detect_explorer_folder_sort(const std::filesystem::path& folder) {
    if (folder.empty())
        return std::nullopt;

    std::error_code ec;
    auto abs = std::filesystem::absolute(folder, ec);
    abs.make_preferred();

    if (ec)
        return std::nullopt;

    LPITEMIDLIST target = ILCreateFromPathW(abs.c_str());
    if (!target)
        return std::nullopt;

    HKEY bagmru = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\Shell\\BagMRU",
                      0, KEY_READ, &bagmru) != ERROR_SUCCESS) {
        ILFree(target);
        return std::nullopt;
    }

    IShellFolder* desktop = nullptr;
    if (FAILED(SHGetDesktopFolder(&desktop)))
        desktop = nullptr;
    std::vector<BYTE> scratch_raw;
    std::vector<BYTE> scratch_idlist;
    const auto slot = walk_bagmru(desktop, desktop, bagmru, target, 0, scratch_raw, scratch_idlist);
    if (desktop)
        desktop->Release();
    RegCloseKey(bagmru);
    ILFree(target);

    if (!slot)
        return std::nullopt;

    const auto shell_path = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\Shell\\Bags\\" +
                            std::to_wstring(*slot) + L"\\Shell";

    HKEY shell = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, shell_path.c_str(), 0, KEY_READ, &shell) != ERROR_SUCCESS)
        return std::nullopt;

    static const wchar_t* kPreferredViewGuids[] = {
        L"{5C4F28B5-465D-4FCE-0FA8-643FEA795A2C}", // Details View Mode
        L"{B36E2A10-7201-468D-912A-17A300A52D4D}", // Tiles / Icon View
    };

    std::optional<ExplorerFolderSort> result = std::nullopt;

    // Step A: Check known primary GUIDs first
    for (const auto* guid : kPreferredViewGuids) {
        HKEY view_key = nullptr;
        if (RegOpenKeyExW(shell, guid, 0, KEY_READ, &view_key) == ERROR_SUCCESS) {
            auto sort_columns = read_sort_blob(view_key);
            RegCloseKey(view_key);

            constexpr size_t kHeaderSize  = 0x14;
            constexpr size_t kCountOffset = 0x10;

            if (sort_columns.size() >= kHeaderSize + sizeof(SORTCOLUMN)) {
                uint32_t col_count = 0;
                std::memcpy(&col_count, sort_columns.data() + kCountOffset, sizeof(uint32_t));

                if (col_count > 0) {
                    const SORTCOLUMN* sort_col = reinterpret_cast<const SORTCOLUMN*>(sort_columns.data() + kHeaderSize);
                    std::optional<SortMode> mode;

                    if (IsEqualPropertyKey(sort_col->propkey, PKEY_ItemNameDisplay) ||
                        IsEqualPropertyKey(sort_col->propkey, PKEY_FileName)) {
                        mode = SortMode::Name;
                    } else if (is_date_sort_key(sort_col->propkey)) {
                        mode = SortMode::MTime;
                    } else if (IsEqualPropertyKey(sort_col->propkey, PKEY_Size)) {
                        mode = SortMode::Size;
                    }

                    if (mode) {
                        result = ExplorerFolderSort{*mode, sort_col->direction == SORT_DESCENDING};
                        break;
                    }
                }
            }
        }
    }

	// Step B: Fall back to iterating subkeys if preferred GUIDs aren't present
    if (!result) {
        DWORD subkey_index = 0;
        wchar_t guid_subkey[256];
        DWORD name_len = std::size(guid_subkey);

        while (RegEnumKeyExW(shell, subkey_index++, guid_subkey, &name_len, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) {
            name_len = std::size(guid_subkey); // Reset size for next iteration
            HKEY view_key = nullptr;
            if (RegOpenKeyExW(shell, guid_subkey, 0, KEY_READ, &view_key) == ERROR_SUCCESS) {
                auto sort_columns = read_sort_blob(view_key);
                RegCloseKey(view_key);

                constexpr size_t kHeaderSize = 0x14;
                constexpr size_t kCountOffset = 0x10;

                if (sort_columns.size() >= kHeaderSize + sizeof(SORTCOLUMN)) {
                    uint32_t col_count = 0;
                    std::memcpy(&col_count, sort_columns.data() + kCountOffset, sizeof(uint32_t));

                    if (col_count > 0) {
                        const SORTCOLUMN* sort_col = reinterpret_cast<const SORTCOLUMN*>(sort_columns.data() + kHeaderSize);
                        std::optional<SortMode> mode;

                        if (IsEqualPropertyKey(sort_col->propkey, PKEY_ItemNameDisplay) ||
                            IsEqualPropertyKey(sort_col->propkey, PKEY_FileName)) {
                            mode = SortMode::Name;
                        } else if (is_date_sort_key(sort_col->propkey)) {
                            mode = SortMode::MTime;
                        } else if (IsEqualPropertyKey(sort_col->propkey, PKEY_Size)) {
                            mode = SortMode::Size;
                        }

                        if (mode) {
                            result = ExplorerFolderSort{*mode, sort_col->direction == SORT_DESCENDING};
                            break;
                        }
                    }
                }
            }
        }
    }

    RegCloseKey(shell);
    return result;
}

}  // namespace biv::platform

#else

namespace biv::platform {

std::optional<ExplorerFolderSort> detect_explorer_folder_sort(const std::filesystem::path&) {
    return std::nullopt;
}

}  // namespace biv::platform

#endif