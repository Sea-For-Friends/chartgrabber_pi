// SPDX-License-Identifier: GPL-3.0-or-later
// folderId and findListedDir (src/core/folder_id.*): the same directory under another name is one folder.
// Real folders and links on the host; the lookup order and the number of questions use a counting probe.
#include "folder_id.h"

#include <gtest/gtest.h>

#include <cstdlib>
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

class FolderIdTest : public ::testing::Test {
protected:
    void SetUp() override {
        char tmpl[] = "/tmp/cgfid-XXXXXX";
        ASSERT_NE(mkdtemp(tmpl), nullptr);
        root_ = tmpl;
    }
    void TearDown() override {
        std::error_code ec;
        fs::permissions(root_ / "locked", fs::perms::owner_all, fs::perm_options::add, ec);
        fs::remove_all(root_, ec);
    }
    fs::path root_;
};

TEST_F(FolderIdTest, AFolderAndALinkToItAreOneIdentityOtherFoldersAndNonFoldersHaveNone) {
    const fs::path real = root_ / "ch a'rts \xd0\x9a\xd0\xb0\xd1\x80\xd1\x82\xd1\x8b";
    fs::create_directories(real);
    fs::create_directories(root_ / "other");
    fs::create_directory_symlink(real, root_ / "link");
    std::ofstream(root_ / "file") << "x";
    fs::create_directory_symlink(root_ / "nowhere", root_ / "dangling");

    const auto id = cg::folderId(real.string());
    ASSERT_TRUE(id.has_value());
    EXPECT_EQ(cg::folderId((root_ / "link").string()), id);
    EXPECT_EQ(cg::folderId(real.string() + "/"), id);
    EXPECT_EQ(cg::folderId((root_ / "other" / ".." / real.filename()).string()), id) << "'..' by identity";
    EXPECT_NE(cg::folderId((root_ / "other").string()), id);
    EXPECT_FALSE(cg::folderId((root_ / "file").string()).has_value());
    EXPECT_FALSE(cg::folderId((root_ / "missing").string()).has_value());
    EXPECT_FALSE(cg::folderId((root_ / "dangling").string()).has_value());
    EXPECT_FALSE(cg::folderId("").has_value());
}

TEST_F(FolderIdTest, AFolderBehindAnUnsearchableParentHasNoIdentity) {
    if (geteuid() == 0)
        GTEST_SKIP() << "root ignores the permission";
    fs::create_directories(root_ / "locked" / "in");
    ASSERT_TRUE(cg::folderId((root_ / "locked" / "in").string()).has_value());
    fs::permissions(root_ / "locked", fs::perms::none);
    EXPECT_FALSE(cg::folderId((root_ / "locked" / "in").string()).has_value());
}

// A relative entry is the folder the system finds from the current folder, as OpenCPN opens it.
TEST_F(FolderIdTest, ARelativeEntryIsResolvedFromTheCurrentFolder) {
    fs::create_directories(root_ / "charts");
    fs::create_directories(root_ / "other");
    const fs::path before = fs::current_path();
    fs::current_path(root_);
    const auto at = findListedDir({"other", "charts"}, (root_ / "charts").string(), cg::folderId);
    fs::current_path(before);
    ASSERT_TRUE(at.has_value());
    EXPECT_EQ(*at, 1u);
}

// ---- the lookup order with a counting probe
class Probe {
public:
    std::map<std::string, std::optional<FolderId>> ids;
    std::vector<std::string> asked;
    cg::FolderIdFn fn() {
        return [this](const std::string& p) {
            asked.push_back(p);
            const auto it = ids.find(p);
            return it == ids.end() ? std::nullopt : it->second;
        };
    }
};

const FolderId kA{1, 5}, kB{1, 6};

TEST(FindListedDir, ATextMatchAsksNoQuestion) {
    Probe probe;
    probe.ids = {{"/link", kA}, {"/a", kA}};
    EXPECT_EQ(findListedDir({"/link", "/a/"}, "/a", probe.fn(), Os::Posix), 1u) << "text wins over identity";
    EXPECT_TRUE(probe.asked.empty());
    EXPECT_EQ(findListedDir({"C:\\Charts\\"}, "c:/charts", probe.fn(), Os::Windows), 0u);
    EXPECT_TRUE(probe.asked.empty());
}

TEST(FindListedDir, WithoutATextMatchTheFolderIsAskedFirstAndOnceThenTheEntriesUpToTheFirstMatch) {
    Probe probe;
    probe.ids = {{"/link", kA}, {"/p", kB}, {"/q", kA}, {"/r", kA}};
    EXPECT_EQ(findListedDir({"/p", "/q", "/r"}, "/link", probe.fn(), Os::Posix), 1u) << "the first one";
    EXPECT_EQ(probe.asked, (std::vector<std::string>{"/link", "/p", "/q"}));
}

TEST(FindListedDir, AFolderWithoutIdentityAsksNoEntry) {
    Probe probe;
    probe.ids = {{"/p", kA}};
    EXPECT_FALSE(findListedDir({"/p"}, "/gone", probe.fn(), Os::Posix).has_value());
    EXPECT_EQ(probe.asked, (std::vector<std::string>{"/gone"}));
}

TEST(FindListedDir, AnEntryWithoutIdentityNeverMatchesAndTheNextOneIsAsked) {
    Probe probe;
    probe.ids = {{"/new", kA}, {"/b", kA}};
    EXPECT_EQ(findListedDir({"/gone", "/b"}, "/new", probe.fn(), Os::Posix), 1u);
    EXPECT_EQ(probe.asked, (std::vector<std::string>{"/new", "/gone", "/b"}));
}

TEST(FindListedDir, AnEmptyEntryNeverMatchesAndIsNotAsked) {
    Probe probe;
    probe.ids = {{"", kA}, {"/new", kA}, {"/x", kB}};
    EXPECT_FALSE(findListedDir({"", "/x"}, "/new", probe.fn(), Os::Posix).has_value());
    EXPECT_EQ(probe.asked, (std::vector<std::string>{"/new", "/x"}));
    EXPECT_FALSE(findListedDir({""}, "", probe.fn(), Os::Posix).has_value());
}

// A child is another folder than its parent and a longer name is not the shorter one.
TEST(FindListedDir, AChildAParentAndANameWithTheSamePrefixAreOtherFolders) {
    Probe probe;
    probe.ids = {{"/a", kA}, {"/a/b", kB}, {"/ab", FolderId{1, 7}}};
    EXPECT_FALSE(findListedDir({"/a"}, "/a/b", probe.fn(), Os::Posix).has_value());
    EXPECT_FALSE(findListedDir({"/a"}, "/ab", probe.fn(), Os::Posix).has_value());
    EXPECT_FALSE(findListedDir({"/a/b"}, "/a", probe.fn(), Os::Posix).has_value());
    EXPECT_FALSE(findListedDir({}, "/a", probe.fn(), Os::Posix).has_value());
}

#ifdef __APPLE__
// The file system resolves letter case and Unicode form to one inode.
TEST_F(FolderIdTest, MacOsLetterCaseAndUnicodeFormGiveTheSameIdentity) {
    fs::create_directories(root_ / "Charts" / "A");
    const std::string composed = "\xc3\xa9"; // e acute
    const std::string decomposed = "e\xcc\x81";
    fs::create_directories(root_ / ("caf" + composed));
    const std::string listed = (root_ / "Charts" / "A").string();
    EXPECT_EQ(findListedDir({listed}, (root_ / "charts" / "a").string(), cg::folderId, Os::Posix), 0u);
    EXPECT_EQ(findListedDir({(root_ / ("caf" + composed)).string()}, (root_ / ("caf" + decomposed)).string(),
                            cg::folderId, Os::Posix),
              0u);
}
#endif

} // namespace
