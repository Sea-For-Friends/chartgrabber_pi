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

// The index of the first entry of `listed` equal to `dir` as text (sameDir), else, only then, of the first
// entry with the identity of `dir`. idOf(dir) is asked first and once; when it gives nullopt no entry is
// asked. An empty entry never matches. No file-system call is made when a text is equal.
std::optional<std::size_t> findListedDir(const std::vector<std::string>& listed, const std::string& dir,
                                         const FolderIdFn& idOf, Os os = kHostOs);

} // namespace cg
