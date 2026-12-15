// SPDX-License-Identifier: GPL-3.0-or-later
// A chart folder listed on a network share is not probed for its identity (a dead share would stall the
// caller), and the text comparison and the link protection stay as they were. findListedDir and
// isRemotePath (src/core/folder_id.*); the probe and the share test are counting fakes.
#include "folder_id.h"

#include <gtest/gtest.h>

#include <cstdio>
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

#if !defined(_WIN32) && !defined(__APPLE__)
// Against the real mount table: every network mount point and a path below it is remote, a sibling whose
// name only starts with the same text is not.
TEST(FolderRemote0335, ARealNetworkMountAndItsChildrenAreRemoteALongerNameIsNot) {
    FILE* f = std::fopen("/proc/self/mounts", "r");
    if (!f)
        GTEST_SKIP() << "no mount table";
    char dev[512], dir[512], type[128];
    std::string net;
    while (std::fscanf(f, "%511s %511s %127s %*[^\n]", dev, dir, type) == 3) {
        const std::string t = type;
        if (t == "nfs" || t == "nfs4" || t == "cifs")
            net = dir;
    }
    std::fclose(f);
    if (net.empty() || net == "/" || net.find('\\') != std::string::npos)
        GTEST_SKIP() << "no network mount here";
    EXPECT_TRUE(cg::isRemotePath(net));
    EXPECT_TRUE(cg::isRemotePath(net + "/sub/dir"));
    EXPECT_FALSE(cg::isRemotePath(net + "x"));
}

TEST(FolderRemote0335, ALocalTemporaryFolderIsLocal) {
    EXPECT_FALSE(cg::isRemotePath("/proc"));
    EXPECT_FALSE(cg::isRemotePath("/proc/self/mounts"));
}
#endif

} // namespace
