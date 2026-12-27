// SPDX-License-Identifier: GPL-3.0-or-later
// JobController: the one running job (download or build from saved tiles), its progress strip, stall
// retries, data budget, chart registration and the OpenCPN shutdown rule. GUI thread only; needs a display
// and OpenCPN, so it is proven by the window tests (tests/job_controller_test.cpp).
#pragma once

#include "chart_queue.h"
#include "cli_runner.h"
#include "folder_id.h"
#include "job_files.h"
#include "job_progress.h"
#include "progress_strip.h"
#include "queue_row.h"
#include "rescan_throttle.h"
#include "settings.h"

#include <wx/arrstr.h>
#include <wx/event.h>
#include <wx/timer.h>
#include <wx/weakref.h>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

class AreaTool;
class ConfigStore;
class Look;

// The OS whose file-name rule applies (a job writes another file name only for Windows); the default
// is the host. A test seam.
cg::Os& swapOs();
// The size and the modification time (seconds since 1970 UTC) of a file; nullopt when it does not exist.
std::optional<cg::StaleFile> statFile(const std::string& p);
// Removes one file from the disk (wxRemoveFile by default); false when it stays. A test seam.
std::function<bool(const std::string&)>& fileRemover();
// The directory identity of a folder (cg::folderId by default); a test seam.
cg::FolderIdFn& folderIdProbe();
// True once OpenCPN reported 5.x with x < 14 (its chart list update runs on the calling thread); default
// false.
bool& staleDropAllowed();
// The state of OpenCPN's chart list file (statFile by default); a test seam.
std::function<std::optional<cg::StaleFile>(const std::string&)>& chartListStat();
// The clock of the chart-list update throttle, in milliseconds (steady); a test seam.
std::function<std::int64_t()>& rescanClockMs();

class JobController : private wxEvtHandler {
public:
    JobController(ConfigStore& config, const Look& look, AreaTool& area); // creates no window
    // What start() passes to resolveCli; production keeps the defaults, tests set a temp path and
    // PATH.
    std::vector<std::string> cliDefaultPaths = hostCliPaths();
    std::optional<std::string> cliPathEnv; // nullopt = the PATH variable
    ~JobController(); // closing_, timers, hooks cleared, runner reset, record saved, strip deleted

    bool busy() const { return phase_ != Phase::Idle; } // from start() until the result is shown
    // Precondition !busy() (else logged and ignored). Reads the settings fresh; the job file is
    // jobsDir()/record.id/job.ini. Sets record.state = Running, saves it, then starts the child.
    void start(cg::ChartRecord record, cg::RunKind kind, bool overwrite);
    // Download, or Update with the saved date when the record has an unfinished update: what every Resume
    // starts.
    static cg::RunKind resumeKind(const cg::ChartRecord& r);
    // The live row of My charts; nullopt when not busy. Polled once a second by MyChartsPanel.
    std::optional<cg::LiveProgress> live() const;
    enum class Submit { Started, Queued, Refused, Closing };
    // Idle: starts the entry now (its follow-up is kept as the weather chart that runs next; entry.replaces
    // are deleted once the job runs). Busy (also while "Update all weather charts" runs): appends it to the
    // waiting charts; it starts by itself when the job before it (and its follow-up) has ended. Started also
    // when the start failed at once (the result shows it, as start() does). Refused: queueRefusal() is not
    // None, nothing changed. Closing: during ~JobController, nothing done.
    Submit submit(cg::QueueEntry entry);
    // What submit would answer now, without changing anything; None when idle.
    cg::QueueRefusal queueRefusal(const cg::QueueEntry& candidate) const;
    // Removes a WAITING entry by its record id; false when none waits with that id. A new chart's record and
    // job directory (also its follow-up's) are deleted; any other entry's record stays as it is on disk.
    bool removeQueued(const std::string& id);
    // Like stop() but the waiting charts stay: the chart ends Interrupted, its follow-up is dropped and the
    // next waiting chart starts when the child has exited. Ignored when idle.
    void stopAndStartNext();
    // The running row and the waiting rows for the strip's queue line and list.
    using QueueRow = ::QueueRow;
    std::vector<QueueRow>
    queueRows() const; // empty when nothing waits; else the running row, then the waiting
    // The sum of the waiting charts' estimates (unknown ones count 0); zero when nothing waits.
    cg::EstimateTotals queuedEstimates() const;
    bool
    isQueued(const std::string& id) const; // a waiting record or follow-up id, or the running job's follow-up
    std::function<void()> onQueueChanged;  // after every change of queueRows(); cleared in ~JobController
    // Plugin start: removes the stale files of Windows updates; one rescan 120 s later when something was
    // removed.
    void cleanupStaleAtStart();
    // Windows: files of a deleted chart that could not be removed (OpenCPN holds them). They are kept in the
    // plugin's own list and removed by the same stale rules as every other stale file.
    void adoptStale(const std::vector<cg::StaleFile>& files);
    // The one way to update OpenCPN's chart list: remembers the folders `extraDirs` (written files) and saves
    // them in the OpenCPN config; on 5.14+ at most one update per 30 s (later requests merge), none while the
    // Options dialog is shown; on 5.10 / 5.12 at once.
    void requestRescan(const std::vector<std::string>& extraDirs = {}, bool startUpdate = false);
    // "Update all weather charts": each chart as start(r, Download, true), one after
    // another; one rescan after the last and one result. Precondition !busy() (else logged and ignored);
    // empty is ignored.
    void startBatch(std::vector<cg::ChartRecord> charts);
    void stop(); // user Stop; also cancels a retry countdown and, once offered, forces the stop

    std::function<void()> onChartsChanged;        // after every saveChart of the job
    std::function<void(bool busy)> onBusyChanged; // on every busy() change
    std::function<void()> onChartListUpdated;     // right after UpdateChartDBInplace
    std::function<void()> onPreferences;          // the strip's "Preferences..." button (StartFailed)

private:
    enum class Phase { Idle, Checking, Running, RetryWait, Stopping };
    using Buttons = std::vector<std::pair<wxString, std::function<void()>>>;

    bool beginRun();
    void continueStart(const std::string& cli, const cg::Settings& cliSettings, const std::string& iniPath,
                       cg::RunKind kind, bool overwrite);
    void onRecord(const cg::StdoutRecord& r);
    void onStderr(const cg::StderrLine& l);
    void onExit(int exitCode);
    void onTick(wxTimerEvent&);
    void onStaleTimer(wxTimerEvent&);
    void onRescanTimer(wxTimerEvent&);
    // every chart list call of the plugin; askAgain: an unsaved one is made again at the next start
    void updateChartList(const wxArrayString& dirs, bool askAgain = true);
    void doRescan();
    // Releases files OpenCPN holds by one pair of chart list updates; returns those that remain.
    std::vector<cg::StaleFile> dropStale(std::vector<cg::StaleFile> stale);
    bool releaseStale(const std::vector<cg::ChartRecord>& charts, const std::vector<cg::StaleFile>& orphans);
    bool sweepStale(bool countFailures = false);
    bool isPending(const std::string& path) const;
    void swapOutputs(const std::string& iniPath, bool overwrite);
    void abandonSwap();
    void completeSwap();
    void requestTerminate();
    void finishJob(cg::Outcome outcome);
    enum class BatchEnd { Updated, Unchanged, Failed, Busy, NotStarted };
    bool
    batchNext(BatchEnd how, bool stop, const wxString& reason = {},
              const Buttons& buttons = {}); // true = the batch took over (next chart started or result shown)
    void finishBatch(const wxString& reason, const Buttons& buttons);
    void rescanChartList(const std::vector<std::string>& files);
    void startFailed(const std::string& why, const wxString& headline = wxString(), bool keepQueue = false);
    void saveRecord();
    void addMessage(std::string line); // one Details line (the last 200 are kept)
    void pushDetails();                // Details of the strip, when they changed since the last push
    void addPictureLine(const std::string& guid,
                        std::string line); // addMessage, or replace this GUID's earlier picture line
    void stampDone();                      // record_.done before a save
    void setPhase(Phase p);
    // How an ended chart counts in the summary of a queue run.
    enum class EndKind { Added, Failed, Skipped, Batch };
    // True: the result is shown. False: waiting charts follow, the next one has been started instead.
    bool showResult(const wxString& headline, Buttons buttons, EndKind end = EndKind::Failed);
    void startEntry(cg::QueueEntry entry, bool fromQueue);
    void noteEnded(const wxString& headline, EndKind end);
    void dropQueue();
    void notifyQueue();
    void stopNow();
    void clearRun();
    wxString runHeader() const;
    wxString detailsBody() const;
    std::vector<cg::ChartRecord> activeRecords() const; // the running record and its follow-up
    Buttons buttonsFor(cg::Outcome o);
    wxString sourceLabel(const std::string& guid) const;
    wxString chartNameOf(const std::string& guid) const;
    wxString detailsText() const;
    ProgressStrip& strip();

    ConfigStore& config_;
    const Look& look_;
    AreaTool& area_;
    std::unique_ptr<CliRunner> runner_;
    CliProbe probe_;                 // the version check before the first start of a program file
    wxWeakRef<ProgressStrip> strip_; // a child of the canvas: null once OpenCPN deleted it
    wxTimer tick_, staleTimer_, rescanTimer_;
    cg::RescanThrottle throttle_;
    std::vector<std::string> rescanDirs_; // folders of written files for the next update
    bool holdLogged_ = false;             // "held" is logged once per hold
    bool calling_ = false;                // the plugin's own chart-list call runs (timers may fire inside it)
    bool optionsPoll_ = false;            // the pending stale tick is the short re-poll, not the timed retry
    bool dropHeld_ = false;               // a stale drop of this tick waited for OpenCPN to be idle
    bool rescanLeft_ = false;             // an update was left at the last shutdown: the stale tick makes it
    bool staleRemoved_ = false;           // a stale file was removed at start or by the timer
    bool rescanned_ = false;              // a job rescan ran (the start-up rescan is then skipped)
    bool startOnly_ = false;              // the requested update is the one left for this start, nothing else
    bool unsavedMarked_ = false;          // the next start's update is asked for after an unsaved one
    bool unsavedLogged_ = false;          // "not saved" is logged once per session
    std::string prevSnapshot_, prevModelRun_,
        newModelRun_; // the picture at start; the run's model run
    // Written folder -> the listed name it was found under by directory identity (for the session).
    std::map<std::string, std::string> sameFolder_;
    bool staleKnown_ = false;               // a record has stale files (a swap, or the records at start)
    std::map<std::string, int> staleFails_; // failed removals per stale path (this session)
    std::set<std::string> keptLogged_;      // stale paths whose "cannot be released" line is logged
    bool staleLeft_ = false;                // the last sweep left a stale entry
    bool extraUpdateDone_ = false;          // the one extra update for a file still held (5.14+) was made
    // The files of this run's chart whose job.ini names another file: the old paths and the names the run
    // writes (also in the record's stale list until the run is Done); both empty = no swap.
    std::vector<std::string> swapFrom_, swapTo_;
    Phase phase_ = Phase::Idle;
    bool closing_ = false;

    // The job in progress.
    cg::ChartRecord record_;
    cg::RunKind kind_ = cg::RunKind::Download;
    cg::Settings settings_;
    std::vector<std::string> argv_;
    bool newChart_ = false;                                     // the record was Running when start() got it
    cg::ChartState restoreState_ = cg::ChartState::Interrupted; // the state start() got
    cg::RetryState retry_;
    int countdown_ = 0; // seconds left of a retry wait
    bool userStopped_ = false, budgetStopped_ = false;
    std::int64_t finishedBytes_ = 0;               // downloaded bytes of the runs of this job that ended
    std::map<std::string, std::int64_t> runBytes_; // downloaded bytes per GUID of the current run
    std::vector<std::pair<std::string, cg::DownloadProgress>> progress_; // latest per GUID, first seen first
    std::vector<cg::FillRecord> fills_;
    std::vector<cg::WrittenRecord> written_;
    bool detailsDirty_ = false;                       // Details changed; the tick or the job end pushes
    std::deque<std::string> messages_;                // last 200 message lines, prefixed
    std::map<std::string, std::string> pictureLines_; // GUID -> its "Weather picture:" line in messages_
    std::string lastError_;
    // The bar of the job: never down within a job.
    int done_ = 0;
    cg::LiveStage stage_ = cg::LiveStage::Sizing;
    int exportPermille_ = 0;
    bool sawTotal_ = false;
    std::optional<std::int64_t> secondsLeft_; // of the DownloadProgress last received
    int quietTicks_ = 0;                      // ticks since the last quiet save of the record
    wxString lead_; // the first-success lines at the top of Details; empty otherwise
    // The weather follow-up: queued record, and what the first job hands to the second.
    std::optional<cg::ChartRecord> next_;
    wxString keptHeadline_, keptDetails_;
    bool keptFirstSuccess_ = false;
    // The batch of "Update all weather charts": charts not started yet, the files and ids of the
    // changed ones, the counters of the result.
    std::deque<cg::ChartRecord> batch_;
    bool inBatch_ = false;
    std::vector<std::string> batchFiles_, batchIds_;
    int nUpdated_ = 0, nUnchanged_ = 0, nFailed_ = 0, nBusy_ = 0, nNotStarted_ = 0;
    std::vector<wxString> failedNames_;

    // The waiting charts and the run they belong to (a queue run: from the first queued chart until a result
    // is shown). Nothing here is kept across a restart.
    cg::ChartQueue queue_;
    std::optional<cg::EstimateTotals> estimate_; // of the running entry; nullopt = unknown
    bool queuedStart_ = false;                   // the running job came from the queue: its folder is checked
    bool stopNext_ = false;                      // the running chart ends by "stop and start next"
    bool firstSuccessJob_ = false;               // the job that ended showed the first-success lines
    std::vector<wxString> runLines_;             // the Details line of every ended chart of the run
    std::vector<wxString> runAddedNames_, runFailedNames_;
    std::vector<cg::BBox> runBoxes_; // the boxes of the added charts
    int runTotal_ = 0;               // charts that count in the summary
    bool runMissing_ = false;        // an added chart has missing tiles
    bool runDropped_ = false;        // the queue was dropped: the ending chart's own result shows
    std::int64_t queueBytes_ = 0;    // downloaded bytes of the charts that ended in this run
    wxString runSuccess_;            // the first-success lines of a chart that ended in this run
    // The base chart of a weather follow-up that runs now: both count as one chart.
    struct EndedBase {
        std::string name;
        bool added = false, missing = false;
        cg::BBox box;
        std::int64_t bytes = 0; // downloaded by the base
        bool counted = false;   // the bytes are in queueBytes_
    };
    std::optional<EndedBase> base_;
};

// Show on chart, shared by the strip and My charts: JumpToPosition to the centre of the box with
// the scale that fits it into the focus canvas viewport, else into the client size of the canvas window.
void showOnChart(const cg::BBox& box, const AreaTool& area);
