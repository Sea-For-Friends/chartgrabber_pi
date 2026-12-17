// SPDX-License-Identifier: GPL-3.0-or-later
#include "queue_list.h"

#include "guard.h"
#include "look.h"
#include "messages.h"

#include <wx/dcclient.h>
#include <wx/sizer.h>

#include <algorithm>

namespace {

constexpr int kXDip = 24;      // the X is this square (Look::minControlHeight() in touch mode)
constexpr int kSourceDip = 90; // the source column
constexpr int kSizeDip = 100;  // the size / state column

// A small flat X in the text colour: no system button, so the Look decides every colour.
class XButton : public wxWindow {
public:
    XButton(wxWindow* parent, int side) : wxWindow(parent, wxID_ANY, wxDefaultPosition, wxSize(side, side)) {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
            wxPaintDC dc(this);
            dc.SetBackground(wxBrush(GetBackgroundColour()));
            dc.Clear();
            const wxSize size = GetClientSize();
            const int arm = std::min(size.x, size.y) / 4;
            const wxPoint mid(size.x / 2, size.y / 2);
            dc.SetPen(wxPen(GetForegroundColour(), std::max(FromDIP(2), 1)));
            dc.DrawLine(mid.x - arm, mid.y - arm, mid.x + arm, mid.y + arm);
            dc.DrawLine(mid.x - arm, mid.y + arm, mid.x + arm, mid.y - arm);
        });
        Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent&) { pressed_ = true; });
        Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& e) {
            const bool click = pressed_ && GetClientRect().Contains(e.GetPosition());
            pressed_ = false;
            if (click && onClick)
                onClick();
        });
    }
    std::function<void()> onClick;
    bool AcceptsFocus() const override { return false; }

private:
    bool pressed_ = false;
};

} // namespace

QueueList::QueueList(wxWindow* parent, const Look& look)
    : wxScrolledWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL | wxTAB_TRAVERSAL),
      look_(look) {
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
        wxPaintDC dc(this);
        dc.SetBackground(wxBrush(GetBackgroundColour()));
        dc.Clear();
    });
    SetSizer(new wxBoxSizer(wxVERTICAL));
    Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) { cg::guarded("queue key", [&] { onKey(e); }); });
    Bind(wxEVT_CONTEXT_MENU, [this](wxContextMenuEvent& e) {
        cg::guarded("queue menu", [&] {
            // a right click comes from a row's window; the Menu key from the list itself (the selected row)
            const int at =
                e.GetEventObject() == this ? selected_ : indexOf(wxDynamicCast(e.GetEventObject(), wxWindow));
            if (at >= 0)
                showMenu(at);
        });
    });
    Bind(wxEVT_SIZE, [this](wxSizeEvent& e) {
        e.Skip();
        const bool wide = GetClientSize().x >= FromDIP(kNarrowDip);
        if (wide == sourceShown_)
            return;
        sourceShown_ = wide;
        for (const Ui& ui : ui_)
            ui.source->Show(wide);
        layoutRows();
    });
    SetMinSize(wxSize(FromDIP(kMinWidthDip), -1));
}

void QueueList::setColours(const wxColour& bg, const wxColour& fg) {
    bg_ = bg;
    fg_ = fg;
    SetBackgroundColour(bg);
    SetForegroundColour(fg);
    for (Ui& ui : ui_)
        applyColours(ui);
    Refresh();
}

void QueueList::applyColours(Ui& ui) {
    for (wxWindow* w : {static_cast<wxWindow*>(ui.panel), static_cast<wxWindow*>(ui.name),
                        static_cast<wxWindow*>(ui.source), static_cast<wxWindow*>(ui.size), ui.x}) {
        w->SetBackgroundColour(bg_);
        w->SetForegroundColour(fg_);
    }
    ui.panel->Refresh();
}

void QueueList::setRows(std::vector<QueueRow> rows) {
    std::string keep;
    if (selected_ >= 0 && selected_ < static_cast<int>(rows_.size()))
        keep = rows_[selected_].id;
    rows_ = std::move(rows);
    selected_ = -1;
    for (size_t i = 0; i < rows_.size(); ++i)
        if (!keep.empty() && rows_[i].id == keep)
            selected_ = static_cast<int>(i);
    rebuild();
}

void QueueList::rebuild() {
    wxSizer* column = GetSizer();
    column->Clear(true); // deletes the row panels and their children
    ui_.clear();
    const int minHeight = look_.minControlHeight();
    const int side = std::max(minHeight, FromDIP(kXDip));
    rowHeight_ = side + FromDIP(4);
    for (size_t i = 0; i < rows_.size(); ++i) {
        const QueueRow& r = rows_[i];
        Ui ui;
        ui.panel = new wxPanel(this);
        ui.panel->SetBackgroundStyle(wxBG_STYLE_PAINT);
        const auto ellipsized = [&](const wxString& text) {
            return new wxStaticText(ui.panel, wxID_ANY, text, wxDefaultPosition, wxDefaultSize,
                                    wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE);
        };
        ui.name = ellipsized(r.name);
        ui.name->SetToolTip(r.name);
        ui.name->SetMinSize(wxSize(FromDIP(kNameMinDip), -1));
        ui.source = ellipsized(r.source);
        ui.source->SetMinSize(wxSize(FromDIP(kSourceDip), -1));
        ui.source->Show(sourceShown_);
        ui.size = ellipsized(queueRowSizeText(r.bytes, r.running));
        ui.size->SetMinSize(wxSize(FromDIP(kSizeDip), -1));
        auto* x = new XButton(ui.panel, side);
        ui.x = x;
        const wxString tip = r.running ? stopThisChartTipText() : removeFromQueueText();
        x->SetToolTip(tip);
        x->SetName(tip); // the accessible name
        x->Show(r.removable);
        x->onClick = [this, r] { cg::guarded("queue x", [&] { activate(r); }); };
        auto* row = new wxBoxSizer(wxHORIZONTAL);
        row->Add(ui.name, 1, wxALIGN_CENTER_VERTICAL | wxLEFT, 4);
        row->Add(ui.source, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 6);
        row->Add(ui.size, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 6);
        row->Add(x, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRESERVE_SPACE_EVEN_IF_HIDDEN, 6);
        ui.panel->SetSizer(row);
        ui.panel->SetMinSize(wxSize(-1, rowHeight_));
        const int index = static_cast<int>(i);
        ui.panel->Bind(wxEVT_PAINT, [panel = ui.panel, this, index](wxPaintEvent&) {
            wxPaintDC dc(panel);
            dc.SetBackground(wxBrush(panel->GetBackgroundColour()));
            dc.Clear();
            if (index == selected_) { // the Look's text colour, never the system selection colour
                dc.SetPen(wxPen(panel->GetForegroundColour()));
                dc.SetBrush(*wxTRANSPARENT_BRUSH);
                dc.DrawRectangle(panel->GetClientRect());
            }
        });
        for (wxWindow* w : {static_cast<wxWindow*>(ui.panel), static_cast<wxWindow*>(ui.name),
                            static_cast<wxWindow*>(ui.source), static_cast<wxWindow*>(ui.size)})
            w->Bind(wxEVT_LEFT_DOWN, [this, index](wxMouseEvent&) {
                select(index);
                SetFocus();
            });
        applyColours(ui);
        column->Add(ui.panel, 0, wxEXPAND);
        ui_.push_back(ui);
    }
    SetScrollRate(0, std::max(rowHeight_, 1));
    fitHeight();
}

void QueueList::setRowsShown(int n) {
    if (n == rowsShown_)
        return; // the strip asks on every placement
    rowsShown_ = n;
    fitHeight();
}

void QueueList::fitHeight() {
    const int visible = std::min(static_cast<int>(rows_.size()), rowsShown_);
    SetMinSize(wxSize(FromDIP(kMinWidthDip), std::max(visible, 1) * rowHeight_));
    layoutRows();
}

void QueueList::layoutRows() {
    Layout();
    GetSizer()->FitInside(this);
}

void QueueList::select(int index) {
    if (index == selected_)
        return;
    const int old = selected_;
    selected_ = index;
    for (int i : {old, index})
        if (i >= 0 && i < static_cast<int>(ui_.size()))
            ui_[i].panel->Refresh();
    if (index < 0 || index >= static_cast<int>(ui_.size()))
        return;
    int first = 0, unused = 0;
    GetViewStart(&unused, &first); // scroll units are rows
    const int visible = std::max(GetClientSize().y / std::max(rowHeight_, 1), 1);
    if (index < first)
        Scroll(0, index);
    else if (index >= first + visible)
        Scroll(0, index - visible + 1);
}

// The X, the menu item and Delete: after the event, because the rows are rebuilt by what they call.
void QueueList::activate(const QueueRow& row) {
    if (row.running && !row.removable)
        return; // a running "Update all weather charts": its own Stop applies
    if (row.running)
        CallAfter([this] {
            if (onStopNext)
                onStopNext();
        });
    else
        CallAfter([this, id = row.id] {
            if (onRemove)
                onRemove(id);
        });
}

void QueueList::showMenu(int index) {
    if (index < 0 || index >= static_cast<int>(rows_.size()))
        return;
    const QueueRow row = rows_[index];
    if (row.running && !row.removable)
        return;
    select(index);
    wxMenu menu;
    wxMenuItem* item = menu.Append(wxID_ANY, row.running ? stopAndStartNextText() : removeFromQueueText());
    menu.Bind(
        wxEVT_MENU, [this, row](wxCommandEvent&) { cg::guarded("queue menu item", [&] { activate(row); }); },
        item->GetId());
    if (menuForTest)
        menuForTest(menu);
    else
        PopupMenu(&menu);
}

void QueueList::onKey(wxKeyEvent& e) {
    const int count = static_cast<int>(rows_.size());
    switch (e.GetKeyCode()) {
    case WXK_UP:
        select(selected_ < 0 ? count - 1 : std::max(selected_ - 1, 0));
        return;
    case WXK_DOWN:
        select(std::min(selected_ + 1, count - 1));
        return;
    case WXK_DELETE:
#ifdef __WXOSX__
    case WXK_BACK:
#endif
        if (selected_ >= 0 && selected_ < count && !rows_[selected_].running) // stopping stays deliberate
            activate(rows_[selected_]);
        return;
    default:
        e.Skip();
    }
}

int QueueList::indexOf(wxWindow* from) const {
    for (; from && from != this; from = from->GetParent())
        for (size_t i = 0; i < ui_.size(); ++i)
            if (ui_[i].panel == from)
                return static_cast<int>(i);
    return -1;
}
