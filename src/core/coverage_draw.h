// SPDX-License-Identifier: GPL-3.0-or-later
// Geometry of the temporary source-coverage drawing: boxes across the 180th meridian, and the hatch lines
// that fill a pixel rectangle except for the holes. No wx, no drawing.
#pragma once

#include "types.h"

#include <vector>

namespace cg {

// A box with west > east crosses the 180th meridian: it becomes [west, 180] and [-180, east]. Any other
// box is returned as it is.
std::vector<BBox> splitAtAntimeridian(const BBox& box);

struct PixRect {
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0; // x0 <= x1, y0 <= y1; screen pixels, y down
};
struct PixSegment {
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

// Hatch lines rising to the right at 45 degrees, `spacing` pixels apart (measured across the lines), over the
// rectangle 0..width x 0..height, with the parts inside any of the holes left out. Cost: one line per
// spacing * sqrt(2) pixels of width + height, each cut by every hole.
std::vector<PixSegment> hatchOutside(int width, int height, const std::vector<PixRect>& holes,
                                     double spacing);

} // namespace cg
