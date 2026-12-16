// SPDX-License-Identifier: GPL-3.0-or-later
// The geometry of the coverage drawing (src/core/coverage_draw.h): boxes across the 180th meridian and the
// hatch lines with holes. Expected values are worked out by hand on small rectangles.
#include "coverage_draw.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <set>
#include <vector>

namespace cg {
namespace {

void expectBox(const BBox& b, double w, double s, double e, double n) {
    EXPECT_DOUBLE_EQ(b.west, w);
    EXPECT_DOUBLE_EQ(b.south, s);
    EXPECT_DOUBLE_EQ(b.east, e);
    EXPECT_DOUBLE_EQ(b.north, n);
}

void expectSegment(const PixSegment& s, double x0, double y0, double x1, double y1) {
    EXPECT_NEAR(s.x0, x0, 1e-9);
    EXPECT_NEAR(s.y0, y0, 1e-9);
    EXPECT_NEAR(s.x1, x1, 1e-9);
    EXPECT_NEAR(s.y1, y1, 1e-9);
}

// The segments of the line x + y = c.
std::vector<PixSegment> onLine(const std::vector<PixSegment>& all, double c) {
    std::vector<PixSegment> out;
    for (const PixSegment& s : all)
        if (std::abs(s.x0 + s.y0 - c) < 1e-6)
            out.push_back(s);
    return out;
}

// 45 degree lines 10 pixels apart (measured across the lines) are 10 * sqrt(2) apart in x + y; this spacing
// makes them exactly 10 apart.
const double kSpacing = 10 / std::sqrt(2.0);

TEST(CoverageDraw, ABoxThatDoesNotCrossThe180thMeridianIsReturnedAsItIs) {
    const auto parts = splitAtAntimeridian({-20, -5, 30, 8});
    ASSERT_EQ(parts.size(), 1u);
    expectBox(parts[0], -20, -5, 30, 8);
}

TEST(CoverageDraw, ABoxWithWestAboveEastBecomesTwoBoxesAtThe180thMeridian) {
    const auto parts = splitAtAntimeridian({170, -12, -165.5, 7});
    ASSERT_EQ(parts.size(), 2u);
    expectBox(parts[0], 170, -12, 180, 7);
    expectBox(parts[1], -180, -12, -165.5, 7);
}

TEST(CoverageDraw, ABoxAcrossTheWrapLongitudeIsCutThereAndEachPieceKeepsAGapFromIt) {
    const auto parts = splitAtLongitude({-125, 25, -66, 49}, -80, 0.5);
    ASSERT_EQ(parts.size(), 2u);
    expectBox(parts[0], -125, 25, -80.5, 49);
    expectBox(parts[1], -79.5, 25, -66, 49);
}

TEST(CoverageDraw, ABoxThatOnlyTouchesTheWrapLongitudeIsMovedOffItAndOthersStayAsTheyAre) {
    auto parts = splitAtLongitude({-125, 25, -80, 49}, -80, 0.5);
    ASSERT_EQ(parts.size(), 1u);
    expectBox(parts[0], -125, 25, -80.5, 49);
    parts = splitAtLongitude({-80, 25, -66, 49}, -80, 0.5);
    ASSERT_EQ(parts.size(), 1u);
    expectBox(parts[0], -79.5, 25, -66, 49);
    parts = splitAtLongitude({-70, 25, -66, 49}, -80, 0.5);
    ASSERT_EQ(parts.size(), 1u);
    expectBox(parts[0], -70, 25, -66, 49);
    parts = splitAtLongitude({-80.2, 25, -79.9, 49}, -80, 0.5); // narrower than the gap: never inverted
    ASSERT_EQ(parts.size(), 2u);
    expectBox(parts[0], -80.2, 25, -80.2, 49);
    expectBox(parts[1], -79.9, 25, -79.9, 49);
}

TEST(CoverageDraw, HatchLinesRiseToTheRightTenPixelsApartAndStopAtTheRectangle) {
    // 20 x 19 pixels, no holes: lines x + y = 10, 20, 30 (the next, 40, is beyond 20 + 19).
    const auto segs = hatchOutside(20, 19, {}, kSpacing);
    ASSERT_EQ(segs.size(), 3u);
    expectSegment(segs[0], 0, 10, 10, 0);
    expectSegment(segs[1], 1, 19, 20, 0);
    expectSegment(segs[2], 11, 19, 20, 10);
}

TEST(CoverageDraw, AHoleCutsTheLinesThatCrossItAndLeavesTheOnesThatOnlyMissIt) {
    // Hole x 3..15, y 8..15. Line 10 passes the hole's left edge before it reaches y 15: untouched. Line 20
    // is inside the hole for x 5..12. Line 30 touches the corner (15, 15) only.
    const auto segs = hatchOutside(20, 19, {{3, 8, 15, 15}}, kSpacing);
    ASSERT_EQ(segs.size(), 4u);
    expectSegment(segs[0], 0, 10, 10, 0);
    expectSegment(segs[1], 1, 19, 5, 15);
    expectSegment(segs[2], 12, 8, 20, 0);
    expectSegment(segs[3], 11, 19, 20, 10);
}

TEST(CoverageDraw, HolesGivenUnsortedNestedOrOverlappingCutOneGapEach) {
    // Line x + y = 20 over x 1..20; holes are full height. 2..9 holds 4..6; 8..11 overlaps 2..9; 15..17 is
    // apart.
    const std::vector<PixRect> holes{{15, 0, 17, 20}, {4, 0, 6, 20}, {8, 0, 11, 20}, {2, 0, 9, 20}};
    const auto segs = onLine(hatchOutside(20, 19, holes, kSpacing), 20);
    ASSERT_EQ(segs.size(), 3u);
    expectSegment(segs[0], 1, 19, 2, 18);
    expectSegment(segs[1], 11, 9, 15, 5);
    expectSegment(segs[2], 17, 3, 20, 0);
}

TEST(CoverageDraw, AHoleThatCoversTheWholeRectangleLeavesNoLine) {
    EXPECT_TRUE(hatchOutside(20, 19, {{0, 0, 20, 19}}, kSpacing).empty());
}

TEST(CoverageDraw, ARectangleWithNoSizeHasNoLines) {
    EXPECT_TRUE(hatchOutside(0, 19, {}, kSpacing).empty());
    EXPECT_TRUE(hatchOutside(20, 0, {}, kSpacing).empty());
}

// A full HD canvas with one box in the middle: the lines of the cost estimate.
TEST(CoverageDraw, AFullHdCanvasGets212LinesAndAtMostTwoSegmentsEach) {
    const auto segs = hatchOutside(1920, 1080, {{600, 300, 1200, 800}}, 10);
    std::set<long> lines;
    for (const PixSegment& s : segs)
        lines.insert(std::lround((s.x0 + s.y0) * 1000));
    EXPECT_EQ(lines.size(), 212u);
    EXPECT_EQ(segs.size(), 290u); // 78 of the lines cross the box and are cut in two
}

} // namespace
} // namespace cg
