// SPDX-License-Identifier: GPL-3.0-or-later
// The charts that wait for the one running download: what each entry carries and the rules that refuse a
// duplicate. No wx; the controller that starts the entries is JobController.
#pragma once

#include "cli_records.h"
#include "job_files.h"

#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace cg {

// One waiting chart: what JobController::start gets, its weather follow-up, the records it replaces.
struct QueueEntry {
    ChartRecord record; // a new chart: state Running in memory, saved Interrupted on disk
    RunKind kind = RunKind::Download;
    bool overwrite = true;
    std::optional<ChartRecord> followUp;    // the weather chart that runs right after it (state Running)
    std::vector<std::string> replaces;      // ids of records deleted once this entry has started
    bool newChart = false;                  // made by the New chart page and never started: Remove deletes it
    std::optional<EstimateTotals> estimate; // the New chart estimate at the press; nullopt = size unknown
};

// InQueue: same chart as a waiting entry; Running: same chart as the running job (or its follow-up);
// NameTaken: same name as a waiting or running chart; Full: kMaxQueued entries wait.
enum class QueueRefusal { None, InQueue, Running, NameTaken, Full };
inline constexpr std::size_t kMaxQueued = 20; // waiting entries; the running job does not count

// Same chart: equal id, or equal sourceGuid, overlayGuid, bbox (exact doubles: the same drawn area) and
// zooms.
bool sameChart(const ChartRecord& a, const ChartRecord& b);
// Same name: equal name, or one path of a.files equal to one of b.files (exact compare of the stored paths).
bool sameName(const ChartRecord& a, const ChartRecord& b);

class ChartQueue {
public:
    // Checks the candidate's record and follow-up against `active` (the running record and its pending
    // follow-up) and against every waiting record and follow-up. Order of the answer: Running, InQueue,
    // NameTaken, Full.
    QueueRefusal refusal(const QueueEntry& candidate, const std::vector<ChartRecord>& active) const;
    QueueRefusal push(QueueEntry e, const std::vector<ChartRecord>& active); // appends when refusal() == None
    std::optional<QueueEntry> pop();                                         // the oldest; nullopt when empty
    std::optional<QueueEntry> remove(const std::string& id); // the entry whose record.id == id
    bool contains(const std::string& id) const;              // record.id or followUp->id of a waiting entry
    std::deque<QueueEntry> takeAll();                        // empties the queue, oldest first
    const std::deque<QueueEntry>& entries() const { return q_; }
    bool empty() const { return q_.empty(); }
    std::size_t size() const { return q_.size(); }

private:
    std::deque<QueueEntry> q_;
};

} // namespace cg
