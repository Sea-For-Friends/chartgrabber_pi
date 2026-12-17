// SPDX-License-Identifier: GPL-3.0-or-later
// The download queue as a short list of rows in the progress strip's Details fold: the running chart and the
// waiting ones, each with a small X; GUI thread only.
#pragma once

#include "queue_row.h"

#include <wx/colour.h>
#include <wx/menu.h>
#include <wx/panel.h>
#include <wx/scrolwin.h>
#include <wx/stattext.h>

#include <functional>
#include <string>
#include <vector>

class Look;

class QueueList : public wxScrolledWindow {
public:
    static constexpr int kRowsShown = 3;     // rows visible before the list scrolls
    static constexpr int kRowsShownLow = 2;  // on a screen too low for the fold
    static constexpr int kNarrowDip = 420;   // under this width the source column goes
    static constexpr int kNameMinDip = 140;  // the name column keeps at least this
    static constexpr int kMinWidthDip = 280; // the width the list asks of the strip
    QueueList(wxWindow* parent, const Look& look);

    // Replaces the rows (the selection stays on the same id when it is still there).
    void setRows(std::vector<QueueRow> rows);
    const std::vector<QueueRow>& rows() const { return rows_; }
    // How many rows are visible at most (kRowsShown or kRowsShownLow); the list is that many rows high, or
    // fewer when it has fewer rows.
    void setRowsShown(int n);
    int rowsShown() const { return rowsShown_; }
    int rowHeight() const { return rowHeight_; }
    int selected() const { return selected_; } // row index, -1 = none
    void setColours(const wxColour& bg, const wxColour& fg);
    bool sourceShown() const { return sourceShown_; }

    // The X of a row, the menu item and the Delete key call these (after the event that caused them, so the
    // rows may be rebuilt inside): a waiting row asks to be removed by its id, the running row to stop and
    // start the next.
    std::function<void(const std::string& id)> onRemove;
    std::function<void()> onStopNext;
    // Test seam: receives the context menu instead of it being popped up.
    static inline std::function<void(wxMenu&)> menuForTest;

    bool AcceptsFocus() const override { return true; }

private:
    struct Ui { // the windows of one row; children of the list
        wxPanel* panel;
        wxStaticText *name, *source, *size;
        wxWindow* x;
    };
    void rebuild();
    void fitHeight();
    void layoutRows();
    void select(int index);
    void activate(const QueueRow& row);
    void showMenu(int index);
    void onKey(wxKeyEvent& e);
    int indexOf(wxWindow* from) const;
    void applyColours(Ui& ui);

    const Look& look_;
    std::vector<QueueRow> rows_;
    std::vector<Ui> ui_;
    int rowsShown_ = kRowsShown;
    int rowHeight_ = 0;
    int selected_ = -1;
    bool sourceShown_ = true;
    wxColour bg_, fg_;
};
