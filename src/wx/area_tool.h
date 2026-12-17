// SPDX-License-Identifier: GPL-3.0-or-later
// The area tool: remembers the viewport of
// every canvas, takes the current view, draws a rectangle by mouse drag or by two taps, and outlines the
// shown area. GUI thread only. Mouse event pixels are canvas client pixels in
// logical (DIP) units; PlugIn_ViewPort, GetCanvasLLPix and GetCanvasPixLL use physical pixels = logical x
// OCPN_GetDisplayContentScaleFactor().
#pragma once

#include "coverage_draw.h"
#include "geo_math.h"
#include "plugin_conf.h"
#include "types.h"

#include <wx/colour.h>
#include <wx/dc.h>
#include <wx/event.h>
#include <wx/gdicmn.h>

#include <array>
#include <cstdint> // ocpn_plugin.h uses uint8_t / uint64_t without including it
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include <ocpn_plugin.h>

// normalizeBox of the two corners; an AreaError is logged ("ChartGrabber: area error: <name>") and
// nothing is returned. Used for the current view and for a drawn rectangle.
// On an AreaError *error is set when error != nullptr.
std::optional<cg::BBox> checkedBox(cg::LatLon a, cg::LatLon b, cg::AreaError* error = nullptr);

class AreaTool {
public:
    // outline: colour of the outline now (Look::outline()); touch: Look::touch(). Both are called on
    // every use. Both are plain callbacks.
    AreaTool(std::function<wxColour()> outline, std::function<bool()> touch);

    void rememberViewport(int canvasIndex, const PlugIn_ViewPort& vp);
    // Viewport of the focus canvas (PluginGetFocusCanvas() against GetCanvasByIndex(i)); canvas 0 when the
    // focus canvas is none of them; nullopt when that canvas has not been drawn yet.
    std::optional<PlugIn_ViewPort> focusViewport() const;

    // Starts drawing; done gets the box (outline kept) or nullopt (cancelled). A running drawing is
    // cancelled.
    void startDrawing(std::function<void(std::optional<cg::BBox>)> done);
    bool drawing() const { return drawing_; }
    bool onMouse(wxMouseEvent& event); // true = consumed

    void setShownArea(std::optional<cg::BBox> box);
    // The coverage of the chosen source, drawn with the outline: the edge line of every box, and in OpenGL
    // the hatch outside the box of a single-box source. nullopt: nothing.
    void setCoverage(std::optional<cg::SourceCoverage> coverage);
    // The hatch outside the coverage on or off (the edge line stays); the next repaint shows it.
    void setHatch(bool on);
    bool hatch() const { return hatch_; }
    void drawDC(wxDC& dc, PlugIn_ViewPort& vp) const;
    void drawGL(PlugIn_ViewPort& vp) const;

    // Cancels a running drawing with done(nullopt) (Cancel button of the hint bar, DeInit).
    void cancel() { finish(std::nullopt); }
    // A running drawing ends WITHOUT calling done (its owner is going away); the shown area is unchanged.
    void abandon();

    // Called from onMouse when the second tap / the drag gives an AreaError, after the first corner was
    // cleared and the canvases refreshed; the tool stays in drawing mode. Empty: nothing.
    std::function<void(cg::AreaError)> onAreaError;
    // Colours of the coverage edge line and hatch now (Look::coverageEdge / coverageHatch); empty: day greys.
    std::function<wxColour()> coverageEdge, coverageHatch;

private:
    static constexpr int kTapPx = 5;     // a move of fewer pixels is a tap
    static constexpr int kCrossArm = 8;  // half length of the first-corner cross, px
    static constexpr int kLineWidth = 2; // px
    static constexpr double kHatchSpacingPx = 10;
    static constexpr double kWrapGapDeg =
        1e-7; // clearance of a piece from the longitude where the view wraps
    static constexpr unsigned char kHatchAlpha = 115; // 45 %

    void finish(std::optional<cg::BBox> box);
    void refreshAll() const;
    cg::LatLon latLonAt(const wxPoint& p) const; // canvas pressCanvas_, its remembered viewport
    // Outline polygon and cross of one canvas, in pixels of that canvas's viewport.
    struct Shapes {
        std::vector<std::array<wxPoint, 4>> box;     // the outline cut where the view wraps: one or two quads
        std::optional<std::array<wxPoint, 4>> cross; // two segments: p0-p1, p2-p3
    };
    Shapes shapes(PlugIn_ViewPort& vp) const;
    // A box cut at the 180th meridian and at the longitude opposite the view centre, where the projection
    // wraps.
    static std::vector<cg::BBox> viewPieces(const cg::BBox& whole, const PlugIn_ViewPort& vp);
    // Coverage in pixels of one canvas: the edge polygon of every box (split at the 180th meridian), and
    // the rectangles to leave out of the hatch (single-box sources only).
    struct CoveragePx {
        std::vector<std::array<wxPoint, 4>> edges;
        std::vector<cg::PixRect> holes;
        bool hatch = false;
    };
    CoveragePx coveragePx(PlugIn_ViewPort& vp) const;

    std::function<wxColour()> outline_;
    std::function<bool()> touch_;
    std::function<void(std::optional<cg::BBox>)> done_;
    std::map<int, PlugIn_ViewPort> viewports_;
    std::optional<cg::BBox> shown_; // outline kept after a drawing / set by the New chart page
    std::optional<cg::SourceCoverage> coverage_;
    std::optional<cg::BBox> live_;    // outline while dragging
    std::optional<cg::LatLon> first_; // first tap corner (cross)
    bool drawing_ = false;
    bool hatch_ = true;    // setHatch
    bool pressed_ = false; // left button down in drawing mode
    int pressCanvas_ = 0;
    wxPoint pressPx_;
    cg::LatLon pressLL_;
};
