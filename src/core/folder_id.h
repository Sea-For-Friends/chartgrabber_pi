// SPDX-License-Identifier: GPL-3.0-or-later
// Which directory a folder name stands for: the same directory under another name (a link, a junction,
// another letter case) is one folder. std and system calls only; no wx.
#pragma once

#include "portable.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace cg {

struct FolderId {
    std::uint64_t volume = 0, index = 0;
    bool operator==(const FolderId&) const = default;
};

// The identity of a directory: Posix st_dev / st_ino, Windows volume serial / file index of the opened
// directory. nullopt when it is missing, unreadable, not a directory, or the file system reports index 0
// or, on Windows, all ones (both mean unknown). A relative name is resolved from the current folder, as
// OpenCPN opens it.
std::optional<FolderId> folderId(const std::string& utf8Dir);

using FolderIdFn = std::function<std::optional<FolderId>(const std::string&)>;

// True when `utf8Dir` lies on a network share (a UNC name, a remote drive, a mount of a network file
// system). It reads only the local mount table / drive type, never the share itself, so it cannot stall.
// A relative name counts as local; a path that reaches a share through a link is judged by resolvedPath.
bool isRemotePath(const std::string& utf8Dir);

#ifndef _WIN32
struct MountEntry {
    std::string dir, type;
};
// The share test over a given mount table (the longest mount point holding the path decides).
bool isRemoteIn(const std::string& utf8Dir, const std::vector<MountEntry>& mounts);
#endif

// The path of an existing directory with every link resolved; empty when it cannot be resolved.
// A directory that was just written is alive, so this cannot stall on a dead share.
std::string resolvedPath(const std::string& utf8Dir);

using ResolveFn = std::function<std::string(const std::string&)>;
using RemoteFn = std::function<bool(const std::string&)>;

// The index of the first entry of `listed` equal to `dir` as text (sameDir), else, only then, of the first
// entry with the identity of `dir`. idOf(dir) is asked first and once; when it gives nullopt no entry is
// asked. An empty entry never matches. No file-system call is made when a text is equal. An entry on a
// network share is not asked (a dead share would stall the caller) unless `dir` is on a share too, by its
// text or by its resolved path (`resolve`, asked only when the text is local).
std::optional<std::size_t> findListedDir(const std::vector<std::string>& listed, const std::string& dir,
                                         const FolderIdFn& idOf, Os os = kHostOs,
                                         const RemoteFn& isRemote = isRemotePath,
                                         const ResolveFn& resolve = resolvedPath);

} // namespace cg
