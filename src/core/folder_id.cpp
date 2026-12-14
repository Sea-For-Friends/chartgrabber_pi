// SPDX-License-Identifier: GPL-3.0-or-later
#include "folder_id.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace cg {

#ifdef _WIN32
std::optional<FolderId> folderId(const std::string& utf8Dir) {
    if (utf8Dir.empty())
        return std::nullopt;
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8Dir.c_str(), -1, nullptr, 0);
    if (n <= 1)
        return std::nullopt;
    std::wstring wide(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8Dir.c_str(), -1, wide.data(), n);
    DWORD oldMode = 0; // no "insert a disk" box for an empty drive
    const BOOL modeSet = SetThreadErrorMode(SEM_FAILCRITICALERRORS, &oldMode);
    std::optional<FolderId> id;
    const HANDLE h = CreateFileW(wide.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION info{};
        if (GetFileInformationByHandle(h, &info) && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            const std::uint64_t index =
                (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
            if (index != 0 && index != ~std::uint64_t{0}) // 0 and all ones: the file system gives no index
                id = FolderId{info.dwVolumeSerialNumber, index};
        }
        CloseHandle(h);
    }
    if (modeSet)
        SetThreadErrorMode(oldMode, nullptr);
    return id;
}
#else
std::optional<FolderId> folderId(const std::string& utf8Dir) {
    struct stat st{};
    if (utf8Dir.empty() || ::stat(utf8Dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_ino == 0)
        return std::nullopt;
    return FolderId{static_cast<std::uint64_t>(st.st_dev), static_cast<std::uint64_t>(st.st_ino)};
}
#endif

std::optional<std::size_t> findListedDir(const std::vector<std::string>& listed, const std::string& dir,
                                         const FolderIdFn& idOf, Os os) {
    if (dir.empty())
        return std::nullopt;
    for (std::size_t i = 0; i < listed.size(); ++i) {
        if (!listed[i].empty() && sameDir(listed[i], dir, os))
            return i;
    }
    const std::optional<FolderId> want = idOf(dir);
    if (!want)
        return std::nullopt;
    for (std::size_t i = 0; i < listed.size(); ++i) {
        if (!listed[i].empty() && idOf(listed[i]) == want)
            return i;
    }
    return std::nullopt;
}

} // namespace cg
