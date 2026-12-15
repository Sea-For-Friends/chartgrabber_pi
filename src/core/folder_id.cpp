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
#if defined(__APPLE__)
#include <sys/mount.h>
#include <sys/param.h>
#else
#include <mntent.h>
#endif
#endif

#include <cstring>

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

#ifdef _WIN32
bool isRemotePath(const std::string& utf8Dir) {
    std::string p = utf8Dir;
    for (char& ch : p)
        if (ch == '/')
            ch = '\\';
    if (p.rfind("\\\\?\\UNC\\", 0) == 0)
        return true;
    if (p.rfind("\\\\?\\", 0) == 0)
        p.erase(0, 4);
    else if (p.rfind("\\\\", 0) == 0)
        return true; // \\server\share
    if (p.size() < 2 || p[1] != ':' || !((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')))
        return false;
    const wchar_t root[4] = {static_cast<wchar_t>(p[0]), L':', L'\\', L'\0'};
    return GetDriveTypeW(root) == DRIVE_REMOTE;
}
#else
namespace {
bool isNetworkFs(const char* type) {
    static const char* const kTypes[] = {"nfs",         "nfs4",      "cifs",   "smb3", "smbfs", "afpfs",
                                         "webdav",      "9p",        "ceph",   "afs",  "davfs", "fuse.sshfs",
                                         "fuse.rclone", "glusterfs", "lustre", "ncpfs"};
    for (const char* t : kTypes)
        if (std::strcmp(type, t) == 0)
            return true;
    return false;
}

bool under(const std::string& path, const char* mount) {
    const std::size_t n = std::strlen(mount);
    if (path.compare(0, n, mount) != 0)
        return false;
    return n == 0 || mount[n - 1] == '/' || path.size() == n || path[n] == '/';
}
} // namespace

bool isRemotePath(const std::string& utf8Dir) {
    if (utf8Dir.empty() || utf8Dir[0] != '/')
        return false;
    // The longest mount point that holds the path decides; its type says whether it is a share.
    std::size_t bestLen = 0;
    bool remote = false;
    const auto consider = [&](const char* mount, const char* type) {
        const std::size_t n = std::strlen(mount);
        if (n >= bestLen && under(utf8Dir, mount)) {
            bestLen = n;
            remote = isNetworkFs(type);
        }
    };
#if defined(__APPLE__)
    struct statfs* fs = nullptr;
    const int count = getmntinfo(&fs, MNT_NOWAIT); // the cached table, no call to the mounts
    for (int i = 0; i < count; ++i)
        consider(fs[i].f_mntonname, fs[i].f_fstypename);
#else
    FILE* f = setmntent("/proc/self/mounts", "r");
    if (!f)
        return false;
    while (const struct mntent* m = getmntent(f))
        consider(m->mnt_dir, m->mnt_type);
    endmntent(f);
#endif
    return remote;
}
#endif

std::optional<std::size_t> findListedDir(const std::vector<std::string>& listed, const std::string& dir,
                                         const FolderIdFn& idOf, Os os, const RemoteFn& isRemote) {
    if (dir.empty())
        return std::nullopt;
    for (std::size_t i = 0; i < listed.size(); ++i) {
        if (!listed[i].empty() && sameDir(listed[i], dir, os))
            return i;
    }
    const std::optional<FolderId> want = idOf(dir);
    if (!want)
        return std::nullopt;
    const bool dirRemote = isRemote && isRemote(dir);
    for (std::size_t i = 0; i < listed.size(); ++i) {
        if (listed[i].empty() || (!dirRemote && isRemote && isRemote(listed[i])))
            continue;
        if (idOf(listed[i]) == want)
            return i;
    }
    return std::nullopt;
}

} // namespace cg
