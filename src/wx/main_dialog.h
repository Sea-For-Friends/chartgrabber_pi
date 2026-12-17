// SPDX-License-Identifier: GPL-3.0-or-later
// The main dialog of Chart Grabber: modeless, owned by the plugin (deleted only in DeInit). Pages New chart /
// My charts. GUI thread only. New chart: always its best size, not resizable. My charts: a fixed width; the
// user may drag it taller (up to the screen) and the list takes the height; the height is not kept across a
// page switch.
#pragma once

#include "progress_strip.h"
#include "types.h"

#include <wx/dialog.h>
#include <wx/simplebook.h>
#include <wx/tglbtn.h>
#include <wx/weakref.h>

#include <optional>

class AreaTool;
class ConfigStore;
class JobController;
class Look;
class MyChartsPanel;
class NewChartPanel;

class MainDialog : public wxDialog {
public:
    MainDialog(wxWindow* parent, ConfigStore& config, const Look& look, AreaTool& area, JobController& jobs);
    ~MainDialog() override; // abandons a drawing, deletes the pages first, then the hint strip

    void showNewChart(cg::AreaKind kind, std::optional<cg::BBox> box); // a running drawing is abandoned
    void present();                                                    // toolbar on an existing dialog
    void drawArea();
    void showMyCharts();
    void chartsChanged(); // JobController::onChartsChanged relay
    void queueChanged();  // JobController::onQueueChanged relay: the page checks and the rows run again
    void busyChanged(bool busy); // JobController::onBusyChanged relay
    void fitScreen(int decoration,
                   const wxRect& work); // px; caps the New chart body, then moves the frame inside work
    void settingsSaved();               // OK of the strip's Settings window: the page reads its sources again

private:
    int measuredDecoration() const;
    void applyCap();
    MyChartsPanel* myCharts() const;
    void fitPage(); // the best size of the page shown; My charts also gets its resize limits
    void hideDialog();
    void selectPage(int page); // 0 New chart, 1 My charts
    void endDrawing();
    void showHint(const wxString& text);
    wxWindow* makeMyChartsPage(wxWindow* parent); // an empty panel
    void refreshMyCharts();                       // empty
    void refreshMyChartsIfDirty();                // a refresh was skipped while the dialog was hidden
    bool myChartsDirty_ = false;

    ConfigStore& config_;
    const Look& look_;
    AreaTool& area_;
    JobController& jobs_;
    int lookToken_ = 0;
    int tabsHeight_ = 0;
    int cap_ = 0;
    int capWidth_ = 0;
    int screenHeight_ = 0; // 0 = unknown
    bool touch_ = false;
    bool closing_ = false;
    wxToggleButton* newChartButton_ = nullptr;
    wxToggleButton* myChartsButton_ = nullptr;
    wxSimplebook* pages_ = nullptr;
    NewChartPanel* newChart_ = nullptr;
    wxWindow* myChartsPage_ = nullptr;
    wxWeakRef<ProgressStrip> hint_; // Role::Hint on the canvas, created on the first drawArea()
};
