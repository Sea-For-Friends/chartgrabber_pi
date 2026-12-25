// The source-bounds.conf reader (src/core/plugin_conf.h boundsFrom) and the shipped data/source-bounds.conf:
// every bundled source is covered, every row parses, the boxes follow the "wider in doubt" rule.
#include "plugin_conf.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace cg {
namespace {

const std::string kA = "{7B743985-BC5F-4AB6-8915-AC5DBBB8F552}";
const std::string kB = "{51C1079B-B55D-4DF7-A410-ADC118F53AB1}";
const std::string kC = "{25dba489-d484-4a13-b65d-aba8967ff3da}";
const std::string kCUpper = "{25DBA489-D484-4A13-B65D-ABA8967FF3DA}";

SourceBounds parseBounds(const std::string& text, std::vector<std::string>& problems) {
    const ConfFile f = parseConf(text);
    EXPECT_TRUE(f.found);
    return boundsFrom(f, problems);
}

std::string slurp(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void expectBox(const BBox& b, double w, double s, double e, double n) {
    EXPECT_DOUBLE_EQ(b.west, w);
    EXPECT_DOUBLE_EQ(b.south, s);
    EXPECT_DOUBLE_EQ(b.east, e);
    EXPECT_DOUBLE_EQ(b.north, n);
}

TEST(SourceBounds, EveryKindIsReadWithItsBoxAndGlobalHasNone) {
    const std::string text = "format\t1\n" + kA + "\tsingle\t1.5\t-2.25\t3\t4.75\n" + kB + "\tglobal\n" + kC +
                             "\tpatchy\t-10\t-20\t30\t40\n" +
                             "{00000000-0000-0000-0000-000000000001}\tcoastal-strip\t5\t6\t7\t8\n" +
                             "{00000000-0000-0000-0000-000000000002}\tmulti\t1\t2\t3\t4\n";
    std::vector<std::string> problems;
    const SourceBounds b = parseBounds(text, problems);
    EXPECT_TRUE(problems.empty());
    ASSERT_EQ(b.size(), 5u);
    EXPECT_EQ(b.at(kA).kind, CoverageKind::Single);
    ASSERT_EQ(b.at(kA).boxes.size(), 1u);
    expectBox(b.at(kA).boxes[0], 1.5, -2.25, 3, 4.75);
    EXPECT_EQ(b.at(kB).kind, CoverageKind::Global);
    EXPECT_TRUE(b.at(kB).boxes.empty());
    EXPECT_EQ(b.at(kCUpper).kind, CoverageKind::Patchy);
    expectBox(b.at(kCUpper).boxes.at(0), -10, -20, 30, 40);
    EXPECT_EQ(b.at("{00000000-0000-0000-0000-000000000001}").kind, CoverageKind::CoastalStrip);
    expectBox(b.at("{00000000-0000-0000-0000-000000000001}").boxes.at(0), 5, 6, 7, 8);
    EXPECT_EQ(b.at("{00000000-0000-0000-0000-000000000002}").kind, CoverageKind::Multi);
}

TEST(SourceBounds, AGlobalRowIgnoresABoxAndColumnsAfterTheNorthValueAreIgnored) {
    std::vector<std::string> problems;
    const SourceBounds b =
        parseBounds(kA + "\tglobal\t1\t2\t3\t4\n" + kB + "\tsingle\t1\t2\t3\t4\tnote\tmore\n", problems);
    EXPECT_TRUE(problems.empty());
    EXPECT_TRUE(b.at(kA).boxes.empty());
    ASSERT_EQ(b.at(kB).boxes.size(), 1u);
    expectBox(b.at(kB).boxes[0], 1, 2, 3, 4);
}

TEST(SourceBounds, ARowsInAMultiRegionSourceAccumulateInFileOrderAndAPatchyOneToo) {
    const std::string text = "format\t1\n" + kA + "\tmulti\t10\t0\t11\t1\n" + kB + "\tpatchy\t1\t1\t2\t2\n" +
                             kA + "\tmulti\t-5\t-6\t-4\t-3\n" + kB + "\tpatchy\t3\t3\t4\t4\n" + kA +
                             "\tmulti\t20\t20\t21\t21\n";
    std::vector<std::string> problems;
    const SourceBounds b = parseBounds(text, problems);
    EXPECT_TRUE(problems.empty());
    ASSERT_EQ(b.at(kA).boxes.size(), 3u);
    expectBox(b.at(kA).boxes[0], 10, 0, 11, 1);
    expectBox(b.at(kA).boxes[1], -5, -6, -4, -3);
    expectBox(b.at(kA).boxes[2], 20, 20, 21, 21);
    ASSERT_EQ(b.at(kB).boxes.size(), 2u);
    expectBox(b.at(kB).boxes[1], 3, 3, 4, 4);
}

TEST(SourceBounds, ABoxThatCrossesThe180thMeridianAndTheLimitsOfTheRangesAreAccepted) {
    std::vector<std::string> problems;
    const SourceBounds b =
        parseBounds(kA + "\tsingle\t170\t-10\t-170\t10\n" + kB + "\tsingle\t-180\t-90\t180\t90\n", problems);
    EXPECT_TRUE(problems.empty());
    expectBox(b.at(kA).boxes.at(0), 170, -10, -170, 10);
    expectBox(b.at(kB).boxes.at(0), -180, -90, 180, 90);
}

TEST(SourceBounds, ALowerCaseGuidIsKeyedUpperCaseAndBomCrlfAndCommentsAreRead) {
    std::vector<std::string> problems;
    const SourceBounds b =
        parseBounds("\xEF\xBB\xBF# c\r\n\r\nformat\t1\r\n" + kC + "\tsingle\t1\t2\t3\t4\r\n", problems);
    EXPECT_TRUE(problems.empty());
    EXPECT_EQ(b.count(kCUpper), 1u);
    EXPECT_EQ(b.count(kC), 0u);
    expectBox(b.at(kCUpper).boxes.at(0), 1, 2, 3, 4);
}

TEST(SourceBounds, AGuidThatIsNotInTheFileIsNotThere) {
    std::vector<std::string> problems;
    const SourceBounds b = parseBounds(kA + "\tsingle\t1\t2\t3\t4\n", problems);
    EXPECT_EQ(b.count(kB), 0u);
    EXPECT_EQ(b.find(kB), b.end());
}

TEST(SourceBounds, EveryBadRowGivesOneProblemWithItsLineAndTheRowsAroundItSurvive) {
    struct Case {
        std::string row;
        std::string problem; // "" = accepted
    };
    const std::vector<Case> cases = {
        {"nonsense\tsingle\t1\t2\t3\t4", "line 3: not a GUID"},
        {kA, "line 3: unknown kind"},
        {kA + "\tcoast\t1\t2\t3\t4", "line 3: unknown kind"},
        {kA + "\tSingle\t1\t2\t3\t4", "line 3: unknown kind"},
        {kA + "\tsingle\t1\t2\t3", "line 3: no box"},
        {kA + "\tsingle", "line 3: no box"},
        {kA + "\tsingle\tx\t2\t3\t4", "line 3: no box"},
        {kA + "\tsingle\t1\ty\t3\t4", "line 3: no box"},
        {kA + "\tsingle\t1\t2\tz\t4", "line 3: no box"},
        {kA + "\tsingle\t1\t2\t3\tw", "line 3: no box"},
        {kA + "\tsingle\t1.5x\t2\t3\t4", "line 3: no box"},
        {kA + "\tsingle\t1\t2\t3\t4,5", "line 3: no box"},
        {kA + "\tsingle\t\t2\t3\t4", "line 3: no box"},
        {kA + "\tsingle\t-180.5\t2\t3\t4", "line 3: box out of range"},
        {kA + "\tsingle\t180.5\t2\t3\t4", "line 3: box out of range"},
        {kA + "\tsingle\t1\t2\t-180.5\t4", "line 3: box out of range"},
        {kA + "\tsingle\t1\t2\t180.5\t4", "line 3: box out of range"},
        {kA + "\tsingle\t1\t-90.5\t3\t4", "line 3: box out of range"},
        {kA + "\tsingle\t1\t2\t3\t90.5", "line 3: box out of range"},
        {kA + "\tsingle\t1\t5\t3\t4", "line 3: box out of range"},
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(c.row);
        std::vector<std::string> problems;
        const SourceBounds b = parseBounds(
            "format\t1\n" + kB + "\tsingle\t1\t2\t3\t4\n" + c.row + "\n" + kC + "\tglobal\n", problems);
        EXPECT_EQ(problems, std::vector<std::string>{c.problem});
        EXPECT_EQ(b.count(kA), 0u) << "the bad row is skipped";
        EXPECT_EQ(b.size(), 2u) << "the rows around it survive";
        EXPECT_EQ(b.count(kB), 1u);
        EXPECT_EQ(b.count(kCUpper), 1u);
    }
}

TEST(SourceBounds, ARowWithAnotherKindOrARepeatOfASingleOrGlobalSourceIsSkippedAndTheFirstWins) {
    const std::string text = "format\t1\n" + kA + "\tsingle\t1\t2\t3\t4\n" + kA + "\tmulti\t5\t6\t7\t8\n" +
                             kA + "\tsingle\t9\t10\t11\t12\n" + kB + "\tglobal\n" + kB + "\tglobal\n" + kB +
                             "\tpatchy\t1\t1\t2\t2\n" + kC + "\tmulti\t1\t1\t2\t2\n" + kC + "\tglobal\n";
    std::vector<std::string> problems;
    const SourceBounds b = parseBounds(text, problems);
    EXPECT_EQ(problems, (std::vector<std::string>{"line 3: kind differs from the first row of the GUID",
                                                  "line 4: repeated GUID", "line 6: repeated GUID",
                                                  "line 7: kind differs from the first row of the GUID",
                                                  "line 9: kind differs from the first row of the GUID"}));
    EXPECT_EQ(b.at(kA).kind, CoverageKind::Single);
    ASSERT_EQ(b.at(kA).boxes.size(), 1u);
    expectBox(b.at(kA).boxes[0], 1, 2, 3, 4);
    EXPECT_EQ(b.at(kB).kind, CoverageKind::Global);
    EXPECT_TRUE(b.at(kB).boxes.empty());
    EXPECT_EQ(b.at(kCUpper).kind, CoverageKind::Multi);
    EXPECT_EQ(b.at(kCUpper).boxes.size(), 1u);
}

TEST(SourceBounds, TheFormatLineAnotherFormatIsReadWithOneProblemAndABadOneToo) {
    struct Case {
        const char* head;
        std::vector<std::string> problems;
    };
    const std::vector<Case> cases = {
        {"", {}},
        {"format\t1\n", {}},
        {"format\t2\n", {"format 2 is newer than 1: read as format 1"}},
        {"format\tx\n", {"bad format line: read as format 1"}},
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(c.head);
        std::vector<std::string> problems;
        const SourceBounds b = parseBounds(std::string(c.head) + kA + "\tsingle\t1\t2\t3\t4\n", problems);
        EXPECT_EQ(problems, c.problems);
        EXPECT_EQ(b.size(), 1u) << "the rows are read anyway";
    }
}

// ---- the shipped file ----

struct Shipped {
    std::set<std::string> guids; // of data/sources
    SourceBounds bounds;
    std::size_t lines = 0;
    std::vector<std::string> problems;
};

Shipped loadShipped() {
    Shipped s;
    const std::filesystem::path root = CG_SOURCE_DIR;
    const std::regex guidRe("\"guid\"\\s*:\\s*\"([^\"]*)\"");
    for (const auto& e : std::filesystem::recursive_directory_iterator(root / "data" / "sources")) {
        const std::string n = e.path().filename().string();
        if (n.size() < 12 || n.compare(n.size() - 12, 12, ".source.json") != 0)
            continue;
        const std::string json = slurp(e.path());
        std::smatch g;
        EXPECT_TRUE(std::regex_search(json, g, guidRe)) << n;
        s.guids.insert(g[1]);
    }
    const ConfFile conf = readConf((root / "data" / "source-bounds.conf").string());
    EXPECT_TRUE(conf.found);
    EXPECT_EQ(conf.format, 1);
    s.lines = conf.rows.size();
    s.bounds = boundsFrom(conf, s.problems);
    return s;
}

TEST(SourceBounds, EveryBundledSourceIsInTheShippedFileAndEveryRowOfTheFileParses) {
    const Shipped s = loadShipped();
    EXPECT_TRUE(s.problems.empty()) << s.problems.size() << " problems, the first: " << s.problems.at(0);
    std::set<std::string> listed;
    for (const auto& kv : s.bounds)
        listed.insert(kv.first);
    for (const std::string& g : s.guids)
        EXPECT_EQ(listed.count(g), 1u) << "bundled source without bounds or a global row: " << g;
    for (const std::string& g : listed)
        EXPECT_EQ(s.guids.count(g), 1u) << "bounds for a source that is not bundled: " << g;
    EXPECT_EQ(listed.size(), 136u);
    EXPECT_EQ(s.lines, 211u) << "every row of the file is used: none skipped, none repeated";
}

TEST(SourceBounds, TheShippedKindsAndBoxCountsMatchTheirClasses) {
    const Shipped s = loadShipped();
    std::size_t single = 0, multi = 0, patchy = 0, strip = 0, global = 0, boxes = 0;
    for (const auto& kv : s.bounds) {
        const SourceCoverage& c = kv.second;
        boxes += c.boxes.size();
        switch (c.kind) {
        case CoverageKind::Single:
            ++single;
            EXPECT_EQ(c.boxes.size(), 1u) << kv.first;
            break;
        case CoverageKind::Multi:
            ++multi;
            EXPECT_GE(c.boxes.size(), 2u) << kv.first;
            break;
        case CoverageKind::Patchy:
            ++patchy;
            EXPECT_GE(c.boxes.size(), 1u) << kv.first;
            break;
        case CoverageKind::CoastalStrip:
            ++strip;
            EXPECT_GE(c.boxes.size(), 1u) << kv.first;
            break;
        case CoverageKind::Global:
            ++global;
            EXPECT_TRUE(c.boxes.empty()) << kv.first;
            break;
        }
    }
    EXPECT_EQ(single, 75u);
    EXPECT_EQ(multi, 13u);
    EXPECT_EQ(patchy, 14u);
    EXPECT_EQ(strip, 18u);
    EXPECT_EQ(global, 16u);
    EXPECT_EQ(boxes, 211u - 16u);
}

TEST(SourceBounds, EveryShippedBoxIsInsideTheMapAndHasAreaAndNoLatitudeIsBeyondTheWebMercatorLimit) {
    const Shipped s = loadShipped();
    for (const auto& kv : s.bounds)
        for (const BBox& b : kv.second.boxes) {
            SCOPED_TRACE(kv.first);
            EXPECT_GE(b.west, -180);
            EXPECT_LE(b.east, 180);
            EXPECT_GE(b.south, -85.06);
            EXPECT_LE(b.north, 85.06);
            EXPECT_LT(b.south, b.north);
            EXPECT_NE(b.west, b.east);
        }
}

// Literals from the source-bounds table and its measured box: box = union of both + 0.1 degrees, where the
// overview was full or not measured the table box + 0.1, latitude clamped to 85.06, a crossing box kept.
TEST(SourceBounds, TheShippedBoxesFollowTheWiderInDoubtRule) {
    const Shipped s = loadShipped();
    struct Case {
        const char* what;
        const char* guid;
        CoverageKind kind;
        BBox first;
    };
    const std::vector<Case> cases = {
        {"the measured box is wider than the table box [110.8 20.9 116 25]: the measured one + 0.1",
         "{6E6A0E91-A076-4651-A530-F7C579910F34}",
         CoverageKind::Single,
         {109.588, 19.211, 118.225, 27.159}},
        {"measured inside the table box [1.06 38.52 4.44 40.2]: the table box + 0.1",
         "{0C31D17C-5FAB-4A03-AC03-16BD45326219}",
         CoverageKind::Single,
         {0.96, 38.42, 4.54, 40.3}},
        {"nothing measured [-70.6 10.9 38.26 70.59]: the table box + 0.1",
         "{51385452-EFA1-4B30-8D8A-606F7F35DF54}",
         CoverageKind::Patchy,
         {-70.7, 10.8, 38.36, 70.69}},
        {"a box crossing 180 [128.5 -28.52 -123.5 24.37] stays crossing",
         "{F12728E1-8C83-4B3C-9763-E0651ED9371C}",
         CoverageKind::Patchy,
         {128.4, -28.62, -123.4, 24.47}},
        {"north 85.06 is not widened beyond the limit; east is measured 43.594 + 0.1",
         "{91D4F1B4-A7CD-4FC8-95F1-637609068FB2}",
         CoverageKind::Single,
         {-36.6, 14.4, 43.694, 85.06}},
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(c.what);
        const auto it = s.bounds.find(c.guid);
        ASSERT_NE(it, s.bounds.end());
        EXPECT_EQ(it->second.kind, c.kind);
        ASSERT_FALSE(it->second.boxes.empty());
        expectBox(it->second.boxes[0], c.first.west, c.first.south, c.first.east, c.first.north);
    }
    const SourceCoverage& multi = s.bounds.at("{A24D9447-118F-4C65-B649-84F3DC66D88C}");
    EXPECT_EQ(multi.kind, CoverageKind::Multi);
    ASSERT_EQ(multi.boxes.size(), 5u);
    expectBox(multi.boxes[0], 39, -22.2, 40.4, -20.8);
    expectBox(multi.boxes[4], 53.9, -16.52, 55.14, -15.26);
    EXPECT_EQ(s.bounds.at("{51C1079B-B55D-4DF7-A410-ADC118F53AB1}").kind, CoverageKind::Global);
}

} // namespace
} // namespace cg
