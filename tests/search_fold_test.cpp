// SPDX-License-Identifier: GPL-3.0-or-later
// The search folding of "More sources..." (every rule of the table, cut and invalid UTF-8), the reader of
// the optional file of old source names, and the shipped file itself.
#include "plugin_conf.h"
#include "search_fold.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;
using cg::foldForSearch;

std::string utf8Of(char32_t c) {
    std::string s;
    if (c < 0x80) {
        s += static_cast<char>(c);
    } else if (c < 0x800) {
        s += static_cast<char>(0xC0 | (c >> 6));
        s += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        s += static_cast<char>(0xE0 | (c >> 12));
        s += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        s += static_cast<char>(0xF0 | (c >> 18));
        s += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        s += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (c & 0x3F));
    }
    return s;
}

TEST(SearchFold, EveryLatinLetterOfTheTableFoldsToItsPlainBaseLetter) {
    // 16 code points from `first`, one expected text each; the multiplication and division signs stay.
    const std::vector<std::pair<char32_t, std::string>> rows = {
        {0x00C0, "a a a a a a ae c e e e e i i i i"}, {0x00D0, "d n o o o o o × o u u u u y th ss"},
        {0x00E0, "a a a a a a ae c e e e e i i i i"}, {0x00F0, "d n o o o o o ÷ o u u u u y th y"},
        {0x0100, "a a a a a a c c c c c c c c d d"},  {0x0110, "d d e e e e e e e e e e g g g g"},
        {0x0120, "g g g g h h h h i i i i i i i i"},  {0x0130, "i i ij ij j j k k k l l l l l l l"},
        {0x0140, "l l l n n n n n n n n n o o o o"},  {0x0150, "o o oe oe r r r r r r s s s s s s"},
        {0x0160, "s s t t t t t t u u u u u u u u"},  {0x0170, "u u u u w w y y y z z z z z z s"},
    };
    for (const auto& [first, expected] : rows) {
        std::istringstream words(expected);
        std::string word;
        char32_t c = first;
        for (; words >> word; ++c)
            EXPECT_EQ(foldForSearch(utf8Of(c)), word) << std::hex << static_cast<unsigned>(c);
        EXPECT_EQ(c, first + 16) << std::hex << static_cast<unsigned>(first);
    }
}

TEST(SearchFold, AsciiCaseTheRemovedMarksAndTheLettersBesideThemAreAsTheTableSays) {
    struct Row {
        const char* what;
        std::string in, out;
    };
    const std::vector<Row> rows = {
        {"ASCII capitals, the ends included", "AZ az @[ 09", "az az @[ 09"},
        {"apostrophes", "'‘’`´ʼ|", "|"},
        {"hyphens and dashes", "-‐‑‒–—―−|", "|"},
        {"combining marks, both ends", "e\xCC\x80|e\xCD\xAF|Cafe\xCC\x81", "e|e|cafe"},
        {"a hyphen is removed, not a space", "Saint-Martin", "saintmartin"},
        {"neighbours of the removed ranges stay", "‖‗‏‚‛ʻʽ˿Ͱ\"", "‖‗‏‚‛ʻʽ˿Ͱ\""},
        {"Romanian comma letters", "ȘșȚț", "sstt"},
        {"neighbours of the Latin blocks stay", "¿ƀȗȜ", "¿ƀȗȜ"},
        {"Greek and CJK stay", "Αα 海", "Αα 海"},
        {"four bytes stay", "\xF0\x9F\x9A\xA2 A", "\xF0\x9F\x9A\xA2 a"},
        {"empty", "", ""},
    };
    for (const Row& r : rows) {
        SCOPED_TRACE(r.what);
        EXPECT_EQ(foldForSearch(r.in), r.out);
    }
}

TEST(SearchFold, CyrillicCapitalsBecomeSmallAndYoBecomesYeAndNothingElseChanges) {
    for (char32_t c = 0x0400; c <= 0x0491; ++c) {
        char32_t expected = c;
        if (c >= 0x0410 && c <= 0x042F)
            expected = c + 0x20;
        else if (c >= 0x0400 && c <= 0x040F)
            expected = c + 0x50;
        if (expected == 0x0451)
            expected = 0x0435;
        EXPECT_EQ(foldForSearch(utf8Of(c)), utf8Of(expected)) << std::hex << static_cast<unsigned>(c);
    }
    EXPECT_EQ(foldForSearch("Ёлка АЛТАЙ Україна Ґ"), "елка алтай україна Ґ");
}

TEST(SearchFold, CutAndInvalidUtf8IsCopiedByteForByteAndTheRestIsStillFolded) {
    struct Row {
        const char* what;
        std::string in, out;
    };
    const std::vector<Row> rows = {
        {"lead alone", "A\xC3", "a\xC3"},
        {"three bytes cut", "\xE2\x80", "\xE2\x80"},
        {"four bytes cut", "\xF0\x9F\x9A", "\xF0\x9F\x9A"},
        {"lead then ASCII",
         "\xC3"
         "A",
         "\xC3"
         "a"},
        {"second continuation missing",
         "\xE2\x80"
         "A",
         "\xE2\x80"
         "a"},
        {"stray continuation",
         "\x80\xBF"
         "B",
         "\x80\xBF"
         "b"},
        {"overlong A in two bytes", "\xC1\x81", "\xC1\x81"},
        {"overlong hyphen in three bytes", "\xE0\x80\xAD", "\xE0\x80\xAD"},
        {"overlong hyphen in four bytes", "\xF0\x80\x80\xAD", "\xF0\x80\x80\xAD"},
        {"never a lead byte",
         "\xFF\xFE"
         "C",
         "\xFF\xFE"
         "c"},
        {"Latin-1 byte, not UTF-8", "C\xF4te", "c\xF4te"},
    };
    for (const Row& r : rows) {
        SCOPED_TRACE(r.what);
        EXPECT_EQ(foldForSearch(r.in), r.out);
    }
    // a view that ends inside a sequence: the byte behind its end is not read
    const char bytes[] = "\xC3\xA9";
    EXPECT_EQ(foldForSearch(std::string_view(bytes, 1)), "\xC3");
}

// A part of a text stays a part of it after folding, so every text that matched by ASCII case still does.
TEST(SearchFold, EveryPartOfATextIsFoundInTheFoldedText) {
    const std::string text = "Côte d'Azur - Saint-Barthélemy Ærø 2015 (Ëлка) e\xCC\x81`X\\Y";
    std::vector<std::size_t> cuts;
    for (std::size_t i = 0; i <= text.size(); ++i)
        if (i == text.size() || (static_cast<unsigned char>(text[i]) & 0xC0) != 0x80)
            cuts.push_back(i);
    const std::string folded = foldForSearch(text);
    for (const std::size_t a : cuts)
        for (const std::size_t b : cuts) {
            if (b <= a)
                continue;
            std::string part = text.substr(a, b - a);
            EXPECT_NE(folded.find(foldForSearch(part)), std::string::npos) << part;
            for (char& c : part) // the old rule ignored the case of ASCII letters
                if (c >= 'a' && c <= 'z')
                    c = static_cast<char>(c - 'a' + 'A');
            EXPECT_NE(folded.find(foldForSearch(part)), std::string::npos) << part;
        }
}

// ---- readSearchNames

const std::string kA = "{aaaaaaaa-1111-4111-8111-111111111111}";
const std::string kAUpper = "{AAAAAAAA-1111-4111-8111-111111111111}";
const std::string kB = "{BBBBBBBB-2222-4222-8222-222222222222}";

class SearchNamesFile : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() /
               (std::string("cg-search d'x-") + std::to_string(std::random_device{}()));
        fs::remove_all(dir_);
        fs::create_directories(dir_);
    }
    void TearDown() override { fs::remove_all(dir_); }
    std::string write(const std::string& text) {
        const fs::path p = dir_ / "names.conf";
        std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
        return p.string();
    }
    fs::path dir_;
};

TEST_F(SearchNamesFile, AMissingOrEmptyFileGivesNoNamesAndNoWarning) {
    for (const std::string& path : {std::string(), (dir_ / "absent.conf").string(), write("")}) {
        SCOPED_TRACE(path);
        std::string warning = "stale";
        EXPECT_TRUE(cg::readSearchNames(path, warning).empty());
        EXPECT_EQ(warning, "");
    }
}

TEST_F(SearchNamesFile, BadLinesAreSkippedOneByOneAndGiveOneWarningWithTheirCount) {
    const std::string text = "# comment\nformat\t1\n" + kA + "\tCôte\nnot a guid\tx\n" +
                             "{CCCCCCCC-3333-4333-8333-333333333333}\tlatin\xF4\n" +
                             "{DDDDDDDD-3333-4333-8333-333333333333}\tsurrogate\xED\xA0\x80\n" +
                             "{EEEEEEEE-3333-4333-8333-333333333333}\tbeyond\xF4\x90\x80\x80\n" +
                             "{FFFFFFFF-3333-4333-8333-333333333333}\tname\textra\xC3\n" +
                             "{99999999-3333-4333-8333-333333333333}\n" + kB + "\tÎles\n" + kA + "\trepeat\n";
    std::string warning;
    const cg::SourceDescriptions d = cg::readSearchNames(write(text), warning);
    EXPECT_EQ(d, (cg::SourceDescriptions{{kAUpper, "Côte"}, {kB, "Îles"}}));
    EXPECT_EQ(warning.find("8 problem"), std::string::npos) << warning;
    EXPECT_EQ(warning.find("7 problem"), 0u) << warning;
    EXPECT_NE(warning.find("line 5: not UTF-8"), std::string::npos) << "the first problem: " << warning;
    EXPECT_EQ(warning.find('\n'), std::string::npos) << "one line";
}

TEST_F(SearchNamesFile, AFileOfTheLimitIsReadAndOneByteMoreIsNot) {
    const std::string row = kA + "\tAncien\n";
    std::string text = row + "#";
    text.resize(262144, 'x'); // 256 KiB
    std::string warning;
    EXPECT_EQ(cg::readSearchNames(write(text), warning).size(), 1u);
    EXPECT_EQ(warning, "");
    text += 'x';
    EXPECT_TRUE(cg::readSearchNames(write(text), warning).empty());
    EXPECT_NE(warning, "");
    EXPECT_EQ(warning.find('\n'), std::string::npos);
}

TEST_F(SearchNamesFile, SomethingThatCannotBeReadGivesNoNamesAndOneWarningAndNeverThrows) {
    std::vector<std::pair<const char*, fs::path>> cases;
    fs::create_directories(dir_ / "a folder");
    cases.emplace_back("a folder", dir_ / "a folder");
#ifndef _WIN32
    ASSERT_EQ(mkfifo((dir_ / "a pipe").c_str(), 0600), 0); // opening it would wait for a writer
    cases.emplace_back("a pipe", dir_ / "a pipe");
    fs::create_symlink("loop", dir_ / "loop");
    cases.emplace_back("a link to itself", dir_ / "loop");
    const std::string locked = write(kA + "\tAncien\n");
    fs::permissions(locked, fs::perms::none);
    if (access(locked.c_str(), R_OK) != 0) // root reads it anyway
        cases.emplace_back("no permission", locked);
#endif
#ifdef __linux__
    // a regular file of size 0 whose first read fails
    fs::create_symlink("/proc/self/mem", dir_ / "read error");
    cases.emplace_back("read error", dir_ / "read error");
#endif
    for (const auto& [what, path] : cases) {
        SCOPED_TRACE(what);
        std::string warning;
        cg::SourceDescriptions d{{kB, "stale"}};
        EXPECT_NO_THROW(d = cg::readSearchNames(path.string(), warning));
        EXPECT_TRUE(d.empty());
        EXPECT_NE(warning, "");
        EXPECT_EQ(warning.find('\n'), std::string::npos);
    }
}

TEST(SearchNamesShipped, ElevenRowsNoProblemEachABundledSource) {
    const fs::path root = CG_SOURCE_DIR;
    std::string warning;
    const cg::SourceDescriptions d =
        cg::readSearchNames((root / "data" / "source-search-names.conf").string(), warning);
    EXPECT_EQ(warning, "");
    const cg::SourceDescriptions expected = {
        {"{EC8D7131-80C6-4B43-B77D-2B585B3772CE}", "SHOM 100 m depth, Gulf of Lion and Côte d'Azur"},
        {"{F8D0CFB0-4844-4A0D-A87E-3D9FBA78FFB8}", "SHOM 100 m depth, Saint-Martin, Saint-Barthélemy"},
        {"{337532FD-F42B-473B-81FE-313042EAD14F}", "SHOM Litto3D lidar depth, Finistère 2014"},
        {"{A24D9447-118F-4C65-B649-84F3DC66D88C}", "SHOM Litto3D lidar depth, Îles Éparses 2012"},
        {"{3A2124BF-365B-4347-B0B2-015A2F09FF9A}",
         "SHOM Litto3D lidar depth, Provence-Alpes-Côte d'Azur 2015"},
        {"{E57F0098-371E-4477-A23E-A6330FF9075D}", "SHOM Litto3D lidar depth, Réunion 2016"},
        {"{A60F19C2-D083-4272-8EE8-46D248B6D9F3}", "SHOM Litto3D lidar depth, Saint-Barthélemy 2019"},
        {"{DAA88925-58F8-4B43-BEE3-A9434C1CA070}",
         "IGN Argentina aerial photo (Buenos Aires, Paraná, towns)"},
        {"{AF0FBD2A-5DA4-4F10-939B-900D51734D6D}", "DGU orthophoto 2023 (Croatia, Primošten to Dubrovnik)"},
        {"{DC68C194-D140-4A88-8EC1-5EC3D459886D}", "DGU orthophoto 2024 (Croatia, Istria to Šibenik)"},
        {"{5F1C343C-5AE6-4B14-9C56-285AA0542819}", "Göteborgs Stad orthophoto 2025 (Gothenburg)"},
    };
    EXPECT_EQ(d, expected);
    std::set<std::string> bundled;
    const std::regex guidRe("\"guid\"\\s*:\\s*\"([^\"]*)\"");
    for (const auto& e : fs::recursive_directory_iterator(root / "data" / "sources")) {
        if (!e.path().filename().string().ends_with(".source.json"))
            continue;
        std::ifstream in(e.path(), std::ios::binary);
        const std::string json{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        std::smatch m;
        ASSERT_TRUE(std::regex_search(json, m, guidRe)) << e.path();
        bundled.insert(m[1]);
    }
    for (const auto& [guid, name] : d)
        EXPECT_TRUE(bundled.count(guid)) << name;
}

} // namespace
