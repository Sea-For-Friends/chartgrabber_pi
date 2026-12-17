// SPDX-License-Identifier: GPL-3.0-or-later
// The queue model: which charts count as the same, which names clash, the order of the answers and the
// limit of waiting charts. No wx.
#include "chart_queue.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace cg;

namespace {

// A chart of its own: id, name, one file named after it and a box that moves with `west`.
ChartRecord chartOf(const std::string& id, const std::string& name, double west = 1.0) {
    ChartRecord r;
    r.id = id;
    r.name = name;
    r.sourceGuid = "{aaaa}";
    r.overlayGuid = "{bbbb}";
    r.bbox = {west, 50.25, west + 2.125, 51.0};
    r.zooms = {8, 9};
    r.files = {"/charts/" + name + ".mbtiles"};
    return r;
}

QueueEntry entryOf(ChartRecord r) {
    QueueEntry e;
    e.record = std::move(r);
    return e;
}

QueueEntry withFollowUp(ChartRecord r, ChartRecord next) {
    QueueEntry e = entryOf(std::move(r));
    e.followUp = std::move(next);
    return e;
}

const std::string kCyr = "\xD0\x9A\xD0\xB0\xD1\x80\xD1\x82\xD0\xB0"; // "Карта"

} // namespace

TEST(ChartQueueTest, PopTakesTheOldestAndRemoveAndTakeAllKeepTheRestInOrder) {
    ChartQueue q;
    EXPECT_FALSE(q.pop().has_value());
    EXPECT_FALSE(q.remove("x").has_value());
    // ids and names are not in sorted order
    ASSERT_EQ(q.push(entryOf(chartOf("e3", "Zulu", 1)), {}), QueueRefusal::None);
    ASSERT_EQ(q.push(entryOf(chartOf("e1", "Alpha", 10)), {}), QueueRefusal::None);
    ASSERT_EQ(q.push(withFollowUp(chartOf("e2", "Mike", 20), chartOf("w2", "Mike weather", 20)), {}),
              QueueRefusal::None);
    ASSERT_EQ(q.push(entryOf(chartOf("e4", "Bravo", 30)), {}), QueueRefusal::None);
    EXPECT_EQ(q.size(), 4u);
    EXPECT_FALSE(q.empty());
    EXPECT_TRUE(q.contains("e1"));
    EXPECT_TRUE(q.contains("w2")) << "a waiting follow-up counts";
    EXPECT_FALSE(q.contains("w9"));

    const auto removed = q.remove("e2");
    ASSERT_TRUE(removed.has_value());
    EXPECT_EQ(removed->record.id, "e2");
    ASSERT_TRUE(removed->followUp.has_value());
    EXPECT_EQ(removed->followUp->id, "w2");
    EXPECT_FALSE(q.contains("w2"));
    EXPECT_FALSE(q.remove("w2").has_value()) << "remove takes a record id, not a follow-up id";
    EXPECT_EQ(q.size(), 3u);

    ASSERT_EQ(q.pop()->record.id, "e3");
    ASSERT_EQ(q.push(entryOf(chartOf("e5", "Echo", 40)), {}), QueueRefusal::None);
    const std::deque<QueueEntry> all = q.takeAll();
    ASSERT_EQ(all.size(), 3u);
    EXPECT_EQ(all[0].record.id, "e1");
    EXPECT_EQ(all[1].record.id, "e4");
    EXPECT_EQ(all[2].record.id, "e5");
    EXPECT_TRUE(q.empty());
    EXPECT_EQ(q.size(), 0u);
    EXPECT_FALSE(q.pop().has_value());
    EXPECT_FALSE(q.contains("e1"));
}

namespace {
struct RefusalRow {
    const char* name;
    std::vector<ChartRecord> active;
    std::vector<QueueEntry> waiting;
    QueueEntry candidate;
    QueueRefusal expected;
};
} // namespace

TEST(ChartQueueTest, EachRuleAnswersItsRefusal) {
    const ChartRecord run = chartOf("r1", "Run", 1);
    const ChartRecord runFollow = chartOf("rw", "Run weather", 1);
    const ChartRecord wait = chartOf("q1", "Wait", 10);
    const ChartRecord waitFollow = chartOf("qw", "Wait weather", 10);
    // the same area as `run` under another id, name and file
    ChartRecord sameArea = chartOf("n1", "Other", 1);
    // a path with Cyrillic, a space and a quote, shared by two charts with different names
    const std::string odd = "/charts/" + kCyr + " d'x/shared.mbtiles";
    ChartRecord sharesFile = chartOf("n2", "Fresh", 50);
    sharesFile.files = {"/charts/own.mbtiles", odd};
    ChartRecord holdsFile = chartOf("q2", "Holder", 60);
    holdsFile.files = {odd};
    ChartRecord cyrA = chartOf("n3", kCyr, 70), cyrB = chartOf("q3", kCyr, 80);

    ChartRecord eastMoved = sameArea;
    eastMoved.bbox.east += 1e-9;
    ChartRecord zoomsMoved = sameArea;
    zoomsMoved.zooms = {8, 10};
    ChartRecord overlayMoved = sameArea;
    overlayMoved.overlayGuid = "{cccc}";
    ChartRecord sourceMoved = sameArea;
    sourceMoved.sourceGuid = "{dddd}";
    ChartRecord caseMoved = chartOf("n4", "wait", 90); // "wait" is not "Wait": the compare is exact

    ChartRecord sameAreaAsWait = chartOf("n5", "Third", 10);

    const std::vector<RefusalRow> rows = {
        {"unrelated chart", {run}, {entryOf(wait)}, entryOf(chartOf("n0", "Plain", 100)), QueueRefusal::None},
        {"equal id as the running chart",
         {run},
         {},
         entryOf(chartOf("r1", "Renamed", 5)),
         QueueRefusal::Running},
        {"same area as the running chart", {run}, {}, entryOf(sameArea), QueueRefusal::Running},
        {"same area as the pending follow-up",
         {run, runFollow},
         {},
         entryOf(chartOf("n6", "Again", 1)),
         QueueRefusal::Running},
        {"follow-up of the candidate is the running chart",
         {run},
         {},
         withFollowUp(chartOf("n7", "Seven", 110), sameArea),
         QueueRefusal::Running},
        {"east edge differs", {run}, {}, entryOf(eastMoved), QueueRefusal::None},
        {"zooms differ", {run}, {}, entryOf(zoomsMoved), QueueRefusal::None},
        {"overlay differs", {run}, {}, entryOf(overlayMoved), QueueRefusal::None},
        {"source differs", {run}, {}, entryOf(sourceMoved), QueueRefusal::None},
        {"equal id as a waiting chart",
         {run},
         {entryOf(wait)},
         entryOf(chartOf("q1", "Else", 120)),
         QueueRefusal::InQueue},
        {"same area as a waiting chart",
         {run},
         {entryOf(wait)},
         entryOf(sameAreaAsWait),
         QueueRefusal::InQueue},
        {"equal id as a waiting follow-up",
         {run},
         {withFollowUp(wait, waitFollow)},
         entryOf(chartOf("qw", "Else", 130)),
         QueueRefusal::InQueue},
        {"follow-up of the candidate is waiting",
         {run},
         {entryOf(wait)},
         withFollowUp(chartOf("n8", "Eight", 140), sameAreaAsWait),
         QueueRefusal::InQueue},
        {"equal name as the running chart",
         {run},
         {},
         entryOf(chartOf("n9", "Run", 150)),
         QueueRefusal::NameTaken},
        {"equal name as a waiting chart",
         {run},
         {entryOf(wait)},
         entryOf(chartOf("n10", "Wait", 160)),
         QueueRefusal::NameTaken},
        {"equal non-ASCII name", {run}, {entryOf(cyrB)}, entryOf(cyrA), QueueRefusal::NameTaken},
        {"equal name as a waiting follow-up",
         {run},
         {withFollowUp(wait, waitFollow)},
         entryOf(chartOf("n11", "Wait weather", 170)),
         QueueRefusal::NameTaken},
        {"a shared file with a space and a quote",
         {run},
         {entryOf(holdsFile)},
         entryOf(sharesFile),
         QueueRefusal::NameTaken},
        {"a name that differs only in case", {run}, {entryOf(wait)}, entryOf(caseMoved), QueueRefusal::None},
    };
    for (const RefusalRow& row : rows) {
        SCOPED_TRACE(row.name);
        ChartQueue q;
        for (const QueueEntry& w : row.waiting)
            ASSERT_EQ(q.push(w, row.active), QueueRefusal::None);
        EXPECT_EQ(q.refusal(row.candidate, row.active), row.expected);
        const std::size_t before = q.size();
        EXPECT_EQ(q.push(row.candidate, row.active), row.expected);
        EXPECT_EQ(q.size(), before + (row.expected == QueueRefusal::None ? 1u : 0u))
            << "only an accepted entry is appended";
    }
}

TEST(ChartQueueTest, TheTwentyFirstWaitingChartIsRefusedAndAFreedPlaceTakesAnother) {
    ChartQueue q;
    for (std::size_t i = 0; i < kMaxQueued; ++i)
        ASSERT_EQ(
            q.push(entryOf(chartOf("e" + std::to_string(i), "Chart " + std::to_string(i), 3.0 * i)), {}),
            QueueRefusal::None)
            << i;
    EXPECT_EQ(q.size(), 20u);
    const QueueEntry late = entryOf(chartOf("late", "Late", 90));
    EXPECT_EQ(q.refusal(late, {}), QueueRefusal::Full);
    EXPECT_EQ(q.push(late, {}), QueueRefusal::Full);
    EXPECT_EQ(q.size(), 20u);
    ASSERT_TRUE(q.remove("e7").has_value());
    EXPECT_EQ(q.push(late, {}), QueueRefusal::None);
    EXPECT_EQ(q.size(), 20u);
    EXPECT_EQ(q.entries().back().record.id, "late");
}

TEST(ChartQueueTest, TheAnswerOrderIsRunningThenInQueueThenNameTakenThenFull) {
    const ChartRecord run = chartOf("r1", "Run", 1);
    ChartQueue q;
    for (std::size_t i = 0; i < kMaxQueued; ++i)
        ASSERT_EQ(
            q.push(entryOf(chartOf("e" + std::to_string(i), "Chart " + std::to_string(i), 3.0 * (i + 1))),
                   {run}),
            QueueRefusal::None);
    // equals the running chart by id, a waiting chart by area and by name, and the queue is full
    ChartRecord all = chartOf("r1", "Chart 0", 3.0);
    EXPECT_EQ(q.refusal(entryOf(all), {run}), QueueRefusal::Running);
    all.id = "x";
    EXPECT_EQ(q.refusal(entryOf(all), {run}), QueueRefusal::InQueue);
    all.bbox.west = 500; // another area, the name is still taken
    EXPECT_EQ(q.refusal(entryOf(all), {run}), QueueRefusal::NameTaken);
    all.name = "Free";
    all.files = {"/charts/Free.mbtiles"};
    EXPECT_EQ(q.refusal(entryOf(all), {run}), QueueRefusal::Full);
}
