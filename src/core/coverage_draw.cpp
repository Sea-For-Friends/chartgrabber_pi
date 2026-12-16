// SPDX-License-Identifier: GPL-3.0-or-later
#include "coverage_draw.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace cg {

std::vector<BBox> splitAtAntimeridian(const BBox& box) {
    if (box.west <= box.east)
        return {box};
    return {{box.west, box.south, 180.0, box.north}, {-180.0, box.south, box.east, box.north}};
}

std::vector<BBox> splitAtLongitude(const BBox& box, double lon, double gap) {
    if (box.west < lon && lon < box.east)
        return {{box.west, box.south, std::max(box.west, lon - gap), box.north},
                {std::min(box.east, lon + gap), box.south, box.east, box.north}};
    BBox b = box;
    if (box.west == lon)
        b.west = std::min(box.east, lon + gap);
    else if (box.east == lon)
        b.east = std::max(box.west, lon - gap);
    return {b};
}

std::vector<PixSegment> hatchOutside(int width, int height, const std::vector<PixRect>& holes,
                                     double spacing) {
    std::vector<PixSegment> out;
    if (width <= 0 || height <= 0 || spacing <= 0)
        return out;
    const double step = spacing * std::sqrt(2.0); // x + y = c, one line per step of c
    std::vector<std::pair<double, double>> cuts;
    for (double c = step; c < width + height; c += step) {
        const double xa = std::max(0.0, c - height), xb = std::min<double>(width, c);
        cuts.clear();
        for (const PixRect& h : holes) { // y = c - x lies in [y0, y1] for x in [c - y1, c - y0]
            const double a = std::max({h.x0, c - h.y1, xa}), b = std::min({h.x1, c - h.y0, xb});
            if (a < b)
                cuts.emplace_back(a, b);
        }
        std::sort(cuts.begin(), cuts.end());
        double x = xa;
        for (const auto& [a, b] : cuts) {
            if (a > x)
                out.push_back({x, c - x, a, c - a});
            x = std::max(x, b);
        }
        if (x < xb)
            out.push_back({x, c - x, xb, c - xb});
    }
    return out;
}

} // namespace cg
