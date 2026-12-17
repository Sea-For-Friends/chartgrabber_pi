// SPDX-License-Identifier: GPL-3.0-or-later
#include "chart_queue.h"

#include <algorithm>
#include <utility>

namespace cg {

bool sameChart(const ChartRecord& a, const ChartRecord& b) {
    return a.id == b.id || (a.sourceGuid == b.sourceGuid && a.overlayGuid == b.overlayGuid &&
                            a.bbox.west == b.bbox.west && a.bbox.south == b.bbox.south &&
                            a.bbox.east == b.bbox.east && a.bbox.north == b.bbox.north && a.zooms == b.zooms);
}

bool sameName(const ChartRecord& a, const ChartRecord& b) {
    return a.name == b.name || std::ranges::any_of(a.files, [&](const std::string& f) {
               return std::ranges::find(b.files, f) != b.files.end();
           });
}

namespace {

// The records of an entry: the chart and, when it has one, its follow-up.
std::vector<const ChartRecord*> recordsOf(const QueueEntry& e) {
    std::vector<const ChartRecord*> r{&e.record};
    if (e.followUp)
        r.push_back(&*e.followUp);
    return r;
}

} // namespace

QueueRefusal ChartQueue::refusal(const QueueEntry& candidate, const std::vector<ChartRecord>& active) const {
    const std::vector<const ChartRecord*> mine = recordsOf(candidate);
    const auto any = [&](auto&& pred) {
        return std::ranges::any_of(mine, [&](const ChartRecord* c) { return pred(*c); });
    };
    if (any([&](const ChartRecord& c) {
            return std::ranges::any_of(active, [&](const ChartRecord& a) { return sameChart(c, a); });
        }))
        return QueueRefusal::Running;
    if (any([&](const ChartRecord& c) {
            return std::ranges::any_of(q_, [&](const QueueEntry& w) {
                return std::ranges::any_of(recordsOf(w),
                                           [&](const ChartRecord* r) { return sameChart(c, *r); });
            });
        }))
        return QueueRefusal::InQueue;
    if (any([&](const ChartRecord& c) {
            return std::ranges::any_of(active, [&](const ChartRecord& a) { return sameName(c, a); }) ||
                   std::ranges::any_of(q_, [&](const QueueEntry& w) {
                       return std::ranges::any_of(recordsOf(w),
                                                  [&](const ChartRecord* r) { return sameName(c, *r); });
                   });
        }))
        return QueueRefusal::NameTaken;
    return q_.size() >= kMaxQueued ? QueueRefusal::Full : QueueRefusal::None;
}

QueueRefusal ChartQueue::push(QueueEntry e, const std::vector<ChartRecord>& active) {
    const QueueRefusal r = refusal(e, active);
    if (r == QueueRefusal::None)
        q_.push_back(std::move(e));
    return r;
}

std::optional<QueueEntry> ChartQueue::pop() {
    if (q_.empty())
        return std::nullopt;
    QueueEntry e = std::move(q_.front());
    q_.pop_front();
    return e;
}

std::optional<QueueEntry> ChartQueue::remove(const std::string& id) {
    const auto it = std::ranges::find(q_, id, [](const QueueEntry& e) { return e.record.id; });
    if (it == q_.end())
        return std::nullopt;
    QueueEntry e = std::move(*it);
    q_.erase(it);
    return e;
}

bool ChartQueue::contains(const std::string& id) const {
    return std::ranges::any_of(
        q_, [&](const QueueEntry& e) { return e.record.id == id || (e.followUp && e.followUp->id == id); });
}

std::deque<QueueEntry> ChartQueue::takeAll() {
    return std::exchange(q_, {});
}

} // namespace cg
