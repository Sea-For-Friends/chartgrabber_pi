// SPDX-License-Identifier: GPL-3.0-or-later
// JobController and showOnChart, against a stand-in
// CLI. The stand-in is a small sh script written into a temp directory (never the real CLI): it saves its
// arguments, prints the stdout / stderr text the test put next to the job file, then exits with the given
// code or waits for a signal. The records it prints are the CLI records (stdout and stderr); the
// error texts are the CLI's. The real CLI is not used here: the proofs that need it are manual.
// A window test: it lives in cg_gui_tests and skips (and says so) without a display.
//
// the stand-in answers `--version` from the file `version` next to it ("chart-grabber-cli 2026.10.0
// (test)" when absent, the tsv level) and counts the probes in `probes`; it records its LC_ALL per run.
//
// The 1 s timer of the controller is stopped in the tests that count ticks and onTick is called by hand, so
// "60 s" and "30 s" cost no time; one test lets the real timer run and checks that it ticks.
#include "area_tool.h"
#include "chart_folder.h"
#include "cli_runner.h"
#include "config_store.h"
#include "job_files.h"
#include "look.h"
#include "messages.h"
#include "ocpn_fakes.h"
#include "progress_strip.h"
#include "queue_list.h"
#include "settings.h"
#include "sources_stub.h"
#include "wx_env.h"

#include <gtest/gtest.h>

#include <wx/app.h>
#include <wx/apptrait.h>
#include <wx/button.h>
#include <wx/evtloop.h>
#include <wx/fileconf.h>
#include <wx/frame.h>
#include <wx/gauge.h>
#include <wx/log.h>
#include <wx/menu.h>
#include <wx/panel.h>
#include <wx/progdlg.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/timer.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <utility>
#include <vector>

// Test-only access to the controller's tick (the 1 s timer handler) and timer. The standard and wx headers
// are already in, so the macro touches only job_controller.h.
#define private public
#include "job_controller.h"
#undef private

#include "rescan_clock.h"

#include <ocpn_plugin.h>

namespace {
// Collects the wxLog lines of one scope and restores the previous target.
class LogCollector : public wxLog {
public:
    std::vector<std::string> messages;
    LogCollector() : previous_(wxLog::SetActiveTarget(this)) {}
    ~LogCollector() override { wxLog::SetActiveTarget(previous_); }

protected:
    void DoLogRecord(wxLogLevel, const wxString& msg, const wxLogRecordInfo&) override {
        messages.push_back(msg.utf8_string());
    }

private:
    wxLog* previous_;
};

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

const std::string kBase = "{11111111-1111-1111-1111-111111111111}";
const std::string kOver = "{22222222-2222-2222-2222-222222222222}";
const std::string kNone = "{33333333-3333-3333-3333-333333333333}";
const std::string kName = "\xD0\x9A\xD0\xB0\xD1\x80\xD1\x82\xD0\xB0 d'x"; // "Карта d'x"
const std::string kSource =
    "\xD0\xA1\xD0\xBF\xD1\x83\xD1\x82\xD0\xBD\xD0\xB8\xD0\xBA Google"; // "Спутник Google"

const std::string kScript =
    std::string("#!/bin/sh\n") + stub::kStopPrelude +
    R"SH(if [ "$1" = --version ]; then # version probe: counted, the answer is in the file `version` next to the script
  d0=$(dirname "$0")
  echo probe >> "$d0/probes"
  cat "$d0/version" 2>/dev/null || echo 'chart-grabber-cli 2026.10.9 (test)'
  exit 0
fi
prev=
for a in "$@"; do
  if [ "$prev" = --job ]; then ini=$a; fi
  prev=$a
done
[ -n "$ini" ] || exit 0 # not a job run (the sources query of the page): touch nothing
dir=$(dirname "$ini")
n=$(cat "$dir/runs" 2>/dev/null || echo 0)
n=$((n + 1))
printf '%s\n' "$@" > "$dir/args.$n"
printf '%s\n' "${LC_ALL-unset}" > "$dir/lcall.$n"
echo $n > "$dir/runs" # last: a test that waits for the count then reads args.$n and lcall.$n
mode=$(cat "$dir/mode.$n" 2>/dev/null)
case $mode in
  wait) trap 'exit 143' TERM ;;
  slowterm) trap 'sleep 0.4; exit 143' TERM ;;
  termzero) trap 'sleep 0.3; exit 0' TERM ;;
  ignore) trap '' TERM ;;
esac
if [ -f "$dir/out.$n" ]; then cat "$dir/out.$n"; fi
if [ -f "$dir/err.$n" ]; then cat "$dir/err.$n" >&2; fi
if [ -f "$dir/hook.$n" ]; then . "$dir/hook.$n"; fi # a test's extra work (writes the Out= file)
case $mode in
  wait|slowterm|termzero|ignore) k=0; while [ $k -lt 1200 ]; do sleep 0.05; k=$((k + 1)); done ;;
  selfkill) kill -9 $$ ;;
esac
exit $(cat "$dir/code.$n" 2>/dev/null || echo 0)
)SH";

std::string u(const wxString& s) {
    return std::string(s.utf8_str());
}

std::string tsv(std::initializer_list<std::string> fields) {
    std::string out;
    for (const std::string& f : fields) {
        if (!out.empty())
            out += '\t';
        out += f;
    }
    return out + "\n";
}

std::string progressDownload(const std::string& guid, int zoom, int processed, int total, std::int64_t bytes,
                             int elapsed) {
    return tsv({"progress", "download", guid, std::to_string(zoom), std::to_string(processed),
                std::to_string(total), "0", std::to_string(bytes), std::to_string(elapsed)});
}

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

void spit(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

// The paths of a record's stale list; the list of paths as stale entries (any file).
std::vector<std::string> stalePaths(const cg::ChartRecord& r) {
    std::vector<std::string> out;
    for (const cg::StaleFile& f : r.stale)
        out.push_back(f.path);
    return out;
}
std::vector<cg::StaleFile> staleOf(const std::vector<std::string>& paths) {
    std::vector<cg::StaleFile> out;
    for (const std::string& p : paths)
        out.push_back({p, -1, 0});
    return out;
}

template <class T> void collect(wxWindow* w, std::vector<T*>& out) {
    if (auto* t = dynamic_cast<T*>(w))
        out.push_back(t);
    for (wxWindow* c : w->GetChildren())
        collect(c, out);
}

class EnvGuard {
public:
    explicit EnvGuard(const char* name) : name_(name) {
        if (const char* v = std::getenv(name)) {
            old_ = v;
            had_ = true;
        }
    }
    ~EnvGuard() {
        if (had_)
            setenv(name_, old_.c_str(), 1);
        else
            unsetenv(name_);
    }

private:
    const char* name_;
    std::string old_;
    bool had_ = false;
};

class JobTest : public ::testing::Test {
protected:
    void SetUp() override {
        if (!wxTheApp || !wxTheApp->IsGUI())
            GTEST_SKIP() << "no display: the job controller test was NOT run";
        loop_.reset(wxTheApp->GetTraits()->CreateEventLoop());
        ASSERT_NE(loop_, nullptr);
        activator_ = std::make_unique<wxEventLoopActivator>(loop_.get());
        char tmpl[] = "/tmp/cgjob-XXXXXX";
        ASSERT_NE(mkdtemp(tmpl), nullptr);
        root_ = tmpl;
        ocpn_fake::privateData = wxString::FromUTF8((root_ / "private").string());
        ocpn_fake::touch = false;
        ocpn_fake::scale = 1.0;
        ocpn_fake::contentScale = 1.0;
        ocpn_fake::jump = {};
        ocpn_fake::updates.clear();
        ocpn_fake::chartDirs.Clear();
        ocpn_fake::optionsDialog = nullptr;
        oldHome_ = getenv("HOME") ? getenv("HOME") : "";
        setenv("HOME", (root_ / "home").c_str(), 1);
        cli_ = (root_ / kName / "fake-cli").string(); // a name with a space, a quote and Cyrillic
        spit(cli_, kScript);
        chmod(cli_.c_str(), 0755);
        config_ = std::make_unique<wxFileConfig>(wxString("cgjobtest"), wxEmptyString,
                                                 wxString::FromUTF8((root_ / "opencpn.conf").string()),
                                                 wxEmptyString, wxCONFIG_USE_LOCAL_FILE);
        store_ = std::make_unique<ConfigStore>(config_.get());
        // the strip takes at most 60 % of the canvas width: wide enough for the longest line
        canvas_ = new wxFrame(nullptr, wxID_ANY, "canvas", wxPoint(-4000, -4000), wxSize(4000, 600));
        store_->setStripHintShown(); // the drag line at the top of Details has its own test
        ocpn_fake::canvasWindow = canvas_;
        area_ = std::make_unique<AreaTool>([] { return wxColour(); }, [] { return false; });
        setSettings([](cg::Settings&) {});
    }
    void TearDown() override {
        cg::sandboxProbe() = [] { return cg::detectSandbox(); }; // a test may have faked Flatpak
        if (!wxTheApp || !wxTheApp->IsGUI())
            return;
        jc_.reset();
        ocpn_fake::canvasWindow = nullptr;
        if (canvas_) {
            canvas_->Close();
            delete canvas_;
        }
        area_.reset();
        store_.reset();
        config_.reset();
        activator_.reset();
        loop_.reset();
        setenv("HOME", oldHome_.c_str(), 1);
        std::error_code ec;
        expectNoProcessesUnder(root_.string());
        fs::remove_all(root_, ec);
    }

    // The rescan timer fires (the test sets the clock first).
    void fireRescanTimer() {
        wxTimerEvent ev(jc().rescanTimer_);
        jc().onRescanTimer(ev);
    }
    // The throttle clock: a test advances it past the 30 s gap, or leaves it for a merged call.
    FakeRescanClock clock_;

    // ---- loop
    bool runUntil(const std::function<bool()>& done, int timeoutMs = 15000) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
        while (!done()) {
            if (Clock::now() >= deadline)
                return false;
            loop_->DispatchTimeout(20);
        }
        return true;
    }
    void runFor(int ms) {
        const auto until = Clock::now() + std::chrono::milliseconds(ms);
        while (Clock::now() < until)
            loop_->DispatchTimeout(20);
    }

    // ---- settings, records, job files
    // The folders of the i-th UpdateChartDBInplace call as UTF-8.
    static std::vector<std::string> dirs(std::size_t i) {
        std::vector<std::string> v;
        for (const wxString& d : ocpn_fake::updates.at(i).dirs)
            v.push_back(d.utf8_string());
        return v;
    }
    void setSettings(const std::function<void(cg::Settings&)>& edit) {
        cg::Settings s = store_->loadSettings();
        s.cliPath = cli_;
        s.stripOnChart = true; // the landed tests are about the chart host; the window host sets it false
        edit(s);
        store_->saveSettings(s);
    }
    // The default chart folder of this test's HOME (it may be missing): a chart goes back to it.
    std::string planned(const std::string& file) const {
        return (root_ / "home" / "Charts" / "ChartGrabber" / file).string();
    }
    cg::ChartRecord makeRecord(const std::string& id, bool withJobIni = true) {
        cg::ChartRecord r;
        r.id = id;
        r.name = kName;
        r.sourceGuid = kBase;
        r.overlayGuid = kOver;
        r.sourceName = kSource;
        r.bbox = {-1.5, 50.25, 2.125, 51.0};
        r.zooms = {8, 9};
        r.created = "2026-10-15T10:15:00";
        r.files = {planned("a.mbtiles"), planned("b.mbtiles")};
        r.state = cg::ChartState::Running; // a new chart, as the dialog hands it over
        if (withJobIni) {
            cg::JobSpec spec;
            spec.sourceGuid = kBase;
            spec.overlayGuid = kOver;
            spec.bbox = r.bbox;
            spec.zooms = r.zooms;
            spec.outFile = "/planned/a.mbtiles";
            spec.overlayOutFile = "/planned/b.mbtiles";
            spec.name = kName;
            spit(jobDir(id) / "job.ini", cg::jobIni(spec));
        }
        return r;
    }
    fs::path jobDir(const std::string& id) const {
        return root_ / "private" / "plugins" / "chartgrabber" / "jobs" / id;
    }
    // What the next run of the stand-in does (runs are numbered from 1).
    void scenario(const std::string& id, int run, const std::string& out, const std::string& err, int code,
                  const std::string& mode = "") {
        const std::string n = std::to_string(run);
        if (!out.empty())
            spit(jobDir(id) / ("out." + n), out);
        if (!err.empty())
            spit(jobDir(id) / ("err." + n), err);
        spit(jobDir(id) / ("code." + n), std::to_string(code));
        if (!mode.empty())
            spit(jobDir(id) / ("mode." + n), mode);
    }
    int runs(const std::string& id) const {
        const std::string t = slurp(jobDir(id) / "runs");
        return t.empty() ? 0 : std::stoi(t);
    }
    std::vector<std::string> argsOf(const std::string& id, int run) const {
        std::vector<std::string> out;
        std::istringstream in(slurp(jobDir(id) / (std::string("args.") + std::to_string(run))));
        for (std::string line; std::getline(in, line);)
            out.push_back(line);
        return out;
    }
    // ---- level of the stand-in, arguments of the default maps / cache folders
    void setVersion(const std::string& line, const std::string& folder = kName) {
        spit(root_ / folder / "version", line + "\n");
    }
    // A second stand-in (own folder, own `version`, own `probes`) for the tests that need two programs.
    std::string standIn(const std::string& folder, const std::string& versionLine) {
        const std::string path = (root_ / folder / "fake-cli").string();
        spit(path, kScript);
        chmod(path.c_str(), 0755);
        setVersion(versionLine, folder);
        return path;
    }
    // A stand-in whose `--version` writes its pid to `pid` and then waits for the file `release` before it
    // answers (a slow program); without `release` it never answers.
    std::string slowStandIn(const std::string& folder) {
        std::string text = kScript;
        const std::string counted = "  echo probe >> \"$d0/probes\"\n";
        const auto at = text.find(counted);
        EXPECT_NE(at, std::string::npos);
        text.insert(at + counted.size(), "  echo $$ > \"$d0/pid.tmp\"; mv \"$d0/pid.tmp\" \"$d0/pid\"\n"
                                         "  while [ ! -f \"$d0/release\" ]; do sleep 0.05; done\n");
        const std::string path = (root_ / folder / "fake-cli").string();
        spit(path, text);
        chmod(path.c_str(), 0755);
        return path;
    }
    void release(const std::string& folder) { spit(root_ / folder / "release", "go\n"); }
    // The pid the slow program's probe wrote; -1 when it never did.
    int slowPid(const std::string& folder) {
        const fs::path file = root_ / folder / "pid";
        if (!runUntil([&] { return fs::exists(file); }))
            return -1;
        int pid = -1;
        std::ifstream(file) >> pid;
        return pid;
    }
    // True once the process is gone and reaped (a zombie still answers kill(pid, 0)).
    bool waitGone(int pid) {
        return runUntil([&] { return ::kill(pid, 0) != 0 && errno == ESRCH; }, 3000);
    }
    int probes(const std::string& folder = kName) const {
        std::istringstream in(slurp(root_ / folder / "probes"));
        int n = 0;
        for (std::string line; std::getline(in, line);)
            ++n;
        return n;
    }
    std::string lcAll(const std::string& id, int run) const {
        std::string t = slurp(jobDir(id) / (std::string("lcall.") + std::to_string(run)));
        if (!t.empty() && t.back() == '\n')
            t.pop_back();
        return t;
    }
    std::string defaultMaps() const { return (root_ / "home" / ".config" / "SAS.Planet" / "Maps").string(); }
    std::string defaultCache() const {
        return (root_ / "private" / "plugins" / "chartgrabber" / "cache").string();
    }
    std::string defaultData() const {
        return (root_ / "private" / "plugins" / "chartgrabber" / "cli-data").string();
    }
    std::string iniOf(const std::string& id) const { return (jobDir(id) / "job.ini").string(); }
    // displayCommand text of the child: env, nice, the program (quoted), then `args`
    std::string shownCommand(const std::string& args) const {
        std::string quoted;
        for (char c : cli_)
            quoted += c == '\'' ? std::string("'\\''") : std::string(1, c);
        return "env LC_ALL=C.UTF-8 nice -n 10 '" + quoted + "' " + args;
    }
    cg::ChartRecord chart(const std::string& id) const {
        for (const cg::ChartRecord& r : store_->loadCharts())
            if (r.id == id)
                return r;
        ADD_FAILURE() << "no chart.ini for " << id;
        return {};
    }
    std::string chartIniText(const std::string& id) const { return slurp(jobDir(id) / "chart.ini"); }

    // ---- controller
    JobController& jc() {
        if (!jc_) {
            jc_ = std::make_unique<JobController>(*store_, look_, *area_);
            jc_->onBusyChanged = [this](bool b) { busyCalls_.push_back(b); };
            jc_->onChartsChanged = [this] { ++changes_; };
            jc_->onPreferences = [this] { ++prefs_; };
        }
        return *jc_;
    }
    void start(const cg::ChartRecord& r, cg::RunKind kind = cg::RunKind::Download, bool overwrite = true) {
        jc().start(r, kind, overwrite);
    }
    // A download with the weather chart that runs right after it.
    void startWithFollowUp(const cg::ChartRecord& r, const cg::ChartRecord& next) {
        cg::QueueEntry e;
        e.record = r;
        e.followUp = next;
        jc().submit(std::move(e));
    }
    bool waitIdle(int timeoutMs = 15000) {
        return runUntil([&] { return !jc().busy(); }, timeoutMs);
    }

    // ---- strip
    ProgressStrip* strip() const {
        std::vector<ProgressStrip*> v; // a child of the canvas
        collect(canvas_, v);
        return v.empty() ? nullptr : v.front();
    }
    std::string stripText() const {
        std::vector<wxStaticText*> v;
        if (strip())
            collect(strip(), v);
        if (v.empty())
            return "<no text>";
        // The strip wraps long text onto several lines: fold each newline (wrap or explicit) to one space.
        std::string text = u(v.front()->GetLabelText());
        for (char& c : text)
            if (c == '\n')
                c = ' ';
        return text;
    }
    bool waitText(const std::string& text, int timeoutMs = 15000) {
        return runUntil([&] { return stripText() == text; }, timeoutMs);
    }
    bool waitTextStarts(const std::string& prefix, int timeoutMs = 15000) {
        return runUntil([&] { return stripText().rfind(prefix, 0) == 0; }, timeoutMs);
    }
    int gaugeValue() const {
        std::vector<wxGauge*> v;
        if (strip())
            collect(strip(), v);
        return v.empty() ? -1 : v.front()->GetValue();
    }
    std::string detailsText() const {
        std::vector<wxTextCtrl*> v;
        if (strip())
            collect(strip(), v);
        return v.empty() ? std::string() : u(v.front()->GetValue());
    }
    // The visible buttons left to right, without Details (Stop included while running).
    std::vector<std::string> buttons() const {
        std::vector<wxButton*> v;
        if (strip())
            collect(strip(), v);
        std::vector<std::string> out;
        for (wxButton* b : v)
            if (b->IsShown() && b->GetLabel() != "Details")
                out.push_back(u(b->GetLabel()));
        return out;
    }
    bool click(const std::string& label, bool pump = true) {
        std::vector<wxButton*> v;
        if (strip())
            collect(strip(), v);
        for (wxButton* b : v) {
            if (!b->IsShown() || u(b->GetLabel()) != label)
                continue;
            wxCommandEvent ev(wxEVT_BUTTON, b->GetId());
            ev.SetEventObject(b);
            b->GetEventHandler()->ProcessEvent(ev);
            wxTheApp->ProcessPendingEvents();
            if (pump)
                runFor(60); // a result button runs its function after the handler returns
            return true;
        }
        return false;
    }
    void tick(int n) {
        wxTimerEvent ev(jc_->tick_);
        for (int i = 0; i < n; ++i)
            jc_->onTick(ev);
    }

    std::unique_ptr<wxEventLoopBase> loop_;
    std::unique_ptr<wxEventLoopActivator> activator_;
    fs::path root_;
    std::string cli_, oldHome_;
    std::unique_ptr<wxFileConfig> config_;
    std::unique_ptr<ConfigStore> store_;
    Look look_;
    std::unique_ptr<AreaTool> area_;
    wxFrame* canvas_ = nullptr;
    std::unique_ptr<JobController> jc_;
    std::vector<bool> busyCalls_;
    int changes_ = 0, prefs_ = 0;
};

// ---------------------------------------------------------------------------------------------- strip lines

// Proof 1: the strip shows the source name, zoom, done/total, MB and time left of every progress record,
// the example included; the gauge follows processed / total.
TEST_F(JobTest, ProgressRecordsUpdateTheStripLine) {
    auto r = makeRecord("20261015-101500");
    scenario(r.id, 1, "",
             tsv({"phase", "download", kBase}) + progressDownload(kBase, 13, 412, 1300, 9400000, 111), 0,
             "wait");
    start(r);
    EXPECT_EQ(busyCalls_, std::vector<bool>{true});
    ASSERT_TRUE(waitText(kSource + ", Coastal: 31 %  9.4 MB  about 4 min left")) << stripText();
    EXPECT_EQ(gaugeValue(), 316); // 412 * 1000 / 1300
    EXPECT_EQ(buttons(), std::vector<std::string>{"Stop"});
    EXPECT_TRUE(strip()->IsShown());
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Running);
}

// Proof 1 (overlay): the seamarks source is named "Seamarks", a GUID of neither source stays a GUID.
TEST_F(JobTest, PhaseAndProgressNameTheSourceByGuid) {
    const std::vector<std::pair<std::string, std::string>> rows = {
        {kBase, kSource}, {kOver, "Seamarks"}, {kNone, kNone}};
    int i = 0;
    for (const auto& [guid, label] : rows) {
        SCOPED_TRACE(label);
        auto r = makeRecord(std::string("20261015-11000") + std::to_string(i++));
        scenario(r.id, 1, "", tsv({"phase", "fill", guid}), 0, "wait");
        start(r);
        ASSERT_TRUE(waitText(label + ": checking the saved tiles...")) << stripText();
        jc().stop();
        ASSERT_TRUE(waitIdle(10000));
    }
    auto r = makeRecord("20261015-110100");
    scenario(r.id, 1, "", progressDownload(kOver, 7, 3, 10, 2000000, 6), 0, "wait");
    start(r);
    ASSERT_TRUE(waitText("Seamarks, zoom 7: 30 %  2.0 MB  about 14 s left")) << stripText(); // 6 * 7 / 3
}

// Proof 1: an export shows the percent and fills the gauge; the overlay file is named "<name> - Seamarks".
TEST_F(JobTest, ExportProgressShowsPercentOfTheNamedChart) {
    auto r = makeRecord("20261015-102000");
    scenario(r.id, 1, "",
             tsv({"phase", "export", kBase}) + tsv({"progress", "export", kBase, "455"}) +
                 tsv({"progress", "export", kOver, "100"}),
             0, "wait");
    start(r);
    ASSERT_TRUE(waitText("Building the chart " + kName + " - Seamarks: 10 %")) << stripText();
    EXPECT_EQ(gaugeValue(), 100);
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
}

// ------------------------------------------------------------------------------------------- Done, 9.3 / 9.4

std::string written(const std::string& guid, const std::string& path, int tiles, std::int64_t bytes) {
    return tsv({"written", guid, path, std::to_string(tiles), std::to_string(bytes)});
}
std::string fill(const std::string& guid, int zoom, int tiles, int missing) {
    return tsv({"fill", guid, std::to_string(zoom), std::to_string(tiles), std::to_string(tiles - missing),
                "0", std::to_string(missing), "5000"});
}

// Proofs 1 and 7: base + seamarks job. Headline, buttons, both files registered in order (refresh on the last
// only), first-success hint and imagery warning once, chart.ini on disk, busy hook, chart hook.
TEST_F(JobTest, TwoChartsAddedRegisteredAndFirstSuccessHintOnce) {
    canvas_->SetSize(wxSize(4000, 600)); // wide enough for the full headline on the strip's three lines
    auto r = makeRecord("20261015-103000");
    fs::create_directories(root_ / "charts"); // the Top up below goes back to this folder
    const std::string a = (root_ / "charts" / (kName + ".mbtiles")).string(),
                      b = (root_ / "charts" / (kName + " - Seamarks.mbtiles")).string();
    scenario(r.id, 1,
             fill(kBase, 8, 100, 0) + fill(kBase, 9, 300, 0) + fill(kOver, 8, 50, 0) +
                 written(kBase, a, 400, 321) + written(kOver, b, 50, 679),
             "", 0);
    ASSERT_FALSE(store_->firstSuccessShown());
    start(r);
    ASSERT_TRUE(waitIdle());
    const std::string headline = "2 charts added: " + kName + ", " + kName + " - Seamarks.";
    EXPECT_EQ(stripText(), headline); // the hint and the warning are in Details
    ASSERT_NE(strip(), nullptr);
    std::vector<wxTextCtrl*> texts;
    collect(strip(), texts);
    ASSERT_EQ(texts.size(), 1u);
    EXPECT_TRUE(texts.front()->IsShown()) << "Details opens by itself on the first success";
    EXPECT_EQ(detailsText().rfind("If the chart is not visible, click it in the chart bar at the bottom. "
                                  "MBTiles charts need OpenGL (Options > Display > Advanced).\n"
                                  "Satellite images can be 40-170 m off the chart: background only, not for "
                                  "navigation near dangers.\n\n",
                                  0),
              0u)
        << detailsText();
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Show", "Close"}));
    ASSERT_EQ(ocpn_fake::updates.size(), 1u); // one rescan for both files (same folder)
    EXPECT_EQ(dirs(0), (std::vector<std::string>{(root_ / "charts").string()}));
    EXPECT_FALSE(ocpn_fake::updates[0].force);
    EXPECT_FALSE(ocpn_fake::updates[0].progress);
    EXPECT_EQ(busyCalls_, (std::vector<bool>{true, false}));
    EXPECT_EQ(changes_, 2); // Running saved at start, the result saved at the end
    EXPECT_TRUE(store_->firstSuccessShown());
    const cg::ChartRecord c = chart(r.id);
    EXPECT_EQ(c.state, cg::ChartState::Complete);
    EXPECT_EQ(c.files, (std::vector<std::string>{a, b}));
    EXPECT_EQ(c.bytes, 1000);
    EXPECT_EQ(c.tiles, 450);
    EXPECT_EQ(c.missing, 0);
    EXPECT_NE(chartIniText(r.id).find("\nState=complete\n"), std::string::npos);

    // Second success (a Top up of the same chart): no hint, no warning.
    ocpn_fake::updates.clear();
    clock_.advance(31000); // past the 30 s gap: the update is not merged
    scenario(r.id, 2, fill(kBase, 8, 100, 0) + written(kBase, a, 400, 321) + written(kOver, b, 50, 679), "",
             0);
    start(chart(r.id));
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "2 charts added: " + kName + ", " + kName + " - Seamarks.");
    EXPECT_EQ(ocpn_fake::updates.size(), 1u); // registered again, once
    EXPECT_EQ(detailsText().find("If the chart is not visible"), std::string::npos) << detailsText();
    EXPECT_EQ(detailsText().find("Satellite images"), std::string::npos);
}

// with the drag line not yet shown, Details starts with it (then the first-success lines);
// after a drop of a strip (the key StripHintShown) a later job has no drag line.
TEST_F(JobTest, TheDragLineStartsDetailsUntilTheFirstDrop) {
    auto r = makeRecord("20261015-103100");
    scenario(r.id, 1, fill(kBase, 8, 100, 0) + written(kBase, "/charts/a.mbtiles", 400, 321), "", 0);
    config_->DeleteEntry("/PlugIns/ChartGrabber/StripHintShown");
    ASSERT_FALSE(store_->stripHintShown());
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(detailsText().rfind("You can drag this strip anywhere on the chart. Double-click it to put it "
                                  "back.\n\nIf the chart is not visible",
                                  0),
              0u)
        << detailsText();
    store_->setStripHintShown();
    scenario(r.id, 2, fill(kBase, 8, 100, 0) + written(kBase, "/charts/a.mbtiles", 400, 321), "", 0);
    start(chart(r.id));
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(detailsText().find("You can drag"), std::string::npos) << detailsText();
}

// OpenCPN deleting the canvas (and so the strip) before the plugin is torn down crashes
// nothing: the controller's weak reference is null and it is destroyed without touching the strip.
TEST_F(JobTest, TheCanvasDeletedBeforeTheControllerTakesTheStripWithIt) {
    auto r = makeRecord("20261015-103200");
    scenario(r.id, 1, fill(kBase, 8, 100, 0) + written(kBase, "/charts/a.mbtiles", 400, 321), "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    wxWeakRef<ProgressStrip> weak(strip());
    ASSERT_TRUE(weak);
    ocpn_fake::canvasWindow = nullptr;
    delete canvas_;
    canvas_ = nullptr;
    EXPECT_FALSE(weak);
    EXPECT_NO_THROW(jc_.reset());
}

// StripOnChart off (the default): the job strip is the child of a floating frame of the canvas's
// top-level window; on: a child of the canvas. The host is read when the strip is created.
TEST_F(JobTest, TheJobStripIsInAFrameByDefaultAndAChildOfTheCanvasWhenTheOptionIsOn) {
    for (const bool onChart : {false, true}) {
        setSettings([&](cg::Settings& s) { s.stripOnChart = onChart; });
        auto r = makeRecord(onChart ? "20261015-103201" : "20261015-103200");
        scenario(r.id, 1, fill(kBase, 8, 100, 0) + written(kBase, "/charts/a.mbtiles", 400, 321), "", 0);
        start(r);
        ASSERT_TRUE(waitIdle());
        ASSERT_NE(strip(), nullptr);
        if (onChart) {
            EXPECT_EQ(strip()->GetParent(), canvas_);
            EXPECT_EQ(ProgressStrip::Host::Canvas, strip()->host());
        } else {
            auto* frame = wxDynamicCast(strip()->GetParent(), wxFrame);
            ASSERT_NE(frame, nullptr);
            EXPECT_EQ(frame->GetParent(), canvas_);
            EXPECT_NE(0, frame->GetWindowStyleFlag() & wxFRAME_FLOAT_ON_PARENT);
            EXPECT_NE(0, frame->GetWindowStyleFlag() & wxFRAME_NO_TASKBAR);
            EXPECT_TRUE(frame->IsShown());
            EXPECT_TRUE(strip()->IsShownOnScreen());
            // The option changed while the strip lives: it keeps its host.
            setSettings([&](cg::Settings& s) { s.stripOnChart = true; });
            EXPECT_EQ(ProgressStrip::Host::Window, strip()->host());
            wxWeakRef<wxFrame> weakFrame(frame);
            jc_.reset(); // ~JobController ends the strip at once: no frame of the plugin is left
            EXPECT_FALSE(weakFrame);
        }
        jc_.reset();
    }
}

// OpenCPN deleting its main window first takes the frame with it.
TEST_F(JobTest, TheWindowHostFrameGoesWithTheMainWindowAndTheControllerSkipsItsDestroy) {
    setSettings([](cg::Settings& s) { s.stripOnChart = false; });
    auto r = makeRecord("20261015-103200");
    scenario(r.id, 1, fill(kBase, 8, 100, 0) + written(kBase, "/charts/a.mbtiles", 400, 321), "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    wxWeakRef<ProgressStrip> weak(strip());
    ASSERT_TRUE(weak);
    ocpn_fake::canvasWindow = nullptr;
    delete canvas_;
    canvas_ = nullptr;
    EXPECT_FALSE(weak);
    EXPECT_NO_THROW(jc_.reset());
}

TEST_F(JobTest, NothingIsRegisteredWhenTheSettingIsOff) {
    setSettings([](cg::Settings& s) { s.registerCharts = false; });
    store_->setFirstSuccessShown();
    auto r = makeRecord("20261015-103100");
    scenario(r.id, 1, written(kBase, "/charts/one.mbtiles", 4, 9), "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "Chart added: one.");
    EXPECT_TRUE(ocpn_fake::updates.empty());
}

// a job that ends Done without a written file calls nothing.
TEST_F(JobTest, NothingIsRegisteredWhenNoFileWasWritten) {
    store_->setFirstSuccessShown();
    ocpn_fake::chartDirs.Add("/x");
    auto r = makeRecord("20261016-100100");
    scenario(r.id, 1, "", "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_TRUE(ocpn_fake::updates.empty());
}

// one UpdateChartDBInplace per job; OpenCPN's folders first (in order), then each folder of
// the written files that is not listed (a trailing '/' ignored), once each, in record order.
TEST_F(JobTest, RegistrationIsOneRescanOfListedFoldersPlusTheJobsFolders) {
    store_->setFirstSuccessShown();
    struct Row {
        const char* name;
        std::vector<std::string> listed;
        std::vector<std::string> files;
        std::vector<std::string> expect;
    };
    const std::vector<Row> rows = {
        {"listed", {"/x", "/charts"}, {"/charts/a.mbtiles"}, {"/x", "/charts"}},
        {"listed with slash", {"/charts/"}, {"/charts/a.mbtiles"}, {"/charts/"}},
        {"listed with slash, spaced name", {"/my charts/"}, {"/my charts/a.mbtiles"}, {"/my charts/"}},
        {"not listed, two files", {"/x"}, {"/charts/a.mbtiles", "/charts/b.mbtiles"}, {"/x", "/charts"}},
        {"two folders", {"/x"}, {"/p/a.mbtiles", "/q/b.mbtiles"}, {"/x", "/p", "/q"}},
        {"odd path",
         {},
         {"/ch a'rts/\xd0\x9c\xd0\xbe\xd1\x80\xd0\xb5/a.mbtiles"},
         {"/ch a'rts/\xd0\x9c\xd0\xbe\xd1\x80\xd0\xb5"}},
    };
    int n = 0;
    for (const Row& row : rows) {
        SCOPED_TRACE(row.name);
        ocpn_fake::updates.clear();
        clock_.advance(31000);
        ocpn_fake::chartDirs.Clear();
        for (const auto& d : row.listed)
            ocpn_fake::chartDirs.Add(wxString::FromUTF8(d));
        auto r = makeRecord(std::string("20261016-10000") + std::to_string(n++));
        std::string out;
        for (const auto& f : row.files)
            out += written(kBase, f, 4, 9);
        scenario(r.id, 1, out, "", 0);
        LogCollector log;
        start(r);
        ASSERT_TRUE(waitIdle());
        ASSERT_EQ(ocpn_fake::updates.size(), 1u);
        EXPECT_EQ(dirs(0), row.expect);
        EXPECT_FALSE(ocpn_fake::updates[0].force);
        EXPECT_FALSE(ocpn_fake::updates[0].progress);
        const std::string line = std::string("ChartGrabber: chart list updated (") +
                                 std::to_string(row.expect.size()) + " folders)";
        EXPECT_NE(std::find(log.messages.begin(), log.messages.end(), line), log.messages.end());
        EXPECT_EQ(stripText().find("did not accept"), std::string::npos);
    }
}

// The chart-list update tells the frame-timer watch: once per UpdateChartDBInplace, after the call returned.
TEST_F(JobTest, TheChartListUpdateHookRunsOnceAfterTheUpdateCall) {
    store_->setFirstSuccessShown();
    ocpn_fake::chartDirs.Add("/x");
    std::vector<std::size_t> updatesSeen;
    jc().onChartListUpdated = [&] { updatesSeen.push_back(ocpn_fake::updates.size()); };
    auto r = makeRecord("20261016-100300");
    scenario(r.id, 1, written(kBase, "/charts/a.mbtiles", 4, 9), "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(updatesSeen, std::vector<std::size_t>{1});
}

TEST_F(JobTest, TheChartListUpdateHookDoesNotRunWithoutAnUpdate) {
    store_->setFirstSuccessShown();
    int calls = 0;
    jc().onChartListUpdated = [&] { ++calls; };
    auto r = makeRecord("20261016-100400");
    scenario(r.id, 1, "", "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_TRUE(ocpn_fake::updates.empty());
    EXPECT_EQ(calls, 0);
}

// The folders of the written files are also saved in OpenCPN's [ChartDirectories] (a rescan alone is lost at
// the next start on 5.14): one entry per new folder in record order, nothing for a folder the config lists or
// for a folder only OpenCPN's in-memory list holds, nothing without written files.
TEST_F(JobTest, RescanSavesTheJobsFoldersInTheOpenCpnConfig) {
    store_->setFirstSuccessShown();
    struct Row {
        const char* name;
        std::vector<std::string> inMemory; // GetChartDBDirArrayString()
        std::vector<std::string> saved;    // [ChartDirectories] before, as stored
        std::vector<std::string> files;
        std::vector<std::string> expect; // [ChartDirectories] values after, in key order
        int logLines;
    };
    const std::vector<Row> rows = {
        {"new folder", {}, {}, {"/charts/a.mbtiles"}, {"/charts^"}, 1},
        {"two files, one folder", {}, {}, {"/charts/a.mbtiles", "/charts/b.mbtiles"}, {"/charts^"}, 1},
        {"two folders", {}, {}, {"/p/a.mbtiles", "/q/b.mbtiles"}, {"/p^", "/q^"}, 2},
        {"already saved", {}, {"/charts^77"}, {"/charts/a.mbtiles"}, {"/charts^77"}, 0},
        {"saved with a slash", {}, {"/charts/^"}, {"/charts/a.mbtiles"}, {"/charts/^"}, 0},
        {"OpenCPN's own folders are not copied", {"/x"}, {}, {"/charts/a.mbtiles"}, {"/charts^"}, 1},
        {"one of two saved", {}, {"/p^"}, {"/p/a.mbtiles", "/q/b.mbtiles"}, {"/p^", "/q^"}, 1},
        {"odd path",
         {},
         {},
         {"/ch a'rts/\xd0\x9c\xd0\xbe\xd1\x80\xd0\xb5/a.mbtiles"},
         {"/ch a'rts/\xd0\x9c\xd0\xbe\xd1\x80\xd0\xb5^"},
         1},
        {"no files", {}, {}, {}, {}, 0},
    };
    int n = 0;
    for (const Row& row : rows) {
        SCOPED_TRACE(row.name);
        ocpn_fake::updates.clear();
        ocpn_fake::chartDirs.Clear();
        for (const auto& d : row.inMemory)
            ocpn_fake::chartDirs.Add(wxString::FromUTF8(d));
        config_->DeleteGroup("/ChartDirectories");
        int i = 1;
        for (const auto& v : row.saved)
            config_->Write(wxString::Format("/ChartDirectories/ChartDir%d", i++), wxString::FromUTF8(v));
        auto r = makeRecord(std::string("20261016-11000") + std::to_string(n++));
        std::string out;
        for (const auto& f : row.files)
            out += written(kBase, f, 4, 9);
        scenario(r.id, 1, out, "", 0);
        LogCollector log;
        start(r);
        ASSERT_TRUE(waitIdle());
        std::vector<std::string> got;
        config_->SetPath("/ChartDirectories");
        wxString key;
        long cookie = 0;
        for (bool more = config_->GetFirstEntry(key, cookie); more; more = config_->GetNextEntry(key, cookie))
            got.push_back(config_->Read(key).ToStdString(wxConvUTF8));
        config_->SetPath("/");
        EXPECT_EQ(got, row.expect);
        EXPECT_EQ(std::count(log.messages.begin(), log.messages.end(),
                             "ChartGrabber: chart folder saved in the OpenCPN config"),
                  row.logLines);
    }
}

// Proof 2: missing tiles -> the headline with the numbers, chart.ini State missing with Tiles / Missing.
TEST_F(JobTest, MissingTilesGiveTheMissingStateAndTheNumbers) {
    store_->setFirstSuccessShown();
    auto one = makeRecord("20261015-104000");
    one.overlayGuid.clear();
    scenario(one.id, 1,
             fill(kBase, 8, 1000, 3) + fill(kBase, 9, 300, 2) + written(kBase, "/charts/m.mbtiles", 1300, 77),
             "", 0);
    start(one);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "Chart added, 5 of 1 300 tiles are missing. Top up later to fill them.");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Show", "Close"}));
    cg::ChartRecord c = chart(one.id);
    EXPECT_EQ(c.state, cg::ChartState::Missing);
    EXPECT_EQ(c.tiles, 1300);
    EXPECT_EQ(c.missing, 5);
    EXPECT_NE(chartIniText(one.id).find("\nState=missing\nTiles=1300\nMissing=5\n"), std::string::npos);

    auto two = makeRecord("20261015-104100"); // base + seamarks: the numbers of both sources add up
    scenario(two.id, 1,
             fill(kBase, 8, 1000, 5) + fill(kOver, 8, 400, 2) + written(kBase, "/charts/n.mbtiles", 1000, 5) +
                 written(kOver, "/charts/n - Seamarks.mbtiles", 400, 6),
             "", 0);
    start(two);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "2 charts added, 7 of 1 400 tiles are missing. Top up later to fill them.");
    c = chart(two.id);
    EXPECT_EQ(c.tiles, 1400);
    EXPECT_EQ(c.missing, 7);
}

// Success clears an old error text; the fill records of a GUID that is neither source are not counted.
TEST_F(JobTest, DoneClearsLastErrorAndIgnoresForeignFillRecords) {
    store_->setFirstSuccessShown();
    auto r = makeRecord("20261015-104200");
    r.lastError = "old trouble";
    scenario(r.id, 1,
             fill(kNone, 8, 999, 999) + fill(kBase, 8, 10, 0) + written(kBase, "/charts/z.mbtiles", 10, 1),
             "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "Chart added: z.");
    const cg::ChartRecord c = chart(r.id);
    EXPECT_EQ(c.lastError, "");
    EXPECT_EQ(c.tiles, 10);
    EXPECT_EQ(c.missing, 0);
}

// 9.3 outcome table, one job per row: headline, state on disk, buttons, last error kept.
struct OutcomeRow {
    const char* name;
    std::string err;
    int code;
    std::string mode;
    std::string headline;
    cg::ChartState state;
    std::vector<std::string> buttons;
    std::string lastError;
};

TEST_F(JobTest, OutcomeTable) {
    using S = cg::ChartState;
    const std::vector<OutcomeRow> rows = {
        {"storage",
         "error: cannot store tiles: no space left\n",
         4,
         "",
         "Cannot save tiles: the disk is full or cannot be written.",
         S::Interrupted,
         {"Resume", "Close"},
         "cannot store tiles: no space left"},
        {"incomplete",
         "error: 12 tiles failed\n",
         4,
         "",
         "The download did not complete; your progress is saved.",
         S::Interrupted,
         {"Resume", "Close"},
         "12 tiles failed"},
        {"refused",
         "error: the area holds no tile at the chosen zooms\n",
         3,
         "",
         "The area has no tiles at the chosen detail.",
         S::Failed,
         {"Close"},
         "the area holds no tile at the chosen zooms"},
        {"exportfailed",
         "error: disk full\n",
         5,
         "",
         "The chart could not be written. Nothing was added.",
         S::Failed,
         {"Build from saved tiles", "Close"},
         "disk full"},
        {"usage",
         "error: --format: expected text or tsv\n",
         2,
         "",
         "The download failed. See Details.",
         S::Failed,
         {"Close"},
         "--format: expected text or tsv"},
        {"internal", "", 1, "", "The download failed. See Details.", S::Failed, {"Close"}, ""},
        {"interrupted",
         "",
         130,
         "",
         "Stopped. Resume any time from My charts.",
         S::Interrupted,
         {"Resume", "Close"},
         ""},
        {"killed",
         "",
         0,
         "selfkill",
         "Stopped by force. Resume continues from the last save (up to 5 minutes lost).",
         S::Interrupted,
         {"Resume", "Close"},
         ""},
    };
    int i = 0;
    for (const OutcomeRow& row : rows) {
        SCOPED_TRACE(row.name);
        auto r = makeRecord(std::string("20261015-12000") + std::to_string(i++));
        scenario(r.id, 1, "", row.err, row.code, row.mode);
        start(r);
        ASSERT_TRUE(waitIdle());
        EXPECT_EQ(stripText(), row.headline);
        EXPECT_EQ(buttons(), row.buttons);
        const cg::ChartRecord c = chart(r.id);
        EXPECT_EQ(c.state, row.state);
        EXPECT_EQ(c.lastError, row.lastError);
        EXPECT_TRUE(ocpn_fake::updates.empty());
    }
    EXPECT_EQ(busyCalls_.size(), rows.size() * 2);
}

// ExportFailed offers "Build from saved tiles": an `export` run with --overwrite and no network flags; the
// numbers of the record stay (the CLI prints no fill records for an export) and decide the state.
TEST_F(JobTest, BuildFromSavedTilesRunsExportAndKeepsTheRecordNumbers) {
    store_->setFirstSuccessShown();
    auto r = makeRecord("20261015-105000");
    r.overlayGuid.clear();
    r.tiles = 1000;
    r.missing = 7;
    scenario(r.id, 1, "", "error: disk full\n", 5);
    scenario(r.id, 2, written(kBase, "/charts/built.mbtiles", 1000, 5), "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    ASSERT_TRUE(click("Build from saved tiles"));
    ASSERT_TRUE(runUntil([&] { return runs(r.id) == 2 && !jc().busy(); }));
    const std::vector<std::string> args = argsOf(r.id, 2);
    EXPECT_EQ(args, (std::vector<std::string>{
                        "export", "--job", iniOf(r.id), "--format=tsv", "--progress=lines", "--cache",
                        defaultCache(), "--datadir=" + defaultData(), "--overwrite", "--stop-on-stdin"}));
    EXPECT_EQ(stripText(), "Chart added, 7 of 1 000 tiles are missing. Top up later to fill them.");
    const cg::ChartRecord c = chart(r.id);
    EXPECT_EQ(c.state, cg::ChartState::Missing);
    EXPECT_EQ(c.tiles, 1000);
    EXPECT_EQ(c.missing, 7);
    EXPECT_EQ(c.lastError, "");
}

// ------------------------------------------------------------------------------------------------- Stop

// Proof 3: Stop -> "Stopping..." at once, the child gets SIGTERM, the result and chart.ini say Interrupted
// within 10 s; Resume runs again (`run --overwrite`) and Details shows the CLI's "continuing the session".
TEST_F(JobTest, StopThenResumeContinuesTheSession) {
    auto r = makeRecord("20261015-106000");
    scenario(r.id, 1, "",
             tsv({"phase", "download", kBase}) + progressDownload(kBase, 13, 412, 1300, 9400000, 111), 0,
             "wait");
    start(r);
    ASSERT_TRUE(waitTextStarts(kSource + ", Coastal"));
    ASSERT_TRUE(click("Stop", false));
    EXPECT_EQ(stripText(), "Stopping - saving progress...");
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(stripText(), "Stopped. Resume any time from My charts.");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Resume", "Close"}));
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Interrupted);

    scenario(r.id, 2, "",
             tsv({"phase", "download", kBase}) + "warning: continuing the session of 2026-10-15 05:17:55\n" +
                 progressDownload(kBase, 14, 5, 1300, 1, 1),
             0, "wait");
    ASSERT_TRUE(click("Resume"));
    ASSERT_TRUE(runUntil([&] {
        const std::string d = detailsText();
        return d.find("continuing the session") != std::string::npos &&
               d.find("z14 5/1300") != std::string::npos;
    }));
    std::string withQuote; // the program path as displayCommand shows it: ' becomes '\''
    for (char c : cli_)
        withQuote += c == '\'' ? std::string("'\\''") : std::string(1, c);
    // a CLI with --progress=lines has no progress note in the fold.
    EXPECT_EQ(detailsText(), kSource + ": z14 5/1300\n\nenv LC_ALL=C.UTF-8 nice -n 10 '" + withQuote +
                                 "' run --job " + iniOf(r.id) + " --format=tsv --progress=lines --cache " +
                                 defaultCache() + " --datadir=" + defaultData() +
                                 " --overwrite\n"
                                 "warning: continuing the session of 2026-10-15 05:17:55\n");
    EXPECT_EQ(argsOf(r.id, 2).front(), "run");
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Running);
    EXPECT_TRUE(jc().busy());
}

// an Update runs the Download argv plus --replace and the date; Stop keeps the date in
// chart.ini; the strip's Resume starts the same update with the same date; Done clears the date.
TEST_F(JobTest, UpdateRunsWithTheDateKeepsItOnStopAndClearsItWhenDone) {
    auto r = makeRecord("20261015-106100");
    r.state = cg::ChartState::Complete;
    r.updateBefore = "2026-09-16T10:00:00";
    store_->saveChart(r);
    const std::vector<std::string> expected{"run",
                                            "--job",
                                            iniOf(r.id),
                                            "--format=tsv",
                                            "--progress=lines",
                                            "--cache",
                                            defaultCache(),
                                            "--datadir=" + defaultData(),
                                            "--overwrite",
                                            "--replace",
                                            "--replace-older-than=2026-09-16T10:00:00",
                                            "--stop-on-stdin"};
    scenario(r.id, 1, "", tsv({"phase", "download", kBase}), 0, "wait");
    start(r, cg::RunKind::Update, true);
    // the stand-in writes its count after its argument file: a non-empty file may still be half written, and
    // a Stop sent before the count lets the next run reuse the number 1.
    ASSERT_TRUE(runUntil([&] { return runs(r.id) == 1; }));
    EXPECT_EQ(argsOf(r.id, 1), expected);
    ASSERT_TRUE(click("Stop", false));
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(chart(r.id).updateBefore, "2026-09-16T10:00:00");
    EXPECT_NE(chartIniText(r.id).find("LastError=\nUpdateBefore=2026-09-16T10:00:00\n"), std::string::npos);

    scenario(r.id, 2, "", "", 0);
    ASSERT_TRUE(click("Resume"));
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(argsOf(r.id, 2), expected);
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Complete);
    EXPECT_EQ(chart(r.id).updateBefore, "");
    EXPECT_NE(chartIniText(r.id).find("UpdateBefore=\nWeather="), std::string::npos);
}

// every Done clears the date: a finished chart has no pending update.
TEST_F(JobTest, BuildFromSavedEndingDoneClearsTheUpdateDate) {
    auto r = makeRecord("20261015-106200");
    r.state = cg::ChartState::Interrupted;
    r.updateBefore = "2026-09-16T10:00:00";
    store_->saveChart(r);
    scenario(r.id, 1, "", "", 0);
    start(r, cg::RunKind::BuildFromSaved, true);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Complete);
    EXPECT_EQ(chart(r.id).updateBefore, "");
    EXPECT_EQ(argsOf(r.id, 1).front(), "export");
}

// a child that ignores the stop: the strip shows only "Stop" while stopping, a second press
// neither kills early nor changes the text, the runner kills after its grace: Killed headline.
TEST_F(JobTest, AChildThatIgnoresTheStopIsKilledByTheRunnerAfterTheGrace) {
    auto r = makeRecord("20261015-107000");
    // the phase text comes from the child (start() itself shows "downloading"), so the trap is installed
    scenario(r.id, 1, "", tsv({"phase", "fill", kBase}), 0, "ignore");
    start(r);
    jc_->runner_->setStopGraceMs(800);
    ASSERT_TRUE(waitTextStarts(kSource + ": checking the saved tiles"));
    ASSERT_TRUE(click("Stop", false));
    EXPECT_EQ(stripText(), "Stopping - saving progress...");
    ASSERT_TRUE(click("Stop", false)); // a second press does nothing
    runFor(200);
    EXPECT_TRUE(jc().busy());
    EXPECT_EQ(buttons(), std::vector<std::string>{"Stop"});
    EXPECT_EQ(stripText(), "Stopping - saving progress...");
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(stripText(), "Stopped by force. Resume continues from the last save (up to 5 minutes lost).");
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Interrupted);
}

// A plain Stop in slow mode below the limit is not a budget stop.
TEST_F(JobTest, UserStopInSlowModeShowsTheStoppedTextNotTheBudgetText) {
    setSettings([](cg::Settings& s) { s.slowConnection = true; });
    auto r = makeRecord("20261015-107100");
    scenario(r.id, 1, "", progressDownload(kBase, 13, 1, 10, 500, 1), 0, "wait");
    start(r);
    ASSERT_TRUE(waitTextStarts(kSource + ", Coastal"));
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(stripText(), "Stopped. Resume any time from My charts.");
    EXPECT_EQ(argsOf(r.id, 1),
              (std::vector<std::string>{"run", "--job", iniOf(r.id), "--format=tsv", "--progress=lines",
                                        "--cache", defaultCache(), "--datadir=" + defaultData(), "--threads",
                                        "1", "--overwrite", "--stop-on-stdin"}));
}

// ------------------------------------------------------------------------------------------ retry, budget

const char* const kStall = "error: no progress for 300 s: tile server silent\n";

// Proof 4: Stalled in normal mode -> three automatic retries with a 60 s countdown each, the same argv,
// the busy flag never drops between them; the fourth stall ends the job.
// Every wait is for a condition, with no time budget that a slow host (an emulated CPU, a loaded machine) can
// miss: a run of the stand-in script costs about a second there. A job that ends too early (no retry) is
// seen at once, not after a timeout. The guard only keeps a hung test from blocking the suite for ever.
TEST_F(JobTest, StallRetriesThreeTimesWithTheSameArgumentsThenPauses) {
    constexpr int kHangGuardMs = 120000;
    auto r = makeRecord("20261015-108000");
    for (int n = 1; n <= 4; ++n)
        scenario(r.id, n, "", kStall, 4);
    start(r);
    jc_->tick_.Stop();
    for (int attempt = 1; attempt <= 3; ++attempt) {
        SCOPED_TRACE(attempt);
        const std::string att = std::to_string(attempt);
        const std::string countdown = "No connection. Retry in 60 s (" + att + " of 3)";
        ASSERT_TRUE(runUntil([&] { return stripText() == countdown || !jc().busy(); }, kHangGuardMs));
        ASSERT_EQ(stripText(), countdown) << "the job ended instead of waiting to retry";
        EXPECT_EQ(runs(r.id), attempt);
        EXPECT_EQ(buttons(), std::vector<std::string>{"Stop"});
        EXPECT_TRUE(jc().busy());
        tick(1);
        EXPECT_EQ(stripText(), "No connection. Retry in 59 s (" + att + " of 3)");
        tick(58);
        EXPECT_EQ(stripText(), "No connection. Retry in 1 s (" + att + " of 3)");
        tick(1); // countdown over: the child runs again
        ASSERT_TRUE(runUntil([&] { return runs(r.id) == attempt + 1; }, kHangGuardMs));
    }
    ASSERT_TRUE(waitIdle(kHangGuardMs));
    EXPECT_EQ(runs(r.id), 4);
    EXPECT_EQ(argsOf(r.id, 2), argsOf(r.id, 1));
    EXPECT_EQ(argsOf(r.id, 4), argsOf(r.id, 1));
    EXPECT_EQ(stripText(), "No connection. Download paused; your progress is saved.");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Resume", "Close"}));
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(chart(r.id).lastError, "no progress for 300 s: tile server silent");
    EXPECT_EQ(busyCalls_, (std::vector<bool>{true, false}));
}

// beginRun forgets the error line of the run before: run 2 exits 4 without one, so it is not a stall.
TEST_F(JobTest, ARetryRunStartsWithoutTheErrorOfTheRunBefore) {
    auto r = makeRecord("20261015-108050");
    scenario(r.id, 1, "", kStall, 4);
    scenario(r.id, 2, "", "", 4);
    start(r);
    jc_->tick_.Stop();
    ASSERT_TRUE(waitText("No connection. Retry in 60 s (1 of 3)")) << stripText();
    tick(60);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(r.id), 2);
    EXPECT_EQ(stripText().find("No connection"), std::string::npos) << stripText();
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Resume", "Close"}));
}

// Slow mode: no automatic retry.
TEST_F(JobTest, SlowModeDoesNotRetryAStall) {
    setSettings([](cg::Settings& s) { s.slowConnection = true; });
    auto r = makeRecord("20261015-108100");
    scenario(r.id, 1, "", kStall, 4);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "No connection. Download paused; your progress is saved.");
    EXPECT_EQ(runs(r.id), 1);
}

// Stop during the countdown: Interrupted at once, no further run, the timer cannot restart anything.
TEST_F(JobTest, StopDuringTheCountdownInterrupts) {
    auto r = makeRecord("20261015-108200");
    scenario(r.id, 1, "", kStall, 4);
    start(r);
    jc_->tick_.Stop();
    ASSERT_TRUE(waitText("No connection. Retry in 60 s (1 of 3)")) << stripText();
    tick(3);
    ASSERT_TRUE(click("Stop"));
    EXPECT_EQ(stripText(), "Stopped. Resume any time from My charts.");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Resume", "Close"}));
    EXPECT_FALSE(jc().busy());
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(busyCalls_, (std::vector<bool>{true, false}));
    tick(60); // a late tick must not start a run
    runFor(300);
    EXPECT_EQ(runs(r.id), 1);
}

// The 1 s timer really ticks: the countdown moves on its own.
TEST_F(JobTest, TheRealTimerCountsTheRetryDown) {
    auto r = makeRecord("20261015-108300");
    scenario(r.id, 1, "", kStall, 4);
    start(r);
    ASSERT_TRUE(waitTextStarts("No connection. Retry in"));
    ASSERT_TRUE(runUntil([&] { return stripText() != "No connection. Retry in 60 s (1 of 3)"; }, 4000))
        << stripText();
    const std::string t = stripText();
    EXPECT_TRUE(t == "No connection. Retry in 59 s (1 of 3)" || t == "No connection. Retry in 58 s (1 of 3)")
        << t;
}

// Proof 5: slow mode with a budget: the sum of the latest bytes per GUID over the data limit stops the job
// (strictly more than the limit); the stop shows the budget text; normal mode has no budget.
struct BudgetRow {
    const char* name;
    bool slow;
    std::string progress;
    bool stops;
};

TEST_F(JobTest, BudgetStopsASlowJobWhenTheLimitIsCrossed) {
    const std::vector<BudgetRow> rows = {
        {"over", true, progressDownload(kBase, 13, 1, 9, 1000001, 1), true},
        {"exactly the limit", true, progressDownload(kBase, 13, 1, 9, 1000000, 1), false},
        {"two sources add up", true,
         progressDownload(kBase, 13, 1, 9, 600000, 1) + progressDownload(kOver, 13, 1, 9, 600000, 1), true},
        {"latest value per source, not a sum of records", true,
         progressDownload(kBase, 13, 1, 9, 600000, 1) + progressDownload(kBase, 13, 2, 9, 700000, 2), false},
        {"normal mode has no budget", false, progressDownload(kBase, 13, 1, 9, 5000000, 1), false},
    };
    store_->setFirstSuccessShown();
    int i = 0;
    for (const BudgetRow& row : rows) {
        SCOPED_TRACE(row.name);
        setSettings([&](cg::Settings& s) {
            s.slowConnection = row.slow;
            s.dataBudgetMb = 1;
        });
        auto r = makeRecord(std::string("20261015-13000") + std::to_string(i++));
        r.overlayGuid = kOver;
        // The child always waits for a signal: a job that must NOT be stopped is seen to be still running.
        scenario(r.id, 1, "", row.progress, 0, "wait");
        start(r);
        if (row.stops) {
            ASSERT_TRUE(waitIdle(10000));
            EXPECT_EQ(stripText(), "Stopped at your data limit (1 MB). Resume to continue.");
            EXPECT_EQ(buttons(), (std::vector<std::string>{"Resume", "Close"}));
            EXPECT_EQ(chart(r.id).state, cg::ChartState::Interrupted);
        } else {
            ASSERT_TRUE(waitTextStarts(kSource + ", Coastal"));
            runFor(300);
            EXPECT_TRUE(jc().busy());
            EXPECT_EQ(stripText().rfind(kSource + ", Coastal", 0), 0u) << stripText();
            jc().stop();
            ASSERT_TRUE(waitIdle(10000));
            EXPECT_EQ(stripText(), "Stopped. Resume any time from My charts.");
        }
    }
}

// ------------------------------------------------------------------------------------- Details and messages

TEST_F(JobTest, DetailsHoldTheLast200MessageLinesWithTheirPrefixes) {
    auto r = makeRecord("20261015-109000");
    std::string err = "error: first error\nwarning: first warning\nplain note\n";
    for (int i = 1; i <= 250; ++i) {
        char line[32];
        std::snprintf(line, sizeof line, "warning: line %03d\n", i);
        err += line;
    }
    scenario(r.id, 1, "", err, 0, "wait");
    start(r);
    ASSERT_TRUE(runUntil([&] { return detailsText().find("warning: line 250\n") != std::string::npos; }));
    const std::string d = detailsText();
    EXPECT_NE(d.find("warning: line 051\n"), std::string::npos); // 3 + 250 = 253 lines, the last 200 stay
    EXPECT_EQ(d.find("warning: line 050\n"), std::string::npos);
    EXPECT_EQ(d.find("plain note"), std::string::npos);
    EXPECT_EQ(d.find("first error"), std::string::npos);
    // the lines kept are exactly 200
    std::size_t count = 0;
    for (std::size_t p = d.find("warning: line"); p != std::string::npos; p = d.find("warning: line", p + 1))
        ++count;
    EXPECT_EQ(count, 200u);
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
}

TEST_F(JobTest, DetailsKeepThePrefixesOfErrorsWarningsAndPlainLines) {
    auto r = makeRecord("20261015-109100");
    scenario(r.id, 1, "", "error: e1\nwarning: w1\nplain note\n", 1);
    start(r);
    ASSERT_TRUE(waitIdle());
    const std::string d = detailsText();
    EXPECT_NE(d.find("\nerror: e1\nwarning: w1\nplain note\n"), std::string::npos) << d;
}

// A burst of lines rebuilds the Details once, at the next tick; the job end pushes what no tick saw.
TEST_F(JobTest, ABurstOfMessageLinesPushesTheDetailsOnceAtTheTickAndAtTheJobEnd) {
    auto r = makeRecord("20261224-030000");
    std::string err;
    for (int i = 1; i <= 50; ++i) {
        char line[32];
        std::snprintf(line, sizeof line, "warning: line %03d\n", i);
        err += line;
    }
    scenario(r.id, 1, "", err, 0, "wait");
    spit(jobDir(r.id) / "hook.1",
         "while [ ! -f \"$dir/more\" ]; do sleep 0.05; done\necho 'warning: last line' >&2\n");
    start(r);
    ASSERT_TRUE(runUntil([&] { return jc().tick_.IsRunning(); }));
    jc().tick_.Stop(); // ticks by hand from here
    const int before = strip()->detailsPushesForTest();
    ASSERT_TRUE(runUntil([&] { return jc().messages_.size() == 50; }));
    EXPECT_EQ(strip()->detailsPushesForTest(), before);
    EXPECT_EQ(detailsText().find("warning: line"), std::string::npos) << detailsText();
    tick(1);
    EXPECT_EQ(strip()->detailsPushesForTest(), before + 1);
    EXPECT_NE(detailsText().find("warning: line 001\n"), std::string::npos) << detailsText();
    EXPECT_NE(detailsText().find("warning: line 050\n"), std::string::npos) << detailsText();
    tick(1);
    EXPECT_EQ(strip()->detailsPushesForTest(), before + 1) << "nothing new";

    spit(jobDir(r.id) / "more", "");
    ASSERT_TRUE(runUntil([&] { return jc().messages_.size() == 51; }));
    EXPECT_EQ(strip()->detailsPushesForTest(), before + 1);
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(strip()->detailsPushesForTest(), before + 2) << "the job end";
    EXPECT_NE(detailsText().find("warning: last line\n"), std::string::npos) << detailsText();
}

// ------------------------------------------------------------------------------------ StartFailed, job file

// Proof 8: a wrong CliPath -> the headline, a working Preferences... button, Close hides the strip; a new
// chart becomes Interrupted, another keeps its state.
TEST_F(JobTest, StartFailedOffersPreferencesAndKeepsOrInterruptsTheRecord) {
    setSettings([&](cg::Settings& s) { s.cliPath = (root_ / "nowhere" / "cli").string(); });
    auto fresh = makeRecord("20261015-110000");
    start(fresh);
    EXPECT_FALSE(jc().busy());
    EXPECT_EQ(stripText(), "Chart Grabber CLI was not found. Install the chart-grabber-c"
                           "li package, or choose the program under Advanced in Preferences.");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Preferences...", "Close"}));
    EXPECT_EQ(chart(fresh.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(prefs_, 0);
    ASSERT_TRUE(click("Preferences..."));
    EXPECT_EQ(prefs_, 1);
    ASSERT_TRUE(click("Close"));
    EXPECT_FALSE(strip()->IsShown());
    EXPECT_TRUE(busyCalls_.empty());

    auto old = makeRecord("20261015-110100");
    old.state = cg::ChartState::Complete;
    store_->saveChart(old);
    start(old);
    EXPECT_EQ(chart(old.id).state, cg::ChartState::Complete);
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Preferences...", "Close"}));
    EXPECT_TRUE(strip()->IsShown()); // the next start() shows the strip again
}

// a chart with files goes back to its folder; under Flatpak a folder outside home stops the job
// before any program is probed or run.
TEST_F(JobTest, AResumeInAFolderFlatpakCannotKeepDoesNotStart) {
    auto r = makeRecord("20261015-120800");
    r.state = cg::ChartState::Interrupted;
    r.files = {"/mnt/boat/a.mbtiles"};
    store_->saveChart(r);
    cg::sandboxProbe() = [] { return cg::Sandbox{true, "/home/nobody", {}}; };
    start(r);
    EXPECT_FALSE(jc().busy());
    EXPECT_EQ(stripText(),
              "OpenCPN from Flathub can only keep charts inside your home folder. Choose a folder there.");
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(probes(), 0);
    EXPECT_EQ(runs(r.id), 0);
    // a folder that was removed: the general rule (this host is not Flatpak)
    cg::sandboxProbe() = [] { return cg::detectSandbox(); };
    r.files = {(root_ / "gone folder" / "a.mbtiles").string()};
    start(r);
    EXPECT_FALSE(jc().busy());
    EXPECT_EQ(stripText(), "This folder cannot be written. Choose another one.");
    EXPECT_EQ(runs(r.id), 0);
}

// Carried item (one "program not found" text): with no CliPath and no Chart Grabber CLI on PATH the headline
// AND the `error:` line under Details are cliNotFoundText(); nothing is probed, no child starts.
TEST_F(JobTest, NoProgramOnPathGivesTheSameTextInTheHeadlineAndTheDetails) {
    // Through the seam, so an installed /usr/bin/chart-grabber-cli cannot be found.
    fs::create_directories(root_ / "empty path");
    jc().cliDefaultPaths = {(root_ / "no-such" / "chart-grabber-cli").string()};
    jc().cliPathEnv = (root_ / "empty path").string();
    setSettings([](cg::Settings& s) { s.cliPath.clear(); });
    auto r = makeRecord("20261015-120700");
    start(r);
    EXPECT_FALSE(jc().busy());
    const std::string text = "Chart Grabber CLI was not found. Install the chart-grabber-c"
                             "li package, or choose the program under Advanced in Preferences.";
    EXPECT_EQ(stripText(), text);
    EXPECT_NE(detailsText().find("error: " + text + "\n"), std::string::npos) << detailsText();
    EXPECT_EQ(probes(), 0);
    EXPECT_EQ(runs(r.id), 0);
}

// with CliPath empty the automatic program is cliDefaultPaths, and it is probed and run.
TEST_F(JobTest, EmptyCliPathUsesTheDefaultPathSeam) {
    const std::string other = standIn("default seam", "chart-grabber-cli 2026.10.9 (test)");
    fs::create_directories(root_ / "empty path");
    jc().cliDefaultPaths = {other};
    jc().cliPathEnv = (root_ / "empty path").string();
    setSettings([](cg::Settings& s) { s.cliPath.clear(); });
    auto r = makeRecord("20261015-120701");
    start(r);
    ASSERT_TRUE(runUntil([&] { return runs(r.id) == 1; })) << "the program of the default list ran the job";
    EXPECT_EQ(probes("default seam"), 1);
    EXPECT_EQ(probes(), 0) << "the fixture's own stand-in is not the one used";
    EXPECT_NE(stripText(), "");
}

// Proof 8: no job.ini -> its headline, state Failed, Close only, no child.
TEST_F(JobTest, MissingJobFileFailsTheChartWithoutRunning) {
    auto r = makeRecord("20261015-111000", false);
    start(r);
    EXPECT_FALSE(jc().busy());
    EXPECT_EQ(stripText(),
              "The download settings of this chart are missing. Delete the chart and make it again.");
    EXPECT_EQ(buttons(), std::vector<std::string>{"Close"});
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Failed);
    EXPECT_EQ(runs(r.id), 0);
    EXPECT_TRUE(busyCalls_.empty());
}

// CG_EXTRA_ARGS (debug builds only): split on spaces, empty parts dropped, appended after the run arguments.
TEST_F(JobTest, ExtraArgumentsAreAppendedInDebugBuilds) {
#ifdef NDEBUG
    GTEST_SKIP() << "CG_EXTRA_ARGS exists in debug builds only: NOT run";
#else
    EnvGuard guard("CG_EXTRA_ARGS");
    setenv("CG_EXTRA_ARGS", "  --stall-timeout   5 x ", 1);
    auto r = makeRecord("20261015-112000");
    start(r, cg::RunKind::Download, true);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(argsOf(r.id, 1),
              (std::vector<std::string>{"run", "--job", iniOf(r.id), "--format=tsv", "--progress=lines",
                                        "--cache", defaultCache(), "--datadir=" + defaultData(),
                                        "--overwrite", "--stall-timeout", "5", "x", "--stop-on-stdin"}));
#endif
}

// ---------------------------------------------------------------------------------------- shutdown (OpenCPN
// closes or the plugin is disabled)

// Quit during a download: the destructor sends the stop line, waits at most 2 s WITHOUT running events (a
// timer due during the wait has not fired when it returns), kills a child that ignores the line, saves the
// record Interrupted and makes no strip, result or rescan request.
TEST_F(JobTest, DestroyedWhileRunningWaitsWithoutEventsKillsAndSavesInterrupted) {
    struct Row {
        const char* mode;
        const char* suffix;
        long minMs, maxMs;
    };
    for (const Row& row :
         {Row{"slowterm", "00", 0, 1500}, Row{"termzero", "01", 0, 1500}, Row{"ignore", "02", 1900, 2500}}) {
        SCOPED_TRACE(row.mode);
        busyCalls_.clear();
        ocpn_fake::updates.clear();
        auto r = makeRecord(std::string("20261015-1140") + row.suffix);
        scenario(r.id, 1, written(kBase, "/charts/late.mbtiles", 4, 9),
                 tsv({"phase", "fill", kBase}) + "error: disk is slow\n", 0, row.mode);
        start(r);
        ASSERT_TRUE(waitTextStarts(kSource + ": checking the saved tiles"));
        runFor(100);
        JobController* raw = jc_.get();
        const cg::ChartRecord second = makeRecord("20261015-114999");
        bool reentered = false;
        wxEvtHandler handler;
        wxTimer timer(&handler);
        handler.Bind(wxEVT_TIMER, [&](wxTimerEvent&) {
            reentered = true;
            raw->stop();
            raw->start(second, cg::RunKind::Download, true);
        });
        timer.StartOnce(100);
        const std::size_t before = busyCalls_.size();
        const int changesBefore = changes_;
        const auto t0 = Clock::now();
        jc_.reset();
        const long tookMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        timer.Stop();
        EXPECT_GE(tookMs, row.minMs);
        EXPECT_LT(tookMs, row.maxMs);
        EXPECT_FALSE(reentered) << "an event was dispatched inside the destructor";
        EXPECT_EQ(runs("20261015-114999"), 0);
        EXPECT_EQ(runs(r.id), 1);
        const cg::ChartRecord c = chart(r.id);
        EXPECT_EQ(c.state, cg::ChartState::Interrupted);
        EXPECT_EQ(c.lastError, "disk is slow");
        EXPECT_EQ(c.files, (std::vector<std::string>{planned("a.mbtiles"), planned("b.mbtiles")}));
        EXPECT_NE(chartIniText(r.id).find("\nState=interrupted\n"), std::string::npos);
        EXPECT_TRUE(ocpn_fake::updates.empty());
        EXPECT_EQ(busyCalls_.size(), before); // the hooks were cleared first
        EXPECT_EQ(changes_, changesBefore);
        EXPECT_EQ(strip(), nullptr);
        EXPECT_FALSE(fs::exists(jobDir("20261015-114999") / "chart.ini")); // start() never ran
    }
}

// Shutdown: no exit arrived (here: a retry wait, the child is gone) -> the destructor saves Interrupted
// itself.
TEST_F(JobTest, DestroyedInARetryWaitSavesInterrupted) {
    auto r = makeRecord("20261015-115000");
    scenario(r.id, 1, "", kStall, 4);
    start(r);
    jc_->tick_.Stop();
    ASSERT_TRUE(waitText("No connection. Retry in 60 s (1 of 3)")) << stripText();
    const std::size_t before = busyCalls_.size();
    jc_.reset();
    const cg::ChartRecord c = chart(r.id);
    EXPECT_EQ(c.state, cg::ChartState::Interrupted);
    EXPECT_EQ(c.lastError, "no progress for 300 s: tile server silent");
    EXPECT_EQ(runs(r.id), 1);
    EXPECT_EQ(busyCalls_.size(), before);
    EXPECT_EQ(strip(), nullptr);
}

// ------------------------------------------------------------------------------------------------ Show

// 9.4: Show moves the view to the centre of the chart's box, the scale fits the box into the canvas; the
// content scale factor multiplies the client size; nothing else moves the view.
TEST_F(JobTest, ShowButtonJumpsToTheChartAndNothingElseDoes) {
    store_->setFirstSuccessShown();
    auto canvas = new wxPanel(canvas_, wxID_ANY, wxDefaultPosition, wxSize(800, 600));
    canvas->SetClientSize(800, 600);
    ocpn_fake::canvasWindow = canvas;
    auto r = makeRecord("20261015-116000");
    r.bbox = {-1.5, 50.25, 2.125, 51.0};
    r.overlayGuid.clear();
    scenario(r.id, 1, written(kBase, "/charts/s.mbtiles", 1, 1), "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(ocpn_fake::jump.calls, 0);
    ASSERT_TRUE(click("Show"));
    ASSERT_EQ(ocpn_fake::jump.calls, 1);
    EXPECT_DOUBLE_EQ(ocpn_fake::jump.lat, 50.625);
    EXPECT_DOUBLE_EQ(ocpn_fake::jump.lon, 0.3125);
    EXPECT_GT(ocpn_fake::jump.scale, 0);
    ocpn_fake::canvasWindow = canvas_;
}

TEST_F(JobTest, ShowOnChartFitsTheBoxIntoTheCanvasOrTheFocusViewport) {
    auto* canvas = new wxPanel(canvas_, wxID_ANY, wxDefaultPosition, wxSize(800, 600));
    canvas->SetClientSize(800, 600);
    ASSERT_EQ(canvas->GetClientSize(), wxSize(800, 600));
    ocpn_fake::canvasWindow = canvas;
    const cg::BBox box{-1, -1, 1,
                       1}; // 2 x 2 degrees at the equator: 222 640 m each way (111 320 m per degree)
    showOnChart(box, *area_);
    ASSERT_EQ(ocpn_fake::jump.calls, 1);
    EXPECT_DOUBLE_EQ(ocpn_fake::jump.lat, 0);
    EXPECT_DOUBLE_EQ(ocpn_fake::jump.lon, 0);
    EXPECT_NEAR(ocpn_fake::jump.scale, 600.0 / 222640.0, 1e-12);

    ocpn_fake::contentScale = 2.0; // physical pixels
    showOnChart(box, *area_);
    EXPECT_NEAR(ocpn_fake::jump.scale, 1200.0 / 222640.0, 1e-12);
    ocpn_fake::contentScale = 1.0;

    const cg::BBox north{10, 49, 12, 51}; // width shrinks with cos(50 deg) = 0.6427876096865393
    canvas->SetClientSize(300, 800);
    ASSERT_EQ(canvas->GetClientSize(), wxSize(300, 800));
    showOnChart(north, *area_);
    EXPECT_DOUBLE_EQ(ocpn_fake::jump.lat, 50);
    EXPECT_DOUBLE_EQ(ocpn_fake::jump.lon, 11);
    EXPECT_NEAR(ocpn_fake::jump.scale, 300.0 / (222640.0 * 0.6427876096865393), 1e-12);

    PlugIn_ViewPort vp{}; // the focus canvas viewport wins over the window
    vp.pix_width = 1000;
    vp.pix_height = 500;
    area_->rememberViewport(0, vp);
    showOnChart(box, *area_);
    EXPECT_NEAR(ocpn_fake::jump.scale, 500.0 / 222640.0, 1e-12);
    EXPECT_EQ(ocpn_fake::jump.calls, 4);
    ocpn_fake::canvasWindow = canvas_;
}

TEST_F(JobTest, ShowOnChartDoesNothingWithoutAnySizeToFit) {
    ocpn_fake::canvasWindow = nullptr;
    showOnChart({-1, -1, 1, 1}, *area_);
    EXPECT_EQ(ocpn_fake::jump.calls, 0);
    ocpn_fake::canvasWindow = canvas_;
}

// ------------------------------------------------------------------- levels, locale

// Proofs 1 and 6, tsv level: the child is `env LC_ALL=C.UTF-8 nice -n 10 <cli> ...`, sees LC_ALL=C.UTF-8
// whatever the user's locale, Stop still ends it (SIGTERM reaches the stand-in itself: env and nice exec) and
// the result is Interrupted; the cache folder is created before the run; one probe ran.
TEST_F(JobTest, TheChildGetsLcAllAndTheTsvArgumentsAndStopStillEndsIt) {
    EnvGuard guard("LC_ALL");
    setenv("LC_ALL", "ru_RU.UTF-8", 1);
    ASSERT_FALSE(fs::exists(defaultCache()));
    auto r = makeRecord("20261015-120000");
    scenario(r.id, 1, "", progressDownload(kBase, 13, 412, 1300, 9400000, 111), 0, "wait");
    start(r);
    ASSERT_TRUE(waitTextStarts(kSource + ", Coastal")) << stripText(); // the trap is set by then
    EXPECT_TRUE(fs::is_directory(defaultCache())) << "created before the child starts";
    EXPECT_EQ(lcAll(r.id, 1), "C.UTF-8");
    EXPECT_EQ(argsOf(r.id, 1),
              (std::vector<std::string>{"run", "--job", iniOf(r.id), "--format=tsv", "--progress=lines",
                                        "--cache", defaultCache(), "--datadir=" + defaultData(),
                                        "--overwrite", "--stop-on-stdin"}));
    EXPECT_NE(detailsText().find("\n" +
                                 shownCommand("run --job " + iniOf(r.id) +
                                              " --format=tsv --progress=lines --cache " + defaultCache() +
                                              " --datadir=" + defaultData() + " --overwrite") +
                                 "\n"),
              std::string::npos)
        << detailsText();
    EXPECT_EQ(probes(), 1);
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(stripText(), "Stopped. Resume any time from My charts.");
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Interrupted);
}

// Proof 4: the folders given in Preferences pass through unchanged after --format/--progress and the cache
// folder is created with its parents.
TEST_F(JobTest, GivenFoldersPassThroughUnchanged) {
    const std::string maps = (root_ / "maps \xD1\x91 d'x").string();
    const std::string cache = (root_ / "\xD0\xBA\xD1\x8D\xD1\x88 d'x" / "a b").string();
    fs::create_directories(maps);
    std::ofstream(fs::path(maps) / "a.zmp") << "x"; // --maps is passed only when the folder holds a source
    setSettings([&](cg::Settings& s) {
        s.mapsDir = maps;
        s.cacheDir = cache;
    });
    const std::string bundled = (root_ / "bundled d'x").string();
    store_->setBundledSourcesDir(bundled);
    auto r = makeRecord("20261015-120100");
    scenario(r.id, 1, "", "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(argsOf(r.id, 1),
              (std::vector<std::string>{"run", "--job", iniOf(r.id), "--format=tsv", "--progress=lines",
                                        "--maps", bundled, "--maps", maps, "--cache", cache,
                                        "--datadir=" + defaultData(), "--overwrite", "--stop-on-stdin"}));
    EXPECT_TRUE(fs::is_directory(cache));
    EXPECT_FALSE(fs::exists(defaultCache()));
    EXPECT_EQ(store_->loadSettings().cacheDir, cache);
}

// ---- the records of --progress=lines (CLI 2026.11.3), captured in tests/fixtures/cli-2026.11.3/

namespace {
const std::string kEsri = "{7B743985-BC5F-4AB6-8915-AC5DBBB8F552}";
const std::string kMarks = "{AB8A8685-AEC6-4E16-80DA-DC4AC37E4777}";

// A capture of the pinned CLI 2026.11.3 with the scratch directory of its capture replaced by /scr.
std::string fixtureNew(const std::string& name) {
    std::string t = slurp(fs::path(CG_FIXTURES_DIR) / "cli-2026.11.3" / name);
    EXPECT_FALSE(t.empty()) << name;
    for (std::size_t at; (at = t.find("$SCRATCH")) != std::string::npos;)
        t.replace(at, 8, "/scr");
    return t;
}

// The first n lines of a fixture text.
std::string headLines(const std::string& text, int n) {
    std::istringstream in(text);
    std::string out, line;
    for (int i = 0; i < n && std::getline(in, line); ++i)
        out += line + "\n";
    return out;
}
} // namespace

// Proof 5: the Details fold of a running job starts with the progress lines, never with a progress note; the
// real stderr of the captured run (phases, a `warning:` between records, the final record printed twice) is
// read as records and messages.
TEST_F(JobTest, TheDetailsStartWithTheProgressLines) {
    auto r = makeRecord("20261015-121000");
    r.sourceGuid = kEsri;
    r.overlayGuid = kMarks;
    scenario(r.id, 1, "", fixtureNew("run-continued.stderr"), 0, "wait");
    start(r);
    ASSERT_TRUE(waitText("Building the chart " + kName + " - Seamarks: 100 %")) << stripText();
    tick(1); // the Details follow at the job's tick
    EXPECT_EQ(
        detailsText(),
        kSource + ": z13 243/243\nSeamarks: z13 243/243\n\n" +
            shownCommand("run --job " + iniOf(r.id) + " --format=tsv --progress=lines --cache " +
                         defaultCache() + " --datadir=" + defaultData() + " --overwrite") +
            "\nwarning: \"Esri World Imagery\": the provider's terms of use may not allow downloading tiles "
            "for "
            "offline use. Read https://www.arcgis.com/home/item.html?id=10df2279f9684e4a9f6a7f08febac2a9 "
            "before downloading; you are responsible for complying.\n"
            "warning: continuing the session of 2026-10-23 12:28:26\n");
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
}

// Proof 4 (R-a), run: `phase download` with no progress record before the export phase (core
// download_runner.cpp:511-512). The strip goes from the "downloading" line to the "writing" line, the Details
// fold has no progress line, and the whole run ends Done with the chart registered.
TEST_F(JobTest, ARunWhosePhaseDownloadHasNoProgressGoesOnToWritingAndEndsDone) {
    store_->setFirstSuccessShown();
    const std::string err = fixtureNew("run-phase-without-progress.stderr");
    auto r = makeRecord("20261015-121100");
    r.sourceGuid = kEsri;
    r.overlayGuid.clear();
    scenario(r.id, 1, "", headLines(err, 1), 0, "wait");
    start(r);
    ASSERT_TRUE(waitText(kSource + ": downloading...")) << stripText();
    EXPECT_EQ(detailsText(),
              "\n" +
                  shownCommand("run --job " + iniOf(r.id) + " --format=tsv --progress=lines --cache " +
                               defaultCache() + " --datadir=" + defaultData() + " --overwrite") +
                  "\n");
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));

    auto w = makeRecord("20261015-121101");
    w.sourceGuid = kEsri;
    w.overlayGuid.clear();
    scenario(w.id, 1, "", headLines(err, 2), 0, "wait");
    start(w);
    ASSERT_TRUE(waitText(kSource + ": building the chart...")) << stripText();
    EXPECT_EQ(detailsText().find(": z"), std::string::npos) << detailsText();
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));

    auto d = makeRecord("20261015-121102");
    d.sourceGuid = kEsri;
    d.overlayGuid.clear();
    scenario(d.id, 1, fill(kEsri, 9, 4, 0) + written(kEsri, "/charts/a.mbtiles", 4, 99), err, 0);
    start(d);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(d.id).state, cg::ChartState::Complete);
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), (std::vector<std::string>{"/charts"}));
    EXPECT_EQ(detailsText().find(": z"), std::string::npos) << detailsText();
}

// Proofs 4 / 5 (R-a, R-b), resume-shaped stream: phase A, phase B, `error: cannot continue <file of B>`, then
// the progress record of A. The figures are those of the record and are shown for A; B gets no progress line;
// the error is kept as an error message.
TEST_F(JobTest, AResumeShapedStreamShowsTheProgressRecordForItsGuidAsGiven) {
    auto r = makeRecord("20261015-121200");
    r.sourceGuid = kEsri;
    r.overlayGuid = kMarks;
    scenario(r.id, 1, "", fixtureNew("resume-refused-b.stderr"), 0, "wait");
    start(r);
    ASSERT_TRUE(waitText(kSource + ", Passage: 7 %  0.3 MB  about 11 s left")) << stripText();
    tick(1);                     // the Details follow at the job's tick
    EXPECT_EQ(gaugeValue(), 78); // 19 * 1000 / 243
    EXPECT_EQ(detailsText(),
              kSource + ": z11 19/243\n\n" +
                  shownCommand("run --job " + iniOf(r.id) + " --format=tsv --progress=lines --cache " +
                               defaultCache() + " --datadir=" + defaultData() + " --overwrite") +
                  "\nerror: cannot continue /scr/data/AutoSave/25574d75ff1b/" + kMarks +
                  "/final.sls: the session does not match the job\n");
    EXPECT_TRUE(jc().busy());
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
}

// Proof 5 (R-b), sums: two phase records and one progress record count the record's bytes once. The limit is
// 1 MB and the record says 999 999 bytes: not exceeded; 1 000 001 bytes of the same stream stop the job.
TEST_F(JobTest, TheDataLimitCountsAResumeShapedStreamOnce) {
    setSettings([](cg::Settings& s) {
        s.slowConnection = true;
        s.dataBudgetMb = 1;
    });
    const std::string err = fixtureNew("resume-refused-b.stderr");
    const auto withBytes = [&](const std::string& bytes) {
        std::string t = err;
        t.replace(t.find("291609"), 6, bytes);
        return t;
    };
    auto r = makeRecord("20261015-121300");
    r.sourceGuid = kEsri;
    r.overlayGuid = kMarks;
    scenario(r.id, 1, "", withBytes("999999"), 0, "wait");
    start(r);
    ASSERT_TRUE(waitTextStarts(kSource + ", Passage: 7 %")) << stripText();
    runFor(300);
    EXPECT_TRUE(jc().busy());
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(stripText(), "Stopped. Resume any time from My charts.");

    auto o = makeRecord("20261015-121301");
    o.sourceGuid = kEsri;
    o.overlayGuid = kMarks;
    scenario(o.id, 1, "", withBytes("1000001"), 0, "wait");
    start(o);
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(stripText(), "Stopped at your data limit (1 MB). Resume to continue.");
}

// Proof 6 (R-c): a progress record with an empty GUID is a progress record: it neither crashes
// nor stops the job, and the next record with a GUID is shown.
TEST_F(JobTest, AProgressRecordWithAnEmptyGuidKeepsTheJobRunningAndTheNextRecordIsShown) {
    const std::string err = fixtureNew("progress-empty-guid.stderr");
    auto r = makeRecord("20261015-121400");
    r.sourceGuid = kEsri;
    r.overlayGuid.clear();
    scenario(r.id, 1, "", headLines(err, 2), 0, "wait");
    start(r);
    ASSERT_TRUE(runUntil([&] { return detailsText().find(": z3 5/243\n") != std::string::npos; }))
        << detailsText();
    runFor(300);
    EXPECT_TRUE(jc().busy());
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Running);
    EXPECT_NE(stripText().find(", zoom 3: 2 %"), std::string::npos) << stripText();
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));

    auto n = makeRecord("20261015-121401");
    n.sourceGuid = kEsri;
    n.overlayGuid.clear();
    scenario(n.id, 1, "", err, 0, "wait");
    start(n);
    ASSERT_TRUE(waitText(kSource + ", Passage: 7 %  0.3 MB  about 23 s left")) << stripText();
    tick(1); // the Details follow at the job's tick
    EXPECT_EQ(detailsText().substr(0, detailsText().find("\n\n")), ": z3 5/243\n" + kSource + ": z11 19/243");
    EXPECT_TRUE(jc().busy());
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
}

// the real stderr of the pinned 2026.11.3 CLI. A run (the plugin's command) puts the CLI's
// navigation notice into Details exactly once, after the phase lines and before the first tile; an export
// capture of the same job holds none. Nothing in the plugin matches the wording: the line is shown as it
// came.
TEST_F(JobTest, TheCliNavigationNoticeReachesDetailsOnceForARunAndNotForAnExport) {
    store_->setFirstSuccessShown();
    const auto capture = [](const char* name) {
        return slurp(fs::path(CG_FIXTURES_DIR) / "cli-2026.11.3" / name);
    };
    const std::string notice =
        "warning: \"EMODnet Bathymetry (world)\": not for navigation. This source is not an "
        "official nautical chart; do not use it to navigate.\n";
    auto r = makeRecord("20261018-078000");
    r.sourceGuid = "{C44877A0-D455-4238-B5E2-C8BFF25FC0D4}";
    ASSERT_NE(capture("run-navigation-warning.stderr").find(notice), std::string::npos);
    scenario(r.id, 1, capture("run-navigation-warning.stdout"), capture("run-navigation-warning.stderr"), 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    const std::string d = detailsText();
    const std::size_t at = d.find(notice);
    ASSERT_NE(at, std::string::npos) << d;
    EXPECT_EQ(d.find(notice, at + 1), std::string::npos) << "once";
    EXPECT_EQ(d.find("not for navigation"),
              at + std::string("warning: \"EMODnet Bathymetry (world)\": ").size());

    auto e = makeRecord("20261018-078100");
    e.sourceGuid = "{C44877A0-D455-4238-B5E2-C8BFF25FC0D4}";
    scenario(e.id, 1, capture("export-navigation-warning.stdout"),
             capture("export-navigation-warning.stderr"), 0);
    start(e, cg::RunKind::BuildFromSaved, true);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(detailsText().find("not for navigation"), std::string::npos) << detailsText();
}

// Proof 5, step 3a: a program that is too old (0.1.0, 2026.10.3) or is no tile program: no child for the job
// (only the probe ran), the result line is cliTooOldText() with Preferences..., a new chart becomes
// Interrupted and another keeps its state.
TEST_F(JobTest, ATooOldProgramStartsNoChildAndKeepsTheRecordState) {
    int i = 0;
    for (const char* line : {"old-tiles 0.1.0 (test)", "chart-grabber-cli 2026.10.3 (test)", "hello world"}) {
        SCOPED_TRACE(line);
        const std::string folder = std::string("old ") + std::to_string(++i);
        const std::string old = standIn(folder, line);
        setSettings([&](cg::Settings& s) { s.cliPath = old; });
        busyCalls_.clear();
        auto fresh = makeRecord(std::string("20261015-12060") + std::to_string(i));
        start(fresh);
        ASSERT_TRUE(waitIdle());
        EXPECT_EQ(stripText(),
                  "Chart Grabber CLI is too old. Install the current chart-grabber-cli package.");
        EXPECT_EQ(buttons(), (std::vector<std::string>{"Preferences...", "Close"}));
        EXPECT_EQ(chart(fresh.id).state, cg::ChartState::Interrupted);
        EXPECT_EQ(runs(fresh.id), 0);
        EXPECT_FALSE(fs::exists(jobDir(fresh.id) / "args.1"));
        EXPECT_EQ(detailsText(), "");
        EXPECT_EQ(probes(folder), 1) << "only the probe ran";
        EXPECT_EQ(busyCalls_, (std::vector<bool>{true, false})) << "busy while the version was checked";
        EXPECT_FALSE(fs::exists(defaultCache())) << "no cache folder for a job that does not start";
        ASSERT_TRUE(click("Preferences..."));
        EXPECT_EQ(prefs_, i);

        auto kept = makeRecord(std::string("20261015-12061") + std::to_string(i));
        kept.state = cg::ChartState::Missing;
        store_->saveChart(kept);
        start(kept);
        EXPECT_EQ(chart(kept.id).state, cg::ChartState::Missing);
        EXPECT_EQ(stripText(),
                  "Chart Grabber CLI is too old. Install the current chart-grabber-cli package.");
        EXPECT_EQ(runs(kept.id), 0);
        EXPECT_EQ(probes(folder), 1) << "the second start uses the cached probe";
        EXPECT_FALSE(jc().busy()) << "a cache hit is answered before start() returns";
        EXPECT_EQ(busyCalls_, (std::vector<bool>{true, false, true, false}));
    }
}

// The version check does not block: while a slow program is asked, busy() is true, there is no strip and no
// cache folder yet, a second start is refused and the loop keeps running; when the answer comes the job runs.
TEST_F(JobTest, ASlowVersionCheckKeepsTheControllerBusyRefusesASecondStartAndThenRunsTheJob) {
    const std::string slow = slowStandIn("slow probe");
    setSettings([&](cg::Settings& s) { s.cliPath = slow; });
    LogCollector log;
    auto r = makeRecord("20261122-100000");
    scenario(r.id, 1, "", progressDownload(kBase, 13, 412, 1300, 9400000, 111), 0, "wait");
    start(r);
    EXPECT_TRUE(jc().busy()) << "start() returned while the version is still being checked";
    EXPECT_EQ(busyCalls_, std::vector<bool>{true});
    ASSERT_GT(slowPid("slow probe"), 0) << "the program was started for the check";
    EXPECT_TRUE(!strip() || !strip()->IsShown()) << "no strip while the version is checked";
    EXPECT_FALSE(fs::exists(defaultCache())) << "the job did not start yet";
    EXPECT_EQ(runs(r.id), 0);
    ASSERT_TRUE(jc().live().has_value());
    EXPECT_EQ(jc().live()->chartId, r.id);

    auto other = makeRecord("20261122-100001");
    start(other);
    EXPECT_NE(std::find(log.messages.begin(), log.messages.end(), "ChartGrabber: job already running"),
              log.messages.end());
    EXPECT_EQ(jc().live()->chartId, r.id) << "the refused start changed nothing";

    runFor(300); // the loop runs during the wait
    EXPECT_TRUE(jc().busy());
    EXPECT_EQ(runs(r.id), 0);
    release("slow probe");
    ASSERT_TRUE(waitTextStarts(kSource + ", Coastal")) << stripText();
    EXPECT_EQ(probes("slow probe"), 1);
    EXPECT_EQ(runs(other.id), 0);
    EXPECT_TRUE(fs::is_directory(defaultCache()));
    EXPECT_EQ(busyCalls_, std::vector<bool>{true}) << "busy did not flicker between the check and the run";
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Interrupted);
}

// A program that does not answer: after the limit the job ends with the "did not answer" text, no job child
// ran, a new chart is Interrupted and another record keeps its state, nothing is cached (the next start
// asks the program again).
TEST_F(JobTest, AProgramThatDoesNotAnswerEndsTheStartWithTheNoAnswerTextAndIsNotCached) {
    const std::string slow = slowStandIn("mute");
    setSettings([&](cg::Settings& s) { s.cliPath = slow; });
    jc().probe_.setTimeoutMs(2000); // the script of a stand-in needs 0.3 to 0.6 s to start on macOS
    LogCollector log;
    const std::string text = "Chart Grabber CLI did not answer within 10 seconds. Try again. If it happens "
                             "again, send the log file with a problem report.";
    auto fresh = makeRecord("20261122-100100");
    start(fresh);
    EXPECT_TRUE(jc().busy());
    const int pid = slowPid("mute");
    ASSERT_GT(pid, 0);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), text);
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Preferences...", "Close"}));
    EXPECT_EQ(chart(fresh.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(runs(fresh.id), 0);
    EXPECT_FALSE(fs::exists(defaultCache())) << "no cache folder for a job that does not start";
    EXPECT_EQ(busyCalls_, (std::vector<bool>{true, false}));
    EXPECT_NE(std::find(log.messages.begin(), log.messages.end(),
                        "ChartGrabber: tile program did not answer in 10 s; stopped"),
              log.messages.end());
    EXPECT_TRUE(waitGone(pid)) << "the hung program was killed";

    auto kept = makeRecord("20261122-100101");
    kept.state = cg::ChartState::Missing;
    store_->saveChart(kept);
    fs::remove(root_ / "mute" / "pid");
    start(kept);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(probes("mute"), 2) << "a program that did not answer is asked again";
    EXPECT_EQ(stripText(), text);
    EXPECT_EQ(chart(kept.id).state, cg::ChartState::Missing);
    EXPECT_EQ(runs(kept.id), 0);
    EXPECT_TRUE(waitGone(slowPid("mute")));

    release("mute");
    auto next = makeRecord("20261122-100102");
    scenario(next.id, 1, "", "", 0);
    start(next);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(probes("mute"), 3);
    EXPECT_EQ(runs(next.id), 1) << "the answer arrived, the job ran";
}

// Stop while the version is checked: the check's child is killed, no job child, no strip, a new chart is
// Interrupted and any other record keeps its state and its progress; the controller is usable again.
TEST_F(JobTest, StopDuringTheVersionCheckKillsTheProbeKeepsTheRecordAndStartsNoJob) {
    const std::string slow = slowStandIn("stoppable");
    setSettings([&](cg::Settings& s) { s.cliPath = slow; });
    auto kept = makeRecord("20261122-100200");
    kept.state = cg::ChartState::Interrupted;
    kept.done = 600;
    store_->saveChart(kept);
    start(kept, cg::RunKind::Download, true);
    const int pid = slowPid("stoppable");
    ASSERT_GT(pid, 0);
    ASSERT_TRUE(jc().busy());
    jc().stop();
    EXPECT_FALSE(jc().busy());
    EXPECT_EQ(busyCalls_, (std::vector<bool>{true, false}));
    EXPECT_TRUE(!strip() || !strip()->IsShown()) << "no strip for a stop before the job started";
    EXPECT_EQ(chart(kept.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(chart(kept.id).done, 600);
    EXPECT_TRUE(waitGone(pid)) << "the probe's child is killed";
    release("stoppable");
    runFor(300);
    EXPECT_EQ(runs(kept.id), 0) << "no job child, not even after the late answer";
    EXPECT_FALSE(jc().busy());
    EXPECT_FALSE(fs::exists(defaultCache()));

    fs::remove(root_ / "stoppable" / "pid");
    fs::remove(root_ / "stoppable" / "release");
    auto fresh = makeRecord("20261122-100201");
    start(fresh);
    ASSERT_GT(slowPid("stoppable"), 0);
    jc().stop();
    EXPECT_FALSE(jc().busy());
    EXPECT_EQ(chart(fresh.id).state, cg::ChartState::Interrupted) << "a new chart is saved as Interrupted";
    EXPECT_EQ(runs(fresh.id), 0);

    release("stoppable");
    fs::remove(root_ / "stoppable" / "pid");
    auto again = makeRecord("20261122-100202");
    scenario(again.id, 1, "", "", 0);
    start(again);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(again.id), 1) << "a stopped check leaves the controller ready";
}

// Stop during the version check runs no event: a 10 ms timer set before the call has not fired when stop()
// returns (the probe's runner is abandoned, not waited for in a nested loop), and the child is gone.
TEST_F(JobTest, StopDuringTheVersionCheckReturnsWithoutDispatchingEvents) {
    const std::string slow = slowStandIn("nonested");
    setSettings([&](cg::Settings& s) { s.cliPath = slow; });
    auto fresh = makeRecord("20261122-100210");
    start(fresh);
    const int pid = slowPid("nonested");
    ASSERT_GT(pid, 0);
    bool fired = false;
    wxEvtHandler handler;
    wxTimer timer(&handler);
    handler.Bind(wxEVT_TIMER, [&](wxTimerEvent&) { fired = true; });
    timer.StartOnce(10);
    std::this_thread::sleep_for(std::chrono::milliseconds(30)); // due when stop() runs
    const auto t0 = Clock::now();
    jc().stop();
    EXPECT_LT(Clock::now() - t0, std::chrono::milliseconds(1500));
    EXPECT_FALSE(fired) << "an event was dispatched inside stop()";
    EXPECT_FALSE(jc().busy());
    EXPECT_TRUE(waitGone(pid));
    EXPECT_TRUE(fired) << "the timer was live";
}

// A second Stop that arrives while the first one still runs (here from the hook that the first one's record
// save fires) does not save the record or end the batch again.
TEST_F(JobTest, ASecondStopInsideTheFirstOneDuringTheVersionCheckSavesOnce) {
    const std::string slow = slowStandIn("twice");
    setSettings([&](cg::Settings& s) { s.cliPath = slow; });
    auto fresh = makeRecord("20261122-100220");
    start(fresh);
    ASSERT_GT(slowPid("twice"), 0);
    int stops = 0;
    jc().onChartsChanged = [&] {
        ++changes_;
        if (++stops == 1)
            jc().stop(); // the second click, inside the first one's save
    };
    const std::size_t busyBefore = busyCalls_.size();
    jc().stop();
    EXPECT_EQ(stops, 1) << "the record was saved once";
    EXPECT_EQ(chart(fresh.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(busyCalls_.size(), busyBefore + 1) << "busy went false once";
    EXPECT_FALSE(jc().busy());
}

// Closing OpenCPN (the controller is destroyed) during the version check: the probe's child is killed, no job
// child starts and a record that is not new keeps its state.
TEST_F(JobTest, DestroyingTheControllerDuringTheVersionCheckKillsTheProbeAndKeepsTheRecord) {
    const std::string slow = slowStandIn("closing");
    setSettings([&](cg::Settings& s) { s.cliPath = slow; });
    auto kept = makeRecord("20261122-100300");
    kept.state = cg::ChartState::Missing;
    store_->saveChart(kept);
    start(kept);
    const int pid = slowPid("closing");
    ASSERT_GT(pid, 0);
    ASSERT_TRUE(jc().busy());
    jc_.reset();
    EXPECT_TRUE(waitGone(pid));
    release("closing");
    runFor(300);
    EXPECT_EQ(runs(kept.id), 0);
    EXPECT_EQ(chart(kept.id).state, cg::ChartState::Missing);
}

// ------------------------------------------------------------------------------------- the bar

std::string exportProgress(const std::string& guid, int permille) {
    return tsv({"progress", "export", guid, std::to_string(permille)});
}

// Proof 3: live() is nullopt when idle; right after the start it is Sizing with the pulse; a progress record
// with a total gives Downloading with the MEAN of the two sources (base 100/200, overlay not seen: 250) and
// the seconds left (elapsed 40 * 100 / 100); Stop gives Stopping with the bar kept.
TEST_F(JobTest, LiveFollowsSizingDownloadingAndStopping) {
    auto r = makeRecord("20261016-100000");
    EXPECT_EQ(jc().live(), std::nullopt);
    scenario(r.id, 1, "", tsv({"phase", "download", kBase}) + progressDownload(kBase, 13, 100, 200, 1000, 40),
             0, "wait");
    start(r);
    auto l = jc().live();
    ASSERT_TRUE(l.has_value());
    EXPECT_EQ(l->chartId, r.id);
    EXPECT_EQ(l->stage, cg::LiveStage::Sizing);
    EXPECT_EQ(l->permille, -1);
    ASSERT_TRUE(runUntil([&] { return jc().live()->stage == cg::LiveStage::Downloading; }));
    l = jc().live();
    EXPECT_EQ(l->permille, 250);
    EXPECT_EQ(l->donePermille, 250);
    EXPECT_EQ(l->secondsLeft, std::optional<std::int64_t>(40));
    jc().stop();
    l = jc().live();
    EXPECT_EQ(l->stage, cg::LiveStage::Stopping);
    EXPECT_EQ(l->permille, 250);
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(jc().live(), std::nullopt);
}

// Proof 3: a `phase fill` is Checking (the bar kept); a later `phase download` is Downloading again; `phase
// export` alone is Building at 0, with export 400 at 400. A trailing message line marks "all records read".
TEST_F(JobTest, LiveShowsCheckingAndBuilding) {
    const std::string marker = "warning: marker\n";
    int n = 0;
    const auto liveAfter = [&](const std::string& err) {
        auto r = makeRecord(std::string("20261016-10010") + std::to_string(n++));
        scenario(r.id, 1, "", err + marker, 0, "wait");
        start(r);
        EXPECT_TRUE(runUntil([&] { return detailsText().find("warning: marker") != std::string::npos; }));
        const auto l = jc().live();
        jc().stop();
        EXPECT_TRUE(waitIdle(10000));
        return l;
    };
    const std::string progress = progressDownload(kBase, 13, 100, 200, 1000, 40);
    auto l = liveAfter(progress + tsv({"phase", "fill", kBase}));
    ASSERT_TRUE(l.has_value());
    EXPECT_EQ(l->stage, cg::LiveStage::Checking);
    EXPECT_EQ(l->permille, 250);
    l = liveAfter(progress + tsv({"phase", "fill", kBase}) + tsv({"phase", "download", kOver}));
    EXPECT_EQ(l->stage, cg::LiveStage::Downloading);
    l = liveAfter(tsv({"phase", "export", kBase}));
    EXPECT_EQ(l->stage, cg::LiveStage::Building);
    EXPECT_EQ(l->permille, 0);
    l = liveAfter(tsv({"phase", "export", kBase}) + exportProgress(kBase, 400));
    EXPECT_EQ(l->stage, cg::LiveStage::Building);
    EXPECT_EQ(l->permille, 400);
    EXPECT_EQ(l->donePermille, 0);
    l = liveAfter(exportProgress(kBase, 650)); // an export record without a phase record before it
    EXPECT_EQ(l->stage, cg::LiveStage::Building);
    EXPECT_EQ(l->permille, 650);
}

// Proof 3: a stall retry wait is RetryWait with the countdown; the bar of the run before is kept; a second
// run whose first progress is LOWER (20/200 -> 50) keeps the higher value (250).
TEST_F(JobTest, RetryWaitCountsDownAndTheBarNeverGoesDownInAJob) {
    auto r = makeRecord("20261016-100300");
    scenario(r.id, 1, "", progressDownload(kBase, 7, 100, 200, 0, 40) + kStall, 4);
    scenario(r.id, 2, "", progressDownload(kBase, 7, 20, 200, 0, 10), 0, "wait");
    start(r);
    jc_->tick_.Stop();
    ASSERT_TRUE(runUntil([&] { return jc().live()->stage == cg::LiveStage::RetryWait; }));
    EXPECT_EQ(jc().live()->retrySeconds, 60);
    EXPECT_EQ(jc().live()->permille, 250);
    tick(3);
    EXPECT_EQ(jc().live()->retrySeconds, 57);
    tick(57);
    ASSERT_TRUE(runUntil([&] { return detailsText().find("z7 20/200") != std::string::npos; }));
    ASSERT_EQ(runs(r.id), 2);
    EXPECT_EQ(jc().live()->stage, cg::LiveStage::Downloading);
    EXPECT_EQ(jc().live()->donePermille, 250);
    EXPECT_EQ(jc().live()->permille, 250);
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
}

// Proof 4: the record written at a user Stop holds Done = the bar (250), capped at 999 when both sources
// finished (1000).
TEST_F(JobTest, TheStopRecordHoldsDoneCappedAt999) {
    auto a = makeRecord("20261016-100400");
    scenario(a.id, 1, "", progressDownload(kBase, 13, 100, 200, 1000, 40), 0, "wait");
    start(a);
    ASSERT_TRUE(runUntil([&] { return jc().live()->donePermille == 250; }));
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(chart(a.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(chart(a.id).done, 250);
    EXPECT_NE(chartIniText(a.id).find("\nBytes=0\nDone=250\n"), std::string::npos);

    auto b = makeRecord("20261016-100500");
    scenario(b.id, 1, "",
             progressDownload(kBase, 13, 200, 200, 1000, 40) +
                 progressDownload(kOver, 13, 200, 200, 1000, 40),
             0, "wait");
    start(b);
    ASSERT_TRUE(runUntil([&] { return jc().live()->donePermille == 1000; }));
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(chart(b.id).done, 999);
}

// Proof 4: Done at the end of a job (Complete and Missing) is 1000.
TEST_F(JobTest, ADoneJobHolds1000) {
    store_->setFirstSuccessShown();
    auto a = makeRecord("20261016-100600");
    a.overlayGuid.clear();
    scenario(a.id, 1, fill(kBase, 8, 100, 0) + written(kBase, "/charts/c.mbtiles", 100, 5),
             progressDownload(kBase, 8, 50, 100, 0, 1), 0);
    start(a);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(a.id).state, cg::ChartState::Complete);
    EXPECT_EQ(chart(a.id).done, 1000);

    auto b = makeRecord("20261016-100700");
    b.overlayGuid.clear();
    scenario(b.id, 1, fill(kBase, 8, 100, 3) + written(kBase, "/charts/d.mbtiles", 100, 5),
             progressDownload(kBase, 8, 50, 100, 0, 1), 0);
    start(b);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(b.id).state, cg::ChartState::Missing);
    EXPECT_EQ(chart(b.id).done, 1000);
}

// Proof 4: a build from saved tiles leaves the stored Done as it is, also when the build ends Complete.
TEST_F(JobTest, ABuildFromSavedLeavesDoneUnchanged) {
    store_->setFirstSuccessShown();
    auto r = makeRecord("20261016-100800");
    r.overlayGuid.clear();
    r.state = cg::ChartState::Failed;
    r.done = 280;
    store_->saveChart(r);
    scenario(r.id, 1, written(kBase, "/charts/e.mbtiles", 100, 5), "", 0);
    start(r, cg::RunKind::BuildFromSaved);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Complete);
    EXPECT_EQ(chart(r.id).done, 280);
}

// Proof 4: a Resume (state Interrupted, Download) starts at the stored Done even when the child's first
// progress is lower (20/200 -> 50 against 640); Top up (Complete) starts at 0 (pulse).
TEST_F(JobTest, AResumeStartsAtTheStoredDoneAndATopUpAtZero) {
    auto r = makeRecord("20261016-100900");
    r.state = cg::ChartState::Interrupted;
    r.done = 640;
    store_->saveChart(r);
    scenario(r.id, 1, "", progressDownload(kBase, 13, 20, 200, 0, 5), 0, "wait");
    start(r);
    EXPECT_EQ(jc().live()->donePermille, 640);
    EXPECT_EQ(jc().live()->permille, 640);
    ASSERT_TRUE(runUntil([&] { return detailsText().find("z13 20/200") != std::string::npos; }));
    EXPECT_EQ(jc().live()->stage, cg::LiveStage::Downloading);
    EXPECT_EQ(jc().live()->permille, 640);
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(chart(r.id).done, 640);

    auto t = makeRecord("20261016-101000");
    t.state = cg::ChartState::Complete;
    t.done = 1000;
    store_->saveChart(t);
    scenario(t.id, 1, "", "", 0, "wait");
    start(t);
    EXPECT_EQ(jc().live()->donePermille, 0);
    EXPECT_EQ(jc().live()->permille, -1);
    EXPECT_EQ(chart(t.id).done, 0);
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
}

// Proof 4: the quiet save: the 60th tick of a running job writes the current Done to chart.ini and does NOT
// call onChartsChanged; the 59th did not.
TEST_F(JobTest, TheSixtiethTickSavesDoneQuietly) {
    auto r = makeRecord("20261016-101100");
    scenario(r.id, 1, "", progressDownload(kBase, 13, 100, 200, 1000, 40), 0, "wait");
    start(r);
    jc_->tick_.Stop();
    ASSERT_TRUE(runUntil([&] { return jc().live()->donePermille == 250; }));
    const int changes = changes_;
    ASSERT_EQ(chart(r.id).done, 0);
    tick(59);
    EXPECT_EQ(chart(r.id).done, 0);
    tick(1);
    EXPECT_EQ(chart(r.id).done, 250);
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Running);
    EXPECT_EQ(changes_, changes);
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
}

// ---- the weather follow-up, the picture's time, the snapshot failure text.
// The weather records are the captured lines of the pinned CLI 2026.11.3 (tests/fixtures/cli-2026.11.3/,
// read from the files, `$SCRATCH` replaced by /scr); only the first job's lines are made by hand (a normal
// chart).

namespace {
const std::string kRain = "{1A696D82-F258-41A4-BCD6-7648D9E08DE2}";
const std::string kRainName = "RainViewer radar (worldwide, current)";

std::string fixtureWeather(const std::string& name) {
    std::string t = slurp(fs::path(CG_FIXTURES_DIR) / "cli-2026.11.3" / name);
    EXPECT_FALSE(t.empty()) << name;
    for (std::size_t at; (at = t.find("$SCRATCH")) != std::string::npos;)
        t.replace(at, 8, "/scr");
    return t;
}
} // namespace

class WeatherTest : public JobTest {
protected:
    // The overlay-only weather chart of step 7a (a new chart: state Running).
    cg::ChartRecord weatherRecord(const std::string& id) {
        cg::ChartRecord r = makeRecord(id);
        r.sourceGuid.clear();
        r.overlayGuid = kRain;
        r.sourceName = kRainName;
        r.name = "North Sea - Weather";
        r.weather = true;
        r.files = {planned("North Sea - Weather.mbtiles")};
        return r;
    }
    // A normal chart that ends Done with a `warning:` line, then the weather chart queued behind it.
    cg::ChartRecord firstChart(const std::string& id) {
        auto r = makeRecord(id);
        r.overlayGuid.clear();
        scenario(r.id, 1, written(kBase, "/charts/" + kName + ".mbtiles", 4, 900) + fill(kBase, 8, 4, 0),
                 "warning: the tiles are slow\n", 0);
        return r;
    }
    cg::ChartRecord queuedWeather(const std::string& id, int code = 0) {
        auto w = weatherRecord(id);
        w.state = cg::ChartState::Interrupted; // what the page saved before the first job
        store_->saveChart(w);
        w.state = cg::ChartState::Running;
        scenario(id, 1, fixtureWeather("run-weather-layer.stdout"),
                 fixtureWeather("run-weather-layer.stderr"), code);
        return w;
    }
    static std::string firstHeadline() { return "Chart added: " + kName + "."; }
};

// Proofs 1 and 6: the first job's result is not shown; the follow-up runs `run --overwrite` (no --replace)
// with its own job.ini; one headline of both, the follow-up's buttons, the first job's `warning:` line in
// Details; each job registers its own files; the picture's time is a Details line and in the follow-up's
// chart.ini.
TEST_F(WeatherTest, AChartDoneStartsTheFollowUpAndTheResultsJoin) {
    store_->setFirstSuccessShown();
    auto first = firstChart("20261016-200000");
    auto next = queuedWeather("20261016-200001");
    startWithFollowUp(first, next);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(first.id), 1);
    ASSERT_EQ(runs(next.id), 1);
    EXPECT_EQ(argsOf(next.id, 1),
              (std::vector<std::string>{"run", "--job", iniOf(next.id), "--format=tsv", "--progress=lines",
                                        "--cache", defaultCache(), "--datadir=" + defaultData(),
                                        "--overwrite", "--stop-on-stdin"}));
    EXPECT_EQ(stripText(), firstHeadline() + " Chart added: North Sea - Weather.");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Show", "Close"}));
    const std::string d = detailsText();
    const std::size_t warn = d.find("warning: the tiles are slow\n");
    const std::size_t pic = d.find("Weather picture: 2026-11-05 15:40 UTC\n");
    ASSERT_NE(warn, std::string::npos) << d;
    ASSERT_NE(pic, std::string::npos) << d;
    EXPECT_LT(warn, pic);
    EXPECT_EQ(chart(first.id).state, cg::ChartState::Complete);
    EXPECT_EQ(chart(next.id).state, cg::ChartState::Complete);
    EXPECT_EQ(chart(next.id).snapshot, "2026-11-05T15:40:00Z");
    EXPECT_EQ(ocpn_fake::updates.size(), 1u) << "the follow-up's update is merged";
    clock_.advance(30000);
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_EQ(busyCalls_, (std::vector<bool>{true, false, true, false}));
}

// Proof 2: the sailor's Stop, the budget stop, a force stop and the closing of the plugin start nothing: the
// first job's own result shows and the saved follow-up stays as the page left it.
TEST_F(WeatherTest, AJobEndedByTheSailorOrByForceStartsNoFollowUp) {
    store_->setFirstSuccessShown();
    struct Row {
        const char* name;
        std::string out, err;
        int code;
        const char* mode;
        bool slow;
        std::string headline;
    };
    const std::vector<Row> rows = {
        {"stop", "", tsv({"phase", "fill", kBase}), 0, "wait", false,
         "Stopped. Resume any time from My charts."},
        {"budget", "", progressDownload(kBase, 13, 1, 9, 1000001, 1), 0, "wait", true,
         "Stopped at your data limit (1 MB). Resume to continue."},
        {"force", "", "", 0, "selfkill", false,
         "Stopped by force. Resume continues from the last save (up to 5 minutes lost)."},
    };
    int i = 0;
    for (const Row& row : rows) {
        SCOPED_TRACE(row.name);
        setSettings([&](cg::Settings& s) {
            s.slowConnection = row.slow;
            s.dataBudgetMb = 1;
        });
        auto first = makeRecord(std::string("20261016-20100") + std::to_string(i));
        scenario(first.id, 1, row.out, row.err, row.code, row.mode);
        const auto next = queuedWeather(std::string("20261016-20110") + std::to_string(i++));
        startWithFollowUp(first, next);
        if (std::string(row.name) == "stop") {
            ASSERT_TRUE(waitTextStarts(kSource + ": checking")); // the child has its trap by now
            jc().stop();
        }
        ASSERT_TRUE(waitIdle(10000));
        EXPECT_EQ(stripText(), row.headline);
        EXPECT_EQ(runs(next.id), 0);
        EXPECT_EQ(chart(next.id).state, cg::ChartState::Interrupted);
        EXPECT_EQ(busyCalls_.size() % 2, 0u);
    }
    // closing: the controller goes away while the first job runs
    auto first = makeRecord("20261016-201500");
    scenario(first.id, 1, "", "", 0, "wait");
    const auto next = queuedWeather("20261016-201501");
    startWithFollowUp(first, next);
    ASSERT_TRUE(waitTextStarts(kSource));
    jc_.reset();
    EXPECT_EQ(runs(next.id), 0);
    EXPECT_EQ(chart(next.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(chart(first.id).state, cg::ChartState::Interrupted);
}

// Proof 3: a Refused first job (its `error:` line stays in Details) and a Stalled one after the three retries
// still start the follow-up; the headline shows both.
TEST_F(WeatherTest, ARefusedOrStalledFirstJobStillStartsTheFollowUp) {
    store_->setFirstSuccessShown();
    auto refused = makeRecord("20261016-202000");
    scenario(refused.id, 1, "", "error: the area holds no tile at the chosen zooms\n", 3);
    auto next = queuedWeather("20261016-202001");
    startWithFollowUp(refused, next);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "The area has no tiles at the chosen detail. Chart added: North Sea - Weather.");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Show", "Close"}));
    EXPECT_NE(detailsText().find("error: the area holds no tile at the chosen zooms\n"), std::string::npos);
    EXPECT_EQ(chart(refused.id).state, cg::ChartState::Failed);
    EXPECT_EQ(runs(next.id), 1);

    auto stalled = makeRecord("20261016-202100");
    for (int n = 1; n <= 4; ++n)
        scenario(stalled.id, n, "", kStall, 4);
    auto next2 = queuedWeather("20261016-202101");
    startWithFollowUp(stalled, next2);
    jc_->tick_.Stop();
    for (int attempt = 1; attempt <= 3; ++attempt) {
        ASSERT_TRUE(
            waitText(std::string("No connection. Retry in 60 s (") + std::to_string(attempt) + " of 3)"))
            << stripText();
        EXPECT_EQ(runs(next2.id), 0);
        tick(60);
        ASSERT_TRUE(runUntil([&] { return runs(stalled.id) == attempt + 1; }));
    }
    ASSERT_TRUE(runUntil([&] { return runs(next2.id) == 1; }));
    jc_->tick_.Stop();
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(),
              "No connection. Download paused; your progress is saved. Chart added: North Sea - Weather.");
    EXPECT_EQ(chart(stalled.id).state, cg::ChartState::Interrupted);
}

// Proof 4: a follow-up that cannot start (no job.ini; no program) still shows the first headline above its
// own.
TEST_F(WeatherTest, AFollowUpThatCannotStartShowsTheJoinedHeadline) {
    store_->setFirstSuccessShown();
    auto first = firstChart("20261016-203000");
    auto noIni = weatherRecord("20261016-203001");
    std::error_code ec;
    fs::remove(jobDir(noIni.id) / "job.ini", ec);
    startWithFollowUp(first, noIni);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(),
              firstHeadline() +
                  " The download settings of this chart are missing. Delete the chart and make it again.");
    EXPECT_EQ(buttons(), std::vector<std::string>{"Close"});
    EXPECT_EQ(chart(noIni.id).state, cg::ChartState::Failed);
    EXPECT_NE(detailsText().find("warning: the tiles are slow\n"), std::string::npos) << detailsText();

    auto first2 = firstChart("20261016-203100");
    auto next2 = queuedWeather("20261016-203101");
    startWithFollowUp(first2, next2);
    setSettings(
        [&](cg::Settings& s) { s.cliPath = (root_ / "nowhere" / "cli").string(); }); // read fresh by start()
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText().rfind(firstHeadline() + " Chart Grabber CLI was not found.", 0), 0u) << stripText();
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Preferences...", "Close"}));
    EXPECT_EQ(chart(next2.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(runs(next2.id), 0);
}

// Proof 6: the very first success: the joined result opens Details and the hint is there once.
TEST_F(WeatherTest, TheFirstSuccessHintOfTheFirstJobOpensTheJoinedDetailsOnce) {
    auto first = firstChart("20261016-205000");
    auto next = queuedWeather("20261016-205001");
    ASSERT_FALSE(store_->firstSuccessShown());
    startWithFollowUp(first, next);
    ASSERT_TRUE(waitIdle());
    ASSERT_NE(strip(), nullptr);
    std::vector<wxTextCtrl*> texts;
    collect(strip(), texts);
    ASSERT_EQ(texts.size(), 1u);
    EXPECT_TRUE(texts.front()->IsShown());
    const std::string d = detailsText();
    EXPECT_EQ(d.rfind("If the chart is not visible", 0), 0u) << d;
    EXPECT_EQ(d.find("If the chart is not visible", 1), std::string::npos);
    EXPECT_NE(d.find("Weather picture: 2026-11-05 15:40 UTC"), std::string::npos);
    EXPECT_TRUE(store_->firstSuccessShown());
}

// The first-ever chart ends Refused, its weather chart Done: the refusal line stays readable, the hint
// follows it once, and the Details are open.
TEST_F(WeatherTest, ARefusedFirstEverChartKeepsItsErrorLineAboveTheHint) {
    auto refused = makeRecord("20261016-205100");
    scenario(refused.id, 1, "", "error: the area holds no tile at the chosen zooms\n", 3);
    auto next = queuedWeather("20261016-205101");
    ASSERT_FALSE(store_->firstSuccessShown());
    startWithFollowUp(refused, next);
    ASSERT_TRUE(waitIdle());
    std::vector<wxTextCtrl*> texts;
    collect(strip(), texts);
    ASSERT_EQ(texts.size(), 1u);
    EXPECT_TRUE(texts.front()->IsShown());
    const std::string d = detailsText();
    const std::size_t err = d.find("error: the area holds no tile at the chosen zooms\n");
    const std::size_t hint = d.find("If the chart is not visible");
    ASSERT_NE(err, std::string::npos) << d;
    ASSERT_NE(hint, std::string::npos) << d;
    EXPECT_LT(err, hint);
    EXPECT_EQ(d.find("If the chart is not visible", hint + 1), std::string::npos);
}

// Proof 7: the picture's time from the real records.
TEST_F(WeatherTest, TheSnapshotOfTheWrittenRecordIsKeptAndShownInDetails) {
    store_->setFirstSuccessShown();
    auto layer = weatherRecord("20261016-206000");
    scenario(layer.id, 1, fixtureWeather("run-weather-layer.stdout"),
             fixtureWeather("run-weather-layer.stderr"), 0);
    start(layer);
    ASSERT_TRUE(waitIdle());
    EXPECT_NE(detailsText().find("Weather picture: 2026-11-05 15:40 UTC\n"), std::string::npos)
        << detailsText();
    EXPECT_NE(chartIniText(layer.id).find("\nSnapshot=2026-11-05T15:40:00Z\n"), std::string::npos);

    auto base = makeRecord("20261016-206100"); // a weather base with seamarks: the overlay's field 5 is empty
    base.sourceGuid = "{FE84A175-2C0F-420F-86DF-5900DE16A33C}";
    base.overlayGuid = "{AB8A8685-AEC6-4E16-80DA-DC4AC37E4777}";
    base.weather = true;
    scenario(base.id, 1, fixtureWeather("run-weather-base-seamarks.stdout"),
             fixtureWeather("run-weather-base-seamarks.stderr"), 0);
    start(base);
    ASSERT_TRUE(waitIdle());
    EXPECT_NE(chartIniText(base.id).find("\nSnapshot=2026-11-05T15:10:00Z\n"), std::string::npos)
        << chartIniText(base.id);
    EXPECT_NE(detailsText().find("Weather picture: 2026-11-05 15:10 UTC\n"), std::string::npos);

    auto none = weatherRecord("20261016-206200"); // a run with no `written` record keeps the previous time
    none.snapshot = "2026-10-01T00:00:00Z";
    scenario(none.id, 1, "", "", 0);
    start(none);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(none.id).snapshot, "2026-10-01T00:00:00Z");
}

// after a step back the CLI prints two snapshot records of one source and the LAST is the
// frame used (HAND-MADE fixture run-weather-stepback): ONE picture line, with the second time; the step-back
// warning is a "warning: " line; the job is Done and the saved picture time is the second one.
TEST_F(WeatherTest, AStepBackShowsOnlyThePictureTheChartHolds) {
    store_->setFirstSuccessShown();
    auto layer = weatherRecord("20261016-206300");
    scenario(layer.id, 1, fixtureWeather("run-weather-stepback.stdout"),
             fixtureWeather("run-weather-stepback.stderr"), 0);
    start(layer);
    ASSERT_TRUE(waitIdle());
    const std::string d = detailsText();
    EXPECT_NE(d.find("Weather picture: 2026-10-23 08:10 UTC\n"), std::string::npos) << d;
    EXPECT_EQ(d.find("08:20 UTC\n"), std::string::npos) << d;
    std::size_t pictures = 0;
    for (std::size_t at = 0; (at = d.find("Weather picture:", at)) != std::string::npos; ++at)
        ++pictures;
    EXPECT_EQ(pictures, 1u) << d;
    EXPECT_NE(d.find("warning: the newest frame 2026-10-23 08:20 UTC of \"" + kRainName +
                     "\" is not served yet; using the previous frame 2026-10-23 08:10 UTC\n"),
              std::string::npos)
        << d;
    EXPECT_EQ(chart(layer.id).state, cg::ChartState::Complete);
    EXPECT_EQ(chart(layer.id).lastError, "");
    EXPECT_EQ(chart(layer.id).snapshot, "2026-10-23T08:10:00Z");
}

// the replace is per GUID: a weather base and a weather overlay (one record each) keep two
// lines.
TEST_F(WeatherTest, TwoSourcesWithOneSnapshotRecordEachKeepTwoPictureLines) {
    auto r = makeRecord("20261016-206400");
    r.sourceGuid = "{FE84A175-2C0F-420F-86DF-5900DE16A33C}";
    r.overlayGuid = kRain;
    r.weather = true;
    scenario(r.id, 1,
             tsv({"snapshot", r.sourceGuid, "2026-10-23T08:10:00Z", "/a"}) +
                 tsv({"snapshot", kRain, "2026-10-23T08:20:00Z", "/b"}),
             "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    const std::string d = detailsText();
    const std::size_t a = d.find("Weather picture: 2026-10-23 08:10 UTC\n");
    const std::size_t b = d.find("Weather picture: 2026-10-23 08:20 UTC\n");
    ASSERT_NE(a, std::string::npos) << d;
    ASSERT_NE(b, std::string::npos) << d;
    EXPECT_LT(a, b);
}

// when the earlier picture line is already out of the 200 kept lines, the new one is appended.
TEST_F(WeatherTest, ARepeatedPictureLineAfterTheLineCapIsAppended) {
    auto r = makeRecord("20261016-206600");
    r.weather = true;
    std::string out = tsv({"snapshot", kRain, "2026-10-23T08:10:00Z", "/a"});
    for (int i = 0; i < 210; ++i)
        out +=
            tsv({"snapshot", std::string("{OTHER-") + std::to_string(i) + "}", "2026-10-23T08:20:00Z", "/b"});
    out += tsv({"snapshot", kRain, "2026-10-23T08:30:00Z", "/c"});
    scenario(r.id, 1, out, "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    const std::string d = detailsText();
    EXPECT_EQ(d.find("08:10 UTC\n"), std::string::npos);
    EXPECT_NE(d.find("Weather picture: 2026-10-23 08:30 UTC\n"), std::string::npos);
}

// the Windows move notes and the .conf rename note (hand-made from core app_paths.cpp and
// snapshot_store.cpp, a path with a space and a Cyrillic folder) are plain Details lines: no prefix, no
// error.
TEST_F(WeatherTest, TheCliNotesAreInformationInDetails) {
    store_->setFirstSuccessShown();
    const std::string from = "C:/Users/Anna Ivanova/AppData/Roaming/chart-grabber";
    const std::string to = "C:/Users/\xD0\x90\xD0\xBD\xD0\xBD\xD0\xB0/AppData/Local/chart-grabber";
    const std::vector<std::string> notes = {
        "note: moved " + from + " to " + to,
        "note: not moving " + from + " to " + to + ": the target is in use; " + to + " is used, " + from +
            " is left as it is",
        "note: cannot move " + from + " to " + to + " (access denied); the cache starts empty",
        "note: renamed " + to + "/Snapshots/{1A696D82}.ini to " + to + "/Snapshots/{1A696D82}.conf"};
    std::string err;
    for (const auto& n : notes)
        err += n + "\n";
    auto r = makeRecord("20261016-206500");
    scenario(r.id, 1, written(kBase, "/charts/" + kName + ".mbtiles", 4, 900) + fill(kBase, 8, 4, 0), err, 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    const std::string d = detailsText();
    for (const auto& n : notes)
        EXPECT_NE(d.find("\n" + n + "\n"), std::string::npos) << n << "\n" << d;
    EXPECT_EQ(d.find("warning: note"), std::string::npos);
    EXPECT_EQ(d.find("error: note"), std::string::npos);
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Complete);
    EXPECT_EQ(chart(r.id).lastError, "");
}

// Proof 8: exit 4 with the real snapshot line.
TEST_F(WeatherTest, ASnapshotFailureGivesItsHeadlineAndResume) {
    auto r = weatherRecord("20261016-207000");
    const std::string line = fixtureWeather("run-weather-snapshot-failed.stderr");
    scenario(r.id, 1, "", line, 4);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "Could not get the latest weather picture. Try again later.");
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Resume", "Close"}));
    EXPECT_NE(detailsText().find(line), std::string::npos) << detailsText();

    auto other = weatherRecord("20261016-207100"); // any other last error keeps the landed headline
    scenario(other.id, 1, "", "error: 12 tiles failed\n", 4);
    start(other);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "The download did not complete; your progress is saved.");
}

// Proof 9: an overlay-only record names the source, never "Seamarks", and the export line names the chart.
TEST_F(WeatherTest, AnOverlayOnlyRecordNamesItsSourceAndItsChart) {
    auto r = weatherRecord("20261016-208000");
    scenario(r.id, 1, "",
             tsv({"phase", "fill", kRain}) + progressDownload(kRain, 7, 3, 10, 2000000, 6) +
                 tsv({"progress", "export", kRain, "455"}),
             0, "wait");
    start(r);
    ASSERT_TRUE(waitText("Building the chart North Sea - Weather: 45 %")) << stripText();
    tick(1); // the Details follow at the job's tick
    EXPECT_NE(detailsText().find(kRainName + ": z7 3/10"), std::string::npos) << detailsText();
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));

    auto q = weatherRecord("20261016-208100");
    scenario(q.id, 1, "", tsv({"phase", "fill", kRain}), 0, "wait");
    start(q);
    ASSERT_TRUE(waitText(kRainName + ": checking the saved tiles...")) << stripText();
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
    auto p = weatherRecord("20261016-208200");
    scenario(p.id, 1, "", progressDownload(kRain, 7, 3, 10, 2000000, 6), 0, "wait");
    start(p);
    ASSERT_TRUE(waitText(kRainName + ", zoom 7: 30 %  2.0 MB  about 14 s left")) << stripText();
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
}

// Proof 10: a weather chart is never updated by date, its Resume starts the bar at 0, a failed export offers
// Resume.
TEST_F(WeatherTest, AWeatherChartResumesAsADownloadFromZero) {
    cg::ChartRecord w = weatherRecord("20261016-209000");
    w.updateBefore = "2026-09-16T10:00:00";
    cg::ChartRecord n = makeRecord("20261016-209001");
    n.updateBefore = "2026-09-16T10:00:00";
    EXPECT_EQ(JobController::resumeKind(w), cg::RunKind::Download);
    EXPECT_EQ(JobController::resumeKind(n), cg::RunKind::Update);

    w.state = cg::ChartState::Interrupted;
    w.done = 600;
    store_->saveChart(w);
    scenario(w.id, 1, "", "", 0, "wait");
    start(w, JobController::resumeKind(w));
    ASSERT_TRUE(runUntil([&] { return chart(w.id).state == cg::ChartState::Running; }))
        << "the version check ends first";
    EXPECT_EQ(jc().live()->donePermille, 0);
    EXPECT_EQ(chart(w.id).done, 0);
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));

    auto x = weatherRecord("20261016-209100");
    scenario(x.id, 1, "", "error: disk full\n", 5);
    start(x);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "The chart could not be written. Nothing was added.");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Resume", "Close"}));
    scenario(x.id, 2, "", "", 0, "wait");
    ASSERT_TRUE(click("Resume"));
    ASSERT_TRUE(runUntil([&] { return runs(x.id) == 2; }));
    EXPECT_EQ(argsOf(x.id, 2).front(), "run");
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
}

// OpenCPN holds the files of the folders it lists: each of `held` is read-only after an update that lists
// it and writable after one that does not.
void holdWhileListed(const std::vector<fs::path>& held) {
    ocpn_fake::onUpdate = [held] {
        for (const fs::path& dir : held) {
            bool listed = false;
            for (const wxString& d : ocpn_fake::updating) {
                std::error_code ec;
                listed = listed || fs::equivalent(fs::path(d.ToStdString(wxConvUTF8)), dir, ec);
            }
            fs::permissions(dir, fs::perms::owner_write,
                            listed ? fs::perm_options::remove : fs::perm_options::add);
        }
    };
}

// ---- Windows weather update writes another file name. The swap OS is set to Windows;
// the rule itself uses the host's path rules (Linux here), so the files are real. The stand-in's hook writes
// the Out= file of job.ini and prints its `written` record; a read-only folder is the file OpenCPN holds.
class SwapTest : public JobTest {
protected:
    void SetUp() override {
        JobTest::SetUp();
        swapOs() = cg::Os::Windows;
        ocpn_fake::onUpdate = nullptr;
        ocpn_fake::removed.clear();
        staleDropAllowed() = false;
        store_->setFirstSuccessShown();
    }
    void TearDown() override {
        swapOs() = cg::kHostOs;
        staleDropAllowed() = false;
        ocpn_fake::onUpdate = nullptr;
        EXPECT_TRUE(ocpn_fake::removed.empty()) << "RemoveChartFromDBInPlace is never called";
        std::error_code ec;
        fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::add, ec);
        JobTest::TearDown();
    }
    fs::path folder() const { return root_ / "home" / "Charts" / "ChartGrabber"; }
    // An existing weather chart (Complete, one file, its job.ini) with the picture file written.
    cg::ChartRecord weatherChart(const std::string& id, const std::string& file = "W.mbtiles") {
        cg::ChartRecord r = makeRecord(id, false);
        r.sourceGuid.clear();
        r.overlayGuid = kRain;
        r.name = fs::path(file).stem().string(); // the file name is the chart's own: its home name
        r.weather = true;
        r.files = {planned(file)};
        r.state = cg::ChartState::Complete;
        spit(r.files[0], "old picture");
        cg::JobSpec spec;
        spec.overlayGuid = kRain;
        spec.zooms = {5};
        spec.overlayOutFile = r.files[0];
        spit(jobDir(id) / "job.ini", cg::jobIni(spec));
        store_->saveChart(r);
        return r;
    }
    // Run `run`: the hook writes the Out= file of the job.ini the child got; readOnly makes the folder
    // read-only afterwards (OpenCPN still holds the old file).
    void picture(const std::string& id, int run, bool readOnly, int code = 0) {
        std::string hook = "out=$(sed -n 's/^Out=//p' \"$ini\")\nprintf new > \"$out\"\n";
        if (readOnly)
            hook += "chmod a-w \"$(dirname \"$out\")\"\n";
        hook += "printf 'written\\t" + kRain + "\\t%s\\t4\\t9\\n' \"$out\"\n";
        scenario(id, run, "", "", code);
        if (code == 0) // a failed run prints no `written` record
            spit(jobDir(id) / (std::string("hook.") + std::to_string(run)), hook);
    }
    void makeWritable() { fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::add); }
    std::string outOf(const std::string& id) const {
        const std::string ini = slurp(jobDir(id) / "job.ini");
        const std::size_t at = ini.find("\nOut=");
        return at == std::string::npos ? "<none>" : ini.substr(at + 5, ini.find('\n', at + 1) - at - 5);
    }
};

TEST_F(SwapTest, TheUpdateWritesAnotherNameKeepsOneRowAndRemovesTheOldFileBeforeTheRescan) {
    const auto r = weatherChart("20261105-100000");
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(folder().string()));
    picture(r.id, 1, false);
    bool goneAtRescan = false;
    ocpn_fake::onUpdate = [&] { goneAtRescan = !fs::exists(planned("W.mbtiles")); };
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(outOf(r.id), planned("W (2).mbtiles"));
    EXPECT_EQ(argsOf(r.id, 1),
              (std::vector<std::string>{"run", "--job", iniOf(r.id), "--format=tsv", "--progress=lines",
                                        "--cache", defaultCache(), "--datadir=" + defaultData(),
                                        "--overwrite", "--stop-on-stdin"}));
    ASSERT_EQ(store_->loadCharts().size(), 1u);
    const auto c = chart(r.id);
    EXPECT_EQ(c.files, (std::vector<std::string>{planned("W (2).mbtiles")}));
    EXPECT_TRUE(c.stale.empty());
    EXPECT_EQ(c.state, cg::ChartState::Complete);
    EXPECT_FALSE(fs::exists(planned("W.mbtiles")));
    EXPECT_TRUE(fs::exists(planned("W (2).mbtiles")));
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_TRUE(goneAtRescan);
    EXPECT_EQ(detailsText().find("restarted"), std::string::npos);
}

TEST_F(SwapTest, AnOldFileHeldUntilTheRescanIsRemovedAfterItAndRescansAgain) {
    const auto r = weatherChart("20261105-100100");
    picture(r.id, 1, true);
    ocpn_fake::onUpdate = [&] { makeWritable(); }; // OpenCPN lets go during its rescan
    LogCollector log;
    start(r);
    ASSERT_TRUE(waitIdle());
    ASSERT_EQ(ocpn_fake::updates.size(), 1u) << "the second update is merged, not made at once";
    EXPECT_EQ(dirs(0), (std::vector<std::string>{folder().string()}));
    EXPECT_FALSE(fs::exists(planned("W.mbtiles")));
    EXPECT_TRUE(chart(r.id).stale.empty());
    EXPECT_EQ(detailsText().find("restarted"), std::string::npos);
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 30000);
    ocpn_fake::chartDirs = ocpn_fake::updates[0].dirs; // OpenCPN keeps the folders it was given
    clock_.advance(30000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_EQ(dirs(1), dirs(0));
    EXPECT_FALSE(ocpn_fake::updates[1].force);
    EXPECT_FALSE(ocpn_fake::updates[1].progress);
    EXPECT_FALSE(jc().rescanTimer_.IsRunning());
}

TEST_F(SwapTest, AnOldFileHeldForGoodStaysInStaleWithTheRestartLineThenTheNextUpdateRemovesItAndSwapsBack) {
    const auto r = weatherChart("20261105-100200");
    picture(r.id, 1, true);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_TRUE(fs::exists(planned("W.mbtiles")));
    auto c = chart(r.id);
    EXPECT_EQ(c.files, (std::vector<std::string>{planned("W (2).mbtiles")}));
    EXPECT_EQ(stalePaths(c), (std::vector<std::string>{planned("W.mbtiles")}));
    EXPECT_NE(chartIniText(r.id).find("Stale0=" + planned("W.mbtiles") + "\n"), std::string::npos);
    EXPECT_NE(
        detailsText().find("OpenCPN still holds the previous file of this chart and may still show it; Chart "
                           "Grabber removes it later."),
        std::string::npos);
    EXPECT_TRUE(ocpn_fake::removed.empty());      // drop not allowed: OpenCPN is never asked
    EXPECT_EQ(c.state, cg::ChartState::Complete); // no error headline
    EXPECT_EQ(stripText().find("rror"), std::string::npos);

    // the next update: the folder is writable again, the stale file goes first, then the name is W again
    makeWritable();
    picture(r.id, 2, false);
    ocpn_fake::updates.clear();
    clock_.advance(31000);
    start(c);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(outOf(r.id), planned("W.mbtiles"));
    c = chart(r.id);
    EXPECT_EQ(c.files, (std::vector<std::string>{planned("W.mbtiles")}));
    EXPECT_TRUE(c.stale.empty());
    EXPECT_FALSE(fs::exists(planned("W (2).mbtiles")));
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(detailsText().find("restarted"), std::string::npos);
}

TEST_F(SwapTest, AFailedRunKeepsTheRecordAndRescansNothing) {
    const auto r = weatherChart("20261105-100300");
    picture(r.id, 1, false, 4);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(outOf(r.id), planned("W (2).mbtiles")); // job.ini keeps the new Out=
    const auto c = chart(r.id);
    EXPECT_EQ(c.files, (std::vector<std::string>{planned("W.mbtiles")}));
    EXPECT_TRUE(c.stale.empty());
    EXPECT_TRUE(fs::exists(planned("W.mbtiles")));
    EXPECT_TRUE(ocpn_fake::updates.empty());
}

TEST_F(SwapTest, OnTheHostRulesNothingChangesAndTenTakenNamesRunAsToday) {
    const auto r = weatherChart("20261105-100400");
    const std::string ini = slurp(jobDir(r.id) / "job.ini");
    swapOs() = cg::Os::Posix;
    scenario(r.id, 1, "", "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(slurp(jobDir(r.id) / "job.ini"), ini);

    swapOs() = cg::Os::Windows;
    for (int k = 2; k <= 9; ++k)
        spit(planned(std::string("W (") + std::to_string(k) + ").mbtiles"), "x");
    scenario(r.id, 2, "", "", 0);
    start(chart(r.id));
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(slurp(jobDir(r.id) / "job.ini"), ini);
}

TEST_F(SwapTest, AJobFileWithoutOutRunsAsTodayAndLogsIt) {
    const auto r = weatherChart("20261105-100500");
    spit(jobDir(r.id) / "job.ini", "[Job]\nZooms=5\n");
    scenario(r.id, 1, "", "", 0);
    LogCollector log;
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(slurp(jobDir(r.id) / "job.ini"), "[Job]\nZooms=5\n");
    EXPECT_NE(std::find(log.messages.begin(), log.messages.end(),
                        "ChartGrabber: cannot switch the chart file name"),
              log.messages.end());
    EXPECT_FALSE(fs::exists(jobDir(r.id) / "job.ini.cg-swap"));
}

TEST_F(SwapTest, OnlyAnExistingFileOfAnOverwritingJobIsSwapped) {
    const auto w = weatherChart("20261105-100600");
    const std::string ini = slurp(jobDir(w.id) / "job.ini");
    scenario(w.id, 1, "", "", 0);
    start(w, cg::RunKind::Download, false); // no overwrite: the CLI refuses an existing file itself
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(slurp(jobDir(w.id) / "job.ini"), ini);
    EXPECT_TRUE(chart(w.id).stale.empty());
    fs::remove(planned("W.mbtiles")); // no file: nothing to replace
    scenario(w.id, 2, "", "", 0);
    start(w);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(slurp(jobDir(w.id) / "job.ini"), ini);
    EXPECT_TRUE(chart(w.id).stale.empty());
}

TEST_F(SwapTest, StartUpCleanupRemovesStaleFilesAndRescansOnceAfter120sUnlessAJobDid) {
    // nothing removable: record unchanged, no timer
    auto held = weatherChart("20261105-100700", "H.mbtiles");
    spit(planned("H (2).mbtiles"), "stale");
    held.stale = staleOf({planned("H (2).mbtiles")});
    store_->saveChart(held);
    fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::remove);
    jc().cleanupStaleAtStart();
    EXPECT_TRUE(fs::exists(planned("H (2).mbtiles")));
    EXPECT_EQ(stalePaths(chart(held.id)), stalePaths(held));
    EXPECT_TRUE(jc().staleTimer_.IsRunning()); // a held file arms the retry
    EXPECT_TRUE(ocpn_fake::updates.empty());
    wxTimerEvent plain(jc().staleTimer_); // drop not allowed: only the plain retry, nothing else
    jc().onStaleTimer(plain);
    EXPECT_TRUE(fs::exists(planned("H (2).mbtiles")));
    EXPECT_TRUE(ocpn_fake::removed.empty());
    EXPECT_EQ(ocpn_fake::updates.size(), 1u) << "still held on 5.14+: the one extra update";
    jc().onStaleTimer(plain);
    EXPECT_EQ(ocpn_fake::updates.size(), 1u) << "and no second one";
    jc().staleTimer_.Stop();
    ocpn_fake::updates.clear();
    jc_.reset(); // the next plugin start
    clock_.advance(31000);

    makeWritable();
    auto other = weatherChart("20261105-100800", "O.mbtiles");
    spit(planned("O (2).mbtiles"), "stale");
    other.stale = staleOf({planned("missing.mbtiles"), planned("O (2).mbtiles")});
    store_->saveChart(other);
    ocpn_fake::chartDirs.Add("/x");
    jc().cleanupStaleAtStart();
    EXPECT_FALSE(fs::exists(planned("H (2).mbtiles")));
    EXPECT_FALSE(fs::exists(planned("O (2).mbtiles")));
    EXPECT_TRUE(chart(held.id).stale.empty());
    EXPECT_TRUE(chart(other.id).stale.empty());
    ASSERT_TRUE(jc().staleTimer_.IsRunning());
    EXPECT_EQ(jc().staleTimer_.GetInterval(), 120000);
    EXPECT_TRUE(jc().staleTimer_.IsOneShot());
    EXPECT_TRUE(ocpn_fake::updates.empty());

    wxTimerEvent ev(jc().staleTimer_);
    jc().onStaleTimer(ev);
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), (std::vector<std::string>{"/x"}));
    EXPECT_FALSE(ocpn_fake::updates[0].force);
    EXPECT_FALSE(ocpn_fake::updates[0].progress);

    // a job rescan ran meanwhile: the timer does nothing
    ocpn_fake::updates.clear();
    clock_.advance(31000);
    auto r = weatherChart("20261105-100900", "P.mbtiles");
    scenario(r.id, 1, written(kRain, planned("P.mbtiles"), 4, 9), "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    jc().onStaleTimer(ev);
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_FALSE(jc().throttle_.pending()) << "the timer did not even ask for an update";
}

// ---- a stale file that stays held is given up after six failed sweeps; the file stays on the disk.
TEST_F(SwapTest, P0336AStaleFileThatCannotBeRemovedIsGivenUpAfterSixSweepsAndNoUpdateFollows) {
    auto held = weatherChart("20261215-100000", "H.mbtiles");
    spit(planned("H (2).mbtiles"), "stale");
    held.stale = staleOf({planned("H (2).mbtiles")});
    store_->saveChart(held);
    fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::remove);
    LogCollector log;
    const std::string line =
        "ChartGrabber: old chart file could not be removed and is left on the disk, delete it by hand: " +
        planned("H (2).mbtiles");
    jc().cleanupStaleAtStart(); // not counted
    for (int sweep = 1; sweep <= 5; ++sweep) {
        EXPECT_FALSE(jc().sweepStale(true));
        EXPECT_EQ(stalePaths(chart(held.id)), stalePaths(held)) << "sweep " << sweep;
        EXPECT_TRUE(jc().staleKnown_);
    }
    EXPECT_EQ(std::count(log.messages.begin(), log.messages.end(), line), 0);
    EXPECT_FALSE(jc().sweepStale(true)); // sweep 6
    EXPECT_TRUE(fs::exists(planned("H (2).mbtiles"))) << "the file stays on the disk";
    EXPECT_TRUE(chart(held.id).stale.empty());
    EXPECT_EQ(chartIniText(held.id).find("Stale"), std::string::npos);
    EXPECT_EQ(std::count(log.messages.begin(), log.messages.end(), line), 1);
    EXPECT_FALSE(jc().staleKnown_) << "no later sweep reads the chart records";
    EXPECT_FALSE(jc().staleLeft_);
    EXPECT_FALSE(jc().sweepStale(true));
    EXPECT_EQ(std::count(log.messages.begin(), log.messages.end(), line), 1) << "one line only";

    // no extra chart-list update after the bound
    ocpn_fake::updates.clear();
    wxTimerEvent ev(jc().staleTimer_);
    jc().onStaleTimer(ev);
    EXPECT_TRUE(ocpn_fake::updates.empty());
    jc().staleTimer_.Stop();
}

TEST_F(SwapTest, P0336AStaleFileReleasedBeforeTheBoundIsStillRemoved) {
    auto held = weatherChart("20261215-100100", "H.mbtiles");
    spit(planned("H (2).mbtiles"), "stale");
    held.stale = staleOf({planned("H (2).mbtiles")});
    store_->saveChart(held);
    fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::remove);
    jc().cleanupStaleAtStart();
    for (int sweep = 1; sweep <= 5; ++sweep)
        EXPECT_FALSE(jc().sweepStale(true));
    EXPECT_TRUE(fs::exists(planned("H (2).mbtiles")));
    makeWritable(); // OpenCPN let go of it
    EXPECT_TRUE(jc().sweepStale(true));
    EXPECT_FALSE(fs::exists(planned("H (2).mbtiles")));
    EXPECT_TRUE(chart(held.id).stale.empty());
    EXPECT_FALSE(jc().staleKnown_);
    jc().staleTimer_.Stop();
}

TEST_F(SwapTest, P0336SweepsThatDoNotFollowAnUpdateDoNotCountTowardTheBound) {
    auto held = weatherChart("20261215-100200", "H.mbtiles");
    spit(planned("H (2).mbtiles"), "stale");
    held.stale = staleOf({planned("H (2).mbtiles")});
    store_->saveChart(held);
    fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::remove);
    jc().cleanupStaleAtStart();
    for (int i = 0; i < 10; ++i)
        EXPECT_FALSE(jc().sweepStale());
    for (int sweep = 1; sweep <= 5; ++sweep)
        EXPECT_FALSE(jc().sweepStale(true));
    EXPECT_EQ(stalePaths(chart(held.id)), stalePaths(held)) << "five counted failures keep the entry";
    EXPECT_FALSE(jc().sweepStale());
    EXPECT_EQ(stalePaths(chart(held.id)), stalePaths(held)) << "an uncounted sweep keeps the count";
    EXPECT_FALSE(jc().sweepStale(true));
    EXPECT_TRUE(chart(held.id).stale.empty());
    jc().staleTimer_.Stop();
}

TEST_F(SwapTest, P0336ShortRepollsWhileOpenCpnIsBusyDoNotUseUpTheBound) {
    auto held = weatherChart("20261215-100300", "H.mbtiles");
    spit(planned("H (2).mbtiles"), "stale");
    held.stale = staleOf({planned("H (2).mbtiles")});
    store_->saveChart(held);
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(folder().string()));
    fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::remove);
    staleDropAllowed() = true;
    jc().cleanupStaleAtStart();
    jc().calling_ = true; // OpenCPN is busy: the drop waits and the tick re-arms itself
    wxTimerEvent ev(jc().staleTimer_);
    for (int i = 0; i < 12; ++i) {
        jc().staleTimer_.Stop();
        jc().onStaleTimer(ev);
        ASSERT_TRUE(jc().staleTimer_.IsRunning()) << "tick " << i;
    }
    EXPECT_EQ(jc().staleTimer_.GetInterval(), cg::RescanThrottle::kOptionsPollMs);
    EXPECT_EQ(stalePaths(chart(held.id)), stalePaths(held)) << "the entry is kept";
    EXPECT_TRUE(jc().staleKnown_);
    jc().calling_ = false;
    holdWhileListed({folder()});
    jc().onStaleTimer(ev);
    EXPECT_FALSE(fs::exists(planned("H (2).mbtiles"))) << "released and removed once OpenCPN is idle";
    EXPECT_TRUE(chart(held.id).stale.empty());
    jc().staleTimer_.Stop();
}

TEST_F(SwapTest, P0336AnOrphanStaleFileThatCannotBeRemovedIsGivenUpAfterSixSweeps) {
    spit(planned("Orphan.mbtiles"), "stale");
    store_->setOrphanStale(staleOf({planned("Orphan.mbtiles")}));
    fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::remove);
    jc().cleanupStaleAtStart();
    for (int sweep = 1; sweep <= 5; ++sweep) {
        EXPECT_FALSE(jc().sweepStale(true));
        EXPECT_EQ(store_->orphanStale().size(), 1u) << "sweep " << sweep;
    }
    EXPECT_FALSE(jc().sweepStale(true));
    EXPECT_TRUE(store_->orphanStale().empty());
    EXPECT_TRUE(fs::exists(planned("Orphan.mbtiles")));
    EXPECT_FALSE(jc().staleKnown_);
    jc().staleTimer_.Stop();
}

// ---- a file OpenCPN 5.10-5.13 still holds after the rescan is released by two chart list updates: one
// without its folder, then the removal, then one with the list as OpenCPN gave it.
TEST_F(SwapTest, AHeldOldFileIsReleasedByAnUpdateWithoutItsFolderAndOneWithTheFullList) {
    const auto r = weatherChart("20261105-110000");
    const std::string listed = folder().string() + "/"; // listed with a trailing '/'
    ocpn_fake::chartDirs.Add("/other");
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(listed));
    ocpn_fake::chartDirs.Add("/z");
    picture(r.id, 1, true);
    staleDropAllowed() = true;
    holdWhileListed({folder()});
    const auto hold = ocpn_fake::onUpdate;
    std::vector<bool> oldThere; // at each update
    ocpn_fake::onUpdate = [&] {
        oldThere.push_back(fs::exists(planned("W.mbtiles")));
        hold();
    };
    int notified = 0;
    jc().onChartListUpdated = [&] { ++notified; };
    LogCollector log;
    start(r);
    ASSERT_TRUE(waitIdle());
    ASSERT_EQ(ocpn_fake::updates.size(), 3u) << "the job's update, then the pair";
    EXPECT_EQ(dirs(1), (std::vector<std::string>{"/other", "/z"}));
    EXPECT_EQ(dirs(2), (std::vector<std::string>{"/other", listed, "/z"}));
    EXPECT_EQ(oldThere, (std::vector<bool>{true, true, false}));
    for (int i : {1, 2}) {
        EXPECT_FALSE(ocpn_fake::updates[i].force);
        EXPECT_FALSE(ocpn_fake::updates[i].progress);
    }
    EXPECT_EQ(notified, 3) << "once after each update";
    EXPECT_FALSE(fs::exists(planned("W.mbtiles")));
    EXPECT_TRUE(fs::exists(planned("W (2).mbtiles")));
    EXPECT_TRUE(chart(r.id).stale.empty());
    EXPECT_EQ(chartIniText(r.id).find("Stale"), std::string::npos);
    EXPECT_EQ(detailsText().find("still holds"), std::string::npos);
    EXPECT_EQ(std::count(log.messages.begin(), log.messages.end(),
                         "ChartGrabber: old chart file released by a chart list update"),
              1);
}

TEST_F(SwapTest, AFileStillHeldAfterTheReleaseStaysStaleAndTheListIsRestored) {
    const auto r = weatherChart("20261105-110100");
    ocpn_fake::chartDirs.Add("/other");
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(folder().string()));
    picture(r.id, 1, true); // nothing lets go
    staleDropAllowed() = true;
    LogCollector log;
    start(r);
    ASSERT_TRUE(waitIdle());
    ASSERT_EQ(ocpn_fake::updates.size(), 3u);
    EXPECT_EQ(dirs(1), (std::vector<std::string>{"/other"}));
    EXPECT_EQ(dirs(2), (std::vector<std::string>{"/other", folder().string()}));
    EXPECT_FALSE(jc().calling_);
    EXPECT_TRUE(fs::exists(planned("W.mbtiles")));
    EXPECT_EQ(stalePaths(chart(r.id)), (std::vector<std::string>{planned("W.mbtiles")}));
    EXPECT_NE(chartIniText(r.id).find("Stale0=" + planned("W.mbtiles") + "\n"), std::string::npos);
    EXPECT_NE(detailsText().find("Chart Grabber removes it later."), std::string::npos);
    EXPECT_EQ(std::count(log.messages.begin(), log.messages.end(),
                         "ChartGrabber: old chart file kept: OpenCPN still holds it"),
              1);
    EXPECT_EQ(std::count(log.messages.begin(), log.messages.end(),
                         "ChartGrabber: old chart file released by a chart list update"),
              0);
    ASSERT_TRUE(jc().staleTimer_.IsRunning()); // the retry, like after a batch
    EXPECT_EQ(jc().staleTimer_.GetInterval(), 120000);
}

TEST_F(SwapTest, TheReleaseLeavesTheFailureCountsAsTheyWere) {
    const std::string stale = planned("W (2).mbtiles");
    spit(stale, "stale");
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(folder().string()));
    fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::remove);
    staleDropAllowed() = true;
    jc().staleFails_[stale] = 3;
    EXPECT_EQ(jc().dropStale({{stale, -1, 0}}), (std::vector<cg::StaleFile>{{stale, -1, 0}}));
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_EQ(jc().staleFails_, (std::map<std::string, int>{{stale, 3}}));
}

TEST_F(SwapTest, AThrowingRemovalStillRestoresTheChartListAndFreesLaterCalls) {
    const std::string stale = planned("W (2).mbtiles");
    spit(stale, "stale");
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(folder().string()));
    staleDropAllowed() = true;
    const auto plain = fileRemover();
    fileRemover() = [](const std::string&) -> bool { throw std::runtime_error("remove failed"); };
    EXPECT_THROW(jc().dropStale({{stale, -1, 0}}), std::runtime_error);
    fileRemover() = plain;
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_TRUE(dirs(0).empty());
    EXPECT_EQ(dirs(1), (std::vector<std::string>{folder().string()}));
    EXPECT_FALSE(jc().calling_);
    jc().requestRescan();
    EXPECT_EQ(ocpn_fake::updates.size(), 3u) << "not held: no call of ours is running";
}

TEST_F(SwapTest, AFileWhoseFolderCannotBeLeftOutIsKeptAndLoggedOnce) {
    const fs::path inner = folder() / "inner", away = root_ / "away";
    fs::create_directories(inner);
    fs::create_directories(away);
    const std::string nested = (inner / "N.mbtiles").string(), unlisted = (away / "U.mbtiles").string();
    spit(nested, "stale");
    spit(unlisted, "stale");
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(folder().string()));
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(inner.string())); // listed itself, and inside a listed one
    staleDropAllowed() = true;
    LogCollector log;
    const std::vector<cg::StaleFile> both = {{nested, -1, 0}, {unlisted, -1, 0}};
    EXPECT_EQ(jc().dropStale(both), both);
    EXPECT_EQ(jc().dropStale(both), both);
    EXPECT_TRUE(ocpn_fake::updates.empty());
    EXPECT_TRUE(fs::exists(nested));
    EXPECT_TRUE(fs::exists(unlisted));
    EXPECT_EQ(std::count(log.messages.begin(), log.messages.end(),
                         "ChartGrabber: old chart file kept: its folder is inside another chart folder"),
              1);
    EXPECT_EQ(std::count(log.messages.begin(), log.messages.end(),
                         "ChartGrabber: old chart file kept: its folder is not in the chart list"),
              1);

    // beside a file that can be released the pair is still made for that one
    const std::string free = planned("F.mbtiles");
    spit(free, "stale");
    EXPECT_EQ(jc().dropStale({{nested, -1, 0}, {free, -1, 0}}),
              (std::vector<cg::StaleFile>{{nested, -1, 0}}));
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_EQ(dirs(0), (std::vector<std::string>{inner.string()}));
    EXPECT_FALSE(fs::exists(free));
}

TEST_F(SwapTest, AFolderListedUnderTwoNamesIsLeftOutUnderBoth) {
    const fs::path link = root_ / "second";
    fs::create_directory_symlink(folder(), link);
    const std::string stale = planned("W (2).mbtiles");
    spit(stale, "stale");
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(link.string()));
    ocpn_fake::chartDirs.Add("/other");
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(folder().string()));
    fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::remove);
    staleDropAllowed() = true;
    holdWhileListed({folder()});
    EXPECT_TRUE(jc().dropStale({{stale, -1, 0}}).empty());
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_EQ(dirs(0), (std::vector<std::string>{"/other"}));
}

TEST_F(SwapTest, OneTimerPassMakesOnePairForTwoChartsAndAnOwnerlessFile) {
    const fs::path d1 = folder() / "d1", d2 = folder() / "d2", d3 = folder() / "d3";
    std::vector<std::string> files;
    for (const fs::path& d : {d1, d2, d3}) {
        fs::create_directories(d);
        files.push_back((d / "S.mbtiles").string());
        spit(files.back(), "stale");
        fs::permissions(d, fs::perms::owner_write, fs::perm_options::remove);
    }
    auto a = weatherChart("20261105-110500", "A.mbtiles"), b = weatherChart("20261105-110600", "B.mbtiles");
    a.stale = staleOf({files[0]});
    b.stale = staleOf({files[1]});
    store_->saveChart(a);
    store_->saveChart(b);
    store_->setOrphanStale(staleOf({files[2]}));
    ocpn_fake::chartDirs.Add("/other");
    for (const fs::path& d : {d1, d2, d3})
        ocpn_fake::chartDirs.Add(wxString::FromUTF8(d.string()));
    jc().cleanupStaleAtStart();
    jc().staleTimer_.Stop();
    staleDropAllowed() = true;
    holdWhileListed({d1, d2, d3});
    wxTimerEvent ev(jc().staleTimer_);
    jc().onStaleTimer(ev);
    ASSERT_EQ(ocpn_fake::updates.size(), 2u) << "one pair, and no further update";
    EXPECT_EQ(dirs(0), (std::vector<std::string>{"/other"}));
    EXPECT_EQ(dirs(1), (std::vector<std::string>{"/other", d1.string(), d2.string(), d3.string()}));
    for (const std::string& f : files)
        EXPECT_FALSE(fs::exists(f)) << f;
    EXPECT_TRUE(chart(a.id).stale.empty());
    EXPECT_TRUE(chart(b.id).stale.empty());
    EXPECT_TRUE(store_->orphanStale().empty());
}

TEST_F(SwapTest, AHeldFileAtStartIsDroppedWhenTheTimerFiresAndTheRecordOfARunningJobIsSkipped) {
    auto held = weatherChart("20261105-110200", "H.mbtiles");
    spit(planned("H (2).mbtiles"), "stale");
    held.stale = staleOf({planned("H (2).mbtiles")});
    store_->saveChart(held);
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(folder().string()));
    fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::remove);
    jc().cleanupStaleAtStart();
    ASSERT_TRUE(jc().staleTimer_.IsRunning());
    EXPECT_TRUE(ocpn_fake::removed.empty());

    staleDropAllowed() = true;
    holdWhileListed({folder()});
    wxTimerEvent ev(jc().staleTimer_);
    jc().onStaleTimer(ev);
    EXPECT_FALSE(fs::exists(planned("H (2).mbtiles")));
    EXPECT_TRUE(chart(held.id).stale.empty());
    ASSERT_EQ(ocpn_fake::updates.size(), 2u); // the pair; it reloads the list itself
    ocpn_fake::onUpdate = nullptr;
    fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::add);

    // the record of the running job is left to the job (its stale file sits in a read-only subfolder)
    const fs::path sub = folder() / "held";
    fs::create_directories(sub);
    spit((sub / "H (3).mbtiles").string(), "stale");
    held.stale = staleOf({(sub / "H (3).mbtiles").string()});
    store_->saveChart(held);
    fs::permissions(sub, fs::perms::owner_write, fs::perm_options::remove);
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(sub.string()));
    ocpn_fake::updates.clear();
    scenario(held.id, 1, "", "", 0, "wait");
    start(held);
    ASSERT_TRUE(runUntil([&] { return runs(held.id) == 1; }));
    jc().onStaleTimer(ev);
    EXPECT_TRUE(ocpn_fake::updates.empty());
    EXPECT_TRUE(fs::exists(sub / "H (3).mbtiles"));
    fs::permissions(sub, fs::perms::owner_write, fs::perm_options::add);
    jc().stop();
    ASSERT_TRUE(waitIdle(10000));
}

// ---- the chart list is rescanned after a weather update only when the file holds a new picture.
// The stand-in prints a `snapshot` record (field 4 hand-made: the pinned CLI prints none yet) and a `written`
// record with field 5.
class SamePictureTest : public SwapTest {
protected:
    static std::string records(const std::string& file, const std::string& time, const std::string& run) {
        return tsv({"snapshot", kRain, time, "/v2/x", run}) + tsv({"written", kRain, file, "4", "9", time});
    }
    cg::ChartRecord update(const std::string& id, bool weather, const std::string& prevT,
                           const std::string& prevRun) {
        auto r = weatherChart(id);
        r.weather = weather;
        r.snapshot = prevT;
        r.modelRun = prevRun;
        store_->saveChart(r);
        return r;
    }
};

TEST_F(SamePictureTest, AnUpdateRescansOnlyForANewPictureAndKeepsTheRecordsFile) {
    swapOs() = cg::Os::Posix;
    const std::string t1 = "2026-10-23T08:20:00Z", t2 = "2026-10-23T08:30:00Z", r1 = "2026-10-23T06:00:00Z",
                      r2 = "2026-10-23T12:00:00Z";
    struct Row {
        const char* what;
        bool weather;
        std::string prevT, prevRun, newT, newRun;
        std::size_t rescans;
        std::string modelRunAfter;
    };
    const std::vector<Row> rows = {
        {"same time, no run", true, t1, "", t1, "", 0, ""},
        {"same time and run", true, t1, r1, t1, r1, 0, r1},
        {"newer time", true, t1, r1, t2, r1, 1, r1},
        {"same time, new run", true, t1, r1, t1, r2, 1, r2},
        {"same time, run missing now", true, t1, r1, t1, "", 0, r1},
        {"nothing known before", true, "", "", t1, "", 1, ""},
        {"a base chart, same time", false, t1, "", t1, "", 1, ""},
    };
    int k = 0;
    for (const Row& row : rows) {
        SCOPED_TRACE(row.what);
        const std::string id = std::string("20261105-1100") + std::to_string(10 + k++);
        const auto r = update(id, row.weather, row.prevT, row.prevRun);
        scenario(id, 1, records(planned("W.mbtiles"), row.newT, row.newRun), "", 0);
        ocpn_fake::updates.clear();
        clock_.advance(31000);
        LogCollector log;
        start(r);
        ASSERT_TRUE(waitIdle());
        EXPECT_EQ(ocpn_fake::updates.size(), row.rescans);
        const auto c = chart(id);
        EXPECT_EQ(c.files, (std::vector<std::string>{planned("W.mbtiles")}));
        EXPECT_EQ(c.snapshot, row.newT);
        EXPECT_EQ(c.modelRun, row.modelRunAfter);
        EXPECT_EQ(c.state, cg::ChartState::Complete);
        const bool logged =
            std::find(log.messages.begin(), log.messages.end(),
                      "ChartGrabber: same weather picture; chart list not updated") != log.messages.end();
        EXPECT_EQ(logged, row.rescans == 0 && row.weather);
    }
}

// The snapshot line is the captured one of CLI 2026.11.3, verbatim: field 4 is the model run.
TEST_F(SamePictureTest, TheCapturedSnapshotLineOfCli20261101CarriesTheModelRun) {
    swapOs() = cg::Os::Posix;
    std::string snap;
    {
        std::istringstream in(
            slurp(fs::path(CG_FIXTURES_DIR) / "cli-2026.11.3" / "run-rtofs-snapshot.stdout"));
        for (std::string l; std::getline(in, l);)
            if (l.rfind("snapshot\t", 0) == 0)
                snap = l + "\n";
    }
    ASSERT_FALSE(snap.empty());
    const std::string t = "2026-11-05T18:00:00Z", run = "2026-11-05T00:00:00Z";
    const auto r = update("20261105-110400", true, t, "2026-11-03T12:00:00Z"); // same time, older run
    scenario(r.id, 1, snap + tsv({"written", kRain, planned("W.mbtiles"), "1", "57344", t}), "", 0);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(r.id).modelRun, run);
    EXPECT_EQ(ocpn_fake::updates.size(), 1u); // a new run: the chart list is rescanned
}

TEST_F(SamePictureTest, TheLastSnapshotRecordOfAStepBackIsTheOneThatCounts) {
    swapOs() = cg::Os::Posix;
    const std::string t1 = "2026-10-23T08:20:00Z", r1 = "2026-10-23T06:00:00Z", r2 = "2026-10-23T12:00:00Z";
    const auto r = update("20261105-110100", true, t1, r1);
    scenario(r.id, 1, tsv({"snapshot", kRain, t1, "/v2/a", r2}) + records(planned("W.mbtiles"), t1, ""), "",
             0);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_TRUE(ocpn_fake::updates.empty()); // the first record's run r2 is replaced by the last one (none)
}

TEST_F(SamePictureTest, AnInterruptedRunDoesNotStoreItsModelRunForTheNextOne) {
    swapOs() = cg::Os::Posix;
    const std::string t1 = "2026-10-23T08:20:00Z", r1 = "2026-10-23T06:00:00Z", r2 = "2026-10-23T12:00:00Z";
    const auto r = update("20261105-110300", true, t1, r1);
    scenario(r.id, 1, tsv({"snapshot", kRain, t1, "/v2/x", r2}), "", 1); // failed: no written record
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(r.id).modelRun, r1);
    scenario(r.id, 2, records(planned("W.mbtiles"), t1, r2), "", 0);
    ocpn_fake::updates.clear();
    start(chart(r.id));
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
}

TEST_F(SamePictureTest, OnWindowsTheSamePictureRemovesTheNewFileKeepsTheOldOneAndRescansNothing) {
    const std::string t1 = "2026-10-23T08:20:00Z";
    const auto r = update("20261105-110200", true, t1, "");
    const std::string hook =
        "out=$(sed -n 's/^Out=//p' \"$ini\")\nprintf new > \"$out\"\nprintf 'snapshot\\t" + kRain + "\\t" +
        t1 + "\\t/v2/x\\nwritten\\t" + kRain + "\\t%s\\t4\\t9\\t" + t1 + "\\n' \"$out\"\n";
    scenario(r.id, 1, "", "", 0);
    spit(jobDir(r.id) / "hook.1", hook);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(outOf(r.id), planned("W (2).mbtiles")); // the run did write the other name
    const auto c = chart(r.id);
    EXPECT_EQ(c.files, (std::vector<std::string>{planned("W.mbtiles")}));
    EXPECT_TRUE(c.stale.empty());
    EXPECT_EQ(chartIniText(r.id).find("Stale0="), std::string::npos);
    EXPECT_TRUE(fs::exists(planned("W.mbtiles")));
    EXPECT_FALSE(fs::exists(planned("W (2).mbtiles")));
    EXPECT_TRUE(ocpn_fake::updates.empty());
}

// -----------------------------------
// "Update all weather charts": three weather charts in the folders d1..d3, the stand-in prints a picture.
// GCC 12 false-positives -Werror=restrict on "lit" + std::to_string(...); append instead.
std::string dirName(int k) {
    std::string s = "d";
    s += std::to_string(k);
    return s;
}

class BatchTest : public SamePictureTest {
protected:
    static constexpr const char* kOld = "2026-10-23T08:20:00Z";
    static constexpr const char* kNew = "2026-10-23T08:30:00Z";
    void SetUp() override {
        SamePictureTest::SetUp();
        swapOs() = cg::Os::Posix;
    }
    void TearDown() override {
        std::error_code ec;
        for (int k = 1; k <= 3; ++k)
            fs::permissions(folder() / dirName(k), fs::perms::owner_write, fs::perm_options::add, ec);
        SamePictureTest::TearDown();
    }
    // Chart k (1..3): id ...0k, name "Weather k", file dk/W.mbtiles, picture kOld.
    cg::ChartRecord wchart(int k) {
        const std::string id = std::string("2026110512000") + std::to_string(k);
        auto r = weatherChart(id, dirName(k) + "/W.mbtiles");
        r.name = std::string("Weather ") + std::to_string(k);
        r.snapshot = kOld;
        store_->saveChart(r);
        return r;
    }
    // The run of chart k prints a picture of `time` and notes its start in the order file.
    void prints(const cg::ChartRecord& r, const std::string& time) {
        scenario(r.id, 1, records(r.files[0], time, ""), "", 0);
        spit(jobDir(r.id) / "hook.1", "echo " + r.id + " >> '" + (root_ / "order").string() + "'\n");
    }
    std::vector<std::string> order() const {
        std::vector<std::string> v;
        std::istringstream in(slurp(root_ / "order"));
        for (std::string line; std::getline(in, line);)
            v.push_back(line);
        return v;
    }
    std::vector<std::string> folders(std::initializer_list<int> ks) const {
        std::vector<std::string> v;
        for (int k : ks)
            v.push_back(planned(dirName(k)));
        return v;
    }
    void batch(const std::vector<cg::ChartRecord>& v) { jc().startBatch(v); }
};

TEST_F(BatchTest, ThreeChartsRunInOrderLikeASingleUpdateAndTheListIsRescannedOnce) {
    std::vector<cg::ChartRecord> v;
    for (int k = 1; k <= 3; ++k) {
        v.push_back(wchart(k));
        prints(v.back(), kNew);
    }
    size_t rescansWhenLastRan = 99;
    ocpn_fake::onUpdate = [&] { rescansWhenLastRan = runs(v[2].id); };
    batch(v);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(order(), (std::vector<std::string>{v[0].id, v[1].id, v[2].id}));
    for (const auto& r : v)
        EXPECT_EQ(argsOf(r.id, 1),
                  (std::vector<std::string>{"run", "--job", iniOf(r.id), "--format=tsv", "--progress=lines",
                                            "--cache", defaultCache(), "--datadir=" + defaultData(),
                                            "--overwrite", "--stop-on-stdin"}));
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), folders({1, 2, 3}));
    EXPECT_EQ(rescansWhenLastRan, 1u);
    EXPECT_EQ(stripText(), "Weather charts: 3 updated.");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Close"}));
    for (const auto& r : v)
        EXPECT_EQ(chart(r.id).snapshot, kNew);
    EXPECT_EQ(busyCalls_, (std::vector<bool>{true, false, true, false, true, false})); // busy flips per chart
}

TEST_F(BatchTest, AFailedChartDoesNotStopTheBatchAndIsNamedInTheResult) {
    std::vector<cg::ChartRecord> v;
    for (int k = 1; k <= 3; ++k)
        v.push_back(wchart(k));
    prints(v[0], kNew);
    scenario(v[1].id, 1, "", "error: no connection", 4);
    prints(v[2], kNew);
    batch(v);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(v[2].id), 1);
    EXPECT_EQ(chart(v[1].id).state, cg::ChartState::Interrupted); // exit 4 is DownloadIncomplete
    EXPECT_EQ(chart(v[1].id).lastError, "no connection");
    EXPECT_EQ(chart(v[2].id).snapshot, kNew);
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), folders({1, 3}));
    EXPECT_EQ(stripText(), "Weather charts: 2 updated, 1 failed (Weather 2).");
}

TEST_F(BatchTest, SamePicturesRescanNothing) {
    std::vector<cg::ChartRecord> v;
    for (int k = 1; k <= 2; ++k) {
        v.push_back(wchart(k));
        prints(v.back(), kOld);
    }
    LogCollector log;
    batch(v);
    ASSERT_TRUE(waitIdle());
    EXPECT_TRUE(ocpn_fake::updates.empty());
    EXPECT_EQ(stripText(), "Weather charts: 2 unchanged.");
    EXPECT_NE(std::find(log.messages.begin(), log.messages.end(),
                        "ChartGrabber: same weather pictures; chart list not updated"),
              log.messages.end());
}

TEST_F(BatchTest, ARunLockedByAnotherRunKeepsItsStateAndErrorAndCountsAsBusy) {
    std::vector<cg::ChartRecord> v;
    for (int k = 1; k <= 3; ++k)
        v.push_back(wchart(k));
    v[1].state = cg::ChartState::Failed;
    v[1].lastError = "old problem";
    store_->saveChart(v[1]);
    prints(v[0], kNew);
    scenario(v[1].id, 1, "", "error: another run of this job is in progress (lock /x/session.lock)", 3);
    prints(v[2], kNew);
    batch(v);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(v[1].id).state, cg::ChartState::Failed);
    EXPECT_EQ(chart(v[1].id).lastError, "old problem");
    EXPECT_EQ(runs(v[2].id), 1);
    EXPECT_EQ(dirs(0), folders({1, 3}));
    EXPECT_EQ(stripText(), "Weather charts: 2 updated, 1 skipped (busy).");
}

TEST_F(BatchTest, ALockedSingleRunKeepsTheStateAndRescansNothingButOtherRefusalsFail) {
    auto r = wchart(1);
    r.state = cg::ChartState::Missing;
    r.lastError = "old problem";
    store_->saveChart(r);
    scenario(r.id, 1, "", "error: another run of this job is in progress", 3);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Missing);
    EXPECT_EQ(chart(r.id).lastError, "old problem");
    EXPECT_EQ(stripText(), "Skipped: another download of this chart is running.");
    EXPECT_TRUE(ocpn_fake::updates.empty());
    scenario(r.id, 2, "", "error: cannot lock /x/session.lock", 3);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(r.id).state, cg::ChartState::Failed);
    EXPECT_EQ(chart(r.id).lastError, "cannot lock /x/session.lock");
}

TEST_F(BatchTest, StopDuringTheSecondChartEndsTheBatchAfterOneRescanForTheFirst) {
    std::vector<cg::ChartRecord> v;
    for (int k = 1; k <= 3; ++k)
        v.push_back(wchart(k));
    prints(v[0], kNew);
    scenario(v[1].id, 1, "", "", 0, "wait");
    LogCollector log;
    batch(v);
    ASSERT_TRUE(runUntil([&] { return runs(v[1].id) == 1; }));
    jc().stop();
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(v[2].id), 0);
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), folders({1}));
    EXPECT_EQ(stripText(), "Weather charts: 1 updated, 1 failed (Weather 2), 1 not updated.");
    EXPECT_NE(
        std::find(log.messages.begin(), log.messages.end(), "ChartGrabber: 1 weather charts not started"),
        log.messages.end());
}

// Stop while the version of the first chart is checked ends the batch: nothing started, nothing changed.
TEST_F(BatchTest, StopDuringTheVersionCheckOfTheFirstChartEndsTheBatchWithNothingStarted) {
    const std::string slow = slowStandIn("batch slow");
    setSettings([&](cg::Settings& s) { s.cliPath = slow; });
    std::vector<cg::ChartRecord> v{wchart(1), wchart(2)};
    const auto before = chart(v[0].id).state;
    LogCollector log;
    batch(v);
    ASSERT_GT(slowPid("batch slow"), 0);
    ASSERT_TRUE(jc().busy());
    jc().stop();
    EXPECT_FALSE(jc().busy());
    EXPECT_EQ(runs(v[0].id), 0);
    EXPECT_EQ(runs(v[1].id), 0);
    EXPECT_EQ(chart(v[0].id).state, before);
    EXPECT_EQ(stripText(), "Weather charts: 2 not updated.");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Close"}));
    EXPECT_NE(
        std::find(log.messages.begin(), log.messages.end(), "ChartGrabber: 2 weather charts not started"),
        log.messages.end());
}

TEST_F(BatchTest, AMissingCliEndsTheBatchAtTheFirstChart) {
    fs::create_directories(root_ / "empty path");
    jc().cliDefaultPaths = {(root_ / "no-such" / "chart-grabber-cli").string()};
    jc().cliPathEnv = (root_ / "empty path").string();
    setSettings([](cg::Settings& s) { s.cliPath.clear(); });
    std::vector<cg::ChartRecord> v{wchart(1), wchart(2)};
    batch(v);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(
        stripText(),
        "Chart Grabber CLI was not found. Install the chart-grabber-cli package, or choose the program under "
        "Advanced in Preferences. Weather charts: 2 not updated.");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Preferences...", "Close"}));
}

// The budget stop ends the batch: its headline above the counts, Close only (as a single update shows it).
TEST_F(BatchTest, TheBudgetStopEndsTheBatchWithItsReasonAboveTheCounts) {
    setSettings([](cg::Settings& s) {
        s.slowConnection = true;
        s.dataBudgetMb = 1;
    });
    auto a = wchart(1), b = wchart(2);
    scenario(a.id, 1, "", progressDownload(kRain, 13, 1, 9, 1000001, 1), 0, "wait");
    batch({a, b});
    ASSERT_TRUE(waitIdle(10000));
    EXPECT_EQ(runs(b.id), 0);
    EXPECT_EQ(stripText(), "Stopped at your data limit (1 MB). Resume to continue. "
                           "Weather charts: 1 failed (Weather 1), 1 not updated.");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Close"}));
}

TEST_F(BatchTest, NothingStartsWhileBusyOrForAnEmptyList) {
    jc().startBatch({});
    EXPECT_FALSE(jc().busy());
    auto a = wchart(1), b = wchart(2);
    scenario(a.id, 1, "", "", 0, "wait");
    start(a);
    jc().startBatch({b});
    jc().stop();
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(b.id), 0);
}

// Windows: the update writes another file name; the old file goes before the ONE rescan or after it.
class BatchSwapTest : public BatchTest {
protected:
    void SetUp() override {
        BatchTest::SetUp();
        swapOs() = cg::Os::Windows;
        store_->setFirstSuccessShown();
    }
    void TearDown() override {
        swapOs() = cg::kHostOs;
        BatchTest::TearDown();
    }
    void
    releaseAtRescan(std::vector<int> ks) { // by value: an initializer_list copy would dangle in the lambda
        ocpn_fake::onUpdate = [this, ks = std::move(ks)] {
            for (int k : ks)
                fs::permissions(folder() / dirName(k), fs::perms::owner_write, fs::perm_options::add);
        };
    }
    size_t count(const std::string& text, const std::string& what) {
        size_t n = 0;
        for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
            ++n;
        return n;
    }
};

TEST_F(BatchSwapTest, OldFilesFreeBeforeTheRescanGoBeforeItAndNoSecondRescanFollows) {
    auto a = wchart(1), b = wchart(2);
    picture(a.id, 1, false);
    picture(b.id, 1, false);
    int goneAtRescan = 0;
    ocpn_fake::onUpdate = [&] {
        goneAtRescan = !fs::exists(planned("d1/W.mbtiles")) + !fs::exists(planned("d2/W.mbtiles"));
    };
    batch({a, b});
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(goneAtRescan, 2);
    EXPECT_TRUE(fs::exists(planned("d1/W (2).mbtiles")));
    // one file name is never listed twice: d1 holds "W (2)" now, so d2 takes "W (3)"
    EXPECT_TRUE(fs::exists(planned("d2/W (3).mbtiles")));
    EXPECT_EQ(detailsText().find("restarted"), std::string::npos);
}

TEST_F(BatchSwapTest, AnOldFileHeldUntilTheRescanIsRemovedAfterItWithExactlyOneSecondRescan) {
    auto a = wchart(1), b = wchart(2);
    picture(a.id, 1, true);
    picture(b.id, 1, true);
    releaseAtRescan({1, 2});
    LogCollector log;
    batch({a, b});
    ASSERT_TRUE(waitIdle());
    ASSERT_EQ(ocpn_fake::updates.size(), 1u) << "the second update is merged";
    ocpn_fake::chartDirs = ocpn_fake::updates[0].dirs; // OpenCPN keeps the folders it was given
    clock_.advance(30000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_EQ(dirs(1), dirs(0));
    EXPECT_FALSE(fs::exists(planned("d1/W.mbtiles")));
    EXPECT_FALSE(fs::exists(planned("d2/W.mbtiles")));
    EXPECT_TRUE(chart(a.id).stale.empty());
    EXPECT_TRUE(chart(b.id).stale.empty());
    EXPECT_EQ(detailsText().find("restarted"), std::string::npos);
}

TEST_F(BatchSwapTest, FilesStillHeldAfterTheRescanAddTheRestartLineOnce) {
    auto a = wchart(1), b = wchart(2);
    picture(a.id, 1, true);
    picture(b.id, 1, true);
    batch({a, b});
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(chart(a.id).stale.size(), 1u);
    EXPECT_EQ(count(detailsText(), u(staleFileText())), 1u);
}

// On 5.14+ (no drop) a file held after the batch rescan is removed by the 120 s retry, which rescans again
// so the file leaves OpenCPN's chart list.
TEST_F(BatchSwapTest, P0262TheRetryAfterABatchRescansWhenItRemovesAHeldFile) {
    auto a = wchart(1), b = wchart(2);
    picture(a.id, 1, true);
    picture(b.id, 1, true);
    batch({a, b});
    ASSERT_TRUE(waitIdle());
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    ASSERT_TRUE(jc().staleTimer_.IsRunning());
    for (int k : {1, 2})
        fs::permissions(folder() / dirName(k), fs::perms::owner_write, fs::perm_options::add);
    clock_.advance(120000); // the retry comes 120 s later: past the 30 s gap
    wxTimerEvent ev(jc().staleTimer_);
    jc().onStaleTimer(ev);
    EXPECT_FALSE(fs::exists(planned("d1/W.mbtiles")));
    EXPECT_FALSE(fs::exists(planned("d2/W.mbtiles")));
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_TRUE(ocpn_fake::removed.empty());
    jc().onStaleTimer(ev); // nothing left to free: no further rescan
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
}

// Files OpenCPN 5.10-5.13 still holds after the batch rescan are released together: one pair of updates.
TEST_F(BatchSwapTest, P0262HeldOldFilesAreReleasedByOnePairOfUpdatesAtTheBatchEnd) {
    auto a = wchart(1), b = wchart(2);
    picture(a.id, 1, true);
    picture(b.id, 1, true);
    staleDropAllowed() = true;
    const std::string d1 = (folder() / dirName(1)).string(), d2 = (folder() / dirName(2)).string();
    ocpn_fake::chartDirs.Add("/other");
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(d1));
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(d2));
    holdWhileListed({d1, d2});
    batch({a, b});
    ASSERT_TRUE(waitIdle());
    ASSERT_EQ(ocpn_fake::updates.size(), 3u) << "the batch's update, then one pair";
    EXPECT_EQ(dirs(1), (std::vector<std::string>{"/other"}));
    EXPECT_EQ(dirs(2), (std::vector<std::string>{"/other", d1, d2}));
    EXPECT_FALSE(fs::exists(planned("d1/W.mbtiles")));
    EXPECT_FALSE(fs::exists(planned("d2/W.mbtiles")));
    EXPECT_TRUE(chart(a.id).stale.empty());
    EXPECT_TRUE(chart(b.id).stale.empty());
    EXPECT_EQ(chartIniText(a.id).find("Stale"), std::string::npos);
    EXPECT_EQ(chartIniText(b.id).find("Stale"), std::string::npos);
    EXPECT_EQ(detailsText().find("restarted"), std::string::npos);
    EXPECT_EQ(detailsText().find("Chart Grabber removes it later."), std::string::npos);
    EXPECT_FALSE(jc().staleTimer_.IsRunning());
    EXPECT_TRUE(ocpn_fake::removed.empty());
}

// A release that does not work keeps the file, the Stale line, the lead text once and arms the 120 s retry;
// the retry then removes it.
TEST_F(BatchSwapTest, P0262AFileTheReleaseCannotFreeArmsTheRetryAndTheTimerRemovesIt) {
    auto a = wchart(1), b = wchart(2);
    picture(a.id, 1, true);
    picture(b.id, 1, true);
    staleDropAllowed() = true;
    for (int k : {1, 2})
        ocpn_fake::chartDirs.Add(wxString::FromUTF8((folder() / dirName(k)).string()));
    batch({a, b});
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(ocpn_fake::updates.size(), 3u);
    EXPECT_TRUE(fs::exists(planned("d1/W.mbtiles")));
    EXPECT_EQ(stalePaths(chart(a.id)), (std::vector<std::string>{planned("d1/W.mbtiles")}));
    EXPECT_NE(chartIniText(b.id).find("Stale0=" + planned("d2/W.mbtiles") + "\n"), std::string::npos);
    EXPECT_EQ(count(detailsText(), u(staleFileText())), 1u);
    ASSERT_TRUE(jc().staleTimer_.IsRunning());
    EXPECT_EQ(jc().staleTimer_.GetInterval(), 120000);
    EXPECT_TRUE(jc().staleTimer_.IsOneShot());
    jc().staleTimer_.Stop();
    for (int k : {1, 2})
        fs::permissions(folder() / dirName(k), fs::perms::owner_write, fs::perm_options::add);
    wxTimerEvent ev(jc().staleTimer_);
    jc().onStaleTimer(ev);
    EXPECT_FALSE(fs::exists(planned("d1/W.mbtiles")));
    EXPECT_TRUE(chart(a.id).stale.empty());
    EXPECT_TRUE(chart(b.id).stale.empty());
}

// Where the drop is not allowed (OpenCPN 5.14+ hangs it) the chart list is never touched, but the retry is
// armed.
TEST_F(BatchSwapTest, P0262WhereTheDropIsNotAllowedNothingIsDroppedButTheRetryIsArmed) {
    auto a = wchart(1);
    picture(a.id, 1, true);
    staleDropAllowed() = false;
    batch({a});
    ASSERT_TRUE(waitIdle());
    EXPECT_TRUE(ocpn_fake::removed.empty());
    EXPECT_EQ(chart(a.id).stale.size(), 1u);
    EXPECT_TRUE(jc().staleTimer_.IsRunning());
}

// Nothing held: no retry is armed.
TEST_F(BatchSwapTest, P0262NoRetryTimerWhenNoFileIsLeft) {
    auto a = wchart(1);
    picture(a.id, 1, false);
    batch({a});
    ASSERT_TRUE(waitIdle());
    EXPECT_FALSE(jc().staleTimer_.IsRunning());
}

// ---- one chart-list update at a time (OpenCPN 5.14+: at most one call per 30 s, merged; none while the
// Options dialog is shown; 5.10 / 5.12: at once)
class RescanTest : public JobTest {
protected:
    void SetUp() override {
        JobTest::SetUp();
        staleDropAllowed() = false; // an unknown version counts as 5.14+
        store_->setFirstSuccessShown();
    }
    void TearDown() override {
        staleDropAllowed() = false;
        ocpn_fake::optionsDialog = nullptr;
        JobTest::TearDown();
    }
    // A finished job that wrote one file into `dir`.
    void jobWritingTo(const std::string& id, const std::string& dir) {
        auto r = makeRecord(id);
        r.overlayGuid.clear();
        scenario(r.id, 1, written(kBase, dir + "/a.mbtiles", 4, 9), "", 0);
        start(r);
        ASSERT_TRUE(waitIdle());
    }
    // The values of OpenCPN's [ChartDirectories] in key order.
    std::vector<std::string> savedDirs() {
        std::vector<std::string> got;
        config_->SetPath("/ChartDirectories");
        wxString key;
        long cookie = 0;
        for (bool more = config_->GetFirstEntry(key, cookie); more; more = config_->GetNextEntry(key, cookie))
            got.push_back(config_->Read(key).ToStdString(wxConvUTF8));
        config_->SetPath("/");
        return got;
    }
    static int count(const LogCollector& log, const std::string& line) {
        return static_cast<int>(
            std::count(log.messages.begin(), log.messages.end(), "ChartGrabber: " + line));
    }
    // OpenCPN's Options dialog as GetActiveOptionsDialog() reports it; shown = false is a hidden one OpenCPN
    // keeps after it closed.
    struct OptionsDialog {
        wxDialog dlg;
        OptionsDialog(wxWindow* parent, bool shown) : dlg(parent, wxID_ANY, "Options") {
            dlg.Show(shown);
            ocpn_fake::optionsDialog = &dlg;
        }
        ~OptionsDialog() { ocpn_fake::optionsDialog = nullptr; }
        void hide() { dlg.Hide(); }
    };
};

// A job that finished and a Delete right after it: one call at once, the Delete is merged and made when
// the 30 s are over.
TEST_F(RescanTest, P0277ADeleteRightAfterAJobIsMergedAndMadeAtThirtySeconds) {
    const std::string dir = (root_ / "charts").string();
    LogCollector log;
    jobWritingTo("20261122-100000", dir);
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), (std::vector<std::string>{dir}));
    EXPECT_EQ(count(log, "chart list updated (1 folders)"), 1);
    EXPECT_FALSE(jc().rescanTimer_.IsRunning());

    clock_.advance(5000);
    ocpn_fake::chartDirs = ocpn_fake::updates[0].dirs; // OpenCPN keeps the folders it was given
    jc().requestRescan();                              // what Delete in My charts does
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(count(log, "chart list update merged"), 0) << "the first waiting request joins nothing";
    clock_.advance(1000);
    jc().requestRescan(); // a second Delete joins the pending one
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(count(log, "chart list update merged"), 1);
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 25000) << "armed by the first waiting request";
    EXPECT_TRUE(jc().rescanTimer_.IsOneShot());

    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 25000) << "not re-armed by the second request";
    clock_.advance(24000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_FALSE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(count(log, "chart list update merged"), 1);
    EXPECT_EQ(count(log, "chart list updated (1 folders)"), 2);
}

// 5.14+, a chart group and no chart file left: the merged call after a Delete is not made and nothing stays
// pending; the next request with a chart file calls at once, with the folder remembered meanwhile.
TEST_F(RescanTest, P0377NoCallWithAChartGroupAndNoChartFileLeft) {
    config_->Write("/Groups/GroupCount", 1L);
    config_->Write("/Canvas/CanvasConfig1/ActiveChartGroup", 0L);
    config_->Write("/Canvas/CanvasConfig2/ActiveChartGroup", 0L);
    int updated = 0;
    jc().onChartListUpdated = [&] { ++updated; };
    const std::string dir = (root_ / "my charts").string();
    ASSERT_TRUE(fs::create_directories(dir));
    LogCollector log;
    jc().requestRescan({dir});
    EXPECT_TRUE(ocpn_fake::updates.empty());
    EXPECT_EQ(updated, 0);
    EXPECT_EQ(count(log, "chart list update skipped (no chart file, chart group set)"), 1);
    EXPECT_FALSE(jc().rescanTimer_.IsRunning());
    EXPECT_FALSE(jc().throttle_.pending()) << "else the next start would make the update";

    spit(dir + "/a.mbtiles", "a");
    jc().requestRescan();
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), (std::vector<std::string>{dir}));
    EXPECT_EQ(updated, 1);

    // inside the 30 s gap: the walk is made when the call is due, not when it is asked
    ocpn_fake::chartDirs = ocpn_fake::updates[0].dirs;
    jc().requestRescan();
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    fs::remove(dir + "/a.mbtiles");
    clock_.advance(30000);
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_FALSE(jc().rescanTimer_.IsRunning());
    EXPECT_FALSE(jc().throttle_.pending());
}

// A group that a canvas shows may not be in [Groups] yet: either canvas key alone stops the call.
TEST_F(RescanTest, P0377NoCallWhenACanvasShowsAChartGroup) {
    const std::string dir = (root_ / "charts").string();
    ASSERT_TRUE(fs::create_directories(dir));
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(dir));
    config_->Write("/Groups/GroupCount", 0L);
    for (const char* canvas : {"CanvasConfig1", "CanvasConfig2"}) {
        const wxString key = wxString::Format("/Canvas/%s/ActiveChartGroup", canvas);
        config_->Write(key, 1L);
        clock_.advance(31000);
        jc().requestRescan();
        EXPECT_TRUE(ocpn_fake::updates.empty()) << canvas;
        config_->Write(key, 0L);
    }
    clock_.advance(31000);
    jc().requestRescan();
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
}

// The call is made as before with no chart group, with a chart file left, and below 5.14.
TEST_F(RescanTest, P0377OtherwiseTheCallIsMade) {
    const std::string dir = (root_ / "charts").string();
    ASSERT_TRUE(fs::create_directories(dir));
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(dir));
    const struct {
        const char* what;
        long groups;
        bool file, below514;
    } cases[] = {{"no group", 0, false, false}, {"a chart left", 2, true, false}, {"5.12", 3, false, true}};
    std::size_t calls = 0;
    for (const auto& c : cases) {
        config_->Write("/Groups/GroupCount", c.groups);
        if (c.file)
            spit(dir + "/b.kap", "b");
        else
            fs::remove(dir + "/b.kap");
        staleDropAllowed() = c.below514;
        clock_.advance(31000);
        jc().requestRescan();
        EXPECT_EQ(ocpn_fake::updates.size(), ++calls) << c.what;
    }
}

// The folder of a new file is saved at once and is in the merged call, once however it is spelled.
TEST_F(RescanTest, P0277TheFolderOfANewFileIsSavedAtOnceAndIsInTheMergedCall) {
    ocpn_fake::chartDirs.Add("/x");
    jc().requestRescan(); // the first call
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), (std::vector<std::string>{"/x"}));

    const std::string dir = (root_ / "charts").string();
    jobWritingTo("20261122-100100", dir);
    EXPECT_EQ(ocpn_fake::updates.size(), 1u) << "held: within 30 s of the first call";
    EXPECT_EQ(savedDirs(), (std::vector<std::string>{dir + "^"})) << "saved although the call is held";
    jc().requestRescan({"/n/"});
    jc().requestRescan({"/n", dir + "/"});
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 30000) << "one timer, not re-armed by the later requests";

    clock_.advance(30000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_EQ(dirs(1), (std::vector<std::string>{"/x", dir, "/n/"}));
    EXPECT_FALSE(ocpn_fake::updates[1].force);
    EXPECT_FALSE(ocpn_fake::updates[1].progress);

    // nothing is remembered after the call
    clock_.advance(31000);
    jc().requestRescan();
    ASSERT_EQ(ocpn_fake::updates.size(), 3u);
    EXPECT_EQ(dirs(2), (std::vector<std::string>{"/x"}));
}

// The wait timer fires before the 30 s are over: no call, the timer is armed again for the rest.
TEST_F(RescanTest, P0277TheTimerFiringEarlyMakesNoCallAndWaitsForTheRest) {
    jc().requestRescan();
    clock_.advance(1000);
    jc().requestRescan();
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    clock_.advance(9000);
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 20000);
    clock_.advance(20000);
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
    fireRescanTimer(); // nothing pending any more
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_FALSE(jc().rescanTimer_.IsRunning());
}

// Options shown: an end of job makes no call until the dialog is hidden; held is logged once; the poll is 2
// s.
TEST_F(RescanTest, P0277AJobEndWhileOptionsIsShownCallsNothingUntilItIsHidden) {
    OptionsDialog options(canvas_, true);
    ASSERT_TRUE(options.dlg.IsShown());
    const std::string dir = (root_ / "charts").string();
    LogCollector log;
    jobWritingTo("20261122-100200", dir);
    EXPECT_TRUE(ocpn_fake::updates.empty());
    EXPECT_EQ(count(log, "chart list update held (Options open)"), 1);
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 2000);
    EXPECT_EQ(savedDirs(), (std::vector<std::string>{dir + "^"}));

    jc().requestRescan(); // a second request in the same hold
    EXPECT_EQ(count(log, "chart list update held (Options open)"), 1) << "logged once per hold";
    EXPECT_EQ(count(log, "chart list update merged"), 0);
    clock_.advance(60000); // however long the dialog stays
    fireRescanTimer();
    EXPECT_TRUE(ocpn_fake::updates.empty());
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 2000);

    options.hide();
    fireRescanTimer(); // first seen hidden: the 30 s gap starts
    EXPECT_TRUE(ocpn_fake::updates.empty());
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 30000);
    clock_.advance(30000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), (std::vector<std::string>{dir}));
    EXPECT_FALSE(jc().rescanTimer_.IsRunning());

    // the next hold logs again
    options.dlg.Show(true);
    clock_.advance(31000);
    jc().requestRescan();
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(count(log, "chart list update held (Options open)"), 2);
}

// A dialog OpenCPN keeps while hidden does not hold the update.
TEST_F(RescanTest, P0277AHiddenOptionsDialogDoesNotHoldTheUpdate) {
    OptionsDialog options(canvas_, false);
    ASSERT_FALSE(options.dlg.IsShown());
    jc().requestRescan();
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
}

// After a hold the 30 s gap starts when the dialog is first seen hidden: a call 5 s ago, Options opens and
// closes, the call comes 30 s after the dialog was seen hidden.
TEST_F(RescanTest, P0277TheGapStartsWhenTheDialogIsFirstSeenHidden) {
    jc().requestRescan();
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    clock_.advance(5000);
    OptionsDialog options(canvas_, true);
    jc().requestRescan();
    options.hide();
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 30000);
    clock_.advance(29000);
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    clock_.advance(1000);
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
}

// A pending update is not called while the plugin closes; the next start makes it once.
TEST_F(RescanTest, P0277AnUpdateWaitingAtShutdownIsLeftForTheNextStart) {
    ocpn_fake::chartDirs.Add("/x");
    jc().requestRescan();
    clock_.advance(1000);
    jc().requestRescan({"/n"});
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    ASSERT_FALSE(store_->rescanPending());
    {
        LogCollector log;
        jc_.reset();
        EXPECT_EQ(count(log, "chart list update left for the next start"), 1);
    }
    EXPECT_EQ(ocpn_fake::updates.size(), 1u) << "no call while closing";
    EXPECT_TRUE(store_->rescanPending());

    clock_.advance(500);
    jc().cleanupStaleAtStart();
    EXPECT_FALSE(store_->rescanPending());
    ASSERT_TRUE(jc().staleTimer_.IsRunning());
    EXPECT_EQ(jc().staleTimer_.GetInterval(), 120000);
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    wxTimerEvent ev(jc().staleTimer_);
    jc().onStaleTimer(ev);
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_EQ(dirs(1), (std::vector<std::string>{"/x"}));
    jc().onStaleTimer(ev); // once
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
}

// An update left at the last shutdown and a shutdown before the 120 s tick: the flag stays set.
TEST_F(RescanTest, P0277AnUpdateLeftAtShutdownSurvivesAShutdownBeforeTheStaleTick) {
    store_->setRescanPending(true);
    jc().cleanupStaleAtStart();
    EXPECT_FALSE(store_->rescanPending());
    jc_.reset();
    EXPECT_TRUE(store_->rescanPending());
    EXPECT_TRUE(ocpn_fake::updates.empty());
}

// Nothing pending at shutdown: no flag, nothing at the next start.
TEST_F(RescanTest, P0277NothingPendingAtShutdownLeavesNoFlag) {
    jc().requestRescan();
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    jc_.reset();
    EXPECT_FALSE(store_->rescanPending());
    jc().cleanupStaleAtStart();
    EXPECT_FALSE(jc().staleTimer_.IsRunning());
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
}

// OpenCPN 5.10 / 5.12: the call is synchronous, every request calls at once; the dialog still holds it.
TEST_F(RescanTest, P0277OnTenAndTwelveEveryRequestCallsAtOnceButNotWhileOptionsIsShown) {
    staleDropAllowed() = true;
    jc().requestRescan();
    jc().requestRescan();
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_FALSE(jc().rescanTimer_.IsRunning());
    OptionsDialog options(canvas_, true);
    jc().requestRescan();
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
    options.hide();
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 3u);
}

// ---- OpenCPN 5.10 / 5.12 do not save the chart list in a session that started without its file
class UnsavedListTest : public RescanTest {
protected:
    void SetUp() override {
        RescanTest::SetUp();
        if (IsSkipped())
            return;
        staleDropAllowed() = true;
        ocpn_fake::onUpdate = nullptr;
        chartListStat() = [this](const std::string& p) {
            asked_.push_back(p);
            return statFile(p);
        };
        fs::create_directories(listFile().parent_path());
    }
    void TearDown() override {
        chartListStat() = statFile;
        ocpn_fake::onUpdate = nullptr;
        RescanTest::TearDown();
    }
    fs::path listFile() const { return cg::chartListFileName(store_->privateDataDir()); }
    // OpenCPN saves its list: the file grows, so the state differs also within one second.
    void save() {
        list_ += 'x';
        spit(listFile().string(), list_);
    }
    void saving(bool on) {
        if (on)
            ocpn_fake::onUpdate = [this] { save(); };
        else
            ocpn_fake::onUpdate = nullptr;
    }
    static constexpr const char* kNotSaved =
        "chart list not saved by OpenCPN; updated again at the next start";
    std::string list_;
    std::vector<std::string> asked_;
};

TEST_F(UnsavedListTest, P0384AnUntouchedOrMissingFileAsksTheNextStartAndLogsOnce) {
    LogCollector log;
    jc().requestRescan(); // no file before and after
    EXPECT_TRUE(store_->rescanPending());
    EXPECT_EQ(asked_, (std::vector<std::string>{listFile().string(), listFile().string()}));
    save(); // the file OpenCPN wrote at its start, never again in this session
    store_->setRescanPending(false);
    jc().requestRescan();
    EXPECT_FALSE(store_->rescanPending()) << "written once per session";
    EXPECT_EQ(count(log, kNotSaved), 1);
}

TEST_F(UnsavedListTest, P0384ASavedUpdateSetsNoFlagAndClearsTheOneOfAnEarlierUnsavedUpdate) {
    LogCollector log;
    saving(true);
    jc().requestRescan(); // the file is made by the call
    EXPECT_FALSE(store_->rescanPending());
    jc().requestRescan(); // and rewritten
    EXPECT_FALSE(store_->rescanPending());
    EXPECT_EQ(count(log, kNotSaved), 0);
    saving(false);
    jc().requestRescan();
    ASSERT_TRUE(store_->rescanPending());
    saving(true);
    jc().requestRescan();
    EXPECT_FALSE(store_->rescanPending());
    saving(false);
    jc().requestRescan();
    EXPECT_TRUE(store_->rescanPending());
    EXPECT_EQ(count(log, kNotSaved), 1) << "once per session, also after a saved one";
}

TEST_F(UnsavedListTest, P0384ASavedUpdateLeavesAnUpdateWaitingAtShutdownForTheNextStart) {
    saving(true);
    store_->setRescanPending(true); // not set by the unsaved-list rule
    jc().requestRescan();
    EXPECT_TRUE(store_->rescanPending());
    store_->setRescanPending(false);
    OptionsDialog options(canvas_, true);
    jc().requestRescan(); // held
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    jc_.reset();
    EXPECT_TRUE(store_->rescanPending());
}

TEST_F(UnsavedListTest, P0384BothUpdatesOfAHeldFileReleaseAreChecked) {
    const fs::path dir = root_ / "charts";
    fs::create_directories(dir);
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(dir.string()));
    const std::vector<cg::StaleFile> old{{(dir / "old.mbtiles").string(), -1, 0}};
    int call = 0, savedCall = 0;
    ocpn_fake::onUpdate = [&] {
        if (++call == savedCall)
            save();
    };
    const auto release = [&](int saved) {
        spit(old[0].path, "old");
        call = 0;
        savedCall = saved;
        asked_.clear();
        EXPECT_TRUE(jc().dropStale(old).empty());
        EXPECT_EQ(call, 2);
        EXPECT_EQ(asked_.size(), 4u);
    };
    release(1); // the second is not saved
    EXPECT_TRUE(store_->rescanPending());
    release(2); // the second is saved and holds everything
    EXPECT_FALSE(store_->rescanPending());
}

TEST_F(UnsavedListTest, P0384OnFivePointFourteenOrAnUnknownVersionTheFileIsNotAskedAndTheFlagStays) {
    staleDropAllowed() = false;
    jc().requestRescan();
    EXPECT_FALSE(store_->rescanPending());
    store_->setRescanPending(true);
    saving(true);
    clock_.advance(30000);
    jc().requestRescan();
    EXPECT_TRUE(store_->rescanPending());
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_TRUE(asked_.empty());
}

TEST_F(UnsavedListTest, P0384TheNextStartMakesOneUpdateAtTheTickAndClearsTheFlag) {
    ocpn_fake::chartDirs.Add("/x");
    jc().requestRescan();
    jc_.reset();
    ASSERT_TRUE(store_->rescanPending());
    saving(true); // the new session has the file and its name
    jc().cleanupStaleAtStart();
    EXPECT_FALSE(store_->rescanPending());
    ASSERT_TRUE(jc().staleTimer_.IsRunning());
    EXPECT_EQ(jc().staleTimer_.GetInterval(), 120000);
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    wxTimerEvent ev(jc().staleTimer_);
    jc().onStaleTimer(ev);
    jc().onStaleTimer(ev);
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_FALSE(store_->rescanPending());
    jc().staleTimer_.Stop();
}

// OpenCPN 5.10 / 5.12 take their folders from the chart list file, which lacks a folder an unsaved update
// added: the start's update names the folders of the plugin's charts.
TEST_F(UnsavedListTest, P0384TheNextStartPassesTheFoldersOfThePluginsChartsTheListLacks) {
    const fs::path dir = root_ / "charts", gone = root_ / "gone";
    fs::create_directories(dir);
    auto r = makeRecord("20261227-100000");
    r.files = {(dir / "a.mbtiles").string(), (dir / "b.mbtiles").string()};
    r.state = cg::ChartState::Complete;
    spit(r.files[0], "a");
    spit(r.files[1], "b");
    store_->saveChart(r);
    auto lost = makeRecord("20261227-100001");
    lost.files = {(gone / "c.mbtiles").string()}; // no file on the disk: its folder is not added
    store_->saveChart(lost);
    ocpn_fake::chartDirs.Add("/x"); // what the chart list file holds
    saving(true);
    store_->setRescanPending(true);
    jc().cleanupStaleAtStart();
    wxTimerEvent ev(jc().staleTimer_);
    jc().onStaleTimer(ev);
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), (std::vector<std::string>{"/x", dir.string()}));
    EXPECT_EQ(savedDirs(), (std::vector<std::string>{dir.string() + "^"}));
    jc().staleTimer_.Stop();
}

TEST_F(UnsavedListTest, P0384AnUnsavedStartUpdateAsksForNoFurtherStart) {
    LogCollector log;
    store_->setRescanPending(true);
    jc().cleanupStaleAtStart();
    wxTimerEvent ev(jc().staleTimer_);
    jc().onStaleTimer(ev);
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_FALSE(store_->rescanPending());
    EXPECT_EQ(count(log, kNotSaved), 0);
    jc().requestRescan(); // a later download of the session does ask
    EXPECT_TRUE(store_->rescanPending());
    EXPECT_EQ(count(log, kNotSaved), 1);
    jc().staleTimer_.Stop();
}

TEST_F(UnsavedListTest, P0384AHeldStartUpdateAsksForNoFurtherStartUnlessAnotherRequestJoinsIt) {
    for (const bool joined : {false, true}) {
        SCOPED_TRACE(joined);
        jc_.reset();
        ocpn_fake::updates.clear();
        store_->setRescanPending(true);
        jc().cleanupStaleAtStart();
        {
            OptionsDialog options(canvas_, true);
            wxTimerEvent ev(jc().staleTimer_);
            jc().onStaleTimer(ev);
            if (joined)
                jc().requestRescan();
        }
        ASSERT_TRUE(ocpn_fake::updates.empty());
        fireRescanTimer();
        ASSERT_EQ(ocpn_fake::updates.size(), 1u);
        EXPECT_EQ(store_->rescanPending(), joined);
        jc().staleTimer_.Stop();
    }
}

// ---- the chart list is called only when OpenCPN is idle: not inside a yield, not while a progress dialog
// is shown, not inside the plugin's own call; a request made then is not lost.
// Runs `fn` from inside a real yield of the test's active loop (wx runs timers and pending events there).
static void runInYield(const std::function<void()>& fn) {
    wxTheApp->CallAfter([fn] {
        const wxEventLoopBase* l = wxEventLoopBase::GetActive();
        EXPECT_TRUE(l && l->IsYielding()) << "the handler must run inside the yield";
        fn();
    });
    ASSERT_TRUE(wxEventLoopBase::GetActive() != nullptr);
    wxEventLoopBase::GetActive()->Yield();
}

// While the active loop is yielding a request makes no call; the poll after the yield makes it (5.10 mode:
// the gap does not hide the call).
TEST_F(RescanTest, P0296ARequestInsideAYieldMakesNoCallAndTheNextPollDoesAfterIt) {
    staleDropAllowed() = true;
    LogCollector log;
    std::size_t during = 99;
    runInYield([&] {
        jc().requestRescan({"/n"});
        during = ocpn_fake::updates.size();
        jc().requestRescan({"/m"}); // same hold
    });
    EXPECT_EQ(during, 0u);
    EXPECT_TRUE(ocpn_fake::updates.empty());
    EXPECT_EQ(count(log, "chart list update held (OpenCPN busy)"), 1) << "logged once per hold";
    EXPECT_EQ(count(log, "chart list update held (Options open)"), 0);
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 2000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), (std::vector<std::string>{"/n", "/m"}));
    EXPECT_FALSE(jc().rescanTimer_.IsRunning());
}

// A poll that fires inside a yield is held again, and a loop that is not yielding is no hold.
TEST_F(RescanTest, P0296ThePollInsideAYieldWaitsAgain) {
    staleDropAllowed() = true;
    jc().requestRescan(); // no hold: at once
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    runInYield([&] {
        jc().requestRescan();
        fireRescanTimer();
        EXPECT_EQ(ocpn_fake::updates.size(), 1u);
        EXPECT_TRUE(jc().rescanTimer_.IsRunning());
        EXPECT_EQ(jc().rescanTimer_.GetInterval(), 2000);
    });
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
}

// A shown progress dialog holds; hidden (or destroyed) it does not. On 5.14 the 30 s gap starts when the
// hold is first seen ended.
TEST_F(RescanTest, P0296AShownProgressDialogHoldsTheUpdateUntilItIsHidden) {
    LogCollector log;
    auto* dlg = new wxGenericProgressDialog("Update", "Updating charts", 100, canvas_);
    ASSERT_TRUE(dlg->IsShown());
    jc().requestRescan({"/n"});
    EXPECT_TRUE(ocpn_fake::updates.empty());
    EXPECT_EQ(count(log, "chart list update held (OpenCPN busy)"), 1);
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 2000);
    clock_.advance(60000);
    fireRescanTimer();
    EXPECT_TRUE(ocpn_fake::updates.empty());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 2000);

    dlg->Hide();
    fireRescanTimer(); // first seen ended: the gap starts
    EXPECT_TRUE(ocpn_fake::updates.empty());
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 30000);
    clock_.advance(30000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), (std::vector<std::string>{"/n"}));
    dlg->Destroy();
}

// 5.10 mode: a destroyed dialog ends the hold at the next poll with no gap.
TEST_F(RescanTest, P0296ADestroyedProgressDialogEndsTheHoldAtTheNextPoll) {
    staleDropAllowed() = true;
    auto* dlg = new wxGenericProgressDialog("Update", "Updating charts", 100, canvas_);
    jc().requestRescan();
    EXPECT_TRUE(ocpn_fake::updates.empty());
    dlg->Destroy(); // deferred: the dialog stays shown until the idle pass deletes it
    // Run the deletion here instead of waiting for an idle pass: on a slow emulated machine the idle
    // pass can come later than any fixed wait.
    wxTheApp->ProcessIdle();
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
}

// A request made inside the plugin's own call makes no nested call (5.14 mode) and is made after the gap,
// with the folders of that request.
TEST_F(RescanTest, P0296ARequestInsideTheOwnCallIsNotLostOnFiveFourteen) {
    LogCollector log;
    std::size_t before = 99, after = 99;
    bool once = true; // the hook must not reset itself: that destroys the running lambda
    ocpn_fake::onUpdate = [&] {
        if (!std::exchange(once, false))
            return;
        before = ocpn_fake::updates.size();
        jc().requestRescan({"/n"});
        after = ocpn_fake::updates.size();
    };
    jc().requestRescan({"/a"});
    ocpn_fake::onUpdate = nullptr;
    EXPECT_EQ(before, 0u);
    EXPECT_EQ(after, before) << "no nested call";
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(dirs(0), (std::vector<std::string>{"/a"}));
    EXPECT_EQ(count(log, "chart list update held (OpenCPN busy)"), 1);
    ASSERT_TRUE(jc().rescanTimer_.IsRunning()) << "the nested request stays armed after the call";
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 1u) << "within the 30 s gap";
    clock_.advance(30000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_EQ(dirs(1), (std::vector<std::string>{"/n"})) << "the folders of the nested request";
    EXPECT_FALSE(jc().rescanTimer_.IsRunning());
}

// 5.10 mode: the request made inside the call is made at the next poll.
TEST_F(RescanTest, P0296ARequestInsideTheOwnCallIsMadeAtTheNextPollOnFiveTen) {
    staleDropAllowed() = true;
    bool once = true;
    ocpn_fake::onUpdate = [&] {
        if (!std::exchange(once, false))
            return;
        jc().requestRescan({"/n"});
    };
    jc().requestRescan({"/a"});
    ocpn_fake::onUpdate = nullptr;
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    ASSERT_TRUE(jc().rescanTimer_.IsRunning());
    EXPECT_EQ(jc().rescanTimer_.GetInterval(), 2000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_EQ(dirs(1), (std::vector<std::string>{"/n"})) << "the folders of the nested request";
}

// The own-call flag is reset when the call throws: the next request is not held.
TEST_F(RescanTest, P0296AThrowingCallDoesNotLeaveTheOwnCallFlagSet) {
    staleDropAllowed() = true;
    bool once = true;
    ocpn_fake::onUpdate = [&once] {
        if (!std::exchange(once, false))
            return;
        throw std::runtime_error("boom");
    };
    jc().requestRescan();
    ocpn_fake::onUpdate = nullptr;
    jc().requestRescan();
    EXPECT_EQ(ocpn_fake::updates.size(), 1u) << "the first call threw before it was recorded";
}

// Options still holds with its own line, logged once per hold; the busy line is another one.
TEST_F(RescanTest, P0296TheTwoHoldLinesAreLoggedOncePerHold) {
    LogCollector log;
    {
        OptionsDialog options(canvas_, true);
        jc().requestRescan();
        jc().requestRescan();
        EXPECT_EQ(count(log, "chart list update held (Options open)"), 1);
        EXPECT_EQ(count(log, "chart list update held (OpenCPN busy)"), 0);
        options.hide();
        fireRescanTimer();
        clock_.advance(30000);
        fireRescanTimer();
        ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    }
    clock_.advance(31000);
    runInYield([&] {
        jc().requestRescan();
        jc().requestRescan();
    });
    EXPECT_EQ(count(log, "chart list update held (OpenCPN busy)"), 1);
    EXPECT_EQ(count(log, "chart list update held (Options open)"), 1);
    fireRescanTimer(); // first seen ended: the gap starts
    clock_.advance(30000);
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
    clock_.advance(31000);
    runInYield([&] { jc().requestRescan(); });
    EXPECT_EQ(count(log, "chart list update held (OpenCPN busy)"), 2) << "the next hold logs again";
}

// Windows weather file OpenCPN 5.10-5.13 still lists: the drop from the chart list waits for an idle OpenCPN.
class HoldStaleTest : public SwapTest {
protected:
    void SetUp() override {
        SwapTest::SetUp();
        staleDropAllowed() = true;
        held_ = weatherChart("20261123-100000", "H.mbtiles");
        spit(planned("H (2).mbtiles"), "stale");
        held_.stale = staleOf({planned("H (2).mbtiles")});
        store_->saveChart(held_);
        ocpn_fake::chartDirs.Add(wxString::FromUTF8(folder().string()));
        fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::remove);
        holdWhileListed({folder()});
        jc().cleanupStaleAtStart(); // the file is held: it stays, the retry is armed
        jc().staleTimer_.Stop();
    }
    void TearDown() override {
        ocpn_fake::optionsDialog = nullptr;
        SwapTest::TearDown();
    }
    void tick() {
        wxTimerEvent ev(jc().staleTimer_);
        jc().onStaleTimer(ev);
    }
    // The tick is held: no chart list call, the path stays in the record, the retry is armed at 2 s.
    void expectHeld() {
        EXPECT_EQ(stalePaths(chart(held_.id)), stalePaths(held_));
        EXPECT_TRUE(fs::exists(planned("H (2).mbtiles")));
        ASSERT_TRUE(jc().staleTimer_.IsRunning());
        EXPECT_EQ(jc().staleTimer_.GetInterval(), 2000);
        EXPECT_TRUE(ocpn_fake::updates.empty());
        jc().staleTimer_.Stop();
    }
    void expectDropped() {
        ASSERT_EQ(ocpn_fake::updates.size(), 2u);
        EXPECT_FALSE(fs::exists(planned("H (2).mbtiles")));
        EXPECT_TRUE(chart(held_.id).stale.empty());
    }
    cg::ChartRecord held_;
};

TEST_F(HoldStaleTest, P0296TheDropWaitsWhileOptionsIsShownAndTheRetryMakesIt) {
    wxDialog options(canvas_, wxID_ANY, "Options");
    options.Show(true);
    ocpn_fake::optionsDialog = &options;
    tick();
    expectHeld();
    options.Hide();
    tick();
    expectDropped();
}

TEST_F(HoldStaleTest, P0296TheDropWaitsInsideAYieldAndTheRetryMakesIt) {
    runInYield([&] {
        tick();
        expectHeld();
    });
    tick();
    expectDropped();
}

// A chart-list request made from inside the plugin's own release is held as busy.
TEST_F(HoldStaleTest, P0296ARequestFromInsideTheReleaseIsHeldAsBusy) {
    LogCollector log;
    const auto hold = ocpn_fake::onUpdate;
    bool once = true;
    ocpn_fake::onUpdate = [&] {
        hold();
        if (std::exchange(once, false))
            jc().requestRescan();
    };
    tick();
    expectDropped();
    EXPECT_EQ(std::count(log.messages.begin(), log.messages.end(),
                         "ChartGrabber: chart list update held (OpenCPN busy)"),
              1);
}

TEST_F(HoldStaleTest, P0296TheDropWaitsWhileAProgressDialogIsShownAndTheRetryMakesIt) {
    auto* dlg = new wxGenericProgressDialog("Update", "Updating charts", 100, canvas_);
    tick();
    expectHeld();
    dlg->Hide();
    tick();
    expectDropped();
    dlg->Destroy();
}

// A job that ends while Options is shown: the drop is held and the 120 s retry is armed.
TEST_F(HoldStaleTest, P0296AJobEndingInAHoldKeepsTheStalePathAndArmsTheRetry) {
    makeWritable();
    fs::remove(planned("H (2).mbtiles"));
    ocpn_fake::onUpdate = nullptr;
    auto r = weatherChart("20261123-100100", "W.mbtiles");
    picture(r.id, 1, true);
    wxDialog options(canvas_, wxID_ANY, "Options");
    options.Show(true);
    ocpn_fake::optionsDialog = &options;
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_TRUE(ocpn_fake::updates.empty());
    EXPECT_EQ(stalePaths(chart(r.id)), (std::vector<std::string>{planned("W.mbtiles")}));
    ASSERT_TRUE(jc().staleTimer_.IsRunning());
    EXPECT_EQ(jc().staleTimer_.GetInterval(), 120000);
}

// An exception that leaves the removal is logged by the stale tick's guard, does not leave the tick, and
// leaves no chart-list call held as busy: the next request calls OpenCPN at once.
TEST_F(HoldStaleTest, P0298AThrowFromTheRemovalIsLoggedAndDoesNotHoldLaterChartListCalls) {
    const auto plain = fileRemover();
    fileRemover() = [plain](const std::string& p) {
        if (ocpn_fake::updates.empty()) // the tick's own sweep: the file is still held
            return plain(p);
        throw std::runtime_error("remove failed");
    };
    LogCollector log;
    tick();
    fileRemover() = plain;
    EXPECT_EQ(
        std::count(log.messages.begin(), log.messages.end(), "ChartGrabber: stale timer: remove failed"), 1);
    EXPECT_EQ(stalePaths(chart(held_.id)), stalePaths(held_)) << "the record was not changed";
    EXPECT_EQ(ocpn_fake::updates.size(), 2u) << "the list was restored";
    EXPECT_FALSE(jc().calling_);

    ocpn_fake::onUpdate = nullptr;
    ocpn_fake::updates.clear();
    jc().requestRescan();
    EXPECT_EQ(ocpn_fake::updates.size(), 1u) << "not held: no call of ours is running";
}

// The rescan timer's own guard: a failure of the throttle clock (outside the chart list call, which has its
// own guard) is logged and does not leave the handler.
TEST_F(HoldStaleTest, P0298AThrowInTheRescanTimerIsLoggedAndNotRethrown) {
    const auto fake = rescanClockMs();
    struct Restore {
        std::function<std::int64_t()> clock;
        ~Restore() { rescanClockMs() = clock; }
    } restore{fake};
    rescanClockMs() = []() -> std::int64_t { throw std::runtime_error("clock failed"); };
    LogCollector log;
    EXPECT_NO_THROW(fireRescanTimer());
    EXPECT_EQ(
        std::count(log.messages.begin(), log.messages.end(), "ChartGrabber: rescan timer: clock failed"), 1);
    EXPECT_TRUE(ocpn_fake::updates.empty());
}

// ---- a chart folder OpenCPN already lists under another name is not added again: real folders and links
// under the test's temporary folder; a counting probe stands for the identity lookup.
class SameFolderTest : public RescanTest {
protected:
    void SetUp() override {
        RescanTest::SetUp();
        real_ = root_ / "ch a'rts \xd0\x9a";
        other_ = root_ / "other";
        third_ = root_ / "third";
        for (const fs::path& d : {real_, other_, third_, real_ / "sub", root_ / "realb"})
            fs::create_directories(d);
        link_ = root_ / "link";
        fs::create_directory_symlink(real_, link_);
        asked_.clear();
        folderIdProbe() = [this](const std::string& p) {
            asked_.push_back(p);
            const auto fake = fakeIds_.find(p);
            return fake == fakeIds_.end() ? cg::folderId(p) : fake->second;
        };
    }
    void TearDown() override {
        folderIdProbe() = cg::folderId;
        RescanTest::TearDown();
    }
    // OpenCPN's config list and its in-memory list hold `listed`.
    void list(const std::vector<fs::path>& listed) {
        config_->DeleteGroup("/ChartDirectories");
        int i = 1;
        ocpn_fake::chartDirs.Clear();
        for (const fs::path& d : listed) {
            config_->Write(wxString::Format("/ChartDirectories/ChartDir%d", i++),
                           wxString::FromUTF8(d.string()) + "^");
            ocpn_fake::chartDirs.Add(wxString::FromUTF8(d.string()));
        }
    }
    // One request for the folders, after the throttle gap, so it calls OpenCPN at once.
    void request(const std::vector<fs::path>& written) {
        clock_.advance(31000);
        std::vector<std::string> v;
        for (const fs::path& d : written)
            v.push_back(d.string());
        const std::size_t before = ocpn_fake::updates.size();
        asked_.clear();
        jc().requestRescan(v);
        ASSERT_EQ(ocpn_fake::updates.size(), before + 1);
    }
    static std::vector<std::string> texts(const std::vector<fs::path>& v, const char* suffix = "") {
        std::vector<std::string> out;
        for (const fs::path& d : v)
            out.push_back(d.string() + suffix);
        return out;
    }
    std::vector<std::string> lastUpdate() const { return dirs(ocpn_fake::updates.size() - 1); }

    fs::path real_, other_, third_, link_;
    std::vector<std::string> asked_;
    std::map<std::string, std::optional<cg::FolderId>> fakeIds_; // overrides the real identity
};

// A link to a listed folder, the listed link, and the folder with a trailing '/': no config entry, no new
// list entry, no "saved" line.
TEST_F(SameFolderTest, P0306AFolderListedUnderAnotherNameIsNotAddedAgain) {
    struct Row {
        const char* name;
        fs::path listed, written;
    };
    const std::vector<Row> rows = {
        {"a link to the listed folder", real_, link_},
        {"the real folder of a listed link", link_, real_},
        {"the listed folder with a trailing slash", real_, fs::path(real_.string() + "/")},
        {"a name with '..'", real_, other_ / ".." / real_.filename()},
    };
    for (const Row& row : rows) {
        SCOPED_TRACE(row.name);
        list({row.listed});
        LogCollector log;
        request({row.written});
        EXPECT_EQ(savedDirs(), (std::vector<std::string>{row.listed.string() + "^"}));
        EXPECT_EQ(lastUpdate(), (std::vector<std::string>{row.listed.string()}));
        EXPECT_EQ(count(log, "chart folder saved in the OpenCPN config"), 0);
    }
}

// OpenCPN has not loaded its list yet: the update gets the listed name, once.
TEST_F(SameFolderTest, P0306WithAnEmptyInMemoryListTheUpdateGetsTheListedNameOnce) {
    list({real_});
    ocpn_fake::chartDirs.Clear();
    request({link_, real_});
    EXPECT_EQ(savedDirs(), (std::vector<std::string>{real_.string() + "^"}));
    EXPECT_EQ(lastUpdate(), (std::vector<std::string>{real_.string()}));
}

// A folder inside a listed folder and a folder that only starts with its name are other folders; a listed
// child does not hide its parent.
TEST_F(SameFolderTest, P0306ASubFolderASiblingAndAParentAreAddedAsToday) {
    list({real_});
    request({real_ / "sub"});
    EXPECT_EQ(savedDirs(), (std::vector<std::string>{real_.string() + "^", (real_ / "sub").string() + "^"}));
    EXPECT_EQ(lastUpdate(), (std::vector<std::string>{real_.string(), (real_ / "sub").string()}));

    list({real_});
    request({root_ / "realb"});
    EXPECT_EQ(savedDirs(),
              (std::vector<std::string>{real_.string() + "^", (root_ / "realb").string() + "^"}));

    list({real_ / "sub"});
    request({real_});
    EXPECT_EQ(savedDirs(), (std::vector<std::string>{(real_ / "sub").string() + "^", real_.string() + "^"}));
    EXPECT_EQ(lastUpdate(), (std::vector<std::string>{(real_ / "sub").string(), real_.string()}));
}

// The user's own duplicates reach the update as listed, in order; nothing is removed or rewritten.
TEST_F(SameFolderTest, P0306AListedDuplicatePairIsPassedOnUnchangedInOrder) {
    list({link_, other_, real_});
    request({real_});
    EXPECT_EQ(lastUpdate(), texts({link_, other_, real_}));
    EXPECT_EQ(savedDirs(), texts({link_, other_, real_}, "^"));
    request({third_});
    EXPECT_EQ(lastUpdate(), texts({link_, other_, real_, third_}));
    EXPECT_EQ(savedDirs(), texts({link_, other_, real_, third_}, "^"));
}

// A listed folder that is missing, a file, or without identity: the compare is by text, the new folder is
// added, and nothing but the usual two lines is logged.
TEST_F(SameFolderTest, P0306AListedFolderThatIsMissingAFileOrUnknownIsComparedByTextOnly) {
    const fs::path file = root_ / "afile";
    std::ofstream(file) << "x";
    list({root_ / "missing", file, other_});
    fakeIds_[other_.string()] = std::nullopt; // the file system reports no index
    LogCollector log;
    request({third_});
    EXPECT_EQ(savedDirs(), texts({root_ / "missing", file, other_, third_}, "^"));
    EXPECT_EQ(log.messages,
              (std::vector<std::string>{"ChartGrabber: chart folder saved in the OpenCPN config",
                                        "ChartGrabber: chart list updated (4 folders)"}));
    EXPECT_EQ(asked_, (std::vector<std::string>{third_.string(), (root_ / "missing").string(), file.string(),
                                                other_.string()}));
}

TEST_F(SameFolderTest, P0306AWrittenFolderWithoutIdentityAsksNoListedFolderAndIsAdded) {
    list({real_});
    fakeIds_[third_.string()] = std::nullopt;
    request({third_});
    EXPECT_EQ(savedDirs(), texts({real_, third_}, "^"));
    EXPECT_EQ(asked_, (std::vector<std::string>{third_.string()}));
}

TEST_F(SameFolderTest, P0306ATextMatchMakesNoFileSystemCall) {
    list({real_, other_});
    request({fs::path(real_.string() + "/"), other_ / "."});
    EXPECT_TRUE(asked_.empty());
}

// Without a text match the written folder is asked once and every listed folder at most once.
TEST_F(SameFolderTest, P0306ANewFolderIsAskedOnceAndEachListedFolderOnce) {
    list({real_, other_});
    request({third_});
    EXPECT_EQ(asked_, (std::vector<std::string>{third_.string(), real_.string(), other_.string()}));
    ocpn_fake::chartDirs = ocpn_fake::updates.back().dirs; // OpenCPN keeps the folders it was given
    request({third_});                                     // now listed by text, in both lists
    EXPECT_TRUE(asked_.empty());
}

// A second request for a folder known under another name asks the folder and the one entry; when the link
// points elsewhere by then, the whole list is asked again and the new listed folder is found.
TEST_F(SameFolderTest, P0306AFolderKnownUnderAnotherNameAsksOnlyTheTwoUntilItChanges) {
    list({other_, third_, real_});
    request({link_});
    EXPECT_EQ(asked_,
              (std::vector<std::string>{link_.string(), other_.string(), third_.string(), real_.string()}));
    request({link_});
    EXPECT_EQ(asked_, (std::vector<std::string>{link_.string(), real_.string()}));
    EXPECT_EQ(savedDirs(), texts({other_, third_, real_}, "^"));

    fs::remove(link_);
    fs::create_directory_symlink(third_, link_);
    request({link_});
    EXPECT_EQ(asked_,
              (std::vector<std::string>{link_.string(), real_.string(), other_.string(), third_.string()}));
    EXPECT_EQ(savedDirs(), texts({other_, third_, real_}, "^"));
    request({link_});
    EXPECT_EQ(asked_, (std::vector<std::string>{link_.string(), third_.string()}));
}

// Two folders of one job that are one directory give one entry; a folder that waits for the held update
// is not queued under another name.
TEST_F(SameFolderTest, P0306TwoNamesOfOneFolderInOneRequestAreOneEntry) {
    list({});
    request({real_, link_});
    EXPECT_EQ(savedDirs(), texts({real_}, "^"));
    EXPECT_EQ(lastUpdate(), texts({real_}));
}

TEST_F(SameFolderTest, P0306AFolderWaitingForTheHeldUpdateIsNotQueuedUnderAnotherName) {
    list({});
    request({other_}); // the call at once; the next request is held
    clock_.advance(1000);
    jc().requestRescan({real_.string()});
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(jc().rescanDirs_, (std::vector<std::string>{real_.string()}));
    config_->DeleteGroup("/ChartDirectories"); // OpenCPN rewrote its list in between
    jc().requestRescan({link_.string()});
    EXPECT_EQ(jc().rescanDirs_, (std::vector<std::string>{real_.string()}));
    clock_.advance(30000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_EQ(dirs(1), (std::vector<std::string>{real_.string()}));
}

// A request made while the plugin's own update runs and OpenCPN's list is empty: no second config entry.
TEST_F(SameFolderTest, P0306ARequestDuringTheOwnUpdateWithAnEmptyListWritesNoSecondEntry) {
    list({real_});
    ocpn_fake::onUpdate = [&] {
        ocpn_fake::chartDirs.Clear(); // half filled while OpenCPN rebuilds it
        jc().requestRescan({link_.string(), fs::path(real_.string() + "/").string()});
    };
    LogCollector log;
    clock_.advance(31000);
    jc().requestRescan();
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_EQ(savedDirs(), texts({real_}, "^"));
    EXPECT_EQ(count(log, "chart folder saved in the OpenCPN config"), 0);
    ocpn_fake::onUpdate = nullptr;
    EXPECT_EQ(jc().rescanDirs_, (std::vector<std::string>{real_.string()})); // the held request waits
    fireRescanTimer(); // the hold is seen as over: the gap starts now
    clock_.advance(31000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_EQ(dirs(1), (std::vector<std::string>{real_.string()}));
}

// A new folder that waits for the held update: a further request for it makes no file-system call.
TEST_F(SameFolderTest, P0306AFolderWaitingInTheQueueIsNotAskedAgain) {
    list({other_, real_});
    request({other_}); // the call at once; the next request is held
    clock_.advance(1000);
    asked_.clear();
    jc().requestRescan({third_.string()});
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_FALSE(asked_.empty());
    EXPECT_EQ(jc().rescanDirs_, (std::vector<std::string>{third_.string()}));
    asked_.clear();
    jc().requestRescan({third_.string()});
    EXPECT_TRUE(asked_.empty());
    EXPECT_EQ(jc().rescanDirs_, (std::vector<std::string>{third_.string()}));
}

// A folder the config holds by text and OpenCPN's list holds under another name by identity only is queued
// by its text, without asking the in-memory list.
TEST_F(SameFolderTest, P0306AFolderInTheConfigByTextIsComparedWithTheMemoryListByTextOnly) {
    list({other_, third_});
    ocpn_fake::chartDirs.Clear();
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(link_.string())); // the link to real_
    config_->Write("/ChartDirectories/ChartDir3", wxString::FromUTF8(real_.string()) + "^");
    request({real_});
    EXPECT_TRUE(asked_.empty());
    EXPECT_EQ(lastUpdate(), (std::vector<std::string>{link_.string(), real_.string()}));
}

// OpenCPN < 5.14 on Windows: a folder listed under a link to the plugin's folder is the one left out.
TEST_F(SameFolderTest, P0306AListedLinkToTheFolderIsLeftOutOfTheReleaseUpdate) {
    swapOs() = cg::Os::Windows;
    staleDropAllowed() = true;
    const fs::path folder = root_ / "home" / "Charts" / "ChartGrabber";
    fs::create_directories(folder);
    const fs::path lnk = root_ / "lnk";
    fs::create_directory_symlink(folder, lnk);
    const std::string stale = (folder / "W (2).mbtiles").string();
    spit(stale, "stale");
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(lnk.string() + "/"));
    fs::permissions(folder, fs::perms::owner_write, fs::perm_options::remove);
    holdWhileListed({folder});
    const std::vector<cg::StaleFile> left = jc().dropStale({{stale, -1, 0}});
    ocpn_fake::onUpdate = nullptr;
    swapOs() = cg::kHostOs;
    staleDropAllowed() = false;
    fs::permissions(folder, fs::perms::owner_write, fs::perm_options::add);
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_TRUE(dirs(0).empty());
    EXPECT_EQ(dirs(1), (std::vector<std::string>{lnk.string() + "/"}));
    EXPECT_TRUE(left.empty());
}

// ---- Windows: every job that replaces an existing chart file writes another free name, so the CLI's rename
// never meets a file OpenCPN holds open. The swap OS is Windows; a read-only folder is the file OpenCPN
// holds.
class ReplaceTest : public SwapTest {
protected:
    // A finished chart of `names` (one or two files: the base, then its seamarks) with the files written and
    // a job.ini naming them. `weather` makes it an overlay-only chart.
    cg::ChartRecord chartOf(const std::string& id, const std::string& name, std::vector<std::string> names,
                            bool weather = false) {
        cg::ChartRecord r = makeRecord(id, false);
        r.name = name;
        r.state = cg::ChartState::Complete;
        r.files.clear();
        for (const std::string& n : names)
            r.files.push_back(planned(n));
        cg::JobSpec spec;
        spec.zooms = {5};
        spec.outFile = r.files[0];
        if (weather) {
            r.weather = true;
            r.sourceGuid.clear();
            r.overlayGuid = kRain;
            spec.overlayGuid = kRain;
            spec.outFile.clear();
            spec.overlayOutFile = r.files[0];
        } else {
            spec.sourceGuid = kBase;
            if (r.files.size() > 1) {
                spec.overlayGuid = kOver;
                spec.overlayOutFile = r.files[1];
            } else {
                r.overlayGuid.clear();
            }
        }
        for (const std::string& f : r.files)
            spit(f, "old");
        spit(jobDir(id) / "job.ini", cg::jobIni(spec));
        store_->saveChart(r);
        return r;
    }
    struct Run {
        int code = 0;
        bool firstOnly = false; // only the base file is written (and its record printed)
        bool unlock = false;    // OpenCPN let go before this run: the folder is writable again
        bool lockAfter = false; // OpenCPN holds the old files again once the run wrote
        std::string mode, err;
        Run& exit(int c) {
            code = c;
            return *this;
        }
        Run& first() {
            firstOnly = true;
            return *this;
        }
        Run& unlocked() {
            unlock = true;
            return *this;
        }
        Run& locked() {
            lockAfter = true;
            return *this;
        }
        Run& inMode(std::string m) {
            mode = std::move(m);
            return *this;
        }
        Run& saying(std::string e) {
            err = std::move(e);
            return *this;
        }
    };
    static size_t count(const std::string& text, const std::string& what) {
        size_t n = 0;
        for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
            ++n;
        return n;
    }
    // Run `run` writes every file the job.ini names (Out, OverlayOut) and prints a written record for each,
    // keeps a copy of the job.ini it saw, then ends with `o.code`.
    void writes(const std::string& id, int run) { writes(id, run, Run()); }
    void writes(const std::string& id, int run, const Run& o) {
        std::string hook = "cp \"$ini\" \"$dir/seen.ini\"\n";
        hook += "out=$(sed -n 's/^Out=//p' \"$ini\")\nov=$(sed -n 's/^OverlayOut=//p' \"$ini\")\n";
        if (o.unlock)
            hook += "chmod u+w \"$(dirname \"$out\")\"\n";
        hook += "printf new > \"$out\"\nprintf 'written\\t" + kBase + "\\t%s\\t4\\t9\\n' \"$out\"\n";
        if (!o.firstOnly)
            hook += "if [ -n \"$ov\" ]; then printf new2 > \"$ov\"; printf 'written\\t" + kOver +
                    "\\t%s\\t4\\t9\\n' \"$ov\"; fi\n";
        if (o.lockAfter)
            hook += "chmod a-w \"$(dirname \"$out\")\"\n";
        spit(jobDir(id) / (std::string("hook.") + std::to_string(run)), hook);
        scenario(id, run, "", o.err, o.code, o.mode);
    }
    // The job.ini the child of the last run saw, and one value of it.
    std::string seen(const std::string& id) const { return slurp(jobDir(id) / "seen.ini"); }
    static std::string valueOf(const std::string& ini, const std::string& key) {
        const std::size_t at = ini.find("\n" + key + "=");
        return at == std::string::npos
                   ? "<none>"
                   : ini.substr(at + key.size() + 2, ini.find('\n', at + 1) - at - key.size() - 2);
    }
    static std::int64_t mtimeOf(const std::string& path) {
        struct stat st{};
        return ::stat(path.c_str(), &st) == 0 ? static_cast<std::int64_t>(st.st_mtime) : -1;
    }
    bool exists(const std::string& file) const { return fs::exists(planned(file)); }
};

// Proof: each kind of job, with and without weather, names the free file in job.ini before the child starts.
TEST_F(ReplaceTest, EveryKindOfJobGetsTheFreeNameInJobIniBeforeTheChildStarts) {
    struct Row {
        const char* what;
        cg::RunKind kind;
        bool weather;
        std::string updateBefore;
    };
    int n = 0;
    for (const Row& row : {Row{"download", cg::RunKind::Download, false, ""},
                           Row{"update by date", cg::RunKind::Update, false, "2026-09-16T10:00:00"},
                           Row{"build from saved tiles", cg::RunKind::BuildFromSaved, false, ""},
                           Row{"weather download", cg::RunKind::Download, true, ""},
                           Row{"weather export", cg::RunKind::BuildFromSaved, true, ""}}) {
        SCOPED_TRACE(row.what);
        const std::string id = std::string("2026113001000") + std::to_string(++n);
        const std::string stem = std::string("K") + std::to_string(n);
        auto r = chartOf(id, stem, {stem + ".mbtiles"}, row.weather);
        r.updateBefore = row.updateBefore;
        writes(id, 1);
        clock_.advance(31000);
        start(r, row.kind);
        ASSERT_TRUE(waitIdle());
        EXPECT_EQ(valueOf(seen(id), "Out"), planned(stem + " (2).mbtiles")) << "named before the child wrote";
        const auto c = chart(id);
        EXPECT_EQ(c.files, (std::vector<std::string>{planned(stem + " (2).mbtiles")}));
        EXPECT_EQ(c.state, cg::ChartState::Complete);
        EXPECT_FALSE(exists(stem + ".mbtiles")) << "the old file went with the list update";
        EXPECT_TRUE(c.stale.empty());
        EXPECT_EQ(valueOf(slurp(jobDir(id) / "job.ini"), "Out"), planned(stem + " (2).mbtiles"));
    }
}

TEST_F(ReplaceTest, WithoutAnExistingFileJobIniIsNotChangedAndTwoFilesAreJudgedEachAlone) {
    auto r = chartOf("20261130020001", "N", {"N.mbtiles", "N - Seamarks.mbtiles"});
    const std::string ini = slurp(jobDir(r.id) / "job.ini");
    fs::remove(planned("N.mbtiles"));
    fs::remove(planned("N - Seamarks.mbtiles"));
    writes(r.id, 1);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(seen(r.id), ini) << "no file exists: nothing to replace";
    EXPECT_TRUE(chart(r.id).stale.empty());

    // only the seamarks file exists: the base keeps its name, the seamarks file gets another
    auto s = chartOf("20261130020002", "S", {"S.mbtiles", "S - Seamarks.mbtiles"});
    fs::remove(planned("S.mbtiles"));
    writes(s.id, 1);
    start(s);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(valueOf(seen(s.id), "Out"), planned("S.mbtiles"));
    EXPECT_EQ(valueOf(seen(s.id), "OverlayOut"), planned("S - Seamarks (2).mbtiles"));
    EXPECT_EQ(chart(s.id).files,
              (std::vector<std::string>{planned("S.mbtiles"), planned("S - Seamarks (2).mbtiles")}));

    // both exist: each gets its own name, rewritten together
    auto b = chartOf("20261130020003", "B", {"B.mbtiles", "B - Seamarks.mbtiles"});
    writes(b.id, 1);
    clock_.advance(31000);
    start(b);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(valueOf(seen(b.id), "Out"), planned("B (2).mbtiles"));
    EXPECT_EQ(valueOf(seen(b.id), "OverlayOut"), planned("B - Seamarks (2).mbtiles"));
    EXPECT_EQ(chart(b.id).files,
              (std::vector<std::string>{planned("B (2).mbtiles"), planned("B - Seamarks (2).mbtiles")}));
    EXPECT_FALSE(exists("B.mbtiles"));
    EXPECT_FALSE(exists("B - Seamarks.mbtiles"));
    EXPECT_EQ(slurp(planned("B (2).mbtiles")), "new");
    EXPECT_EQ(slurp(planned("B - Seamarks (2).mbtiles")), "new2");
}

// Proof 2: the name returns to the home name, a name the sailor gave keeps its number, non-ASCII, names in
// use elsewhere are skipped, and nine taken names mean no swap.
TEST_F(ReplaceTest, TheNameAlternatesBetweenHomeAndTwoAndASailorsOwnNumberStaysItsHome) {
    auto r = chartOf("20261130030001", "X", {"X.mbtiles"});
    writes(r.id, 1);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(r.id).files, (std::vector<std::string>{planned("X (2).mbtiles")}));
    writes(r.id, 2);
    clock_.advance(31000);
    start(chart(r.id));
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(r.id).files, (std::vector<std::string>{planned("X.mbtiles")})) << "back to the home name";
    EXPECT_FALSE(exists("X (2).mbtiles"));

    auto o = chartOf("20261130030002", "Y (2)", {"Y (2).mbtiles"});
    writes(o.id, 1);
    start(o);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(o.id).files, (std::vector<std::string>{planned("Y (2) (2).mbtiles")}));

    const std::string cyr = "\xD0\x9A\xD0\xB0\xD1\x80\xD1\x82\xD0\xB0 d'x";
    auto c = chartOf("20261130030003", cyr, {cg::chartFileName(cyr)});
    writes(c.id, 1);
    start(c);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(c.id).files,
              (std::vector<std::string>{planned("\xD0\x9A\xD0\xB0\xD1\x80\xD1\x82\xD0\xB0 dx (2).mbtiles")}));
}

TEST_F(ReplaceTest, ANameUsedOnDiskOrByAnyRecordInAnotherFolderIsSkippedAndNineTakenNamesMeanNoSwap) {
    auto r = chartOf("20261130040001", "Z", {"Z.mbtiles"});
    // a file of that name on disk; a record of another folder that holds "Z (3)" and one that has "Z (4)"
    // stale
    spit(planned("Z (2).mbtiles"), "somebody's");
    auto other = chartOf("20261130040002", "Q", {"other/Z (3).mbtiles"});
    auto third = chartOf("20261130040003", "R", {"R.mbtiles"});
    third.stale = {{planned("third/Z (4).mbtiles"), -1, 0}};
    store_->saveChart(third);
    writes(r.id, 1);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(valueOf(seen(r.id), "Out"), planned("Z (5).mbtiles"));
    EXPECT_TRUE(exists("Z (2).mbtiles")) << "never touched";
    EXPECT_EQ(slurp(planned("Z (2).mbtiles")), "somebody's");

    auto full = chartOf("20261130040004", "F", {"F.mbtiles"});
    for (int k = 2; k <= 9; ++k)
        spit(planned(std::string("F (") + std::to_string(k) + ").mbtiles"), "x");
    const std::string ini = slurp(jobDir(full.id) / "job.ini");
    scenario(full.id, 1, "", "", 0);
    start(full);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(slurp(jobDir(full.id) / "job.ini"), ini) << "no free name: the run goes on as today";
    EXPECT_TRUE(chart(full.id).stale.empty());
    EXPECT_EQ(chart(full.id).files, (std::vector<std::string>{planned("F.mbtiles")}));
}

// Proof 3: Done: the record, job.ini and the stale entries (with size and time) agree, saved before the
// update.
TEST_F(ReplaceTest, DoneSavesTheRecordWithTheOldFilesInStaleAndTheirIdBeforeTheListUpdate) {
    auto r = chartOf("20261130050001", "D", {"D.mbtiles", "D - Seamarks.mbtiles"});
    const std::int64_t m0 = mtimeOf(planned("D.mbtiles")), m1 = mtimeOf(planned("D - Seamarks.mbtiles"));
    writes(r.id, 1, Run().locked());
    cg::ChartRecord atUpdate;
    bool sawIt = false;
    ocpn_fake::onUpdate = [&] {
        if (!sawIt)
            atUpdate = chart(r.id);
        sawIt = true;
    };
    start(r);
    ASSERT_TRUE(waitIdle());
    ASSERT_TRUE(sawIt);
    const std::vector<cg::StaleFile> old = {{planned("D.mbtiles"), 3, m0},
                                            {planned("D - Seamarks.mbtiles"), 3, m1}};
    const std::vector<std::string> now = {planned("D (2).mbtiles"), planned("D - Seamarks (2).mbtiles")};
    EXPECT_EQ(atUpdate.files, now) << "saved before the update";
    EXPECT_EQ(atUpdate.stale, old);
    EXPECT_EQ(atUpdate.state, cg::ChartState::Complete);
    const auto c = chart(r.id);
    EXPECT_EQ(c.files, now);
    EXPECT_EQ(c.stale, old) << "held: they stay";
    EXPECT_EQ(valueOf(slurp(jobDir(r.id) / "job.ini"), "Out"), now[0]);
    EXPECT_EQ(valueOf(slurp(jobDir(r.id) / "job.ini"), "OverlayOut"), now[1]);
    EXPECT_NE(chartIniText(r.id).find("Stale0=" + old[0].path + "\nStaleId0=3:" + std::to_string(m0) + "\n"),
              std::string::npos);
    EXPECT_EQ(count(detailsText(), u(staleFileText())), 1u);
    ASSERT_TRUE(jc().staleTimer_.IsRunning());
    EXPECT_EQ(jc().staleTimer_.GetInterval(), 120000);
}

// Proof 4: every end that is not Done leaves the old files and the record as they were and removes the new
// files; the next start uses the same names again.
TEST_F(ReplaceTest, AnEndThatIsNotDoneLeavesTheChartAsItWasAndTheNextStartUsesTheSameNames) {
    struct Row {
        const char* what;
        Run run;
        bool slow = false; // the data budget is 1 MB
    };
    const std::vector<Row> rows = {
        {"exit 3", Run().exit(3)},
        {"exit 4", Run().exit(4)},
        {"exit 5", Run().exit(5)},
        {"exit 5 after the first of two files", Run().exit(5).first()},
        {"exit 130", Run().exit(130)},
        {"killed", Run().inMode("selfkill")},
        {"budget", Run().saying(progressDownload(kBase, 13, 1, 9, 1000001, 1)).inMode("wait"), true},
        {"locked", Run().exit(3).saying("error: another run of this job is in progress")},
    };
    int n = 0;
    for (const Row& row : rows) {
        SCOPED_TRACE(row.what);
        setSettings([&](cg::Settings& s) {
            s.slowConnection = row.slow;
            s.dataBudgetMb = 1;
        });
        const std::string id = std::string("2026113006000") + std::to_string(++n);
        const std::string stem = std::string("E") + std::to_string(n);
        const auto r = chartOf(id, stem, {stem + ".mbtiles", stem + " - Seamarks.mbtiles"});
        writes(id, 1, row.run);
        start(r);
        ASSERT_TRUE(waitIdle(20000));
        const auto c = chart(id);
        EXPECT_EQ(c.files, r.files);
        EXPECT_TRUE(c.stale.empty());
        EXPECT_EQ(slurp(planned(stem + ".mbtiles")), "old");
        EXPECT_EQ(slurp(planned(stem + " - Seamarks.mbtiles")), "old");
        EXPECT_FALSE(exists(stem + " (2).mbtiles")) << "the new file is gone";
        EXPECT_FALSE(exists(stem + " - Seamarks (2).mbtiles"));
        const std::string first = valueOf(seen(id), "Out");
        EXPECT_EQ(first, planned(stem + " (2).mbtiles"));
        // the next start: the same name again
        setSettings([&](cg::Settings& s) { s.slowConnection = false; });
        writes(id, 2);
        clock_.advance(31000);
        start(c);
        ASSERT_TRUE(waitIdle(20000));
        EXPECT_EQ(valueOf(seen(id), "Out"), first);
        EXPECT_EQ(chart(id).files, (std::vector<std::string>{planned(stem + " (2).mbtiles"),
                                                             planned(stem + " - Seamarks (2).mbtiles")}));
    }
}

TEST_F(ReplaceTest, ARunThatDoesNotStartKeepsTheChartAndTheNextStartUsesTheSameName) {
    const std::string cli = cli_;
    struct Row {
        const char* what;
        std::function<void()> prepare;
    };
    const std::string old = standIn("old cli", "old-tiles 0.1.0 (test)");
    const std::vector<Row> rows = {
        {"the CLI is missing",
         [&] { setSettings([&](cg::Settings& s) { s.cliPath = (root_ / "nowhere" / "cli").string(); }); }},
        {"the CLI is too old", [&] { setSettings([&](cg::Settings& s) { s.cliPath = old; }); }},
    };
    int n = 0;
    for (const Row& row : rows) {
        SCOPED_TRACE(row.what);
        const std::string id = std::string("2026113007000") + std::to_string(++n);
        const std::string stem = std::string("G") + std::to_string(n);
        const auto r = chartOf(id, stem, {stem + ".mbtiles"});
        row.prepare();
        start(r);
        ASSERT_TRUE(waitIdle());
        const auto c = chart(id);
        EXPECT_EQ(c.files, r.files);
        EXPECT_TRUE(c.stale.empty());
        EXPECT_EQ(slurp(planned(stem + ".mbtiles")), "old");
        EXPECT_FALSE(exists(stem + " (2).mbtiles"));
        setSettings([&](cg::Settings& s) { s.cliPath = cli; });
        writes(id, 1);
        start(c);
        ASSERT_TRUE(waitIdle());
        EXPECT_EQ(valueOf(seen(id), "Out"), planned(stem + " (2).mbtiles"));
    }
}

TEST_F(ReplaceTest, StopInTheVersionCheckAndStopInTheRetryWaitLeaveTheChartAsItWas) {
    const std::string slow = slowStandIn("stoppable");
    setSettings([&](cg::Settings& s) { s.cliPath = slow; });
    const auto r = chartOf("20261130080001", "H", {"H.mbtiles"});
    start(r);
    ASSERT_GT(slowPid("stoppable"), 0);
    jc().stop();
    EXPECT_FALSE(jc().busy());
    EXPECT_EQ(chart(r.id).files, r.files);
    EXPECT_TRUE(chart(r.id).stale.empty());
    EXPECT_FALSE(exists("H (2).mbtiles"));
    release("stoppable");
    runFor(200);

    setSettings([&](cg::Settings& s) { s.cliPath = cli_; });
    const auto t = chartOf("20261130080002", "T", {"T.mbtiles"});
    writes(t.id, 1, Run().exit(4).saying("error: no progress for 60 s"));
    start(t);
    ASSERT_TRUE(runUntil([&] { return jc().phase_ == JobController::Phase::RetryWait; }));
    EXPECT_TRUE(exists("T (2).mbtiles")) << "a retry wait keeps the names";
    EXPECT_EQ(stalePaths(chart(t.id)), (std::vector<std::string>{planned("T (2).mbtiles")}));
    jc().stop();
    ASSERT_TRUE(waitIdle());
    EXPECT_FALSE(exists("T (2).mbtiles"));
    EXPECT_TRUE(chart(t.id).stale.empty());
    EXPECT_EQ(chart(t.id).files, t.files);
    EXPECT_EQ(slurp(planned("T.mbtiles")), "old");
}

// A retry whose child cannot start (the CLI is gone) gives the new names up: nothing stays in the record's
// stale list, nothing is pending, the files are removed.
TEST_F(ReplaceTest, P0308ARetryThatCannotStartTheChildGivesTheSwappedNamesUp) {
    const auto t = chartOf("20261130080012", "S", {"S.mbtiles"});
    writes(t.id, 1, Run().exit(4).saying("error: no progress for 60 s"));
    start(t);
    ASSERT_TRUE(runUntil([&] { return jc().phase_ == JobController::Phase::RetryWait; }));
    ASSERT_TRUE(exists("S (2).mbtiles"));
    ASSERT_EQ(stalePaths(chart(t.id)), (std::vector<std::string>{planned("S (2).mbtiles")}));
    const char* path = std::getenv("PATH"); // the child runs through env: without a PATH it cannot start
    const std::string savedPath = path ? path : "";
    setenv("PATH", "", 1);
    jc_->tick_.Stop();
    tick(60);
    setenv("PATH", savedPath.c_str(), 1);
    EXPECT_EQ(jc().phase_, JobController::Phase::Idle);
    EXPECT_FALSE(exists("S (2).mbtiles"));
    EXPECT_TRUE(chart(t.id).stale.empty());
    EXPECT_TRUE(jc().swapFrom_.empty());
    EXPECT_TRUE(jc().swapTo_.empty());
    EXPECT_EQ(chart(t.id).files, t.files);
    EXPECT_EQ(slurp(planned("S.mbtiles")), "old");
}

// A stale tick while the swapped job runs sees only its own pending name: it does not use up the one extra
// update that the old file needs after the job.
TEST_F(ReplaceTest, P0308AStaleTickInsideTheJobKeepsTheExtraUpdate) {
    const auto r = chartOf("20261130080013", "E", {"E.mbtiles"});
    writes(r.id, 1, Run().inMode("wait"));
    start(r);
    ASSERT_TRUE(runUntil([&] { return exists("E (2).mbtiles"); }));
    ASSERT_TRUE(jc().staleKnown_);
    wxTimerEvent tick(jc().staleTimer_);
    jc().onStaleTimer(tick);
    EXPECT_FALSE(jc().extraUpdateDone_);
    EXPECT_TRUE(jc().staleKnown_) << "the pending name is still known";
    EXPECT_TRUE(exists("E (2).mbtiles"));
    jc().stop();
    ASSERT_TRUE(waitIdle());
}

// Proof 5: the process ends mid-job: the next start removes the new file, not the old one.
TEST_F(ReplaceTest, AControllerDestroyedMidJobLeavesTheNewNameInTheSavedRecordForTheNextStart) {
    const auto r = chartOf("20261130090001", "M", {"M.mbtiles"});
    writes(r.id, 1, Run().inMode("wait"));
    start(r);
    ASSERT_TRUE(runUntil([&] { return exists("M (2).mbtiles"); }));
    wxTimerEvent tick(jc().staleTimer_); // a sweep while the job runs leaves the name the job writes alone
    jc().onStaleTimer(tick);
    jc().requestRescan();
    EXPECT_TRUE(exists("M (2).mbtiles"));
    EXPECT_EQ(stalePaths(chart(r.id)), (std::vector<std::string>{planned("M (2).mbtiles")}));
    jc_.reset(); // OpenCPN closes
    EXPECT_TRUE(exists("M (2).mbtiles"));
    ConfigStore fresh(config_.get()); // a fresh store reads what was saved
    const auto saved = fresh.loadCharts();
    ASSERT_EQ(saved.size(), 1u);
    EXPECT_EQ(saved[0].files, r.files);
    EXPECT_EQ(saved[0].state, cg::ChartState::Interrupted);
    EXPECT_EQ(stalePaths(saved[0]), (std::vector<std::string>{planned("M (2).mbtiles")}));
    jc().cleanupStaleAtStart();
    EXPECT_FALSE(exists("M (2).mbtiles"));
    EXPECT_EQ(slurp(planned("M.mbtiles")), "old");
    EXPECT_TRUE(chart(r.id).stale.empty());
    EXPECT_EQ(chart(r.id).files, r.files);
}

// Proof 6: the removal rule, at the plugin start (the one place all records are swept).
TEST_F(ReplaceTest, ARemovalNeverTouchesAFileARecordUsesOrOneThatChangedAndKeepsWhatIsHeld) {
    auto a = chartOf("20261130100001", "A", {"A.mbtiles"});
    auto b = chartOf("20261130100002", "B", {"B.mbtiles"});
    spit(planned("used.mbtiles"), "in use");
    spit(planned("ours.mbtiles"), "abc");
    spit(planned("grown.mbtiles"), "abcdef");
    spit(planned("touched.mbtiles"), "abc");
    spit(planned("noid.mbtiles"), "any");
    const std::int64_t ours = mtimeOf(planned("ours.mbtiles")), touched = mtimeOf(planned("touched.mbtiles"));
    b.files = {planned("B.mbtiles"), planned("used.mbtiles")};
    store_->saveChart(b);
    a.stale = {{planned("used.mbtiles"), -1, 0},    {planned("ours.mbtiles"), 3, ours},
               {planned("grown.mbtiles"), 3, ours}, {planned("touched.mbtiles"), 3, touched - 5},
               {planned("noid.mbtiles"), -1, 0},    {planned("missing.mbtiles"), -1, 0}};
    store_->saveChart(a);
    jc().cleanupStaleAtStart();
    EXPECT_TRUE(exists("used.mbtiles")) << "a record's file";
    EXPECT_FALSE(exists("ours.mbtiles")) << "size and time match";
    EXPECT_TRUE(exists("grown.mbtiles")) << "size differs: the sailor's own file";
    EXPECT_TRUE(exists("touched.mbtiles")) << "time differs";
    EXPECT_FALSE(exists("noid.mbtiles")) << "an old record without an id is removed as before";
    EXPECT_TRUE(chart(a.id).stale.empty()) << "what stays on the disk leaves the list";
    EXPECT_EQ(slurp(planned("grown.mbtiles")), "abcdef");

    // held: stays in stale, with its id
    auto h = chartOf("20261130100003", "Hd", {"Hd.mbtiles"});
    spit(planned("held.mbtiles"), "abc");
    h.stale = {{planned("held.mbtiles"), 3, mtimeOf(planned("held.mbtiles"))}};
    store_->saveChart(h);
    fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::remove);
    jc_.reset();
    jc().cleanupStaleAtStart();
    EXPECT_TRUE(exists("held.mbtiles"));
    EXPECT_EQ(chart(h.id).stale, h.stale);
}

// Proof 7, 5.14 rules: a deferred update (30 s gap) removes nothing before it; the removal comes right before
// the call; a removal after the call asks for exactly one more update; a file still held gets one extra
// update at the stale tick and then none.
TEST_F(ReplaceTest, TheOldFileIsRemovedRightBeforeADeferredUpdateAndNotBefore) {
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(folder().string()));
    jc().requestRescan(); // an update just ran: the next one waits 30 s
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    const auto r = chartOf("20261130110001", "L", {"L.mbtiles"});
    writes(r.id, 1);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(ocpn_fake::updates.size(), 1u) << "deferred";
    EXPECT_TRUE(exists("L.mbtiles")) << "nothing is removed before the update";
    EXPECT_EQ(stalePaths(chart(r.id)), (std::vector<std::string>{planned("L.mbtiles")}));
    bool goneAtCall = false;
    ocpn_fake::onUpdate = [&] { goneAtCall = !exists("L.mbtiles"); };
    ocpn_fake::chartDirs = ocpn_fake::updates[0].dirs;
    clock_.advance(30000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_TRUE(goneAtCall) << "removed before the call";
    EXPECT_TRUE(chart(r.id).stale.empty());
    EXPECT_FALSE(jc().rescanTimer_.IsRunning()) << "a removal before the call asks for no more update";
}

TEST_F(ReplaceTest, AFileFreedDuringTheUpdateAsksForExactlyOneMoreUpdate) {
    const auto r = chartOf("20261130110002", "P", {"P.mbtiles"});
    writes(r.id, 1, Run().locked());
    ocpn_fake::onUpdate = [&] { makeWritable(); }; // OpenCPN lets go inside the update
    start(r);
    ASSERT_TRUE(waitIdle());
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_FALSE(exists("P.mbtiles")) << "removed after the call";
    EXPECT_TRUE(chart(r.id).stale.empty());
    ASSERT_TRUE(jc().rescanTimer_.IsRunning()) << "one more update, merged by the 30 s gap";
    EXPECT_TRUE(jc().throttle_.pending());
    clock_.advance(30000);
    fireRescanTimer();
    EXPECT_EQ(ocpn_fake::updates.size(), 2u);
    EXPECT_FALSE(jc().rescanTimer_.IsRunning()) << "and then none";
}

TEST_F(ReplaceTest, AFileStillHeldAtTheStaleTickGetsOneExtraUpdateAndThenNone) {
    const auto r = chartOf("20261130110003", "Q", {"Q.mbtiles"});
    writes(r.id, 1, Run().locked());
    start(r);
    ASSERT_TRUE(waitIdle());
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    ASSERT_TRUE(jc().staleTimer_.IsRunning());
    EXPECT_EQ(jc().staleTimer_.GetInterval(), 120000);
    clock_.advance(120000);
    wxTimerEvent ev(jc().staleTimer_);
    jc().onStaleTimer(ev);
    EXPECT_EQ(ocpn_fake::updates.size(), 2u) << "the extra update";
    EXPECT_TRUE(exists("Q.mbtiles"));
    clock_.advance(120000);
    jc().onStaleTimer(ev);
    EXPECT_EQ(ocpn_fake::updates.size(), 2u) << "then none, until the next update or start";
    EXPECT_TRUE(fs::exists(planned("Q.mbtiles")));
}

// 5.10 rules: a file the update left is released by the pair of updates, any chart's.
TEST_F(ReplaceTest, OnFiveTenAHeldOldFileOfAnyChartIsDroppedFromTheChartListAndRemoved) {
    staleDropAllowed() = true;
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(folder().string()));
    const auto r = chartOf("20261130120001", "V", {"V.mbtiles", "V - Seamarks.mbtiles"});
    writes(r.id, 1, Run().locked());
    holdWhileListed({folder()});
    start(r);
    ASSERT_TRUE(waitIdle());
    ASSERT_EQ(ocpn_fake::updates.size(), 3u) << "one pair for both files";
    EXPECT_TRUE(dirs(1).empty());
    EXPECT_FALSE(exists("V.mbtiles"));
    EXPECT_FALSE(exists("V - Seamarks.mbtiles"));
    EXPECT_TRUE(chart(r.id).stale.empty());
}

// Proof 8: a second job on the chart inside the gap: both old files go with the one update.
TEST_F(ReplaceTest, ASecondJobInsideTheGapTakesTheThirdNameAndBothOldFilesGoWithOneUpdate) {
    ocpn_fake::chartDirs.Add(wxString::FromUTF8(folder().string()));
    jc().requestRescan();
    const auto r = chartOf("20261130130001", "W", {"W.mbtiles"});
    writes(r.id, 1);
    start(r);
    ASSERT_TRUE(waitIdle());
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_TRUE(exists("W.mbtiles")) << "held until the deferred update";
    // OpenCPN still has the old file open when the job starts (the version check runs first); it lets go
    // before the child writes
    const std::string slow = slowStandIn("version-check");
    setSettings([&](cg::Settings& s) { s.cliPath = slow; });
    writes(r.id, 2, Run().unlocked());
    start(chart(r.id));
    ASSERT_GT(slowPid("version-check"), 0);
    fs::permissions(folder(), fs::perms::owner_write, fs::perm_options::remove);
    release("version-check");
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(valueOf(seen(r.id), "Out"), planned("W (3).mbtiles"));
    EXPECT_EQ(chart(r.id).files, (std::vector<std::string>{planned("W (3).mbtiles")}));
    EXPECT_EQ(stalePaths(chart(r.id)),
              (std::vector<std::string>{planned("W.mbtiles"), planned("W (2).mbtiles")}));
    ASSERT_EQ(ocpn_fake::updates.size(), 1u);
    ocpn_fake::chartDirs = ocpn_fake::updates[0].dirs;
    clock_.advance(30000);
    fireRescanTimer();
    ASSERT_EQ(ocpn_fake::updates.size(), 2u) << "one update";
    EXPECT_FALSE(exists("W.mbtiles"));
    EXPECT_FALSE(exists("W (2).mbtiles"));
    EXPECT_TRUE(exists("W (3).mbtiles"));
    EXPECT_TRUE(chart(r.id).stale.empty());
}

// Without chart registration no list is updated: the old file is removed at the job end when nothing holds
// it.
TEST_F(ReplaceTest, WithoutChartRegistrationTheOldFileIsRemovedAtTheJobEnd) {
    setSettings([](cg::Settings& s) { s.registerCharts = false; });
    const auto r = chartOf("20261130160001", "Rg", {"Rg.mbtiles"});
    writes(r.id, 1);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_TRUE(ocpn_fake::updates.empty());
    EXPECT_FALSE(exists("Rg.mbtiles"));
    EXPECT_TRUE(exists("Rg (2).mbtiles"));
    EXPECT_TRUE(chart(r.id).stale.empty());
    EXPECT_EQ(chart(r.id).files, (std::vector<std::string>{planned("Rg (2).mbtiles")}));
}

// Proof 11: on the host rules (Posix) nothing changes: arguments, job.ini, record text, one update, no stale
// bookkeeping.
TEST_F(ReplaceTest, OnPosixAJobOverAnExistingFileRunsExactlyAsBefore) {
    swapOs() = cg::Os::Posix;
    const auto r = chartOf("20261130140001", "U", {"U.mbtiles", "U - Seamarks.mbtiles"});
    const std::string ini = slurp(jobDir(r.id) / "job.ini");
    writes(r.id, 1);
    start(r);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(seen(r.id), ini);
    EXPECT_EQ(slurp(jobDir(r.id) / "job.ini"), ini);
    EXPECT_EQ(argsOf(r.id, 1),
              (std::vector<std::string>{"run", "--job", iniOf(r.id), "--format=tsv", "--progress=lines",
                                        "--cache", defaultCache(), std::string("--datadir=") + defaultData(),
                                        "--overwrite", "--stop-on-stdin"}));
    EXPECT_EQ(chart(r.id).files, r.files);
    EXPECT_EQ(chartIniText(r.id).find("Stale"), std::string::npos);
    EXPECT_EQ(ocpn_fake::updates.size(), 1u);
    EXPECT_FALSE(jc().staleKnown_) << "no record is read for stale files";
    EXPECT_FALSE(jc().staleTimer_.IsRunning());
}

// ------------------------------------------------------------------------------------------ download queue

// The charts of these tests are made by qchart(k): each has its own id, name, file and area, so no two of
// them are the same chart. A hook in the stand-in notes the start of every run in `order` and flags (file
// `overlap`) a run that starts while another stand-in process still lives: the queue runs one child at a
// time. The hold variant keeps the child alive until the test creates the file go.<id>.
class QueueTest : public BatchTest {
protected:
    void SetUp() override {
        BatchTest::SetUp();
        if (IsSkipped())
            return;
        jc().onQueueChanged = [this] { rowsSeen_.push_back(jc().queueRows().size()); };
    }
    void TearDown() override {
        if (!IsSkipped()) {
            EXPECT_FALSE(fs::exists(root_ / "overlap"))
                << "two children ran at once: " << slurp(root_ / "overlap");
        }
        BatchTest::TearDown();
    }

    cg::ChartRecord qchart(int k) {
        char id[32];
        std::snprintf(id, sizeof id, "20261217-%03d", k);
        cg::ChartRecord r = makeRecord(id);
        r.name = kName + " " + std::to_string(k);
        r.overlayGuid.clear();
        r.bbox = {k - 1.5, 50.25, k + 2.125, 51.0};
        r.files = {planned(r.name + ".mbtiles")};
        return r;
    }
    // The run prints one written file and its fill (missing tiles of `missing`), and `err` on stderr.
    void doneRun(const cg::ChartRecord& r, int missing = 0, const std::string& err = "") {
        scenario(r.id, 1, fill(kBase, 8, 100, missing) + written(kBase, r.files[0], 100, 1000), err, 0);
    }
    std::string goFile(const cg::ChartRecord& r) const { return (root_ / ("go." + r.id)).string(); }
    void go(const cg::ChartRecord& r) { spit(goFile(r), "go\n"); }
    void hook(const cg::ChartRecord& r, bool hold = false) {
        const std::string root = root_.string();
        std::string t = "for f in '" + root + "'/active.*; do\n" +
                        "  [ -e \"$f\" ] && kill -0 \"$(cat \"$f\")\" 2>/dev/null && echo \"$f\" >> '" +
                        root + "/overlap'\n" + "done\n" + "echo $$ > '" + root + "/active." + r.id + "'\n" +
                        "echo " + r.id + " >> '" + root + "/order'\n";
        t += hold ? "while [ ! -f '" + goFile(r) + "' ]; do sleep 0.05; done\n" : std::string("sleep 0.3\n");
        spit(jobDir(r.id) / "hook.1", t);
    }
    bool waitStarted(const cg::ChartRecord& r) {
        return runUntil([&] {
            const std::vector<std::string> o = order();
            return std::find(o.begin(), o.end(), r.id) != o.end();
        });
    }
    // A new chart as the New chart page hands it over: on disk it is Interrupted, in memory Running; the
    // follow-up is saved Interrupted too.
    cg::QueueEntry newEntry(const cg::ChartRecord& r, std::optional<cg::ChartRecord> follow = std::nullopt) {
        cg::ChartRecord saved = r;
        saved.state = cg::ChartState::Interrupted;
        store_->saveChart(saved);
        cg::QueueEntry e;
        e.record = r;
        e.newChart = true;
        if (follow) {
            cg::ChartRecord f = *follow;
            f.state = cg::ChartState::Interrupted;
            store_->saveChart(f);
            f.state = cg::ChartState::Running;
            e.followUp = f;
        }
        return e;
    }
    JobController::Submit press(const cg::ChartRecord& r,
                                std::optional<cg::ChartRecord> follow = std::nullopt) {
        return jc().submit(newEntry(r, std::move(follow)));
    }
    // An existing chart (Resume): saved as it is, not written again until it starts.
    cg::QueueEntry resumeEntry(cg::ChartRecord r) {
        r.state = cg::ChartState::Interrupted;
        store_->saveChart(r);
        cg::QueueEntry e;
        e.record = r;
        return e;
    }
    // %A %B %C %D stand for the names of the charts.
    static std::string named(std::string s, const std::vector<cg::ChartRecord>& ch) {
        for (std::size_t i = 0; i < ch.size(); ++i) {
            const std::string key = std::string("%") + static_cast<char>('A' + i);
            for (std::size_t p; (p = s.find(key)) != std::string::npos;)
                s.replace(p, 2, ch[i].name);
        }
        return s;
    }
    void defaultSettings() {
        setSettings([&](cg::Settings& s) {
            s = cg::Settings{};
            s.cliPath = cli_;
            s.stripOnChart = true;
        });
    }

    // ---- the strip's queue list (rows are the panels of the list, each with name, source, size and the X)
    std::vector<wxPanel*> listRows() {
        std::vector<wxPanel*> out;
        const QueueList* list = strip() ? strip()->queueList() : nullptr;
        if (list)
            for (wxWindow* c : list->GetChildren())
                if (auto* p = dynamic_cast<wxPanel*>(c))
                    out.push_back(p);
        return out;
    }
    std::vector<std::string> listIds() const {
        std::vector<std::string> ids;
        if (strip() && strip()->queueList())
            for (const QueueRow& r : strip()->queueList()->rows())
                ids.push_back(r.id);
        return ids;
    }
    // A click on the X of row `index`.
    void clickX(std::size_t index) {
        const auto rows = listRows();
        ASSERT_LT(index, rows.size());
        wxWindow* x = nullptr;
        for (wxWindow* c : rows[index]->GetChildren())
            if (!dynamic_cast<wxStaticText*>(c))
                x = c;
        ASSERT_NE(x, nullptr);
        for (wxEventType type : {wxEVT_LEFT_DOWN, wxEVT_LEFT_UP}) {
            wxMouseEvent e(type);
            e.SetEventObject(x);
            e.SetPosition(wxPoint(2, 2));
            x->ProcessWindowEvent(e);
        }
    }
    // The context menu of row `index`: its item is chosen; returns the item's label.
    std::string chooseMenuItem(std::size_t index) {
        const auto rows = listRows();
        std::string label;
        if (index >= rows.size())
            return label;
        QueueList::menuForTest = [&](wxMenu& m) {
            if (m.GetMenuItemCount() != 1)
                return;
            label = m.GetMenuItems()[0]->GetItemLabel().utf8_string();
            m.SendEvent(m.GetMenuItems()[0]->GetId());
        };
        wxContextMenuEvent e(wxEVT_CONTEXT_MENU, rows[index]->GetId(), wxPoint(-1, -1));
        e.SetEventObject(rows[index]);
        rows[index]->ProcessWindowEvent(e);
        QueueList::menuForTest = nullptr;
        return label;
    }
    // The chart's child prints `progress` to stderr once `go.<id>` exists (the hook holds until then).
    void progressAfterGo(const cg::ChartRecord& r, const std::string& progress) {
        spit(root_ / ("late." + r.id), progress);
        hook(r, true);
        std::ofstream(jobDir(r.id) / "hook.1", std::ios::app)
            << "cat '" << (root_ / ("late." + r.id)).string() << "' >&2\n";
    }

    std::vector<std::size_t> rowsSeen_; // queueRows().size() at every onQueueChanged
};

// A chart pressed while one runs waits and starts after it and its weather follow-up; no two children ever
// run (the hook flags an overlap, checked in TearDown); the rows list the running chart first.
TEST_F(QueueTest, P0345AChartPressedWhileOneRunsStartsAfterItAndItsFollowUpAndOneAtATime) {
    // the areas are not in order of pressing: Show must take the extremes, not the first or the last
    const auto a = qchart(4), w = qchart(2), b = qchart(3), c = qchart(1);
    for (const auto* r : {&a, &w, &b, &c}) {
        doneRun(*r);
        hook(*r);
    }
    cg::QueueEntry ea = newEntry(a, w);
    ea.estimate = cg::EstimateTotals{20, 7'000'000, 0, false};
    EXPECT_EQ(jc().submit(std::move(ea)), JobController::Submit::Started);
    ASSERT_TRUE(waitStarted(a)); // a runs for 0.3 s: b and c arrive while it lives
    cg::QueueEntry eb = newEntry(b);
    eb.estimate = cg::EstimateTotals{10, 5'000'000, 0, false};
    EXPECT_EQ(jc().submit(std::move(eb)), JobController::Submit::Queued);
    EXPECT_EQ(press(c), JobController::Submit::Queued);
    EXPECT_TRUE(jc().busy());
    EXPECT_EQ(runs(b.id), 0);

    const auto rows = jc().queueRows();
    ASSERT_EQ(rows.size(), 3u);
    EXPECT_EQ(rows[0].id, a.id);
    EXPECT_EQ(u(rows[0].name), a.name + " + weather");
    EXPECT_EQ(u(rows[0].source), kSource);
    EXPECT_TRUE(rows[0].running);
    EXPECT_TRUE(rows[0].removable);
    EXPECT_EQ(rows[0].bytes, std::optional<std::int64_t>(7'000'000));
    EXPECT_EQ(rows[1].id, b.id);
    EXPECT_EQ(u(rows[1].name), b.name);
    EXPECT_FALSE(rows[1].running);
    EXPECT_EQ(rows[1].bytes, std::optional<std::int64_t>(5'000'000));
    EXPECT_EQ(rows[2].id, c.id);
    EXPECT_FALSE(rows[2].bytes.has_value());
    EXPECT_TRUE(jc().isQueued(b.id));
    EXPECT_TRUE(jc().isQueued(w.id)) << "the pending follow-up of the running chart counts";
    EXPECT_FALSE(jc().isQueued(a.id));
    EXPECT_FALSE(jc().isQueued("nothing"));

    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(order(), (std::vector<std::string>{a.id, w.id, b.id, c.id}));
    EXPECT_TRUE(jc().queueRows().empty());
    EXPECT_EQ(rowsSeen_, (std::vector<std::size_t>{2, 3, 2, 0})) << "pressed, pressed, started, started";
    // the follow-up counts with its chart: three charts, named by the chart
    EXPECT_EQ(stripText(), "3 charts added: " + a.name + ", " + b.name + ", " + c.name + ".");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Show", "Close"}));
    EXPECT_EQ(detailsText().rfind(
                  a.name + ": chart added.\n" + b.name + ": chart added.\n" + c.name + ": chart added.\n", 0),
              0u)
        << detailsText();
    for (const auto* r : {&a, &w, &b, &c})
        EXPECT_EQ(chart(r->id).state, cg::ChartState::Complete) << r->id;
    // Show: the box around the added charts (the follow-up has none of its own)
    ocpn_fake::jump = {};
    ASSERT_TRUE(click("Show"));
    ASSERT_EQ(ocpn_fake::jump.calls, 1);
    EXPECT_DOUBLE_EQ(ocpn_fake::jump.lat, 50.625);
    EXPECT_DOUBLE_EQ(ocpn_fake::jump.lon, 2.8125); // west -0.5 (the last chart), east 6.125 (the first)
}

// A chart pressed while the weather follow-up of a failed chart runs: the base decides, so the chart counts
// as failed with its own headline, whatever the weather chart did; the later chart is added.
TEST_F(QueueTest, P0345AChartPressedDuringTheFollowUpOfAFailedBaseCountsTheBaseAsFailed) {
    const auto a = qchart(1), w = qchart(2), b = qchart(3);
    scenario(a.id, 1, "", "error: the area holds no tile at the chosen zooms\n", 3);
    doneRun(w);
    hook(w);
    doneRun(b);
    ASSERT_EQ(press(a, w), JobController::Submit::Started);
    ASSERT_TRUE(waitStarted(w)); // the weather chart runs for 0.3 s
    ASSERT_EQ(press(b), JobController::Submit::Queued);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "1 of 2 charts added. Failed: " + a.name + ". See Details.");
    EXPECT_EQ(detailsText().rfind(a.name + ": failed - The area has no tiles at the chosen detail.\n" +
                                      b.name + ": chart added.\n",
                                  0),
              0u)
        << detailsText();
}

// A chart pressed while "Update all weather charts" runs starts after the batch; the batch's counts line is
// the first line of the run in Details and the batch is not counted as a chart.
TEST_F(QueueTest, P0345AChartPressedDuringUpdateAllWeatherChartsStartsAfterTheBatch) {
    std::vector<cg::ChartRecord> v;
    for (int k = 1; k <= 2; ++k) {
        v.push_back(wchart(k));
        scenario(v.back().id, 1, records(v.back().files[0], kNew, ""), "", 0);
        hook(v.back());
    }
    const auto b = qchart(5);
    doneRun(b);
    hook(b);
    batch(v);
    ASSERT_TRUE(waitStarted(v[0]));
    EXPECT_EQ(press(b), JobController::Submit::Queued);
    const auto rows = jc().queueRows();
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(u(rows[0].name), "Update all weather charts");
    EXPECT_TRUE(rows[0].running);
    EXPECT_FALSE(rows[0].removable) << "the batch has its own Stop";
    EXPECT_EQ(rows[1].id, b.id);
    EXPECT_EQ(runs(b.id), 0);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(order(), (std::vector<std::string>{v[0].id, v[1].id, b.id}));
    EXPECT_EQ(stripText(), "Chart added: " + b.name + ".");
    EXPECT_EQ(detailsText().rfind("Weather charts: 2 updated.\n" + b.name + ": chart added.\n", 0), 0u)
        << detailsText();
}

struct SummaryRow {
    const char* name;
    std::string outA, errA;
    int codeA;
    std::string outB, errB;
    int codeB;
    std::string headline;
    std::vector<std::string> buttons;
    std::string details;
    std::optional<double> showLon; // where Show jumps (the added charts' box)
};

// A run of several charts ends in one summary and one Details line per chart; Show only when something was
// added, and it jumps to the added charts.
TEST_F(QueueTest, P0345ARunOfSeveralChartsEndsInOneSummaryWithOneDetailsLinePerChart) {
    const std::string refusedErr = "error: the area holds no tile at the chosen zooms\n";
    const std::string refusedLine = "The area has no tiles at the chosen detail.";
    const std::string okOut = "ok";
    const std::vector<SummaryRow> rows = {
        {"all added",
         okOut,
         "",
         0,
         okOut,
         "",
         0,
         "2 charts added: %A, %B.",
         {"Show", "Close"},
         "%A: chart added.\n%B: chart added.\n",
         1.8125},
        {"some failed",
         okOut,
         "",
         0,
         "",
         refusedErr,
         3,
         "1 of 2 charts added. Failed: %B. See Details.",
         {"Show", "Close"},
         "%A: chart added.\n%B: failed - " + refusedLine + "\n",
         11.3125},
        {"none added",
         "",
         "error: 12 tiles failed\n",
         4,
         "",
         refusedErr,
         3,
         "No chart added. Failed: %A, %B. See Details.",
         {"Close"},
         "%A: failed - The download did not complete; your progress is saved.\n%B: failed - " + refusedLine +
             "\n",
         std::nullopt},
    };
    int idx = 0;
    for (const SummaryRow& row : rows) {
        SCOPED_TRACE(row.name);
        std::vector<cg::ChartRecord> ch = {qchart(10 * idx + 1), qchart(10 * idx + 2)};
        ++idx;
        const std::string* outs[2] = {&row.outA, &row.outB};
        const std::string* errs[2] = {&row.errA, &row.errB};
        const int codes[2] = {row.codeA, row.codeB};
        for (int i = 0; i < 2; ++i) {
            if (*outs[i] == "ok")
                doneRun(ch[i]);
            else
                scenario(ch[i].id, 1, "", *errs[i], codes[i]);
        }
        ASSERT_EQ(press(ch[0]), JobController::Submit::Started);
        ASSERT_EQ(press(ch[1]), JobController::Submit::Queued);
        ASSERT_TRUE(waitIdle());
        EXPECT_EQ(stripText(), named(row.headline, ch));
        EXPECT_EQ(buttons(), row.buttons);
        EXPECT_EQ(detailsText().rfind(named(row.details, ch), 0), 0u) << detailsText();
        if (row.showLon) {
            ocpn_fake::jump = {};
            ASSERT_TRUE(click("Show"));
            ASSERT_EQ(ocpn_fake::jump.calls, 1);
            EXPECT_DOUBLE_EQ(ocpn_fake::jump.lat, 50.625);
            EXPECT_DOUBLE_EQ(ocpn_fake::jump.lon, *row.showLon);
        }
    }
}

// A chart pressed with nothing running shows today's result, with no line of a run in Details.
TEST_F(QueueTest, P0345AChartPressedWithNothingRunningShowsTodaysResult) {
    const auto a = qchart(1);
    doneRun(a);
    EXPECT_EQ(press(a), JobController::Submit::Started);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "Chart added: " + a.name + ".");
    EXPECT_EQ(buttons(), (std::vector<std::string>{"Show", "Close"}));
    EXPECT_EQ(detailsText().find("chart added."), std::string::npos) << detailsText();
}

// A chart another run of the same job holds (exit 3 lock) gets its Details line but is neither counted nor
// named as failed.
TEST_F(QueueTest, P0345AChartSkippedByTheLockIsNeitherCountedNorNamedAsFailed) {
    const auto a = qchart(1), b = qchart(2), c = qchart(3);
    scenario(a.id, 1, "", "error: another run of this job is in progress (lock /x/session.lock)", 3);
    doneRun(b);
    doneRun(c);
    ASSERT_EQ(press(a), JobController::Submit::Started);
    ASSERT_EQ(press(b), JobController::Submit::Queued);
    ASSERT_EQ(press(c), JobController::Submit::Queued);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "2 charts added: " + b.name + ", " + c.name + ".");
    EXPECT_EQ(detailsText().rfind(a.name +
                                      ": failed - Skipped: another download of this chart is running.\n" +
                                      b.name + ": chart added.\n" + c.name + ": chart added.\n",
                                  0),
              0u)
        << detailsText();
}

// The first-success lines of a chart that ended in the middle of the run reach the result that is shown,
// once, below the run lines; Details opens by itself.
TEST_F(QueueTest, P0345TheFirstSuccessLinesSurviveAMidRunFirstSuccess) {
    config_->DeleteEntry(
        "/PlugIns/ChartGrabber/FirstSuccessShown"); // the stale-file tests' base marks it shown
    ASSERT_FALSE(store_->firstSuccessShown());
    const auto a = qchart(1), b = qchart(2);
    doneRun(a);
    doneRun(b);
    ASSERT_EQ(press(a), JobController::Submit::Started);
    ASSERT_EQ(press(b), JobController::Submit::Queued);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(), "2 charts added: " + a.name + ", " + b.name + ".");
    const std::string d = detailsText();
    const std::string hint =
        "If the chart is not visible, click it in the chart bar at the bottom. MBTiles charts need OpenGL "
        "(Options > Display > Advanced).\n";
    const std::string warning =
        "Satellite images can be 40-170 m off the chart: background only, not for navigation near dangers.\n";
    EXPECT_EQ(d.rfind(a.name + ": chart added.\n" + b.name + ": chart added.\n" + hint + warning, 0), 0u)
        << d;
    EXPECT_EQ(d.find(hint, d.find(hint) + 1), std::string::npos) << "the hint appears once";
    EXPECT_TRUE(store_->firstSuccessShown());
    std::vector<wxTextCtrl*> texts;
    collect(strip(), texts);
    ASSERT_EQ(texts.size(), 1u);
    EXPECT_TRUE(texts.front()->IsShown()) << "Details opens by itself on the first success";
}

struct ContinueRow {
    const char* name;
    std::string out, err;
    int code;
    std::string headline;
};

// Every end of a chart that is not a drop case lets the next chart start.
TEST_F(QueueTest, P0345EveryEndThatIsNotADropCaseStartsTheNextChart) {
    const std::string failed = "1 of 2 charts added. Failed: %A. See Details.";
    const std::vector<ContinueRow> rows = {
        {"done with missing tiles", fill(kBase, 8, 100, 5), "", 0,
         "2 charts added: %A, %B. Some charts have missing tiles. Top up later from My charts."},
        {"download incomplete", "", "error: 12 tiles failed\n", 4, failed},
        {"refused", "", "error: the area holds no tile at the chosen zooms\n", 3, failed},
        {"export failed", "", "error: disk full\n", 5, failed},
        {"usage error", "", "error: --format: expected text or tsv\n", 2, failed},
        {"internal error", "", "", 1, failed},
        {"interrupted without a press", "", "", 130, failed},
        {"locked by another run", "", "error: another run of this job is in progress (lock /x/session.lock)",
         3, "Chart added: %B."},
    };
    int idx = 0;
    for (const ContinueRow& row : rows) {
        SCOPED_TRACE(row.name);
        std::vector<cg::ChartRecord> ch = {qchart(10 * idx + 1), qchart(10 * idx + 2)};
        ++idx;
        std::string out = row.out;
        if (row.code == 0)
            out += written(kBase, ch[0].files[0], 100, 1000);
        scenario(ch[0].id, 1, out, row.err, row.code);
        doneRun(ch[1]);
        ASSERT_EQ(press(ch[0]), JobController::Submit::Started);
        ASSERT_EQ(press(ch[1]), JobController::Submit::Queued);
        ASSERT_TRUE(waitIdle());
        EXPECT_EQ(runs(ch[0].id), 1);
        EXPECT_EQ(runs(ch[1].id), 1);
        EXPECT_EQ(chart(ch[1].id).state, cg::ChartState::Complete);
        EXPECT_EQ(stripText(), named(row.headline, ch));
    }
}

struct DropRow {
    const char* name;
    std::function<void(std::vector<cg::ChartRecord>&)> arrange, trigger;
    std::optional<std::string> headline; // nullopt: no result is shown
    std::string detailsHead;
    std::vector<int> ran, dropped; // indexes into the four charts
    std::function<void()> after;
};

// Each case that ends the queue drops every waiting chart and starts none of them; a dropped new chart is an
// Interrupted row on disk, each dropped chart is logged, and the ending chart shows its own result.
TEST_F(QueueTest, P0345EachDropCaseDropsEveryWaitingChartAndStartsNone) {
    const std::string stopped = "Stopped. Resume any time from My charts.";
    const std::string notFound =
        "Chart Grabber CLI was not found. Install the chart-grabber-cli package, or choose the program under "
        "Advanced in Preferences.";
    const std::string tooOld = "Chart Grabber CLI is too old. Install the current chart-grabber-cli package.";
    const std::string noAnswer =
        "Chart Grabber CLI did not answer within 10 seconds. Try again. If it happens "
        "again, send the log file with a problem report.";
    std::optional<EnvGuard> pathGuard;
    const std::string slowFolder = "slow queue", muteFolder = "mute queue";
    const std::vector<DropRow> rows = {
        {"Stop while running",
         [&](auto& ch) {
             scenario(ch[0].id, 1, "", "", 0, "wait");
             hook(ch[0]);
         },
         [&](auto& ch) {
             ASSERT_TRUE(waitStarted(ch[0]));
             jc().stop();
         },
         stopped,
         "",
         {0},
         {1, 2},
         nullptr},
        {"Stop in the retry wait",
         [&](auto& ch) {
             for (int n = 1; n <= 4; ++n)
                 scenario(ch[0].id, n, "", kStall, 4);
         },
         [&](auto&) {
             ASSERT_TRUE(waitText("No connection. Retry in 60 s (1 of 3)")) << stripText();
             jc().stop();
         },
         stopped,
         "",
         {0},
         {1, 2},
         nullptr},
        {"Stop while the version is checked",
         [&](auto&) {
             const std::string slow = slowStandIn(slowFolder);
             setSettings([&](cg::Settings& s) { s.cliPath = slow; });
         },
         [&](auto&) {
             const int pid = slowPid(slowFolder);
             ASSERT_GT(pid, 0);
             jc().stop();
             EXPECT_TRUE(waitGone(pid));
         },
         std::nullopt,
         "",
         {},
         {1, 2},
         nullptr},
        {"the second Stop press forces the stop",
         [&](auto& ch) {
             scenario(ch[0].id, 1, "", "", 0, "ignore");
             hook(ch[0]);
         },
         [&](auto& ch) {
             ASSERT_TRUE(waitStarted(ch[0]));
             jc_->runner_->setStopGraceMs(800);
             jc().stop();
             EXPECT_EQ(press(ch[3]), JobController::Submit::Queued) << "a press after Stop is kept";
             jc().stop();
         },
         "Stopped by force. Resume continues from the last save (up to 5 minutes lost).",
         "",
         {0},
         {1, 2, 3},
         nullptr},
        {"the data limit counted over the run",
         [&](auto& ch) {
             setSettings([](cg::Settings& s) {
                 s.slowConnection = true;
                 s.dataBudgetMb = 1;
             });
             scenario(ch[0].id, 1, fill(kBase, 8, 100, 0) + written(kBase, ch[0].files[0], 100, 1000),
                      progressDownload(kBase, 13, 1, 10, 600000, 1), 0);
             hook(ch[0], true);
             scenario(ch[1].id, 1, "", progressDownload(kBase, 13, 1, 10, 600001, 1), 0, "wait");
             hook(ch[1]);
         },
         [&](auto& ch) {
             ASSERT_TRUE(waitStarted(ch[0]));
             go(ch[0]);
         },
         "Stopped at your data limit (1 MB). Resume to continue.",
         "%A: chart added.\n%B: failed - Stopped at your data limit (1 MB). Resume to continue.\n",
         {0, 1},
         {2},
         nullptr},
        {"a stall after the retries",
         [&](auto& ch) {
             for (int n = 1; n <= 4; ++n)
                 scenario(ch[0].id, n, "", kStall, 4);
         },
         [&](auto& ch) {
             for (int attempt = 1; attempt <= 3; ++attempt) {
                 ASSERT_TRUE(waitText("No connection. Retry in 60 s (" + std::to_string(attempt) + " of 3)"))
                     << stripText();
                 jc_->tick_.Stop();
                 tick(60);
                 ASSERT_TRUE(runUntil([&] { return runs(ch[0].id) == attempt + 1; }));
             }
         },
         "No connection. Download paused; your progress is saved.",
         "",
         {0},
         {1, 2},
         nullptr},
        {"a full disk",
         [&](auto& ch) { scenario(ch[0].id, 1, "", "error: cannot store tiles: no space left\n", 4); },
         [&](auto&) {},
         "Cannot save tiles: the disk is full or cannot be written.",
         "",
         {0},
         {1, 2},
         nullptr},
        {"a child that dies without a Stop",
         [&](auto& ch) { scenario(ch[0].id, 1, "", "", 0, "selfkill"); },
         [&](auto&) {},
         "Stopped by force. Resume continues from the last save (up to 5 minutes lost).",
         "",
         {0},
         {1, 2},
         nullptr},
        {"no CLI at the next start",
         [&](auto& ch) {
             doneRun(ch[0]);
             hook(ch[0], true);
         },
         [&](auto& ch) {
             ASSERT_TRUE(waitStarted(ch[0]));
             setSettings([&](cg::Settings& s) { s.cliPath = (root_ / "nowhere" / "cli").string(); });
             go(ch[0]);
         },
         notFound,
         "%A: chart added.\n%B: failed - " + notFound + "\n",
         {0},
         {2},
         nullptr},
        {"a program that is too old at the next start",
         [&](auto& ch) {
             doneRun(ch[0]);
             hook(ch[0], true);
         },
         [&](auto& ch) {
             ASSERT_TRUE(waitStarted(ch[0]));
             const std::string old = standIn("old queue", "chart-grabber-cli 2026.10.3 (test)");
             setSettings([&](cg::Settings& s) { s.cliPath = old; });
             go(ch[0]);
         },
         tooOld,
         "%A: chart added.\n%B: failed - " + tooOld + "\n",
         {0},
         {2},
         nullptr},
        {"a program that does not answer at the next start",
         [&](auto& ch) {
             doneRun(ch[0]);
             hook(ch[0], true);
         },
         [&](auto& ch) {
             ASSERT_TRUE(waitStarted(ch[0]));
             const std::string mute = slowStandIn(muteFolder);
             jc().probe_.setTimeoutMs(2000);
             setSettings([&](cg::Settings& s) { s.cliPath = mute; });
             go(ch[0]);
         },
         noAnswer,
         "%A: chart added.\n%B: failed - " + noAnswer + "\n",
         {0},
         {2},
         [&] { EXPECT_TRUE(waitGone(slowPid(muteFolder))) << "the hung program was killed"; }},
        {"a child that cannot be started at the next start",
         [&](auto& ch) {
             doneRun(ch[0]);
             hook(ch[0], true);
         },
         [&](auto& ch) {
             ASSERT_TRUE(waitStarted(ch[0]));
             pathGuard.emplace("PATH");
             setenv("PATH", "", 1); // the child runs through env: without a PATH it cannot start
             go(ch[0]);
         },
         notFound,
         "%A: chart added.\n%B: failed - " + notFound + "\n",
         {0},
         {2},
         [&] { pathGuard.reset(); }},
    };
    int idx = 0;
    for (const DropRow& row : rows) {
        SCOPED_TRACE(row.name);
        std::vector<cg::ChartRecord> ch;
        for (int i = 1; i <= 4; ++i)
            ch.push_back(qchart(4 * idx + i));
        ++idx;
        rowsSeen_.clear();
        LogCollector log;
        defaultSettings();
        row.arrange(ch);
        ASSERT_EQ(press(ch[0]), JobController::Submit::Started);
        ASSERT_EQ(press(ch[1]), JobController::Submit::Queued);
        ASSERT_EQ(press(ch[2]), JobController::Submit::Queued);
        row.trigger(ch);
        ASSERT_TRUE(waitIdle(20000));
        if (row.after)
            row.after();
        EXPECT_TRUE(jc().queueRows().empty());
        ASSERT_FALSE(rowsSeen_.empty());
        EXPECT_EQ(rowsSeen_.back(), 0u) << "the list was told that nothing waits any more";
        for (int i = 0; i < 4; ++i) {
            if (std::count(row.ran.begin(), row.ran.end(), i))
                EXPECT_GE(runs(ch[i].id), 1) << i;
            else
                EXPECT_EQ(runs(ch[i].id), 0) << "chart " << i << " must not start";
        }
        for (int i : row.dropped) {
            EXPECT_NE(std::find(log.messages.begin(), log.messages.end(),
                                "ChartGrabber: chart not started: " + ch[i].name),
                      log.messages.end())
                << i;
            EXPECT_EQ(chart(ch[i].id).state, cg::ChartState::Interrupted)
                << "a dropped new chart stays on disk";
            EXPECT_FALSE(jc().isQueued(ch[i].id));
        }
        if (row.headline) {
            EXPECT_EQ(stripText(), *row.headline);
        }
        EXPECT_EQ(detailsText().rfind(named(row.detailsHead, ch), 0), 0u) << detailsText();
    }
}

// A chart pressed after the Stop press is kept and starts once the stop has ended; the charts that waited at
// the press do not.
TEST_F(QueueTest, P0345AChartPressedAfterTheStopPressStillStarts) {
    const auto a = qchart(1), b = qchart(2), c = qchart(3);
    scenario(a.id, 1, "", "", 0, "wait");
    hook(a);
    doneRun(b);
    doneRun(c);
    ASSERT_EQ(press(a), JobController::Submit::Started);
    ASSERT_EQ(press(b), JobController::Submit::Queued);
    ASSERT_TRUE(waitStarted(a));
    jc().stop();
    EXPECT_TRUE(jc().queueRows().empty());
    EXPECT_EQ(press(c), JobController::Submit::Queued) << "the child has not ended yet";
    EXPECT_TRUE(jc().isQueued(c.id));
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(b.id), 0);
    EXPECT_EQ(runs(c.id), 1);
    EXPECT_EQ(chart(a.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(chart(b.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(chart(c.id).state, cg::ChartState::Complete);
    // the stopped chart is skipped: not counted as failed, so the run has one chart and no summary
    EXPECT_EQ(stripText().find("of 2 charts"), std::string::npos) << stripText();
}

// "Stop and start next": the running chart ends Interrupted, its follow-up is dropped, the waiting charts
// stay and the next one starts; the chart gets a Details line but is not counted. Idle, it does nothing.
TEST_F(QueueTest, P0345StopAndStartNextInterruptsTheChartDropsItsFollowUpAndStartsTheNext) {
    const auto d = qchart(1), w = qchart(2), e = qchart(3), f = qchart(4);
    scenario(d.id, 1, "", "", 0, "wait");
    hook(d);
    doneRun(w);
    doneRun(e);
    doneRun(f);
    ASSERT_EQ(press(d, w), JobController::Submit::Started);
    ASSERT_EQ(press(e), JobController::Submit::Queued);
    ASSERT_EQ(press(f), JobController::Submit::Queued);
    ASSERT_TRUE(waitStarted(d));
    jc().stopAndStartNext();
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(w.id), 0) << "the follow-up of a stopped chart is dropped";
    EXPECT_EQ(chart(w.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(chart(d.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(runs(e.id), 1);
    EXPECT_EQ(runs(f.id), 1);
    EXPECT_EQ(order(), (std::vector<std::string>{d.id}));
    EXPECT_EQ(stripText(), "2 charts added: " + e.name + ", " + f.name + ".");
    EXPECT_EQ(detailsText().rfind(
                  d.name + ": stopped.\n" + e.name + ": chart added.\n" + f.name + ": chart added.\n", 0),
              0u)
        << detailsText();
    const std::size_t calls = busyCalls_.size();
    jc().stopAndStartNext();
    EXPECT_FALSE(jc().busy());
    EXPECT_EQ(busyCalls_.size(), calls);
}

// The same in the version check: nothing ran yet, the chart is Interrupted and the next one starts.
TEST_F(QueueTest, P0345StopAndStartNextDuringTheVersionCheckStartsTheNextChart) {
    const std::string slow = slowStandIn("slow next");
    setSettings([&](cg::Settings& s) { s.cliPath = slow; });
    const auto a = qchart(1), b = qchart(2);
    doneRun(b);
    ASSERT_EQ(press(a), JobController::Submit::Started);
    ASSERT_EQ(press(b), JobController::Submit::Queued);
    const int pid = slowPid("slow next");
    ASSERT_GT(pid, 0);
    jc().stopAndStartNext();
    EXPECT_TRUE(jc().busy()) << "the next chart is being checked";
    EXPECT_EQ(chart(a.id).state, cg::ChartState::Interrupted);
    release("slow next");
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(a.id), 0);
    EXPECT_EQ(runs(b.id), 1);
    EXPECT_EQ(stripText(), "Chart added: " + b.name + ".");
    EXPECT_EQ(detailsText().rfind(a.name + ": stopped.\n" + b.name + ": chart added.\n", 0), 0u)
        << detailsText();
}

// A new chart waits Interrupted on disk and is Running only once it starts.
TEST_F(QueueTest, P0345ANewChartIsInterruptedOnDiskUntilItStarts) {
    const auto a = qchart(1), b = qchart(2);
    doneRun(a);
    hook(a, true);
    doneRun(b);
    hook(b, true);
    ASSERT_EQ(press(a), JobController::Submit::Started);
    ASSERT_TRUE(waitStarted(a));
    ASSERT_EQ(press(b), JobController::Submit::Queued);
    EXPECT_EQ(chart(b.id).state, cg::ChartState::Interrupted);
    go(a);
    ASSERT_TRUE(waitStarted(b));
    EXPECT_EQ(chart(b.id).state, cg::ChartState::Running);
    go(b);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(b.id).state, cg::ChartState::Complete);
}

// Removing a waiting new chart deletes its record and job folder, also its follow-up's; removing an existing
// chart leaves its record as it is; neither starts.
TEST_F(QueueTest, P0345RemoveQueuedDeletesANewChartAndKeepsAnExistingOne) {
    const auto a = qchart(1), n = qchart(2), nw = qchart(3);
    auto e = qchart(4);
    e.done = 300;
    doneRun(a);
    hook(a, true);
    ASSERT_EQ(press(a), JobController::Submit::Started);
    ASSERT_TRUE(waitStarted(a));
    const int pressed = changes_;
    ASSERT_EQ(press(n, nw), JobController::Submit::Queued);
    EXPECT_EQ(changes_, pressed + 1) << "the saved new chart appears in My charts";
    ASSERT_EQ(jc().submit(resumeEntry(e)), JobController::Submit::Queued);
    EXPECT_EQ(changes_, pressed + 1) << "an existing chart was not written";
    ASSERT_TRUE(fs::exists(jobDir(n.id) / "chart.ini"));
    ASSERT_TRUE(fs::exists(jobDir(nw.id) / "chart.ini"));
    const std::string before = chartIniText(e.id);
    ASSERT_FALSE(before.empty());

    EXPECT_FALSE(jc().removeQueued("nothing"));
    const int changesBefore = changes_;
    EXPECT_TRUE(jc().removeQueued(n.id));
    EXPECT_FALSE(fs::exists(jobDir(n.id)));
    EXPECT_FALSE(fs::exists(jobDir(nw.id)));
    EXPECT_EQ(changes_, changesBefore + 1) << "My charts is told that a record went";
    EXPECT_FALSE(jc().isQueued(n.id));
    EXPECT_FALSE(jc().isQueued(nw.id));
    EXPECT_EQ(rowsSeen_.back(), 2u);
    EXPECT_FALSE(jc().removeQueued(n.id)) << "gone already";

    const int changesAfter = changes_;
    EXPECT_TRUE(jc().removeQueued(e.id));
    EXPECT_EQ(changes_, changesAfter);
    EXPECT_EQ(chartIniText(e.id), before) << "the record of an existing chart stays as it is";
    EXPECT_TRUE(jc().queueRows().empty());
    EXPECT_EQ(rowsSeen_.back(), 0u);
    go(a);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(n.id), 0);
    EXPECT_EQ(runs(nw.id), 0);
    EXPECT_EQ(runs(e.id), 0);
}

// Closing the plugin with charts waiting writes no record for them and starts none.
TEST_F(QueueTest, P0345DeInitWithWaitingChartsWritesNoRecordAndStartsNone) {
    const auto a = qchart(1), n = qchart(2);
    auto e = qchart(3);
    e.done = 450;
    scenario(a.id, 1, "", "", 0, "wait");
    hook(a);
    ASSERT_EQ(press(a), JobController::Submit::Started);
    ASSERT_TRUE(waitStarted(a));
    ASSERT_EQ(press(n), JobController::Submit::Queued);
    ASSERT_EQ(jc().submit(resumeEntry(e)), JobController::Submit::Queued);
    const std::string newBefore = chartIniText(n.id), existingBefore = chartIniText(e.id);
    ASSERT_NE(newBefore.find("State=interrupted"), std::string::npos) << newBefore;
    LogCollector log;
    jc_.reset();
    EXPECT_EQ(chartIniText(n.id), newBefore);
    EXPECT_EQ(chartIniText(e.id), existingBefore);
    EXPECT_EQ(runs(n.id), 0);
    EXPECT_EQ(runs(e.id), 0);
    EXPECT_EQ(chart(a.id).state, cg::ChartState::Interrupted);
    EXPECT_NE(std::find(log.messages.begin(), log.messages.end(), "ChartGrabber: 2 charts not started"),
              log.messages.end());
}

// The records an entry replaces go when it starts: not while it waits, and not when its start fails at once.
TEST_F(QueueTest, P0345TheReplacedRecordsAreDeletedWhenTheEntryStartsNotWhenItWaits) {
    const auto a = qchart(1), b = qchart(2), c = qchart(3), d = qchart(4);
    auto old1 = qchart(11), old2 = qchart(12), old3 = qchart(13);
    for (auto* o : {&old1, &old2, &old3}) {
        o->state = cg::ChartState::Complete;
        store_->saveChart(*o);
    }
    doneRun(a);
    hook(a, true);
    doneRun(b);
    hook(b, true);
    ASSERT_EQ(press(a), JobController::Submit::Started);
    ASSERT_TRUE(waitStarted(a));
    cg::QueueEntry eb = newEntry(b);
    eb.replaces = {old1.id};
    ASSERT_EQ(jc().submit(std::move(eb)), JobController::Submit::Queued);
    EXPECT_TRUE(fs::exists(jobDir(old1.id) / "chart.ini")) << "queued: nothing is deleted yet";
    go(a);
    ASSERT_TRUE(waitStarted(b));
    EXPECT_FALSE(fs::exists(jobDir(old1.id))) << "b runs: the record it replaces is gone";
    go(b);
    ASSERT_TRUE(waitIdle());

    // idle: deleted as soon as the job runs
    doneRun(c);
    cg::QueueEntry ec = newEntry(c);
    ec.replaces = {old2.id};
    EXPECT_EQ(jc().submit(std::move(ec)), JobController::Submit::Started);
    EXPECT_TRUE(jc().busy());
    EXPECT_FALSE(fs::exists(jobDir(old2.id)));
    ASSERT_TRUE(waitIdle());

    // idle, the start fails at once (no job file): the old record stays
    fs::remove(jobDir(d.id) / "job.ini");
    cg::QueueEntry ed = newEntry(d);
    ed.replaces = {old3.id};
    EXPECT_EQ(jc().submit(std::move(ed)), JobController::Submit::Started);
    ASSERT_TRUE(waitIdle());
    EXPECT_TRUE(fs::exists(jobDir(old3.id) / "chart.ini"));
    EXPECT_EQ(runs(d.id), 0);
}

// A waiting chart whose folder is refused at its start ends alone, a chart whose job file is gone as well;
// the next chart starts. A new chart started at once is not checked here (the page did it).
TEST_F(QueueTest, P0345AQueuedNewChartWithARefusedFolderEndsAloneAndTheNextOneStarts) {
    const auto a = qchart(1), d = qchart(4);
    auto b = qchart(2), c = qchart(3), g = qchart(5);
    fs::remove(jobDir(b.id) / "job.ini");
    c.files = {(root_ / "gone d'ir" / "c.mbtiles").string()};
    g.files = {(root_ / "gone d'ir" / "g.mbtiles").string()};
    doneRun(a);
    doneRun(d);
    doneRun(g);
    ASSERT_EQ(press(a), JobController::Submit::Started);
    ASSERT_EQ(press(b), JobController::Submit::Queued);
    ASSERT_EQ(press(c), JobController::Submit::Queued);
    ASSERT_EQ(press(d), JobController::Submit::Queued);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(b.id), 0);
    EXPECT_EQ(runs(c.id), 0);
    EXPECT_EQ(runs(d.id), 1);
    EXPECT_EQ(chart(c.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(stripText(), "2 of 4 charts added. Failed: " + b.name + ", " + c.name + ". See Details.");
    EXPECT_EQ(
        detailsText().rfind(a.name + ": chart added.\n" + b.name +
                                ": failed - The download settings of this chart are missing. Delete the "
                                "chart and make it again.\n" +
                                c.name + ": failed - This folder cannot be written. Choose another one.\n" +
                                d.name + ": chart added.\n",
                            0),
        0u)
        << detailsText();
    EXPECT_EQ(press(g), JobController::Submit::Started);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(g.id), 1) << "started at once, a new chart is not checked again";
}

// queueRefusal answers what submit would, None when idle; a refused submit changes nothing.
TEST_F(QueueTest, P0345QueueRefusalAnswersWhatSubmitWouldAndARefusedSubmitChangesNothing) {
    const auto a = qchart(1), w = qchart(2), b = qchart(3);
    scenario(a.id, 1, "", "", 0, "wait");
    hook(a);
    cg::QueueEntry sameAsA;
    sameAsA.record = qchart(1);
    EXPECT_EQ(jc().queueRefusal(sameAsA), cg::QueueRefusal::None) << "nothing runs";

    ASSERT_EQ(press(a, w), JobController::Submit::Started);
    ASSERT_TRUE(waitStarted(a));
    EXPECT_EQ(jc().queueRefusal(sameAsA), cg::QueueRefusal::Running);
    cg::QueueEntry sameAsFollowUp;
    sameAsFollowUp.record = qchart(2);
    EXPECT_EQ(jc().queueRefusal(sameAsFollowUp), cg::QueueRefusal::Running);
    cg::QueueEntry sameName;
    sameName.record = qchart(7);
    sameName.record.name = a.name;
    sameName.record.files = {planned("another.mbtiles")};
    EXPECT_EQ(jc().queueRefusal(sameName), cg::QueueRefusal::NameTaken);
    EXPECT_EQ(jc().submit(sameAsA), JobController::Submit::Refused);
    EXPECT_TRUE(jc().queueRows().empty());
    EXPECT_TRUE(rowsSeen_.empty());

    ASSERT_EQ(press(b), JobController::Submit::Queued);
    cg::QueueEntry again;
    again.record = qchart(3);
    EXPECT_EQ(jc().queueRefusal(again), cg::QueueRefusal::InQueue);
    EXPECT_EQ(jc().submit(again), JobController::Submit::Refused);
    EXPECT_EQ(jc().queueRows().size(), 2u);
    EXPECT_EQ(rowsSeen_.size(), 1u);
    jc().stop();
    ASSERT_TRUE(waitIdle());
}

// The strip is fed from the queue: the Next line and the list follow every press, the X of a waiting row
// removes that chart (its saved record goes), the menu of the running row stops it and starts the next.
TEST_F(QueueTest, P0346TheStripListsTheQueueTheXRemovesAWaitingChartAndTheMenuStartsTheNext) {
    const auto a = qchart(1), b = qchart(2), c = qchart(3);
    scenario(a.id, 1, "", "", 0, "wait");
    hook(a);
    doneRun(b);
    hook(b);
    doneRun(c);
    cg::QueueEntry ea = newEntry(a);
    ea.estimate = cg::EstimateTotals{20, 7'000'000, 0, false};
    ASSERT_EQ(jc().submit(std::move(ea)), JobController::Submit::Started);
    ASSERT_TRUE(waitStarted(a));
    ASSERT_NE(strip(), nullptr);
    EXPECT_FALSE(strip()->queueLine()->IsShown());
    cg::QueueEntry eb = newEntry(b), ec = newEntry(c);
    eb.estimate = cg::EstimateTotals{10, 5'000'000, 0, false};
    ec.estimate = cg::EstimateTotals{10, 3'000'000, 0, false};
    ASSERT_EQ(jc().submit(std::move(eb)), JobController::Submit::Queued);
    EXPECT_EQ(u(strip()->queueLine()->GetLabelText()), "Next: " + b.name + " (about 5.0 MB)");
    ASSERT_EQ(jc().submit(std::move(ec)), JobController::Submit::Queued);
    EXPECT_EQ(u(strip()->queueLine()->GetLabelText()),
              "Next: " + b.name + ", then 1 more (about 8.0 MB in all)");
    EXPECT_TRUE(strip()->queueLine()->IsShown());

    strip()->openDetails(true);
    EXPECT_EQ(listIds(), (std::vector<std::string>{a.id, b.id, c.id}));
    ASSERT_NO_FATAL_FAILURE(clickX(2));
    ASSERT_TRUE(runUntil([&] { return !jc().isQueued(c.id); }));
    EXPECT_FALSE(fs::exists(jobDir(c.id))) << "the new chart's record goes with its X";
    EXPECT_EQ(listIds(), (std::vector<std::string>{a.id, b.id}));
    EXPECT_EQ(listRows().size(), 2u);
    EXPECT_EQ(u(strip()->queueLine()->GetLabelText()), "Next: " + b.name + " (about 5.0 MB)");
    EXPECT_TRUE(jc().isQueued(b.id));

    EXPECT_EQ(chooseMenuItem(0), "Stop and start next");
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(runs(b.id), 1);
    EXPECT_EQ(chart(a.id).state, cg::ChartState::Interrupted);
    EXPECT_EQ(chart(b.id).state, cg::ChartState::Complete);
    EXPECT_FALSE(strip()->queueLine()->IsShown());
    EXPECT_FALSE(strip()->queueList()->IsShown());
}

// A chart pressed while the weather follow-up of a chart runs: the base chart's bytes join the run's, so the
// data limit counts them. The same follow-up alone stays under the limit.
TEST_F(QueueTest, P0346TheBaseChartsBytesCountTowardTheLimitWhenAChartIsPressedDuringItsFollowUp) {
    setSettings([](cg::Settings& s) {
        s.slowConnection = true;
        s.dataBudgetMb = 1;
    });
    const auto a = qchart(1), w = qchart(2), b = qchart(3), c = qchart(4), d = qchart(5);
    // each of base and follow-up downloads 600 000 bytes: under the 1 MB limit alone, over it together
    const std::string some = progressDownload(kBase, 13, 1, 9, 600000, 1);
    const std::string more = progressDownload(kBase, 13, 2, 9, 600000, 2);
    doneRun(a, 0, some);
    hook(a);
    progressAfterGo(w, more);
    scenario(w.id, 1, "", "", 0, "wait");
    doneRun(b);
    ASSERT_EQ(press(a, w), JobController::Submit::Started);
    ASSERT_TRUE(waitStarted(w)); // the base ended: the follow-up waits for its go
    ASSERT_EQ(press(b), JobController::Submit::Queued);
    go(w);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(stripText(),
              "Chart added: " + a.name + ". Stopped at your data limit (1 MB). Resume to continue.");
    EXPECT_EQ(runs(b.id), 0) << "the limit covers the whole queue";
    EXPECT_EQ(chart(w.id).state, cg::ChartState::Interrupted);

    // the same pair with nobody pressed: 600 000 bytes of the follow-up alone are under the limit
    doneRun(c, 0, some);
    hook(c);
    doneRun(d, 0, more);
    hook(d);
    ASSERT_EQ(press(c, d), JobController::Submit::Started);
    ASSERT_TRUE(waitIdle());
    EXPECT_EQ(chart(c.id).state, cg::ChartState::Complete);
    EXPECT_EQ(chart(d.id).state, cg::ChartState::Complete);
    EXPECT_EQ(stripText().find("data limit"), std::string::npos) << stripText();
}

} // namespace
