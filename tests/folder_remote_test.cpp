// SPDX-License-Identifier: GPL-3.0-or-later
// A chart folder listed on a network share is not probed for its identity (a dead share would stall the
// caller), and the text comparison and the link protection stay as they were. findListedDir and
// isRemotePath (src/core/folder_id.*); the probe and the share test are counting fakes.
#include "folder_id.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using cg::findListedDir;
using cg::FolderId;
using cg::Os;

namespace {

const FolderId kA{1, 5}, kB{1, 6};

struct Fakes {
    std::map<std::string, FolderId> ids;
    std::vector<std::string> shares; // paths that count as network shares
    std::vector<std::string> asked;
    std::vector<std::string> remoteAsked;
    cg::FolderIdFn idFn() {
        return [this](const std::string& p) -> std::optional<FolderId> {
            asked.push_back(p);
            const auto it = ids.find(p);
            if (it == ids.end())
                return std::nullopt;
            return it->second;
        };
    }
    cg::RemoteFn remoteFn() {
        return [this](const std::string& p) {
            remoteAsked.push_back(p);
            for (const auto& s : shares)
                if (s == p)
                    return true;
            return false;
        };
    }
};

TEST(FolderRemote0335, AListedEntryOnAShareIsNotProbedAndTheNextLocalOneIs) {
    Fakes f;
    f.ids = {{"/new", kA}, {"/net/c", kB}, {"/loc", kA}};
    f.shares = {"/net/c"};
    EXPECT_EQ(findListedDir({"/net/c", "/loc"}, "/new", f.idFn(), Os::Posix, f.remoteFn()), 1u);
    EXPECT_EQ(f.asked, (std::vector<std::string>{"/new", "/loc"})) << "the share is never asked";
}

TEST(FolderRemote0335, AShareEntryWithTheSameIdentityIsNotAMatchWhenTheFolderIsLocal) {
    Fakes f;
    f.ids = {{"/new", kA}, {"/net/c", kA}};
    f.shares = {"/net/c"};
    EXPECT_FALSE(findListedDir({"/net/c"}, "/new", f.idFn(), Os::Posix, f.remoteFn()).has_value());
    EXPECT_EQ(f.asked, (std::vector<std::string>{"/new"}));
}

TEST(FolderRemote0335, WhenTheFolderIsOnAShareTooItsShareEntriesAreProbed) {
    Fakes f;
    f.ids = {{"/net/new", kA}, {"/net/c", kA}};
    f.shares = {"/net/new", "/net/c"};
    EXPECT_EQ(findListedDir({"/net/c"}, "/net/new", f.idFn(), Os::Posix, f.remoteFn()), 0u);
    EXPECT_EQ(f.asked, (std::vector<std::string>{"/net/new", "/net/c"}));
}

TEST(FolderRemote0335, ATextMatchOnAShareNeedsNeitherTheProbeNorTheShareTest) {
    Fakes f;
    f.shares = {"//srv/share/c"};
    EXPECT_EQ(findListedDir({"/x", "//srv/share/c/"}, "//srv/share/c", f.idFn(), Os::Posix, f.remoteFn()),
              1u);
    EXPECT_TRUE(f.asked.empty());
    EXPECT_TRUE(f.remoteAsked.empty());
    EXPECT_EQ(findListedDir({"C:\\Charts\\"}, "c:/charts", f.idFn(), Os::Windows, f.remoteFn()), 0u);
    EXPECT_TRUE(f.asked.empty());
    EXPECT_TRUE(f.remoteAsked.empty());
}

TEST(FolderRemote0335, ALocalFolderStillMatchesALocalEntryByIdentityAfterAShareEntry) {
    Fakes f;
    f.ids = {{"/new", kA}, {"/loc1", kB}, {"/loc2", kA}};
    f.shares = {"/net/c"};
    EXPECT_EQ(findListedDir({"/net/c", "/loc1", "/loc2"}, "/new", f.idFn(), Os::Posix, f.remoteFn()), 2u);
    EXPECT_EQ(f.asked, (std::vector<std::string>{"/new", "/loc1", "/loc2"}));
}

TEST(FolderRemote0335, ALocalLinkThatResolvesIntoAShareStillFindsTheShareEntry) {
    Fakes f;
    f.ids = {{"/home/u/charts", kA}, {"/mnt/nas/charts", kA}};
    f.shares = {"/mnt/nas/charts"};
    const cg::ResolveFn resolve = [](const std::string& p) {
        return p == "/home/u/charts" ? std::string("/mnt/nas/charts") : p;
    };
    EXPECT_EQ(
        findListedDir({"/mnt/nas/charts"}, "/home/u/charts", f.idFn(), Os::Posix, f.remoteFn(), resolve), 0u);
    EXPECT_EQ(f.asked, (std::vector<std::string>{"/home/u/charts", "/mnt/nas/charts"}));
}

TEST(FolderRemote0335, ALocalFolderThatResolvesToItselfKeepsShareEntriesUnprobed) {
    Fakes f;
    f.ids = {{"/new", kA}, {"/net/c", kA}};
    f.shares = {"/net/c"};
    const cg::ResolveFn same = [](const std::string& p) { return p; };
    EXPECT_FALSE(findListedDir({"/net/c"}, "/new", f.idFn(), Os::Posix, f.remoteFn(), same).has_value());
    EXPECT_EQ(f.asked, (std::vector<std::string>{"/new"}));
}

// The 2026.12.2 protection with the real default share test: a link and a trailing slash on real folders.
TEST(FolderRemote0335, ALinkToAListedLocalFolderIsStillFoundWithTheDefaultShareTest) {
    char tmpl[] = "/tmp/cgrem-XXXXXX";
    ASSERT_NE(mkdtemp(tmpl), nullptr);
    const fs::path root = tmpl;
    fs::create_directories(root / "charts");
    fs::create_directory_symlink(root / "charts", root / "link");
    EXPECT_EQ(findListedDir({(root / "charts").string()}, (root / "link").string(), cg::folderId), 0u);
    EXPECT_EQ(findListedDir({(root / "link").string()}, (root / "charts").string() + "/", cg::folderId), 0u);
    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST(FolderRemote0335, EmptyAndRelativeNamesAndTheRootAreLocal) {
    EXPECT_FALSE(cg::isRemotePath(""));
    EXPECT_FALSE(cg::isRemotePath("charts/sub"));
    EXPECT_FALSE(cg::isRemotePath("./charts"));
    EXPECT_FALSE(cg::isRemotePath("/"));
}

#if !defined(_WIN32)
// A mount table given by the test: nested mounts (the longest mount point decides) and the type names.
TEST(FolderRemote0335, TheLongestMountPointDecidesAndEveryNetworkTypeCounts) {
    const std::vector<cg::MountEntry> t = {
        {"/", "ext4"},   {"/mnt", "cifs"},          {"/mnt/local", "ext4"}, {"/mnt/local/deep", "nfs4"},
        {"/net", "nfs"}, {"/g", "fuse.gvfsd-fuse"}, {"/o", "fuse.sshfs"},   {"/p", "9p"}};
    EXPECT_FALSE(cg::isRemoteIn("/home/u", t));
    EXPECT_TRUE(cg::isRemoteIn("/mnt", t));
    EXPECT_TRUE(cg::isRemoteIn("/mnt/charts/a", t));
    EXPECT_FALSE(cg::isRemoteIn("/mnt/local/x", t));
    EXPECT_TRUE(cg::isRemoteIn("/mnt/local/deep/x", t));
    EXPECT_FALSE(cg::isRemoteIn("/mntx", t));
    EXPECT_TRUE(cg::isRemoteIn("/net/a", t));
    EXPECT_TRUE(cg::isRemoteIn("/g/smb", t));
    EXPECT_TRUE(cg::isRemoteIn("/o/a", t));
    EXPECT_TRUE(cg::isRemoteIn("/p/a", t));
    // a later, shorter entry never beats an earlier, longer one; an equal length is replaced by the later
    EXPECT_TRUE(cg::isRemoteIn("/mnt/local/deep", {{"/mnt/local/deep", "nfs4"}, {"/mnt", "ext4"}}));
    EXPECT_FALSE(cg::isRemoteIn("/mnt/a", {{"/mnt/a", "cifs"}, {"/mnt/a", "ext4"}}));
}

TEST(FolderRemote0335, ARealLinkIsResolved) {
    char tmpl[] = "/tmp/cgres-XXXXXX";
    ASSERT_NE(mkdtemp(tmpl), nullptr);
    const fs::path root = fs::canonical(tmpl);
    fs::create_directories(root / "charts");
    fs::create_directory_symlink(root / "charts", root / "link");
    EXPECT_EQ(cg::resolvedPath((root / "link").string()), (root / "charts").string());
    EXPECT_EQ(cg::resolvedPath((root / "none").string()), "");
    std::error_code ec;
    fs::remove_all(root, ec);
}
#endif

#if !defined(_WIN32) && !defined(__APPLE__)
TEST(FolderRemote0335, ALocalTemporaryFolderIsLocal) {
    EXPECT_FALSE(cg::isRemotePath("/proc"));
    EXPECT_FALSE(cg::isRemotePath("/proc/self/mounts"));
}
#endif

} // namespace
