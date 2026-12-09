#pragma once
// bro.eye.marks: check a view's own account of what it drew against the
// pixels. A view (a chart, a map, a diagram on a canvas) declares its marks
// as rects in CSS px; each is judged present (enough pixels of its colour in
// its rect), visible (it stands out from the pixels just outside its rect),
// and, for labels, clear of the other labels.

#include "eye/eye_types.h"

#include <string>
#include <vector>

namespace bro::eye {

struct EyeMark {
    std::string id;
    std::string kind = "mark";   // "mark" | "label"
    EyeRect rect;                // CSS px, before rotation
    double angleDeg = 0.0;       // rotation of rect about (originX, originY), counter-clockwise on screen
    double originX = 0.0, originY = 0.0;
    bool hasColor = false;
    uint8_t r = 0, g = 0, b = 0; // declared fill (marks) or ink (labels)
};

struct EyeMarksOptions {
    double scale = 1.0;          // frame px per CSS px
    double colorTolerance = 12.0;// Oklab deltaE*100 within which a pixel is "the mark's colour"
    double minAreaPx = 2.0;      // frame px of the mark's colour for it to be present
    double minDeltaE = 6.0;      // deltaE*100 between the mark and its surround to be visible
    double minExtentPx = 2.0;    // frame px: the thinner side of the mark's pixels, below which it reads as nothing
    double ringPx = 3.0;         // width of the surround sampled, in frame px
    double minLabelOverlap = 0.15;// fraction of the smaller label covered to count a clash
};

struct EyeMarkResult {
    std::string id;
    std::string kind;
    bool present = false;
    bool visible = false;
    double areaPx = 0.0;         // frame px matching the declared colour (or differing from the surround)
    double coverage = 0.0;       // areaPx / rect area in frame px
    double deltaE = 0.0;         // mark vs surround, *100
    double extentPx = 0.0;       // thinner side of the bounding box of the mark's pixels, frame px
    bool clipped = false;        // part of the rect lies outside the frame
    std::vector<std::string> overlaps; // labels: ids of labels it clashes with
};

struct EyeMarksResult {
    bool ok = true;
    int marks = 0;
    int missing = 0;             // not present
    int invisible = 0;           // present but not distinguishable from the surround
    int labelClashes = 0;        // label pairs overlapping
    std::vector<EyeMarkResult> results;
};

EyeMarksResult checkMarks(const EyeImageView& img, const std::vector<EyeMark>& marks, const EyeMarksOptions& opts);

}  // namespace bro::eye
