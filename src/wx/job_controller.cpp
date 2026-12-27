// SPDX-License-Identifier: GPL-3.0-or-later
#include "job_controller.h"

#include "area_tool.h"
#include "chart_folder.h"
#include "config_store.h"
#include "geo_math.h"
#include "guard.h"
#include "look.h"
#include "messages.h"
#include "plugin_log.h"
#include "portable.h"
#include "progress_strip.h"
#include "wx_util.h"

#include <wx/dialog.h>
#include <wx/evtloop.h>
#include <wx/filename.h>
#include <wx/intl.h>
#include <wx/log.h>
#include <wx/progdlg.h>
#include <wx/toplevel.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include <ocpn_plugin.h>

namespace {

constexpr std::size_t kMaxMessages = 200; // the last 200 stderr message lines

bool staleExists(const std::string& p) {
    return wxFileExists(cg::fromUtf8(p));
}
bool staleRemove(const std::string& p) {
    return fileRemover()(p);
}
} // namespace

std::function<bool(const std::string&)>& fileRemover() {
    static std::function<bool(const std::string&)> remover = [](const std::string& p) {
        return wxRemoveFile(cg::fromUtf8(p));
    };
    return remover;
}

// The size and the modification time (seconds since 1970 UTC) of a file; nullopt when it does not exist.
std::optional<cg::StaleFile> statFile(const std::string& p) {
    const wxString w = cg::fromUtf8(p);
    if (!wxFileExists(w))
        return std::nullopt;
    const wxFileName name(w);
    cg::StaleFile f{p, -1, 0};
    const wxULongLong size = name.GetSize();
    if (size != wxInvalidSize)
        f.size = static_cast<std::int64_t>(size.GetValue());
    const wxDateTime time = name.GetModificationTime();
    f.mtime = time.IsValid() ? static_cast<std::int64_t>(time.GetTicks()) : 0;
    return f;
}

namespace {
// One pass over `stale`: what no record uses and still is what it was is removed.
cg::StaleSweep sweepList(const std::vector<cg::StaleFile>& stale, const std::set<std::string>& usedKeys) {
    return cg::removeStale(
        stale, [&](const std::string& p) { return usedKeys.contains(cg::pathKey(p)); }, statFile,
        staleRemove);
}

std::vector<std::string> utf8List(const wxArrayString& a) {
    std::vector<std::string> out;
    for (const wxString& s : a)
        out.push_back(cg::toUtf8(s));
    return out;
}

} // namespace

cg::FolderIdFn& folderIdProbe() {
    static cg::FolderIdFn probe = cg::folderId;
    return probe;
}

// The identity probe with a memo: one path is asked once while the memo lives.
namespace {
cg::FolderIdFn memoProbe(std::map<std::string, std::optional<cg::FolderId>>& memo) {
    return [&memo](const std::string& p) {
        const auto it = memo.find(p);
        if (it != memo.end())
            return it->second;
        return memo.emplace(p, folderIdProbe()(p)).first->second;
    };
}
} // namespace

cg::Os& swapOs() {
    static cg::Os os = cg::kHostOs;
    return os;
}

JobController::JobController(ConfigStore& config, const Look& look, AreaTool& area)
    : config_(config), look_(look), area_(area), runner_(std::make_unique<CliRunner>()), tick_(this),
      staleTimer_(this), rescanTimer_(this) {
    Bind(wxEVT_TIMER, &JobController::onTick, this, tick_.GetId());
    Bind(wxEVT_TIMER, &JobController::onStaleTimer, this, staleTimer_.GetId());
    Bind(wxEVT_TIMER, &JobController::onRescanTimer, this, rescanTimer_.GetId());
}

std::function<std::optional<cg::StaleFile>(const std::string&)>& chartListStat() {
    static std::function<std::optional<cg::StaleFile>(const std::string&)> stat = statFile;
    return stat;
}

std::function<std::int64_t()>& rescanClockMs() {
    static std::function<std::int64_t()> clock = [] {
        return static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                             std::chrono::steady_clock::now().time_since_epoch())
                                             .count());
    };
    return clock;
}

bool& staleDropAllowed() {
    static bool allowed = false;
    return allowed;
}

namespace {
enum class HostHold { None, Options, Busy };

// Why OpenCPN cannot take a chart-list call now (GUI thread). Options: its Options dialog is shown.
// Busy: the active event loop is inside a yield (OpenCPN 5.14+ closes MBTiles charts inside wxYield, and
// wx runs timers there), or a progress dialog is shown (OpenCPN's chart update, texture or ENC build; it
// yields on every Update), or the plugin's own call runs.
HostHold hostHold(bool ownCallRunning) {
    wxDialog* d = GetActiveOptionsDialog(); // OpenCPN keeps the dialog object while it is hidden
    if (d && d->IsShown())
        return HostHold::Options;
    if (ownCallRunning)
        return HostHold::Busy;
    const wxEventLoopBase* loop = wxEventLoopBase::GetActive();
    if (loop && loop->IsYielding())
        return HostHold::Busy;
    for (wxWindow* w : wxTopLevelWindows) { // wxGenericProgressDialog has no wx class info: C++ cast
        if (dynamic_cast<wxGenericProgressDialog*>(w) && w->IsShown())
            return HostHold::Busy;
    }
    return HostHold::None;
}
} // namespace

// What OpenCPN still holds (Windows) and the plain removal left, on OpenCPN 5.x, x < 14: one chart list
// update without the files' folders makes OpenCPN close them, then they are removed, then a second update
// lists the folders again. The chart database object stays; rebuilding it would hide every MBTiles chart.
// A folder inside another chart folder, or not in the list, cannot be left out: its files stay for the
// retries. Returns the files that remain.
std::vector<cg::StaleFile> JobController::dropStale(std::vector<cg::StaleFile> stale) {
    if (stale.empty() || !staleDropAllowed())
        return stale;
    if (hostHold(calling_) != HostHold::None) { // retried by the stale tick once OpenCPN is idle
        dropHeld_ = true;
        return stale;
    }
    const wxArrayString dirs = GetChartDBDirArrayString();
    const std::vector<std::string> listed = utf8List(dirs);
    std::map<std::string, std::optional<cg::FolderId>> memo;
    const cg::FolderIdFn idOf = memoProbe(memo);
    std::vector<cg::StaleFile> left, release;
    std::set<std::size_t> without; // entries of `dirs` left out of the first update
    for (const cg::StaleFile& f : stale) {
        const std::string parent = cg::parentDir(f.path);
        const bool nested = std::ranges::any_of(
            listed, [&](const std::string& d) { return cg::isTextAncestorDir(d, parent); });
        std::vector<std::size_t> at; // every entry that lists the folder: by text or by identity
        if (!nested) {
            std::vector<std::string> rest = listed;
            while (const auto i = cg::findListedDir(rest, parent, idOf)) {
                at.push_back(*i);
                rest[*i].clear(); // an empty entry never matches
            }
        }
        if (at.empty()) {
            left.push_back(f);
            if (keptLogged_.insert(f.path).second)
                cg::logLine(nested ? "old chart file kept: its folder is inside another chart folder"
                                   : "old chart file kept: its folder is not in the chart list");
            continue;
        }
        without.insert(at.begin(), at.end());
        release.push_back(f);
    }
    if (release.empty())
        return left;
    wxArrayString others;
    for (std::size_t i = 0; i < dirs.GetCount(); ++i)
        if (!without.contains(i))
            others.Add(dirs[i]);
    std::set<std::string> gone;
    std::exception_ptr failure;
    calling_ = true;
    try {
        updateChartList(others);
        for (const cg::StaleFile& f : release) {
            if (gone.contains(f.path) || staleRemove(f.path)) {
                gone.insert(f.path);
                continue;
            }
            left.push_back(f);
            cg::logLine("old chart file kept: OpenCPN still holds it");
        }
    } catch (...) {
        failure = std::current_exception();
    }
    try {
        updateChartList(dirs); // always: the folders go back into the list
    } catch (...) {
        if (!failure)
            failure = std::current_exception();
    }
    calling_ = false; // a throw must not leave every later chart-list call held as busy
    if (failure)
        std::rethrow_exception(failure);
    if (!gone.empty())
        cg::logLine("old chart file released by a chart list update");
    return left;
}

// One pass of dropStale over the stale lists of `charts` and the ownerless list; saves what changed. True
// when a file of a chart remains.
bool JobController::releaseStale(const std::vector<cg::ChartRecord>& charts,
                                 const std::vector<cg::StaleFile>& orphans) {
    std::vector<cg::StaleFile> all = orphans;
    for (const cg::ChartRecord& r : charts)
        all.insert(all.end(), r.stale.begin(), r.stale.end());
    const std::vector<cg::StaleFile> left = dropStale(all);
    const auto released = [&](const cg::StaleFile& f) { return std::ranges::find(left, f) == left.end(); };
    bool remains = false;
    for (cg::ChartRecord r : charts) {
        if (std::erase_if(r.stale, released) > 0)
            config_.saveChart(r);
        remains = remains || !r.stale.empty();
    }
    std::vector<cg::StaleFile> kept = orphans;
    if (std::erase_if(kept, released) > 0)
        config_.setOrphanStale(kept);
    return remains;
}

// Removes what the stale lists name: never a path a record's files holds, never a file that is not what
// it was when it was left. True when a file is gone from the disk now. The running job's own pending names
// are left alone. Only when a stale file is known (a swap, or a record at plugin start).
bool JobController::sweepStale(bool countFailures) {
    if (!staleKnown_)
        return false;
    std::vector<cg::ChartRecord> charts = config_.loadCharts();
    std::set<std::string> used;
    for (const cg::ChartRecord& r : charts)
        for (const std::string& f : r.files)
            used.insert(cg::pathKey(f));
    if (busy())
        for (const std::string& f : record_.files)
            used.insert(cg::pathKey(f));
    bool removed = false, pendingLeft = false;
    staleLeft_ = false;
    std::map<std::string, int> fails; // the counts of this sweep; paths no longer left are forgotten
    std::vector<std::string> given;   // paths given up: the file stays, the entry goes
    // Only a sweep after a chart list update and the timed retry count toward the bound; the others keep the
    // counts as they are.
    auto bound = [&](std::vector<cg::StaleFile>& left) {
        if (countFailures) {
            cg::boundStaleAttempts(left, staleFails_, fails, cg::kStaleMaxAttempts, given);
            return;
        }
        for (const cg::StaleFile& f : left)
            if (const auto at = staleFails_.find(f.path); at != staleFails_.end())
                fails[f.path] = at->second;
    };
    for (cg::ChartRecord& r : charts) {
        if (r.stale.empty())
            continue;
        const bool mine = busy() && r.id == record_.id;
        std::vector<cg::StaleFile> keep, todo;
        for (const cg::StaleFile& e : r.stale)
            (mine && isPending(e.path) ? keep : todo).push_back(e);
        cg::StaleSweep sw = sweepList(todo, used);
        removed = removed || sw.removed;
        bound(sw.left);
        if (sw.left != todo) {
            keep.insert(keep.end(), sw.left.begin(), sw.left.end());
            r.stale = std::move(keep);
            config_.saveChart(r);
            if (mine)
                record_.stale = r.stale;
        }
        // the running job's pending names are not a file the list update must wait for
        const bool others = std::ranges::any_of(
            r.stale, [&](const cg::StaleFile& e) { return !(mine && isPending(e.path)); });
        staleLeft_ = staleLeft_ || others;
        pendingLeft = pendingLeft || (mine && others != !r.stale.empty());
    }
    // files of deleted charts that OpenCPN held: no record owns them
    const std::vector<cg::StaleFile> orphans = config_.orphanStale();
    if (!orphans.empty()) {
        cg::StaleSweep sw = sweepList(orphans, used);
        removed = removed || sw.removed;
        bound(sw.left);
        if (sw.left != orphans)
            config_.setOrphanStale(sw.left);
        staleLeft_ = staleLeft_ || !sw.left.empty();
    }
    staleFails_ = std::move(fails);
    for (const std::string& path : given)
        cg::logLine(wxString::Format(
            "old chart file could not be removed and is left on the disk, delete it by hand: %s",
            cg::fromUtf8(path)));
    staleKnown_ = staleLeft_ || pendingLeft;
    return removed;
}

void JobController::adoptStale(const std::vector<cg::StaleFile>& files) {
    if (files.empty())
        return;
    std::vector<cg::StaleFile> all = config_.orphanStale();
    for (const cg::StaleFile& f : files)
        if (std::ranges::none_of(
                all, [&](const cg::StaleFile& e) { return cg::pathKey(e.path) == cg::pathKey(f.path); }))
            all.push_back(f);
    config_.setOrphanStale(all);
    staleKnown_ = true;
    staleLeft_ = true;
    extraUpdateDone_ = false;
    if (!staleTimer_.IsRunning())      // a pending tick is not postponed by the next Delete
        staleTimer_.StartOnce(120000); // like after a swap: a held file can go in a later update
}

bool JobController::isPending(const std::string& path) const {
    return std::ranges::any_of(swapTo_,
                               [&](const std::string& n) { return cg::pathKey(n) == cg::pathKey(path); });
}

void JobController::cleanupStaleAtStart() {
    staleKnown_ = true; // the records tell
    extraUpdateDone_ = false;
    staleRemoved_ = sweepStale();
    if (config_.rescanPending()) { // the last run ended with an update waiting
        config_.setRescanPending(false);
        rescanLeft_ = true;
    }
    if (staleRemoved_ || staleLeft_ || rescanLeft_)
        staleTimer_.StartOnce(120000);
}

void JobController::requestRescan(const std::vector<std::string>& extraDirs, bool startUpdate) {
    std::map<std::string, std::optional<cg::FolderId>> memo; // one request: no path is asked twice
    const cg::FolderIdFn idOf = memoProbe(memo);
    const cg::FolderIdFn textOnly = [](const std::string&) { return std::nullopt; };
    for (const std::string& dir : extraDirs) {
        if (dir.empty()) // every caller passes the parent of a written file
            continue;
        const std::vector<std::string> cfg = config_.openCpnChartDirs();
        std::optional<std::size_t> at = cg::findListedDir(cfg, dir, textOnly);
        const bool textInConfig = at.has_value();
        if (!at) {
            // Known under another name from an earlier request: ask only the two before the whole list.
            const auto known = sameFolder_.find(dir);
            if (known != sameFolder_.end()) {
                const auto pos = std::ranges::find(cfg, known->second);
                if (pos != cfg.end() && cg::findListedDir({known->second}, dir, idOf))
                    at = static_cast<std::size_t>(pos - cfg.begin());
            }
        }
        if (!at)
            at = cg::findListedDir(cfg, dir, idOf);
        std::string name = dir;
        if (at) {
            name = cfg[*at];
            if (!cg::sameDir(name, dir))
                sameFolder_[dir] = name;
        } else {
            config_.appendOpenCpnChartDir(dir);
            cg::logLine("chart folder saved in the OpenCPN config");
        }
        // Text first, so a name that is already queued or listed makes no file-system call. A name the
        // config holds by text is compared with the other lists by text only.
        const std::vector<std::string> inMemory = utf8List(GetChartDBDirArrayString());
        bool known =
            cg::findListedDir(rescanDirs_, name, textOnly) || cg::findListedDir(inMemory, name, textOnly);
        if (!known && !textInConfig)
            known = cg::findListedDir(inMemory, name, idOf) || cg::findListedDir(rescanDirs_, name, idOf);
        if (!known)
            rescanDirs_.push_back(name);
    }
    rescanned_ = true;
    const bool wasPending = throttle_.pending();
    startOnly_ = startUpdate && !wasPending; // a held update stays the start's only while nothing joins it
    const HostHold hold = hostHold(calling_);
    const bool options = hold != HostHold::None;
    if (throttle_.request(rescanClockMs()(), !staleDropAllowed(), options) ==
        cg::RescanThrottle::Decision::CallNow) {
        doRescan();
        return;
    }
    if (options) {
        if (!holdLogged_)
            cg::logLine(hold == HostHold::Options ? "chart list update held (Options open)"
                                                  : "chart list update held (OpenCPN busy)");
        holdLogged_ = true;
    } else if (wasPending) {
        cg::logLine("chart list update merged");
    }
    if (!rescanTimer_.IsRunning())
        rescanTimer_.StartOnce(static_cast<int>(throttle_.waitMs(rescanClockMs()(), options)));
}

void JobController::onRescanTimer(wxTimerEvent&) {
    cg::guarded("rescan timer", [&] {
        if (closing_)
            return;
        const std::int64_t now = rescanClockMs()();
        const bool options = hostHold(calling_) != HostHold::None;
        if (throttle_.due(now, !staleDropAllowed(), options) == cg::RescanThrottle::Decision::CallNow) {
            doRescan();
            return;
        }
        const std::int64_t wait = throttle_.waitMs(now, options);
        if (wait > 0)
            rescanTimer_.StartOnce(static_cast<int>(wait));
    });
}

// OpenCPN 5.x, x < 14, saves the chart list under the file name it read at its start. After a start without
// that file the name is empty and no update of the session is saved, so the next start must make one again.
// The start's own update asks for no further one: a file OpenCPN can never write costs no update at every
// start.
void JobController::updateChartList(const wxArrayString& dirs, bool askAgain) {
    const bool check = staleDropAllowed();
    std::string file;
    std::optional<cg::StaleFile> before;
    if (check) {
        file = cg::chartListFileName(config_.privateDataDir());
        before = chartListStat()(file);
    }
    UpdateChartDBInplace(dirs, false, false);
    if (check) {
        if (cg::chartListSaved(before, chartListStat()(file))) {
            if (unsavedMarked_) { // a later saved update holds everything
                config_.setRescanPending(false);
                unsavedMarked_ = false;
            }
        } else if (askAgain && !unsavedMarked_) { // one config write, not one per update
            config_.setRescanPending(true);
            unsavedMarked_ = true;
            if (!unsavedLogged_)
                cg::logLine("chart list not saved by OpenCPN; updated again at the next start");
            unsavedLogged_ = true;
        }
    }
    if (onChartListUpdated)
        onChartListUpdated();
}

// ONE UpdateChartDBInplace over OpenCPN's chart folders plus the remembered folders (a per-file add hangs
// OpenCPN 5.14+). On 5.14+ no update is made while the config names a chart group and the folders hold no
// chart file:
// OpenCPN then finishes inside the call, shows its group notice twice, nested, and the hidden first box
// keeps every window disabled. The next update with a chart file drops the deleted chart from the list.
void JobController::doRescan() {
    rescanTimer_.Stop();
    holdLogged_ = false;
    sweepStale(); // before: a file nobody holds goes first and is never listed without a file
    wxArrayString dirs = GetChartDBDirArrayString();
    for (const std::string& dir : rescanDirs_) {
        bool listed = false;
        for (const wxString& d : dirs)
            listed = listed || cg::sameDir(cg::toUtf8(d), dir);
        if (!listed)
            dirs.Add(cg::fromUtf8(dir));
    }
    if (!staleDropAllowed() && config_.hasChartGroup() && !cg::holdsChartFile(utf8List(dirs))) {
        throttle_.skipped(); // rescanDirs_ stays for the next update
        cg::logLine("chart list update skipped (no chart file, chart group set)");
        return;
    }
    rescanDirs_.clear();
    throttle_.called(rescanClockMs()()); // before the call: a request made during it stays pending
    calling_ = true;
    cg::guarded("chart list update", [&] {
        updateChartList(dirs, !startOnly_);
        cg::logLine(wxString::Format("chart list updated (%d folders)", static_cast<int>(dirs.GetCount())));
    });
    calling_ = false;
    // after: on 5.14+ the files are closed and the new list is not finished yet; one more update drops the
    // missing ones
    if (sweepStale(true))
        requestRescan();
}

void JobController::onStaleTimer(wxTimerEvent&) {
    cg::guarded("stale timer", [&] {
        if (closing_)
            return;
        dropHeld_ = false;
        const bool poll = optionsPoll_; // the 2 s re-poll while OpenCPN is busy is not a retry of the file
        optionsPoll_ = false;
        // this tick removed a file outside a release (which reloads the list itself): OpenCPN's list must be
        // rescanned even after a job rescan
        bool dropped = false;
        if (staleKnown_) {
            dropped = sweepStale(!poll);
            if (staleDropAllowed() && staleLeft_) { // 5.10 / 5.12: what is left is released
                std::vector<cg::ChartRecord> charts = config_.loadCharts();
                std::erase_if(charts, [&](const cg::ChartRecord& r) {
                    return r.stale.empty() || (busy() && r.id == record_.id);
                });
                releaseStale(charts, config_.orphanStale());
            }
        }
        const bool freed = dropped || rescanLeft_;
        if (dropped)
            staleRemoved_ = true;
        if (dropHeld_) {
            optionsPoll_ = true;
            staleTimer_.StartOnce(cg::RescanThrottle::kOptionsPollMs);
        }
        // 5.14+: a file still held can only go in the window of a list update: one more update per swap or
        // start
        const bool extra = staleLeft_ && !staleDropAllowed() && !extraUpdateDone_;
        if (extra)
            extraUpdateDone_ = true;
        if (!freed && !extra && (!staleRemoved_ || rescanned_))
            return;
        const bool start = rescanLeft_;
        rescanLeft_ = false;
        // 5.10 / 5.12 list the folders of their chart list file: a folder that an unsaved update added is
        // not in it, so the start's update names the folders of the plugin's charts
        std::vector<std::string> own;
        if (start && staleDropAllowed()) {
            for (const cg::ChartRecord& r : config_.loadCharts())
                for (const std::string& f : r.files)
                    if (staleExists(f) && std::ranges::find(own, cg::parentDir(f)) == own.end())
                        own.push_back(cg::parentDir(f));
        }
        requestRescan(own, start);
    });
}

// Windows: a file of the chart that exists is written under another free name, so the CLI's rename never
// meets a file OpenCPN holds open. job.ini is rewritten; the names that will be created go to the record's
// stale list BEFORE the child starts (an end without a result leaves them to the next start). Any failure:
// logged, the run goes on as today.
void JobController::swapOutputs(const std::string& iniPath, bool overwrite) {
    if (swapOs() != cg::Os::Windows || !overwrite || record_.files.empty() || record_.files.size() > 2 ||
        !std::ranges::any_of(record_.files, staleExists))
        return;
    const std::vector<std::string> files = record_.files;
    std::vector<cg::ChartRecord> charts = config_.loadCharts();
    std::set<std::string> used;
    for (const cg::ChartRecord& r : charts)
        for (const std::string& f : r.files)
            used.insert(cg::pathKey(f));
    record_.stale =
        sweepList(record_.stale, used).left; // tried again: a name that is free again counts as free
    // OpenCPN drops one of two charts with one file name: a name any record uses, in any folder, is taken
    std::set<std::string> names;
    const auto addNames = [&](const cg::ChartRecord& r) {
        for (const std::string& f : r.files)
            names.insert(cg::fileNameKey(f));
        for (const cg::StaleFile& f : r.stale)
            names.insert(cg::fileNameKey(f.path));
    };
    for (const cg::ChartRecord& r : charts)
        if (r.id != record_.id)
            addNames(r);
    addNames(record_);
    const auto taken = [&](const std::string& p) {
        return staleExists(p) || names.contains(cg::fileNameKey(p));
    };
    std::vector<std::string> to = files;
    for (std::size_t i = 0; i < files.size(); ++i) {
        if (!staleExists(files[i]))
            continue;
        const auto name = cg::alternateFile(files[i], cg::homeFileName(record_, i), taken);
        if (!name)
            return;
        to[i] = *name;
    }
    const wxString ini = cg::fromUtf8(iniPath), tmp = ini + ".cg-swap";
    std::ostringstream text;
    text << std::ifstream(cg::fsPath(iniPath), std::ios::binary).rdbuf();
    const auto rewritten = cg::rewriteJobOutputs(text.str(), to[0], files.size() > 1 ? to[1] : std::string());
    if (!rewritten) {
        if (to != files)
            cg::logLine("cannot switch the chart file name");
        return;
    }
    if (*rewritten != text.str()) {
        bool ok = false;
        {
            std::ofstream o(cg::fsPath(iniPath + ".cg-swap"), std::ios::binary);
            o << *rewritten;
            ok = o.good();
        }
        ok = ok && wxRenameFile(tmp, ini, true);
        if (!ok) {
            cg::logLine("cannot switch the chart file name");
            return;
        }
    }
    for (std::size_t i = 0; i < files.size(); ++i) {
        if (to[i] == files[i])
            continue;
        swapFrom_.push_back(files[i]);
        swapTo_.push_back(to[i]);
        record_.stale.push_back({to[i], -1, 0});
    }
    if (!swapTo_.empty()) {
        staleKnown_ = true;
        extraUpdateDone_ = false;
    }
}

// The run ended without a result: the old files stay the chart, the new names are removed now (what cannot
// be removed stays in stale).
void JobController::abandonSwap() {
    for (const std::string& p : swapTo_) {
        if (staleExists(p) && !staleRemove(p))
            continue;
        std::erase_if(record_.stale,
                      [&](const cg::StaleFile& f) { return cg::pathKey(f.path) == cg::pathKey(p); });
    }
    swapFrom_.clear();
    swapTo_.clear();
}

// Done: the new names are the chart's files; each old file that is no longer one waits for its removal.
void JobController::completeSwap() {
    std::erase_if(record_.stale, [&](const cg::StaleFile& f) { return isPending(f.path); });
    for (const std::string& old : swapFrom_) {
        const bool kept = std::ranges::any_of(
            record_.files, [&](const std::string& f) { return cg::pathKey(f) == cg::pathKey(old); });
        if (const auto id = statFile(old); id && !kept)
            record_.stale.push_back(*id);
    }
    swapFrom_.clear();
    swapTo_.clear();
    staleKnown_ = true;
}

JobController::~JobController() {
    closing_ = true; // in this order
    if (next_)
        cg::logLine("weather chart not started");
    if (inBatch_ && !batch_.empty())
        cg::logLine(wxString::Format("%d weather charts not started", static_cast<int>(batch_.size())));
    if (!queue_.empty()) { // no record is written: a new chart stays Interrupted as the page saved it
        cg::logLine(wxString::Format("%d charts not started", static_cast<int>(queue_.size())));
        queue_.takeAll();
    }
    tick_.Stop();
    staleTimer_.Stop();
    rescanTimer_.Stop();
    // an async update while OpenCPN closes is unsafe: the next start makes it (also one carried over
    // from the last start that the 120 s tick has not made yet)
    if (throttle_.pending() || rescanLeft_) {
        config_.setRescanPending(true);
        cg::logLine("chart list update left for the next start");
    }
    onChartsChanged = nullptr;
    onBusyChanged = nullptr;
    onPreferences = nullptr;
    onQueueChanged = nullptr;
    if (phase_ ==
        Phase::Checking) { // a new chart stays Running on disk; the next start recovers it as Interrupted
        probe_.cancel();
        phase_ = Phase::Idle;
    }
    onChartListUpdated = nullptr;
    runner_.reset(); // stop, wait up to 2 s without events, kill, detach; no exit callback arrives
    if (phase_ != Phase::Idle) { // no exit arrived (detached, or a retry wait): the record says so
        record_.state = cg::ChartState::Interrupted;
        if (!lastError_.empty())
            record_.lastError = lastError_;
        saveRecord();
        phase_ = Phase::Idle;
    }
    if (strip_)
        strip_->Destroy();
}

ProgressStrip& JobController::strip() {
    if (!strip_) {
        // GetOCPNCanvasWindow() is never null while the plugin is initialised (caller: any strip() use)
        strip_ = new ProgressStrip(GetOCPNCanvasWindow(), look_, ProgressStrip::Role::Job, &config_,
                                   config_.loadSettings().stripOnChart ? ProgressStrip::Host::Canvas
                                                                       : ProgressStrip::Host::Window);
        strip_->onStop = [this] { stop(); };
        strip_->onRemoveQueued = [this](const std::string& id) { removeQueued(id); };
        strip_->onStopAndStartNext = [this] { stopAndStartNext(); };
        strip_->setQueue(queueRows());
    }
    return *strip_;
}

// How far the job got goes into every save of the record; an export does not change it.
void JobController::stampDone() {
    if (kind_ == cg::RunKind::BuildFromSaved)
        return;
    const bool finished =
        record_.state == cg::ChartState::Complete || record_.state == cg::ChartState::Missing;
    record_.done = finished ? 1000 : std::min(done_, 999);
}

std::optional<cg::LiveProgress> JobController::live() const {
    if (!busy())
        return std::nullopt;
    cg::LiveProgress p;
    p.chartId = record_.id;
    p.stage = phase_ == Phase::Stopping    ? cg::LiveStage::Stopping
              : phase_ == Phase::RetryWait ? cg::LiveStage::RetryWait
                                           : stage_;
    p.donePermille = done_;
    p.permille = p.stage == cg::LiveStage::Building ? exportPermille_ : (sawTotal_ || done_ > 0) ? done_ : -1;
    if (p.stage == cg::LiveStage::Downloading)
        p.secondsLeft = secondsLeft_;
    if (p.stage == cg::LiveStage::RetryWait)
        p.retrySeconds = countdown_;
    return p;
}

void JobController::saveRecord() {
    stampDone();
    config_.saveChart(record_);
    if (onChartsChanged)
        onChartsChanged();
}

void JobController::setPhase(Phase p) {
    const bool was = busy();
    phase_ = p;
    if (busy() != was && onBusyChanged)
        onBusyChanged(busy());
}

wxString JobController::sourceLabel(const std::string& guid) const {
    if (guid == record_.sourceGuid && !record_.sourceName.empty())
        return cg::fromUtf8(record_.sourceName);
    if (guid == record_.overlayGuid && !guid.empty()) {
        if (record_.sourceGuid.empty()) // an overlay-only (weather) chart: the layer is the chart's source
            return cg::fromUtf8(record_.sourceName.empty() ? guid : record_.sourceName);
        return uiText(UiText::Seamarks);
    }
    return cg::fromUtf8(guid);
}

wxString JobController::chartNameOf(const std::string& guid) const {
    if (guid == record_.overlayGuid && !guid.empty() && !record_.sourceGuid.empty())
        return cg::fromUtf8(cg::seamarksName(record_.name));
    return cg::fromUtf8(record_.name);
}

wxString JobController::runHeader() const {
    wxString t;
    for (const wxString& l : runLines_)
        t << l << "\n";
    return t + runSuccess_;
}

wxString JobController::detailsText() const {
    return runHeader() + detailsBody();
}

wxString JobController::detailsBody() const {
    if (argv_.empty() && messages_.empty())
        return lead_;
    wxString t;
    if (!lead_.empty())
        t << lead_ << "\n";
    for (const auto& [guid, p] : progress_)
        t << sourceLabel(guid) << ": z" << p.zoom << " " << static_cast<long long>(p.processed) << "/"
          << static_cast<long long>(p.total) << "\n";
    t << "\n" << cg::fromUtf8(cg::displayCommand(argv_)) << "\n";
    for (const std::string& m : messages_)
        t << cg::fromUtf8(m) << "\n";
    return t;
}

// A result ends the job: a follow-up still queued is dropped (finishJob moved it out when it starts it).
// With charts waiting nothing is shown: the ended chart is noted and the next one starts. Else the result
// is shown; a run of several charts ends in one summary unless the queue was dropped.
bool JobController::showResult(const wxString& headline, Buttons buttons, EndKind end) {
    if (next_) {
        cg::logLine("weather chart not started");
        next_.reset();
    }
    noteEnded(headline, end);
    if (!queue_.empty() && !closing_) {
        // the first-success lines would be lost with the lead of the next job
        if (firstSuccessJob_ || keptFirstSuccess_)
            runSuccess_ = firstSuccessHint() + "\n" + imageryWarningText() + "\n";
        firstSuccessJob_ = keptFirstSuccess_ = stopNext_ = runDropped_ = false;
        keptHeadline_.clear();
        queueBytes_ += finishedBytes_;
        startEntry(*queue_.pop(), true); // the depth of this recursion is at most kMaxQueued + 1
        notifyQueue();
        return false;
    }
    wxString shown = headline;
    if (!keptHeadline_.empty()) // the follow-up's result: the first job's headline above it
        shown = keptHeadline_ + "\n" + headline;
    if (runLines_.size() <= 1) // one chart: today's result without a run
        runLines_.clear();
    if (runTotal_ >= 2 && !runDropped_) {
        shown = queueRunText(runAddedNames_, runFailedNames_, runMissing_);
        buttons.clear();
        if (!runBoxes_.empty()) {
            cg::BBox all = runBoxes_.front();
            for (const cg::BBox& b : runBoxes_) {
                all.west = std::min(all.west, b.west);
                all.south = std::min(all.south, b.south);
                all.east = std::max(all.east, b.east);
                all.north = std::max(all.north, b.north);
            }
            buttons.push_back({showButtonText(), [this, all] { showOnChart(all, area_); }});
        }
        buttons.push_back({closeButtonText(), [this] { strip().Hide(); }});
    }
    const bool openDetails = keptFirstSuccess_ || !runSuccess_.empty();
    keptHeadline_.clear();
    strip().showResult(shown, detailsText(), std::move(buttons));
    if (openDetails)
        strip().openDetails(true);
    clearRun();
    return true;
}

// The ended chart goes into the run: its Details line and, unless the sailor chose it or another run had
// it, the counts of the summary. A weather follow-up counts with its base as one chart.
void JobController::noteEnded(const wxString& headline, EndKind end) {
    const wxString first = headline.BeforeFirst('\n');
    if (end == EndKind::Batch) { // the counts line of "Update all weather charts"
        runLines_.push_back(first);
        return;
    }
    std::string name = record_.name;
    bool added = end == EndKind::Added;
    bool missing = added && record_.missing > 0;
    cg::BBox box = record_.bbox;
    wxString shownFirst = first;
    if (base_) { // the base decides: a chart whose base failed is failed, whatever the weather chart did
        name = base_->name;
        missing = base_->missing || (added && record_.missing > 0);
        added = base_->added;
        if (added) {
            box = base_->box;
        } else {
            shownFirst = keptHeadline_.BeforeFirst('\n');
            if (end != EndKind::Skipped)
                end = EndKind::Failed;
        }
        base_.reset();
    }
    const wxString shown = cg::fromUtf8(name);
    if (added) {
        runLines_.push_back(queueAddedLine(shown));
        ++runTotal_;
        runAddedNames_.push_back(shown);
        runBoxes_.push_back(box);
        runMissing_ = runMissing_ || missing;
        return;
    }
    // a chart the sailor stopped is not a failure; its counts stay as they were
    const bool stopped =
        shownFirst == outcomeHeadline(cg::Outcome::Interrupted, {}, {}, {}).BeforeFirst('\n');
    runLines_.push_back(stopped ? queueStoppedLine(shown) : queueFailedLine(shown, shownFirst));
    if (end == EndKind::Failed) {
        ++runTotal_;
        runFailedNames_.push_back(shown);
    }
}

void JobController::clearRun() {
    runLines_.clear();
    runAddedNames_.clear();
    runFailedNames_.clear();
    runBoxes_.clear();
    runTotal_ = 0;
    runMissing_ = runDropped_ = stopNext_ = firstSuccessJob_ = false;
    queueBytes_ = 0;
    runSuccess_.clear();
    base_.reset();
}

std::vector<cg::ChartRecord> JobController::activeRecords() const {
    std::vector<cg::ChartRecord> active{record_};
    if (next_)
        active.push_back(*next_);
    return active;
}

// Drops every waiting chart (the sailor's Stop, the data limit, a failure every next chart would hit); the
// ending chart then shows its own result.
void JobController::dropQueue() {
    runDropped_ = true;
    if (queue_.empty())
        return;
    for (const cg::QueueEntry& e : queue_.takeAll())
        cg::logLine("chart not started: " + cg::fromUtf8(e.record.name));
    notifyQueue();
}

void JobController::notifyQueue() {
    if (strip_ && !closing_)
        strip_->setQueue(queueRows());
    if (onQueueChanged)
        onQueueChanged();
}

cg::QueueRefusal JobController::queueRefusal(const cg::QueueEntry& candidate) const {
    return busy() ? queue_.refusal(candidate, activeRecords()) : cg::QueueRefusal::None;
}

JobController::Submit JobController::submit(cg::QueueEntry entry) {
    Submit result = Submit::Started;
    cg::guarded("job submit", [&] {
        if (closing_) {
            result = Submit::Closing;
        } else if (queueRefusal(entry) != cg::QueueRefusal::None) {
            result = Submit::Refused;
        } else if (busy()) {
            const bool saved = entry.newChart;
            queue_.push(std::move(entry), activeRecords());
            if (base_ && !base_->counted) { // a run forms around the base of the running follow-up
                queueBytes_ += base_->bytes;
                base_->counted = true;
            }
            result = Submit::Queued;
            if (saved && onChartsChanged)
                onChartsChanged(); // the page saved the new chart: its row appears
            notifyQueue();
        } else {
            startEntry(std::move(entry), false);
        }
    });
    return result;
}

// Starts one entry; its follow-up is kept as the next job. The records it replaces go once it runs.
void JobController::startEntry(cg::QueueEntry entry, bool fromQueue) {
    next_ = std::move(entry.followUp);
    queuedStart_ = fromQueue;
    const std::string id = entry.record.id;
    start(std::move(entry.record), entry.kind, entry.overwrite);
    queuedStart_ = false;
    if (!busy() || record_.id != id) // it failed at once (the result shows it, a later chart may run)
        return;
    estimate_ = entry.estimate;
    for (const std::string& old : entry.replaces)
        config_.deleteChartDir(old);
}

bool JobController::removeQueued(const std::string& id) {
    bool removed = false;
    cg::guarded("queue remove", [&] {
        const std::optional<cg::QueueEntry> e = queue_.remove(id);
        if (!e)
            return;
        removed = true;
        if (e->newChart) { // it never existed for the sailor: no tiles are lost
            config_.deleteChartDir(e->record.id);
            if (e->followUp)
                config_.deleteChartDir(e->followUp->id);
            if (onChartsChanged)
                onChartsChanged();
        }
        notifyQueue();
    });
    return removed;
}

void JobController::stopAndStartNext() {
    cg::guarded("job stop next", [&] {
        if (closing_)
            return;
        if (phase_ == Phase::Checking || phase_ == Phase::Running || phase_ == Phase::RetryWait)
            stopNext_ = true; // while Stopping the flag of the first press stays
        stopNow();
    });
}

bool JobController::isQueued(const std::string& id) const {
    return queue_.contains(id) || (next_ && next_->id == id);
}

std::vector<JobController::QueueRow> JobController::queueRows() const {
    std::vector<QueueRow> rows;
    if (queue_.empty() || !busy())
        return rows;
    const auto named = [](const cg::ChartRecord& r, bool weather) {
        const wxString n = cg::fromUtf8(r.name);
        return weather ? wxString::Format(_("%s + weather"), n) : n;
    };
    QueueRow run;
    run.id = record_.id;
    run.running = true;
    if (inBatch_) {
        run.name = updateAllWeatherButtonText();
        run.removable = false;
    } else {
        run.name = named(record_, next_.has_value());
        run.source = cg::fromUtf8(record_.sourceName);
    }
    if (estimate_)
        run.bytes = estimate_->bytesToDownload;
    rows.push_back(std::move(run));
    for (const cg::QueueEntry& e : queue_.entries()) {
        QueueRow w;
        w.id = e.record.id;
        w.name = named(e.record, e.followUp.has_value());
        w.source = cg::fromUtf8(e.record.sourceName);
        if (e.estimate)
            w.bytes = e.estimate->bytesToDownload;
        rows.push_back(std::move(w));
    }
    return rows;
}

cg::EstimateTotals JobController::queuedEstimates() const {
    cg::EstimateTotals sum;
    for (const cg::QueueEntry& e : queue_.entries()) {
        if (!e.estimate)
            continue;
        sum.tiles += e.estimate->tiles;
        sum.bytesToDownload += e.estimate->bytesToDownload;
        sum.bytesOnDisk += e.estimate->bytesOnDisk;
    }
    return sum;
}

void JobController::addMessage(std::string line) {
    messages_.push_back(std::move(line));
    if (messages_.size() > kMaxMessages)
        messages_.pop_front();
    detailsDirty_ = true;
}

// A burst of lines from the child must not rebuild the Details text once per line.
void JobController::pushDetails() {
    if (!detailsDirty_ || !strip_)
        return;
    detailsDirty_ = false;
    strip_->setDetails(detailsText());
}

// Every Resume continues an unfinished update with the same date; a weather chart is
// never updated by date.
cg::RunKind JobController::resumeKind(const cg::ChartRecord& r) {
    return r.weather || r.updateBefore.empty() ? cg::RunKind::Download : cg::RunKind::Update;
}

void JobController::start(cg::ChartRecord record, cg::RunKind kind, bool overwrite) {
    cg::guarded("job start", [&] {
        if (busy() || closing_) {
            cg::logLine("job already running");
            return;
        }
        const bool fromQueue = std::exchange(queuedStart_, false);
        stopNext_ = firstSuccessJob_ = false;
        estimate_.reset();
        record_ = std::move(record);
        lead_ = std::move(keptDetails_); // the first job's lines of a weather follow-up, else empty
        keptDetails_.clear();
        kind_ = kind;
        settings_ = config_.loadSettings();
        newChart_ = record_.state == cg::ChartState::Running;
        restoreState_ = record_.state;
        argv_.clear();
        messages_.clear();
        detailsDirty_ = false;
        progress_.clear();
        runBytes_.clear();
        fills_.clear();
        written_.clear();
        pictureLines_.clear();
        prevSnapshot_ = record_.snapshot;
        prevModelRun_ = record_.modelRun;
        newModelRun_.clear();
        lastError_.clear();
        finishedBytes_ = 0;
        // a Resume starts the bar where the job stopped; Top up, Update, an export and a weather chart (it
        // may take a newer picture) start at 0
        done_ = restoreState_ == cg::ChartState::Interrupted && kind != cg::RunKind::BuildFromSaved &&
                        !record_.weather
                    ? record_.done
                    : 0;
        stage_ = cg::LiveStage::Sizing;
        exportPermille_ = 0;
        sawTotal_ = false;
        secondsLeft_.reset();
        quietTicks_ = 0;
        retry_ = {};
        userStopped_ = budgetStopped_ = false;
        swapFrom_.clear();
        swapTo_.clear();
        const Buttons closeOnly{{closeButtonText(), [this] { strip().Hide(); }}};

        const std::string iniPath = config_.jobsDir() + "/" + record_.id + "/job.ini";
        if (!wxFileName::FileExists(cg::fromUtf8(iniPath))) {
            record_.state = cg::ChartState::Failed;
            saveRecord();
            if (batchNext(BatchEnd::Failed, false))
                return;
            showResult(jobFileMissingText(), closeOnly, EndKind::Failed);
            return;
        }
        // A chart that is already on the list (Resume, Update, Top up) goes back to its folder; a new chart's
        // folder is checked by the New chart page when it is pressed, and again here when it waited in the
        // queue (a removed stick). The folder may differ from Settings.
        if ((!newChart_ || fromQueue) && !record_.files.empty()) {
            const wxString folder = wxFileName(cg::fromUtf8(record_.files.front())).GetPath();
            const wxString refusal =
                chartFolderRefusal(folder, cg::sameDir(cg::toUtf8(folder), config_.chartDir(cg::Settings{})));
            if (!refusal.empty()) {
                startFailed({}, refusal, true); // a refusal ends only this chart
                return;
            }
        }
        std::string why;
        const auto cli = resolveCli(settings_, &why, cliDefaultPaths, cliPathEnv);
        if (!cli) {
            startFailed(why);
            return;
        }
        const cg::Settings cliSettings = config_.cliSettings(settings_);
        setPhase(Phase::Checking);
        probe_.check(
            *cli, cliSettings, [this, cli = *cli, cliSettings, iniPath, kind, overwrite](CliProbe::Result r) {
                cg::guarded("job probe", [&] {
                    if (r == CliProbe::Result::Supported) {
                        continueStart(cli, cliSettings, iniPath, kind, overwrite);
                        return;
                    }
                    setPhase(Phase::Idle);
                    startFailed({}, r == CliProbe::Result::TooOld ? cliTooOldText() : cliNoAnswerText());
                });
            });
    });
}

// What follows a supported version check: the cache root, the command line, then the child.
void JobController::continueStart(const std::string& cli, const cg::Settings& cliSettings,
                                  const std::string& iniPath, cg::RunKind kind, bool overwrite) {
    // The plugin's own cache root: created here so the CLI and the disk check find it; failure only
    // logged.
    if (kind != cg::RunKind::BuildFromSaved &&
        !wxFileName::Mkdir(cg::fromUtf8(cliSettings.cacheDir), wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL))
        cg::logLine(wxString::Format("cannot create %s", cg::fromUtf8(cliSettings.cacheDir)));
    argv_ = cg::cliCommand(cli, cg::runArguments(iniPath, kind, overwrite, cliSettings, record_.updateBefore),
                           true);
#ifndef NDEBUG
    if (const char* extra = std::getenv("CG_EXTRA_ARGS")) { // debug builds only: split on ASCII spaces
        std::string part;
        for (const char* c = extra;; ++c) {
            if (*c == ' ' || *c == '\0') {
                if (!part.empty())
                    argv_.push_back(part);
                part.clear();
                if (*c == '\0')
                    break;
            } else {
                part += *c;
            }
        }
    }
#endif
    swapOutputs(iniPath, overwrite);
    record_.state = cg::ChartState::Running;
    saveRecord();
    setPhase(Phase::Running);
    const std::string& first = record_.sourceGuid.empty() ? record_.overlayGuid : record_.sourceGuid;
    strip().showProgress(
        phaseLine(kind != cg::RunKind::BuildFromSaved ? "download" : "export", sourceLabel(first)), -1,
        stopButtonText());
    detailsDirty_ = true;
    pushDetails();
    tick_.Start(1000);
    beginRun();
}

// Starts (or restarts, after a retry wait) the child with argv_; false = it did not start (StartFailed
// shown).
bool JobController::beginRun() {
    progress_.clear();
    runBytes_.clear();
    fills_.clear();
    written_.clear();
    lastError_.clear(); // a retry run starts without the error line of the run before
    CliRunner::Callbacks cb;
    cb.onRecord = [this](const cg::StdoutRecord& r) { cg::guarded("job record", [&] { onRecord(r); }); };
    cb.onStderr = [this](const cg::StderrLine& l) { cg::guarded("job stderr", [&] { onStderr(l); }); };
    cb.onExit = [this](int code, bool) { cg::guarded("job exit", [&] { onExit(code); }); };
    std::string error;
    if (runner_->start(argv_, std::move(cb), &error))
        return true;
    startFailed(error);
    return false;
}

// StartFailed: a new chart becomes Interrupted, any other keeps the state it had.
void JobController::startFailed(const std::string& why, const wxString& headline, bool keepQueue) {
    if (!keepQueue)
        dropQueue(); // the program would be missing or unusable for every waiting chart
    tick_.Stop();
    abandonSwap();
    record_.state = newChart_ ? cg::ChartState::Interrupted : restoreState_;
    saveRecord();
    if (!why.empty())
        messages_.push_back("error: " + why);
    setPhase(Phase::Idle);
    const wxString shown =
        headline.empty() ? outcomeHeadline(cg::Outcome::StartFailed, {}, {}, {}) : headline;
    const Buttons buttons{{preferencesButtonText(),
                           [this] {
                               if (onPreferences)
                                   onPreferences();
                           }},
                          {closeButtonText(), [this] { strip().Hide(); }}};
    if (batchNext(BatchEnd::NotStarted, true, shown, buttons)) // the CLI would be missing for every chart
        return;
    showResult(shown, buttons);
}

void JobController::onRecord(const cg::StdoutRecord& r) {
    if (closing_)
        return;
    if (const auto* f = std::get_if<cg::FillRecord>(&r))
        fills_.push_back(*f);
    else if (const auto* w = std::get_if<cg::WrittenRecord>(&r))
        written_.push_back(*w);
    else if (const auto* s = std::get_if<cg::SnapshotRecord>(&r)) {
        newModelRun_ = s->modelRun; // the LAST snapshot record is the frame used
        addPictureLine(s->guid,
                       weatherPictureLine(cg::fromUtf8(cg::snapshotTimeText(s->time))).utf8_string());
    }
}

// After a step back the CLI prints two snapshot records of one source; the LAST is the frame used (CLI
// 2026.10.10), so a later line of the same GUID replaces the earlier one in Details.
void JobController::addPictureLine(const std::string& guid, std::string line) {
    const auto old = pictureLines_.find(guid);
    if (old == pictureLines_.end()) {
        pictureLines_[guid] = line;
        addMessage(std::move(line));
        return;
    }
    const auto it = std::find(messages_.rbegin(), messages_.rend(), old->second);
    old->second = line;
    if (it == messages_.rend()) { // dropped by the 200-line cap
        addMessage(std::move(line));
        return;
    }
    *it = std::move(line);
    detailsDirty_ = true;
}

void JobController::onStderr(const cg::StderrLine& l) {
    if (const auto* m = std::get_if<cg::MessageLine>(&l)) {
        if (m->kind == cg::MessageLine::Kind::Error)
            lastError_ = m->text;
        if (closing_)
            return;
        const char* prefix = m->kind == cg::MessageLine::Kind::Error     ? "error: "
                             : m->kind == cg::MessageLine::Kind::Warning ? "warning: "
                                                                         : "";
        addMessage(prefix + m->text);
        return;
    }
    if (closing_)
        return;
    const bool running = phase_ == Phase::Running;
    if (const auto* ph = std::get_if<cg::PhaseRecord>(&l)) {
        if (ph->name == "fill") {
            stage_ = cg::LiveStage::Checking;
        } else if (ph->name == "export") {
            stage_ = cg::LiveStage::Building;
            exportPermille_ = 0;
        } else {
            stage_ = sawTotal_ ? cg::LiveStage::Downloading : cg::LiveStage::Sizing;
        }
        if (running)
            strip().showProgress(phaseLine(ph->name, sourceLabel(ph->guid)), -1, stopButtonText());
    } else if (const auto* p = std::get_if<cg::DownloadProgress>(&l)) {
        auto it = std::find_if(progress_.begin(), progress_.end(),
                               [&](const auto& e) { return e.first == p->guid; });
        if (it == progress_.end())
            progress_.emplace_back(p->guid, *p);
        else
            it->second = *p;
        runBytes_[p->guid] = p->downloadedBytes;
        done_ = std::max(done_, cg::jobPermille(progress_, {record_.sourceGuid, record_.overlayGuid}));
        secondsLeft_ = cg::secondsLeft(*p);
        if (p->total > 0) {
            sawTotal_ = true;
            stage_ = cg::LiveStage::Downloading;
        }
        if (running)
            strip().showProgress(progressLine(sourceLabel(p->guid), *p),
                                 p->total > 0 ? static_cast<int>(p->processed * 1000 / p->total) : -1,
                                 stopButtonText());
        detailsDirty_ = true;
        // the sum over the finished runs and the current one against the budget.
        std::int64_t total = queueBytes_ + finishedBytes_;
        for (const auto& [guid, bytes] : runBytes_)
            total += bytes;
        if (running && settings_.slowConnection && !budgetStopped_ &&
            total > static_cast<std::int64_t>(settings_.dataBudgetMb) * 1'000'000) {
            budgetStopped_ = true;
            dropQueue();
            requestTerminate();
        }
    } else if (const auto* e = std::get_if<cg::ExportProgress>(&l)) {
        stage_ = cg::LiveStage::Building;
        exportPermille_ = e->permille;
        if (running)
            strip().showProgress(exportLine(chartNameOf(e->guid), e->permille), e->permille,
                                 stopButtonText());
    }
}

void JobController::requestTerminate() {
    setPhase(Phase::Stopping);
    runner_->terminate();
    strip().showProgress(stoppingText(), -1, stopButtonText());
}

void JobController::stop() {
    cg::guarded("job stop", [&] {
        if (closing_)
            return;
        if (phase_ != Phase::Idle)
            dropQueue(); // the sailor stops downloading: nothing waiting starts; a later press is kept
        stopNow();
    });
}

void JobController::stopNow() {
    cg::guarded("job stop", [&] {
        switch (phase_) {
        case Phase::Checking:
            // Idle before the cancel: nothing may run this case twice (a second click, the probe's own
            // callback)
            setPhase(Phase::Idle);
            probe_.cancel();
            if (newChart_) { // the caller saved it as Running; any other record is still as it was
                record_.state = cg::ChartState::Interrupted;
                saveRecord();
            }
            if (!batchNext(BatchEnd::NotStarted, true)) {
                if (stopNext_) // no result is shown otherwise, as before
                    showResult(outcomeHeadline(cg::Outcome::Interrupted, {}, {}, {}),
                               buttonsFor(cg::Outcome::Interrupted), EndKind::Skipped);
                else
                    clearRun();
            }
            break;
        case Phase::Running:
            userStopped_ = true;
            requestTerminate();
            break;
        case Phase::Stopping: // a second press does nothing: the runner kills after its grace
            break;
        case Phase::RetryWait:
            tick_.Stop();
            abandonSwap();
            record_.state = cg::ChartState::Interrupted;
            saveRecord();
            setPhase(Phase::Idle);
            if (batchNext(BatchEnd::Failed, true))
                break;
            showResult(outcomeHeadline(cg::Outcome::Interrupted, {}, {}, {}),
                       buttonsFor(cg::Outcome::Interrupted), stopNext_ ? EndKind::Skipped : EndKind::Failed);
            break;
        case Phase::Idle:
            break;
        }
    });
}

void JobController::onTick(wxTimerEvent&) {
    cg::guarded("job timer", [&] {
        if (closing_)
            return;
        pushDetails(); // before a retry below empties the progress lines
        if (phase_ == Phase::Running && kind_ != cg::RunKind::BuildFromSaved && ++quietTicks_ >= 60) {
            // a power cut leaves a value at most a minute old; no onChartsChanged (it rebuilds every row)
            quietTicks_ = 0;
            stampDone();
            config_.saveChart(record_);
        } else if (phase_ == Phase::RetryWait) {
            if (--countdown_ > 0) {
                strip().showProgress(retryText(retry_.attempt, countdown_), -1, stopButtonText());
            } else {
                setPhase(Phase::Running);
                beginRun();
            }
        }
    });
}

void JobController::onExit(int exitCode) {
    if (closing_) { // whatever the exit, the record says Interrupted and nothing else happens
        record_.state = cg::ChartState::Interrupted;
        if (!lastError_.empty())
            record_.lastError = lastError_;
        saveRecord();
        phase_ = Phase::Idle;
        return;
    }
    for (const auto& [guid, bytes] : runBytes_)
        finishedBytes_ += bytes;
    runBytes_.clear();
    const cg::Outcome outcome = cg::classifyExit(exitCode, lastError_, false);
    if (outcome == cg::Outcome::Stalled && !userStopped_ && !budgetStopped_ &&
        cg::shouldRetry(outcome, settings_, retry_)) {
        ++retry_.attempt;
        countdown_ = cg::kRetryDelaySec;
        setPhase(Phase::RetryWait);
        strip().showProgress(retryText(retry_.attempt, countdown_), -1, stopButtonText());
        return;
    }
    finishJob(outcome);
}

JobController::Buttons JobController::buttonsFor(cg::Outcome o) {
    const wxString close = closeButtonText();
    auto closeFn = [this] { strip().Hide(); };
    switch (o) {
    case cg::Outcome::Done:
        return {{showButtonText(), [this, box = record_.bbox] { showOnChart(box, area_); }},
                {close, closeFn}};
    case cg::Outcome::ExportFailed:
        if (record_.weather) // an export of a weather source takes the source's last picture
            return {{resumeButtonText(), [this, rec = record_] { start(rec, cg::RunKind::Download, true); }},
                    {close, closeFn}};
        return {{buildFromSavedButtonText(),
                 [this, rec = record_] { start(rec, cg::RunKind::BuildFromSaved, true); }},
                {close, closeFn}};
    case cg::Outcome::Stalled:
    case cg::Outcome::StorageError:
    case cg::Outcome::DownloadIncomplete:
    case cg::Outcome::Interrupted:
    case cg::Outcome::Killed:
        return {{resumeButtonText(), [this, rec = record_] { start(rec, resumeKind(rec), true); }},
                {close, closeFn}};
    default:
        return {{close, closeFn}};
    }
}

// The result of a job whose child ended: record update, registration, hints, strip.
void JobController::finishJob(cg::Outcome outcome) {
    tick_.Stop();
    pushDetails(); // the lines since the last tick: a next job may start before any result shows them
    if (!userStopped_ && (outcome == cg::Outcome::Stalled || outcome == cg::Outcome::StorageError ||
                          outcome == cg::Outcome::Killed))
        dropQueue(); // the link, the disk or the child: every next chart would hit it
    cg::FillTotals fill;
    for (const std::string& guid : {record_.sourceGuid, record_.overlayGuid}) {
        if (guid.empty())
            continue;
        const cg::FillTotals f = cg::sumFill(fills_, guid);
        fill.tiles += f.tiles;
        fill.missing += f.missing;
        fill.bytes += f.bytes;
    }
    std::vector<wxString> names;
    std::vector<std::string> files;
    std::int64_t bytes = 0;
    std::string newSnapshot;
    const bool swapping = !swapTo_.empty();
    const bool ignoreWritten = swapping && outcome != cg::Outcome::Done;
    if (ignoreWritten)
        abandonSwap(); // the old files stay the chart; what this run wrote is ignored
    const std::vector<cg::WrittenRecord> none;
    for (const cg::WrittenRecord& w : ignoreWritten ? none : written_) {
        const std::string path = cg::nativeSeparators(w.path); // the CLI prints '/' on Windows
        names.push_back(wxFileName(cg::fromUtf8(path)).GetName());
        files.push_back(path);
        bytes += w.bytes;
        if (!w.snapshot.empty()) // the last non-empty one: a seamark overlay's empty field leaves the base's
            newSnapshot = record_.snapshot = w.snapshot;
    }
    // a weather update that took the picture the file already holds leaves OpenCPN's list alone
    const bool samePicture = outcome == cg::Outcome::Done && record_.weather &&
                             !cg::pictureChanged(prevSnapshot_, prevModelRun_, newSnapshot, newModelRun_);
    if (!newModelRun_.empty() && !newSnapshot.empty()) // only with the file it belongs to
        record_.modelRun = newModelRun_;
    if (samePicture && swapping) {
        abandonSwap(); // OpenCPN never listed the new name: nothing holds it; the chart stays as it is
        files = record_.files;
    }
    if (!files.empty()) {
        record_.files = files;
        record_.bytes = bytes;
    }
    const bool budget = budgetStopped_ && outcome == cg::Outcome::Interrupted;
    // another run of this job holds the lock; nothing ran, the chart stays as it was
    const bool locked = cg::runLocked(outcome, lastError_);
    if (locked) {
        record_.state = restoreState_;
    } else if (outcome == cg::Outcome::Done) {
        if (!fills_.empty()) { // a build from saved tiles prints no fill records: its numbers stay
            record_.tiles = fill.tiles;
            record_.missing = fill.missing;
        }
        fill.tiles = record_.tiles;
        fill.missing = record_.missing;
        record_.state = record_.missing > 0 ? cg::ChartState::Missing : cg::ChartState::Complete;
        record_.lastError.clear();
        // a finished chart has no pending update; any other end keeps its date for Resume
        record_.updateBefore.clear();
    } else {
        record_.lastError = lastError_;
        switch (outcome) {
        case cg::Outcome::Refused:
        case cg::Outcome::ExportFailed:
        case cg::Outcome::UsageError:
        case cg::Outcome::InternalError:
            record_.state = cg::ChartState::Failed;
            break;
        default:
            record_.state = cg::ChartState::Interrupted;
        }
    }
    bool firstSuccess = false;
    wxString headline = locked   ? runLockedText()
                        : budget ? budgetStopText(settings_.dataBudgetMb)
                                 : outcomeHeadline(outcome, fill, names, lastError_);
    const bool swapped = swapping && outcome == cg::Outcome::Done && !samePicture;
    if (swapped) { // the old files leave the record; OpenCPN may still hold them; saved before the list
                   // update
        completeSwap();
        saveRecord();
    }
    if (outcome == cg::Outcome::Done) {
        if (samePicture) {
            cg::logLine("same weather picture; chart list not updated");
        } else if (settings_.registerCharts && !files.empty() && inBatch_) {
            batchFiles_.insert(batchFiles_.end(), files.begin(), files.end()); // one rescan at the batch end
            batchIds_.push_back(record_.id);
        } else if (settings_.registerCharts && !files.empty()) {
            rescanChartList(files);
            if (!record_.stale.empty()) {
                record_.stale = dropStale(record_.stale); // 5.10 / 5.12; its updates reload the list
                if (!record_.stale.empty()) {
                    lead_ += staleFileText() + "\n";
                    staleTimer_.StartOnce(120000); // retry the held file like after a batch
                }
            }
        } else if (swapped) {
            sweepStale(); // the list is not updated: a try at the job end
        }
        if (!config_.firstSuccessShown()) {
            lead_ +=
                firstSuccessHint() + "\n" + imageryWarningText() + "\n"; // after the first job's kept lines
            firstSuccess = true;
            config_.setFirstSuccessShown();
        }
    }
    saveRecord();
    setPhase(Phase::Idle);
    firstSuccessJob_ = firstSuccess;
    if (batchNext(locked                         ? BatchEnd::Busy
                  : outcome != cg::Outcome::Done ? BatchEnd::Failed
                  : samePicture                  ? BatchEnd::Unchanged
                                                 : BatchEnd::Updated,
                  userStopped_ || budgetStopped_ || outcome == cg::Outcome::Killed,
                  budget ? headline : wxString()))
        return;
    // the weather chart runs next, unless the sailor ended this job
    if (next_ && !userStopped_ && !budgetStopped_ && outcome != cg::Outcome::Killed) {
        keptHeadline_ = headline;
        keptDetails_ = detailsText();
        keptFirstSuccess_ = firstSuccess;
        // the base keeps its bytes: they join the run when a chart is pressed during the follow-up
        const bool inRun = !queue_.empty() || !runLines_.empty();
        if (inRun)
            queueBytes_ += finishedBytes_;
        base_ = EndedBase{record_.name,
                          outcome == cg::Outcome::Done,
                          outcome == cg::Outcome::Done && record_.missing > 0,
                          record_.bbox,
                          finishedBytes_,
                          inRun};
        cg::ChartRecord next = std::move(*next_);
        next_.reset();
        start(std::move(next), cg::RunKind::Download, true);
        return;
    }
    const EndKind end = outcome == cg::Outcome::Done                               ? EndKind::Added
                        : locked || stopNext_ || (userStopped_ && !queue_.empty()) ? EndKind::Skipped
                                                                                   : EndKind::Failed;
    if (showResult(headline, buttonsFor(outcome), end) && firstSuccess)
        strip().openDetails(true);
}

// The folders of the written `files` go to the one chart-list update (see requestRescan).
void JobController::rescanChartList(const std::vector<std::string>& files) {
    std::vector<std::string> dirs;
    for (const std::string& f : files)
        dirs.push_back(cg::parentDir(f));
    requestRescan(dirs);
}

void JobController::startBatch(std::vector<cg::ChartRecord> charts) {
    cg::guarded("batch start", [&] {
        if (busy() || closing_ || inBatch_) {
            cg::logLine("job already running");
            return;
        }
        if (charts.empty())
            return;
        batch_.assign(std::make_move_iterator(charts.begin()), std::make_move_iterator(charts.end()));
        inBatch_ = true;
        batchFiles_.clear();
        batchIds_.clear();
        failedNames_.clear();
        nUpdated_ = nUnchanged_ = nFailed_ = nBusy_ = nNotStarted_ = 0;
        cg::ChartRecord first = std::move(batch_.front());
        batch_.pop_front();
        start(std::move(first), cg::RunKind::Download, true);
    });
}

// A chart of the batch ended (or could not start): count it; then the next chart, or the batch result.
bool JobController::batchNext(BatchEnd how, bool stop, const wxString& reason, const Buttons& buttons) {
    if (!inBatch_)
        return false;
    switch (how) {
    case BatchEnd::Updated:
        ++nUpdated_;
        break;
    case BatchEnd::Unchanged:
        ++nUnchanged_;
        break;
    case BatchEnd::Failed:
        ++nFailed_;
        failedNames_.push_back(cg::fromUtf8(record_.name));
        break;
    case BatchEnd::Busy:
        ++nBusy_;
        break;
    case BatchEnd::NotStarted:
        ++nNotStarted_;
        break;
    }
    if (stop || batch_.empty()) {
        finishBatch(reason, buttons);
        return true;
    }
    cg::ChartRecord next = std::move(batch_.front());
    batch_.pop_front();
    start(std::move(next), cg::RunKind::Download, true);
    return true;
}

void JobController::finishBatch(const wxString& reason, const Buttons& buttons) {
    inBatch_ = false;
    if (!batchFiles_.empty()) {
        rescanChartList(batchFiles_);
        bool left = false;
        if (staleKnown_) { // the list update removed what it could; 5.10 / 5.12 releases the rest
            std::vector<cg::ChartRecord> charts = config_.loadCharts();
            std::erase_if(charts, [&](const cg::ChartRecord& r) {
                return r.stale.empty() || std::ranges::find(batchIds_, r.id) == batchIds_.end();
            });
            left = releaseStale(charts, {}); // no rescan: its updates reload the list
        }
        if (left) {
            lead_ += staleFileText() + "\n";
            staleTimer_.StartOnce(120000); // retry the held files like after a start
        }
    } else if (nUpdated_ == 0 && nUnchanged_ > 0) {
        cg::logLine("same weather pictures; chart list not updated");
    }
    if (nNotStarted_ + static_cast<int>(batch_.size()) > 0)
        cg::logLine(wxString::Format("%d weather charts not started",
                                     nNotStarted_ + static_cast<int>(batch_.size())));
    const int notUpdated = nNotStarted_ + static_cast<int>(batch_.size());
    batch_.clear();
    if (onChartsChanged)
        onChartsChanged();
    // a start failure or the budget stop: the reason headline above the counts, as a single update shows it
    const wxString counts =
        updateAllResultText(nUpdated_, nUnchanged_, nFailed_, nBusy_, notUpdated, failedNames_);
    showResult(reason.empty() ? counts : reason + "\n" + counts,
               buttons.empty() ? Buttons{{closeButtonText(), [this] { strip().Hide(); }}} : buttons,
               EndKind::Batch);
}

void showOnChart(const cg::BBox& box, const AreaTool& area) {
    int w = 0, h = 0;
    if (const auto vp = area.focusViewport()) {
        w = vp->pix_width;
        h = vp->pix_height;
    } else if (wxWindow* canvas = GetOCPNCanvasWindow()) {
        const wxSize s = canvas->GetClientSize();
        const double f = OCPN_GetDisplayContentScaleFactor();
        w = static_cast<int>(s.x * f);
        h = static_cast<int>(s.y * f);
    }
    if (w <= 0 || h <= 0)
        return;
    const cg::LatLon c = cg::centre(box);
    JumpToPosition(c.lat, c.lon, cg::fitScalePpm(box, w, h));
}
