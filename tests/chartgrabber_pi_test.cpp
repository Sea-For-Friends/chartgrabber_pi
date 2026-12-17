// SPDX-License-Identifier: GPL-3.0-or-later
// The toolbar tool of ChartGrabberPi against the recording
// fakes of ocpn_fakes.cpp. The expected file names and call order are the literals of the plugin interface.
#include "chartgrabber_pi.h"
#include "config_store.h"
#include "job_controller.h"
#include "job_files.h"
#include "log_capture.h"
#include "main_dialog.h"
#include "ocpn_fakes.h"
#include "plugin_log.h"
#include "plugin_version.h"
#include "progress_strip.h"
#include "settings_dialog.h"
#include "sources_stub.h"
#include "wx_env.h"

#include <gtest/gtest.h>

#include <wx/app.h>
#include <wx/apptrait.h>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/dcmemory.h>
#include <wx/evtloop.h>
#include <wx/fileconf.h>
#include <wx/frame.h>
#include <wx/image.h>
#include <wx/weakref.h>

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <regex>
#include <sstream>
#include <sys/stat.h>

#include <ocpn_plugin.h>

namespace {

using Kind = ocpn_fake::ToolCall::Kind;

class PluginToolTest : public ::testing::Test {
protected:
    void SetUp() override {
        if (!wxTheApp || !wxTheApp->IsGUI())
            GTEST_SKIP() << "no display: the plugin toolbar test was NOT run";
        char tmpl[] = "/tmp/cgpi-XXXXXX";
        ASSERT_NE(mkdtemp(tmpl), nullptr);
        root_ = tmpl;
        ocpn_fake::privateData = wxString::FromUTF8((root_ / "private").string());
        // a space, a quote, non-ASCII; under root_ so that the earlier favourites file can sit beside the
        // sources
        plugDir_ = (root_ / "pl\xC3\xA5gin 'd'").string();
        stub::installFavourites(plugDir_);
        ocpn_fake::dataDir = wxString::FromUTF8(plugDir_);
        ocpn_fake::toolbar.clear();
        config_ = std::make_unique<wxFileConfig>(wxString("cgpitest"), wxEmptyString,
                                                 wxString::FromUTF8((root_ / "opencpn.conf").string()),
                                                 wxEmptyString, wxCONFIG_USE_LOCAL_FILE);
        ocpn_fake::config = config_.get();
        frame_ = new wxFrame(nullptr, wxID_ANY, "canvas", wxPoint(50, 60), wxSize(800, 480));
        ocpn_fake::canvasWindow = frame_;
        ocpn_fake::canvases = {frame_};
        ocpn_fake::focus = frame_;
        pi_ = std::make_unique<ChartGrabberPi>(nullptr);
        caps_ = pi_->Init();
        ASSERT_NE(caps_, 0);
    }
    void TearDown() override {
        if (!frame_)
            return;
        pi_->DeInit();
        pi_.reset();
        ocpn_fake::canvasWindow = nullptr;
        ocpn_fake::canvases.clear();
        ocpn_fake::focus = nullptr;
        ocpn_fake::config = nullptr;
        frame_->Destroy();
        wxTheApp->ProcessPendingEvents();
        wxTheApp->ProcessIdle();
        config_.reset();
        std::error_code ec;
        std::filesystem::remove_all(root_, ec);
    }
    wxString file(const char* name) const { return wxString::FromUTF8(plugDir_ + "/data/") + name; }

    std::filesystem::path root_;
    std::string plugDir_;
    std::unique_ptr<wxFileConfig> config_;
    wxFrame* frame_ = nullptr;
    std::unique_ptr<ChartGrabberPi> pi_;
    int caps_ = 0;
};

} // namespace

TEST_F(PluginToolTest, InitInsertsACheckToolWithTheDarkSquareFile) {
    ASSERT_EQ(ocpn_fake::toolbar.size(), 1u);
    const auto& c = ocpn_fake::toolbar[0];
    EXPECT_EQ(c.kind, Kind::Insert);
    EXPECT_EQ(c.itemKind, int(wxITEM_CHECK));
    EXPECT_EQ(c.normal, file("chartgrabber_tool.svg"));
    EXPECT_EQ(c.rollover, file("chartgrabber_tool.svg"));
    EXPECT_EQ(c.toggled, file("chartgrabber_tool_toggled.svg"));
    EXPECT_EQ(ocpn_fake::dataDirAsked, "chartgrabber_pi");
}

TEST_F(PluginToolTest, BusySwapsTheRolloverFileThenToggles) {
    ocpn_fake::toolbar.clear();
    pi_->setToolBusy(true);
    ASSERT_EQ(ocpn_fake::toolbar.size(), 2u);
    EXPECT_EQ(ocpn_fake::toolbar[0].kind, Kind::Bitmaps); // bitmaps first, then the state
    EXPECT_EQ(ocpn_fake::toolbar[0].id, 7);
    EXPECT_EQ(ocpn_fake::toolbar[0].normal, file("chartgrabber_tool.svg"));
    EXPECT_EQ(ocpn_fake::toolbar[0].rollover, file("chartgrabber_tool_rollover_toggled.svg"));
    EXPECT_EQ(ocpn_fake::toolbar[0].toggled, file("chartgrabber_tool_toggled.svg"));
    EXPECT_EQ(ocpn_fake::toolbar[1].kind, Kind::State);
    EXPECT_EQ(ocpn_fake::toolbar[1].id, 7);
    EXPECT_TRUE(ocpn_fake::toolbar[1].state);

    ocpn_fake::toolbar.clear();
    pi_->setToolBusy(false);
    ASSERT_EQ(ocpn_fake::toolbar.size(), 2u);
    EXPECT_EQ(ocpn_fake::toolbar[0].kind, Kind::Bitmaps);
    EXPECT_EQ(ocpn_fake::toolbar[0].normal, file("chartgrabber_tool.svg"));
    EXPECT_EQ(ocpn_fake::toolbar[0].rollover, file("chartgrabber_tool.svg"));
    EXPECT_EQ(ocpn_fake::toolbar[0].toggled, file("chartgrabber_tool_toggled.svg"));
    EXPECT_EQ(ocpn_fake::toolbar[1].kind, Kind::State);
    EXPECT_FALSE(ocpn_fake::toolbar[1].state);
}

TEST_F(PluginToolTest, ClickReassertsTheIdleStateBeforeAnythingElse) {
    ocpn_fake::toolbar.clear();
    pi_->OnToolbarToolCallback(7);
    ASSERT_FALSE(ocpn_fake::toolbar.empty());
    EXPECT_EQ(ocpn_fake::toolbar[0].kind, Kind::State); // undoes the click's own flip of the CHECK tool
    EXPECT_EQ(ocpn_fake::toolbar[0].id, 7);
    EXPECT_FALSE(ocpn_fake::toolbar[0].state);
}

TEST_F(PluginToolTest, ClickReassertsTheBusyStateThatSetToolBusyStored) {
    pi_->setToolBusy(true);
    ocpn_fake::toolbar.clear();
    pi_->OnToolbarToolCallback(7);
    ASSERT_FALSE(ocpn_fake::toolbar.empty());
    EXPECT_EQ(ocpn_fake::toolbar[0].kind, Kind::State);
    EXPECT_EQ(ocpn_fake::toolbar[0].id, 7);
    EXPECT_TRUE(ocpn_fake::toolbar[0].state);

    pi_->setToolBusy(false);
    ocpn_fake::toolbar.clear();
    pi_->OnToolbarToolCallback(7);
    ASSERT_FALSE(ocpn_fake::toolbar.empty());
    EXPECT_EQ(ocpn_fake::toolbar[0].kind, Kind::State);
    EXPECT_FALSE(ocpn_fake::toolbar[0].state);
}

TEST_F(PluginToolTest, InitResetsTheStoredBusyState) {
    pi_->setToolBusy(true);
    pi_->DeInit();
    ASSERT_NE(pi_->Init(), 0);
    ocpn_fake::toolbar.clear();
    pi_->OnToolbarToolCallback(7);
    ASSERT_FALSE(ocpn_fake::toolbar.empty());
    EXPECT_EQ(ocpn_fake::toolbar[0].kind, Kind::State);
    EXPECT_FALSE(ocpn_fake::toolbar[0].state);
}

TEST_F(PluginToolTest, PluginManagerPictureIsTheToolFileAt32) {
    ocpn_fake::svgAsked.clear();
    pi_->GetPlugInBitmap();
    EXPECT_EQ(ocpn_fake::svgAsked, file("chartgrabber_tool.svg"));
    EXPECT_EQ(ocpn_fake::svgSize, (std::pair<unsigned, unsigned>(32, 32)));
}

// the strip's "Preferences..." (shown by a start that failed: the CLI path is not there)
// opens ONE modeless Settings window with the canvas as parent; a second press raises it; DeInit deletes it
// at once, before anything else, so its callbacks cannot outlive the library.
TEST_F(PluginToolTest, TheStripsPreferencesOpensOneModelessSettingsWindowThatDeInitDeletesAtOnce) {
    ConfigStore store(config_.get());
    cg::Settings s = store.loadSettings();
    s.cliPath = (root_ / "no-such" / "chart-grabber-cli").string();
    s.stripOnChart = true; // these tests find the strip as a child of the canvas (the chart host)
    store.saveSettings(s);
    cg::ChartRecord r;
    r.id = "20261015-090000";
    r.name = "Resumable";
    r.sourceGuid = "{B}";
    r.bbox = {-1.5, 50.25, 2.125, 51.0};
    r.zooms = {8, 9};
    r.created = "2026-10-15T10:15:00";
    r.state = cg::ChartState::Interrupted;
    store.saveChart(r);
    std::ofstream(store.jobsDir() + "/" + r.id + "/job.ini") << "[Job]\n";
    pi_->OnToolbarToolCallback(7); // opens the main dialog
    wxWindow* resume = wxWindow::FindWindowByLabel("Resume");
    ASSERT_NE(resume, nullptr);
    wxCommandEvent press(wxEVT_BUTTON, resume->GetId());
    press.SetEventObject(resume);
    resume->GetEventHandler()->ProcessEvent(press);
    wxWindow* prefs = nullptr; // the strip's button, not the New chart page's
    for (wxWindow* child : frame_->GetChildren())
        if (dynamic_cast<ProgressStrip*>(child))
            prefs = wxWindow::FindWindowByLabel("Preferences...", child);
    ASSERT_NE(prefs, nullptr) << "the strip shows the start failure with Preferences...";
    ASSERT_EQ(SettingsDialog::shown(), nullptr);
    wxCommandEvent open(wxEVT_BUTTON, prefs->GetId());
    open.SetEventObject(prefs);
    prefs->GetEventHandler()->ProcessEvent(open);
    wxTheApp->ProcessPendingEvents(); // the strip runs the action with CallAfter
    SettingsDialog* dlg = SettingsDialog::shown();
    ASSERT_NE(dlg, nullptr) << "returned with the window shown";
    EXPECT_FALSE(dlg->IsModal());
    EXPECT_EQ(dlg->GetParent(), static_cast<wxWindow*>(frame_));
    prefs->GetEventHandler()->ProcessEvent(open); // a second press raises the same window
    wxTheApp->ProcessPendingEvents();
    EXPECT_EQ(SettingsDialog::shown(), dlg);
    int windows = 0;
    for (auto n = wxTopLevelWindows.GetFirst(); n; n = n->GetNext())
        windows += dynamic_cast<SettingsDialog*>(n->GetData()) ? 1 : 0;
    EXPECT_EQ(windows, 1) << "no second window";
    wxWeakRef<SettingsDialog> ref(dlg);
    pi_->DeInit();
    EXPECT_FALSE(ref) << "no idle ran in between";
    EXPECT_EQ(SettingsDialog::shown(), nullptr);
}

// The hatch setting saved from OpenCPN's Options > Plugins > Preferences (modal) and from the strip's
// Preferences... (modeless) reaches the area tool at once: off, then on again.
TEST_F(PluginToolTest, P0353TheHatchSettingSavedFromEitherPluginEntryReachesTheAreaToolAtOnce) {
    ConfigStore store(config_.get());
    cg::Settings s = store.loadSettings();
    s.cliPath = (root_ / "no-such" / "chart-grabber-cli").string();
    s.stripOnChart = true;
    store.saveSettings(s);
    cg::ChartRecord r;
    r.id = "20261015-090000";
    r.name = "Resumable";
    r.sourceGuid = "{B}";
    r.bbox = {-1.5, 50.25, 2.125, 51.0};
    r.zooms = {8, 9};
    r.created = "2026-10-15T10:15:00";
    r.state = cg::ChartState::Interrupted;
    store.saveChart(r);
    std::ofstream(store.jobsDir() + "/" + r.id + "/job.ini") << "[Job]\n";
    pi_->OnToolbarToolCallback(7);
    wxWindow* resume = wxWindow::FindWindowByLabel("Resume");
    ASSERT_NE(resume, nullptr);
    wxCommandEvent press(wxEVT_BUTTON, resume->GetId());
    press.SetEventObject(resume);
    resume->GetEventHandler()->ProcessEvent(press);
    wxWindow* prefs = nullptr;
    for (wxWindow* child : frame_->GetChildren())
        if (dynamic_cast<ProgressStrip*>(child))
            prefs = wxWindow::FindWindowByLabel("Preferences...", child);
    ASSERT_NE(prefs, nullptr);
    // Ticks the hatch box of the shown Settings window and presses OK.
    const auto saveHatch = [](bool on) {
        SettingsDialog* dlg = SettingsDialog::shown();
        ASSERT_NE(dlg, nullptr);
        auto* box = dynamic_cast<wxCheckBox*>(wxWindow::FindWindowByName("hatchCoverage", dlg));
        ASSERT_NE(box, nullptr);
        box->SetValue(on);
        wxCommandEvent ok(wxEVT_BUTTON, wxID_OK);
        ok.SetEventObject(dlg->FindWindow(wxID_OK));
        dlg->GetEventHandler()->ProcessEvent(ok);
    };
    for (const bool modal : {true, false}) {
        for (const bool on : {false, true}) {
            SCOPED_TRACE(std::string(modal ? "options entry " : "strip entry ") + (on ? "on" : "off"));
            ASSERT_NE(pi_->hatchOn(), on) << "the area tool starts on the other value";
            if (modal) {
                wxTheApp->CallAfter([&] { saveHatch(on); });
                pi_->ShowPreferencesDialog(frame_);
            } else {
                wxCommandEvent open(wxEVT_BUTTON, prefs->GetId());
                open.SetEventObject(prefs);
                prefs->GetEventHandler()->ProcessEvent(open);
                wxTheApp->ProcessPendingEvents();
                saveHatch(on);
            }
            EXPECT_EQ(pi_->hatchOn(), on);
            wxTheApp->ProcessIdle(); // the modeless window is deleted in idle
        }
    }
}

namespace {
// The source choice of the open main dialog: the last wxChoice below it (the route choice comes first); the
// weather layer choice and the two detail drop-downs of the Advanced fold
// are skipped.
wxChoice* sourceChoiceOf(wxWindow* w) {
    wxChoice* found = nullptr;
    for (wxWindow* c : w->GetChildren()) {
        if (auto* ch = dynamic_cast<wxChoice*>(c)) {
            if (ch->GetName() != "weatherLayer" && ch->GetName() != "leastDetail" &&
                ch->GetName() != "mostDetail")
                found = ch;
        } else if (auto* deeper = sourceChoiceOf(c))
            found = deeper;
    }
    return found;
}
} // namespace

// OK of the Settings window opened from the strip tells the open main dialog to read
// its sources again; Cancel does not.
TEST_F(PluginToolTest, TheStripsSettingsOkMakesTheOpenPageReadItsSourcesAgain) {
    std::unique_ptr<wxEventLoopBase> loop(wxApp::GetInstance()->GetTraits()->CreateEventLoop());
    wxEventLoopActivator active(loop.get());
    const auto runUntil = [&](const std::function<bool()>& done, int ms = 15000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (!done() && std::chrono::steady_clock::now() < deadline)
            loop->DispatchTimeout(20);
        return done();
    };
    const char* const kMapnik = "{D643C5A1-4331-4387-9BE2-DDDF185C117E}";
    const char* const kEsri = "{7B743985-BC5F-4AB6-8915-AC5DBBB8F552}";
    stub::Sources cli(root_);
    cli.records({{kMapnik, "", "OSM OpenStreetMap.org - MAPNIK", 3857, "ok", ""},
                 {kEsri, "", "ESRI ArcGIS.Imagery", 3857, "ok", ""}});
    ConfigStore store(config_.get());
    cg::Settings s = store.loadSettings();
    s.cliPath = cli.cli();
    s.stripOnChart = true; // these tests find the strip as a child of the canvas (the chart host)
    store.saveSettings(s);
    cg::ChartRecord r;
    r.id = "20261015-090000";
    r.name = "Resumable";
    r.sourceGuid = "{B}";
    r.bbox = {-1.5, 50.25, 2.125, 51.0};
    r.zooms = {8, 9};
    r.created = "2026-10-15T10:15:00";
    r.state = cg::ChartState::Interrupted;
    store.saveChart(r);
    std::ofstream(store.jobsDir() + "/" + r.id + "/job.ini") << "[Job]\n";
    pi_->OnToolbarToolCallback(7);
    MainDialog* main = nullptr;
    for (auto n = wxTopLevelWindows.GetFirst(); n; n = n->GetNext())
        if (auto* m = dynamic_cast<MainDialog*>(n->GetData()))
            main = m;
    ASSERT_NE(main, nullptr);
    wxChoice* choice = sourceChoiceOf(main);
    ASSERT_NE(choice, nullptr);
    ASSERT_TRUE(runUntil([&] { return choice->IsEnabled() && choice->GetCount() == 2; }));

    chmod(cli.cli().c_str(), 0644); // the start fails and the strip offers Preferences...
    wxWindow* resume = wxWindow::FindWindowByLabel("Resume");
    ASSERT_NE(resume, nullptr);
    wxCommandEvent press(wxEVT_BUTTON, resume->GetId());
    press.SetEventObject(resume);
    resume->GetEventHandler()->ProcessEvent(press);
    wxWindow* prefs = nullptr;
    ASSERT_TRUE(runUntil([&] {
        for (wxWindow* child : frame_->GetChildren())
            if (dynamic_cast<ProgressStrip*>(child))
                prefs = wxWindow::FindWindowByLabel("Preferences...", child);
        return prefs && prefs->IsShown();
    }));
    chmod(cli.cli().c_str(), 0755);
    cli.records({{kMapnik, "", "OSM OpenStreetMap.org - MAPNIK", 3857, "ok", ""}});
    for (const bool ok : {false, true}) {
        SCOPED_TRACE(ok ? "OK" : "Cancel");
        wxCommandEvent open(wxEVT_BUTTON, prefs->GetId());
        open.SetEventObject(prefs);
        prefs->GetEventHandler()->ProcessEvent(open);
        // the strip runs the action with CallAfter: wait for the Settings window
        ASSERT_TRUE(runUntil([] { return SettingsDialog::shown() != nullptr; })) << "no Settings window";
        SettingsDialog* dlg = SettingsDialog::shown();
        ASSERT_NE(dlg, nullptr);
        const int id = ok ? wxID_OK : wxID_CANCEL;
        wxCommandEvent e(wxEVT_BUTTON, id);
        e.SetEventObject(dlg->FindWindow(id));
        dlg->GetEventHandler()->ProcessEvent(e);
        if (ok) {
            EXPECT_TRUE(runUntil([&] { return choice->IsEnabled() && choice->GetCount() == 1; }));
        } else {
            // Absence-wait: Cancel must read nothing again; drain every pending event, then look.
            for (int i = 0; i < 1000 && loop->DispatchTimeout(20) == 1; ++i) {
            }
            EXPECT_EQ(choice->GetCount(), 2u) << "Cancel reads nothing again";
        }
        // the idle delete of the Settings window (shown() is false already after the Hide)
        EXPECT_TRUE(runUntil([] {
            for (auto n = wxTopLevelWindows.GetFirst(); n; n = n->GetNext())
                if (dynamic_cast<SettingsDialog*>(n->GetData()))
                    return false;
            return true;
        })) << "the Settings window stayed";
    }
}

// the CLI gets exactly one bundled --maps folder, the per-version one; stale folders beside it
// (an older Import leaves them) are never named. The stub prints the records it is given, so which GUID wins
// is shown by this argument list, not by the stub's output.
TEST_F(PluginToolTest, TheCliGetsOnlyTheVersionedBundledSourcesFolder) {
    std::unique_ptr<wxEventLoopBase> loop(wxApp::GetInstance()->GetTraits()->CreateEventLoop());
    wxEventLoopActivator active(loop.get());
    pi_->DeInit();
    const std::filesystem::path plug = root_ / "plugin";
    const std::string cur = std::string("sources-") + cg::kPluginVersionString;
    for (const char* d : {"sources", "sources-0.0.1", cur.c_str()}) {
        std::filesystem::create_directories(plug / "data" / d / "Sea" / "a.zmp");
        std::ofstream(plug / "data" / d / "Sea" / "a.zmp" / "params.txt")
            << "GUID={11111111-2222-3333-4444-555555555555}\nParentSubMenu=" << d << "\n";
    }
    ocpn_fake::dataDir = wxString::FromUTF8(plug.string());
    ASSERT_NE(pi_->Init(), 0);
    stub::Sources cli(root_);
    cli.records({{"{11111111-2222-3333-4444-555555555555}", "", "x", 3857, "ok", ""}});
    ConfigStore store(config_.get());
    cg::Settings s = store.loadSettings();
    s.cliPath = cli.cli();
    store.saveSettings(s);
    pi_->OnToolbarToolCallback(7);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (cli.argv().empty() && std::chrono::steady_clock::now() < deadline)
        loop->DispatchTimeout(20);
    ASSERT_FALSE(cli.argv().empty()) << "the CLI was not asked for sources";
    const std::string want = (plug / "data" / cur).string();
    for (const std::string& a : cli.argv()) {
        SCOPED_TRACE(a);
        EXPECT_NE(a.find(want), std::string::npos);
        EXPECT_EQ(a.find((plug / "data" / "sources").string() + " "), std::string::npos);
        EXPECT_EQ(a.find("sources-0.0.1"), std::string::npos);
        EXPECT_EQ(a.find("data/sources/"), std::string::npos);
        size_t n = 0;
        for (size_t at = a.find(plug.string()); at != std::string::npos; at = a.find(plug.string(), at + 1))
            ++n;
        EXPECT_EQ(n, 1u) << "exactly one bundled folder";
    }
}

// the plugin's own log file over Init / DeInit.
namespace {

std::string slurpFile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

// The file's lines without the 23-character stamp and its space (each line must carry a stamp).
std::vector<std::string> unstamped(const std::filesystem::path& p) {
    std::vector<std::string> lines;
    std::istringstream in(slurpFile(p));
    for (std::string line; std::getline(in, line);) {
        EXPECT_TRUE(std::regex_match(line, std::regex(R"(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3} .*)")))
            << line;
        lines.push_back(line.size() > 24 ? line.substr(24) : line);
    }
    return lines;
}

bool matches(const std::string& line, const std::string& re) {
    return std::regex_match(line, std::regex(re));
}

// Restores the fakes the log tests steer.
struct FakeReset {
    ~FakeReset() {
        ocpn_fake::contentScale = 1.0;
        ocpn_fake::chartbarHeight = 0;
        ocpn_fake::privateDataNull = false;
    }
};

} // namespace

TEST_F(PluginToolTest, InitStartsTheLogFileWithTheSupportHeaderAndDeInitEndsIt) {
    FakeReset reset;
    const auto logFile = root_ / "private" / "plugins" / "chartgrabber" / "chartgrabber.log";
    pi_->DeInit();
    std::filesystem::create_directories(logFile.parent_path());
    std::ofstream(logFile) << "old session\n";
    std::ofstream(logFile.string() + ".1") << "older session\n";
    const std::string cli = (root_ / "tile cli").string();
    std::ofstream(cli) << "#!/bin/sh\n";
    chmod(cli.c_str(), 0755);
    config_->Write("/Settings/ConfigVersionString", "Version 5.10.2 Build 2026-01-02");
    config_->Write("/Settings/OpenGL", "1");
    config_->Write("/PlugIns/ChartGrabber/CliPath", wxString::FromUTF8(cli));
    config_->Write("/PlugIns/ChartGrabber/StripOnChart",
                   7L); // invalid: the 8.7 line, before the settings line
    ocpn_fake::contentScale = 1.5;
    ocpn_fake::chartbarHeight = 37;
    ASSERT_NE(pi_->Init(), 0);

    EXPECT_FALSE(std::filesystem::exists(logFile.string() + ".1"));
    const std::vector<std::string> lines = unstamped(logFile);
    ASSERT_GE(lines.size(), 7u);
    EXPECT_TRUE(matches(lines[0], R"(Chart Grabber )" CG_VERSION_STRING
                                  R"(, library \S.* \(\d+ bytes, modified \d{4}-\d\d-\d\d \d\d:\d\d:\d\d\))"))
        << lines[0];
    EXPECT_TRUE(matches(
        lines[1],
        R"(OpenCPN \(config saved by\) Version 5\.10\.2 Build 2026-01-02, program /.+, plugin API 1\.18)"))
        << lines[1];
    // The run-time version drops a zero micro number ("wxWidgets 3.4" for 3.4.0); the built-with one keeps
    // it.
    EXPECT_TRUE(matches(lines[2], R"(wxWidgets 3\.\d+(\.\d+)*.* \(built with wxWidgets 3\.\d+\.\d+.*\))"))
        << lines[2];
#ifdef __WXGTK__
    const std::string display = "x11"; // the Xvfb the window tests run on
#else
    const std::string display = "unknown"; // only wxGTK tells X11 from Wayland
#endif
    EXPECT_TRUE(matches(
        lines[3],
        "display " + display +
            R"(, WAYLAND_DISPLAY (set|unset), GDK_BACKEND=\S+, OCPN_DISABLE_X11_GDK_BACKEND (set|unset), XDG_SESSION_TYPE=\S+, content scale 1\.50)"))
        << lines[3];
    EXPECT_EQ(lines[4], "OpenGL on");
    const wxSize client = frame_->GetClientSize();
    EXPECT_EQ(lines[5], std::string("canvases 1, primary canvas ") + std::to_string(client.x) + "x" +
                            std::to_string(client.y) + " px, chart bar 37 px");
    EXPECT_EQ(lines[6], "setting StripOnChart=7 is invalid; using 0");
    ASSERT_GE(lines.size(), 8u);
    EXPECT_EQ(lines[7], "settings: CLI " + cli + ", chart sources " + std::string(getenv("HOME")) +
                            std::string("/Charts/Chart sources, charts ") + std::string(getenv("HOME")) +
                            "/Charts/ChartGrabber, saved tiles " + (root_ / "private").string() +
                            "/plugins/chartgrabber/cache, progress on the chart off, debug off");
    EXPECT_EQ(lines[2].rfind("old", 0), std::string::npos);

    pi_->DeInit();
    EXPECT_EQ(unstamped(logFile).back(), "session end");
    ASSERT_NE(pi_->Init(), 0); // a new session starts a fresh file
    const std::vector<std::string> second = unstamped(logFile);
    EXPECT_TRUE(matches(second[0], "Chart Grabber .*"));
    EXPECT_EQ(std::count(second.begin(), second.end(), "session end"), 0);
}

// The "modified" stamp of the library line is the file's mtime in local time: the
// mtime is set through utimensat, the expectation is built from the same time_t.
TEST_F(PluginToolTest, TheHeaderLibraryLineShowsTheFileModificationTimeInLocalTime) {
#ifdef __APPLE__
    // struct stat names its times st_atimespec/st_mtimespec there, and the header line names the test
    // program rather than the library, which this test does not resolve.
    GTEST_SKIP() << "the library path of the plugin code is not known to the test on macOS";
#else
    const auto logFile = root_ / "private" / "plugins" / "chartgrabber" / "chartgrabber.log";
    pi_->DeInit();
    // The test binary holds the plugin code, so its file is the library the header line names.
    Dl_info where{};
    ASSERT_NE(dladdr(reinterpret_cast<void*>(&cg::writePluginLogHeader), &where), 0);
    const std::string exe = where.dli_fname;
    struct stat before{};
    ASSERT_EQ(stat(exe.c_str(), &before), 0);
    const timespec saved[2] = {before.st_atim, before.st_mtim};
    const std::time_t secs =
        1615000000 + 7; // 2021-03-06, the half second keeps the conversion error off the edge
    const timespec set[2] = {{secs, 500000000}, {secs, 500000000}};
    ASSERT_EQ(utimensat(AT_FDCWD, exe.c_str(), set, 0), 0);
    ASSERT_NE(pi_->Init(), 0);
    utimensat(AT_FDCWD, exe.c_str(), saved, 0);
    std::tm tm{};
    localtime_r(&secs, &tm);
    char want[32];
    std::strftime(want, sizeof want, "%Y-%m-%d %H:%M:%S", &tm);
    const std::vector<std::string> lines = unstamped(logFile);
    ASSERT_FALSE(lines.empty());
    EXPECT_NE(lines[0].find(std::string(", modified ") + want + ")"), std::string::npos)
        << lines[0] << " want " << want;
#endif
}

TEST_F(PluginToolTest, TheHeaderSaysOpenGlUnknownWithoutTheConfigKeyAndDebugOnWhenStored) {
    const auto logFile = root_ / "private" / "plugins" / "chartgrabber" / "chartgrabber.log";
    pi_->DeInit();
    config_->Write("/PlugIns/ChartGrabber/DebugLog", 1L);
    ASSERT_NE(pi_->Init(), 0);
    const std::vector<std::string> lines = unstamped(logFile);
    ASSERT_GE(lines.size(), 7u);
    EXPECT_EQ(lines[4], "OpenGL unknown");
    EXPECT_NE(lines[6].find(", debug on"), std::string::npos) << lines[6];
    EXPECT_TRUE(cg::pluginLogDebug());

    pi_->DeInit();
    config_->Write("/Settings/OpenGL", "0");
    ASSERT_NE(pi_->Init(), 0);
    EXPECT_EQ(unstamped(logFile)[4], "OpenGL off");
    pi_->DeInit();
    config_->Write("/Settings/OpenGL", "x");
    ASSERT_NE(pi_->Init(), 0);
    EXPECT_EQ(unstamped(logFile)[4], "OpenGL unknown");
}

TEST_F(PluginToolTest, WithoutAConfigObjectTheSettingsLineSaysSo) {
    const auto logFile = root_ / "private" / "plugins" / "chartgrabber" / "chartgrabber.log";
    pi_->DeInit();
    ocpn_fake::config = nullptr;
    ASSERT_NE(pi_->Init(), 0);
    const std::vector<std::string> lines = unstamped(logFile);
    ASSERT_GE(lines.size(), 7u);
    EXPECT_EQ(lines[4], "OpenGL unknown");
    EXPECT_EQ(lines[6], "settings: none (no OpenCPN config)");
}

TEST_F(PluginToolTest, ANullPrivateLocationWritesNoLogFileAndInitStillSucceeds) {
    FakeReset reset;
    pi_->DeInit();
    std::error_code ec;
    std::filesystem::remove_all(root_ / "private", ec);
    ocpn_fake::privateDataNull = true;
    ASSERT_NE(pi_->Init(), 0);
    EXPECT_EQ(cg::pluginLogPath(), "");
    pi_->DeInit();
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root_))
        EXPECT_NE(entry.path().filename(), "chartgrabber.log") << entry.path();
}

TEST_F(PluginToolTest, TheFirstOverlayCallOfEachKindWritesOneLine) {
    const auto logFile = root_ / "private" / "plugins" / "chartgrabber" / "chartgrabber.log";
    const auto count = [&](const std::string& text) {
        const std::vector<std::string> lines = unstamped(logFile);
        return std::count(lines.begin(), lines.end(), text);
    };
    wxBitmap bitmap(10, 10);
    wxMemoryDC dc(bitmap);
    PlugIn_ViewPort vp{};
    pi_->RenderOverlayMultiCanvas(dc, &vp, 0, OVERLAY_OVER_SHIPS);
    EXPECT_EQ(count("first chart draw: no OpenGL"), 1);
    pi_->RenderOverlayMultiCanvas(dc, &vp, 0, OVERLAY_OVER_SHIPS);
    EXPECT_EQ(count("first chart draw: no OpenGL"), 1);
    EXPECT_EQ(count("first chart draw: OpenGL"), 0);
    pi_->RenderGLOverlayMultiCanvas(nullptr, &vp, 0, OVERLAY_OVER_SHIPS);
    pi_->RenderGLOverlayMultiCanvas(nullptr, &vp, 0, OVERLAY_OVER_SHIPS);
    EXPECT_EQ(count("first chart draw: OpenGL"), 1);
}

// OpenCPN sends position fixes (the heartbeat of the frame-timer watch) only to a plugin with this flag; the
// call itself changes nothing visible.
TEST_F(PluginToolTest, InitAsksForNmeaEventsAndAPositionFixChangesNothing) {
    EXPECT_NE(caps_ & WANTS_NMEA_EVENTS, 0);
    PlugIn_Position_Fix_Ex fix{};
    LogCapture log;
    EXPECT_NO_THROW(pi_->SetPositionFixEx(fix));
    EXPECT_TRUE(log.lines.empty());
}

// The version OpenCPN reports (hand-made message text) decides whether a stale file may be dropped.
TEST_F(PluginToolTest, TheOpenCpnConfigMessageSetsTheDropSeamAndOtherMessagesDoNot) {
    const auto msg = [](int minor) {
        return wxString::Format("{\"OpenCPN Version Major\": 5, \"OpenCPN Version Minor\": %d}", minor);
    };
    EXPECT_NE(caps_ & WANTS_PLUGIN_MESSAGING, 0);
    staleDropAllowed() = false;
    wxString id = "OpenCPN Config", body = msg(10);
    pi_->SetPluginMessage(id, body);
    EXPECT_TRUE(staleDropAllowed());
    wxString other = "SOMETHING_ELSE", body14 = msg(14);
    pi_->SetPluginMessage(other, body14);
    EXPECT_TRUE(staleDropAllowed());
    pi_->SetPluginMessage(id, body14);
    EXPECT_FALSE(staleDropAllowed());
    staleDropAllowed() = false;
}

// The edge line of the chosen source reaches the chart through the plugin's overlay draw, in the grey of the
// colour scheme OpenCPN reports (the hatch is drawn in OpenGL only and is not read back here).
TEST_F(PluginToolTest, TheCoverageEdgeOnTheChartFollowsTheColourScheme) {
    std::unique_ptr<wxEventLoopBase> loop(wxApp::GetInstance()->GetTraits()->CreateEventLoop());
    wxEventLoopActivator active(loop.get());
    const char* const kEsri = "{7B743985-BC5F-4AB6-8915-AC5DBBB8F552}";
    std::ofstream(plugDir_ + "/data/source-bounds.conf", std::ios::binary)
        << "format\t1\n"
        << kEsri << "\tsingle\t8\t47\t14\t53\n";
    stub::Sources cli(root_);
    cli.records({{kEsri, "", "ESRI ArcGIS.Imagery", 3857, "ok", ""}});
    ConfigStore store(config_.get());
    cg::Settings s = store.loadSettings();
    s.cliPath = cli.cli();
    store.saveSettings(s);
    pi_->OnToolbarToolCallback(7);
    MainDialog* main = nullptr;
    for (auto n = wxTopLevelWindows.GetFirst(); n; n = n->GetNext())
        if (auto* m = dynamic_cast<MainDialog*>(n->GetData()))
            main = m;
    ASSERT_NE(main, nullptr);
    wxChoice* choice = sourceChoiceOf(main);
    ASSERT_NE(choice, nullptr);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while ((!choice->IsEnabled() || choice->GetCount() != 1) && std::chrono::steady_clock::now() < deadline)
        loop->DispatchTimeout(20);
    ASSERT_EQ(choice->GetCount(), 1u);

    // lon 10 / lat 50 is the canvas centre (100,100) of the fake projection, 10 pixels per degree: the left
    // edge of the box (lon 8) is x 80.
    PlugIn_ViewPort vp{};
    vp.clat = 50;
    vp.clon = 10;
    vp.view_scale_ppm = 10;
    vp.pix_width = vp.pix_height = 200;
    vp.bValid = true;
    const auto edgeGrey = [&] {
        wxBitmap bitmap(200, 200, 24);
        wxMemoryDC dc(bitmap);
        dc.SetBackground(*wxWHITE_BRUSH);
        dc.Clear();
        EXPECT_TRUE(pi_->RenderOverlayMultiCanvas(dc, &vp, 0, OVERLAY_LEGACY));
        dc.SelectObject(wxNullBitmap);
        const wxImage img = bitmap.ConvertToImage();
        for (int x = 79; x <= 81; ++x)
            if (img.GetRed(x, 100) != 255)
                return int(img.GetRed(x, 100));
        return -1;
    };
    EXPECT_EQ(edgeGrey(), 48);
    pi_->SetColorScheme(PI_GLOBAL_COLOR_SCHEME_DUSK);
    EXPECT_EQ(edgeGrey(), 184);
    pi_->SetColorScheme(PI_GLOBAL_COLOR_SCHEME_NIGHT);
    EXPECT_EQ(edgeGrey(), 106);
}
