#pragma once

// Internal declarations of bro.verify.proveLayout / repairLayout:
//   host_verify_layout_model.cpp   the container model (sizes read from computed style and
//                                  htmlayout's intrinsic widths) and CSS flex / grid sizing
//                                  evaluated at one (width, font scale)
//   host_verify_layout_content.cpp the items' content widths by font scale
//   host_verify_layout_checks.cpp  each check decided over the whole width x font-scale box
//   host_verify_layout_tree.cpp    text metrics, nested containers, @media regimes
//   host_verify_layout.cpp         contrast, repair, and the JS surface

#include "bronze_host/host_verify.h"
#include "dom/element.h"

#include <brothemes/color.h>

#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace htmlayout::layout { struct LayoutNode; }

namespace bro::bronze_host::verify_layout_detail {

constexpr double kInf = std::numeric_limits<double>::infinity();

// A linear function c + w*W + f*F of the container's border-box width W and the font scale F.
struct Lin {
    double c = 0.0, w = 0.0, f = 0.0;
    double at(double W, double F) const { return c + w * W + f * F; }
};
inline Lin operator+(Lin a, Lin b) { return {a.c + b.c, a.w + b.w, a.f + b.f}; }
inline Lin operator-(Lin a, Lin b) { return {a.c - b.c, a.w - b.w, a.f - b.f}; }
inline Lin operator*(double k, Lin a) { return {k * a.c, k * a.w, k * a.f}; }
inline Lin constLin(double v) { return {v, 0.0, 0.0}; }

struct LayoutProveConfig {
    double widthMin = 320.0;
    double widthMax = 1440.0;
    double fontScaleMin = 1.0;
    double fontScaleMax = 1.0;
    double minItemWidth = 0.0;
    double minApca = 0.0;
    double minWcag = 0.0;
    int maxWrapLines = 0;         // 0 = disabled
    bool checkOverflow = true;
    bool checkOverlap = true;
    bool checkTextOverflow = true;
    bool recursive = true;        // prove nested flex/grid containers
    bool checkMedia = true;       // partition [widthMin, widthMax] across @media breakpoints
    std::vector<double> extraBreakpoints;
    // A nested container is no narrower than each of these at a font scale: its
    // text needs more room as it grows, so a width the range has may be one it
    // never has at that scale. (No width in them: w is 0.)
    std::vector<Lin> widthFloors;
};

struct LayoutViolation {
    std::string kind; // "overflow" | "min-width" | "overlap" | "contrast" | "text-overflow" | "wrap-lines"
    std::string selector;
    std::string containerSelector;
    dom::Element* element = nullptr;
    dom::Element* container = nullptr;
    int depth = 0;
    int itemIndex = -1;
    int peerIndex = -1;
    double counterexampleWidth = 0.0;
    double counterexampleFontScale = 1.0;
    double actual = 0.0;
    double required = 0.0;
    std::string message;
};

// What the prover could not decide: a container or a check outside its model.
struct LayoutUnsupported {
    std::string selector;
    std::string check;   // "container" or the check left undecided
    std::string reason;
};

struct FlexItemModel {
    dom::Element* el = nullptr;
    bool isAnonymousText = false;
    double liveWidth = -1.0;        // laid-out border-box width for anonymous text items
    std::string selector;
    // Border-box sizes as functions of (W, F).
    Lin base;                       // flex base size (a grid item: its preferred width when definite)
    bool widthAuto = true;
    Lin widthSpec;                  // the definite `width`, when not auto
    bool minAuto = true;
    Lin minSpec;                    // `min-width` when not auto
    bool hasMax = false;
    Lin maxSpec;                    // `max-width` when not none
    Lin minContent, maxContent;     // htmlayout's intrinsic widths
    bool scrollContainer = false;   // overflow other than visible: no content-based minimum
    bool stretch = false;           // cross-axis stretch (column flex, grid)
    bool autoML = false;
    bool autoMR = false;
    std::string crossAlign;         // effective cross/track horizontal alignment (column flex, grid)
    bool scalesWithFont = false;
    double grow = 0.0;
    double shrink = 1.0;
    double pbX = 0.0;
    Lin pbXLin;
    double mLeft = 0.0, mRight = 0.0, mTop = 0.0, mBottom = 0.0;
    Lin mLeftLin, mRightLin;
    // HarfBuzz longest unbreakable run, by font scale (when the text can overflow)
    bool hasWordMetrics = false;
    Lin word;
    // Width bounds over the proved box, for nested containers
    double derivedWMin = 0.0;
    double derivedWMax = 0.0;
    std::vector<Lin> derivedFloors; // and what it is no narrower than, by font scale
    // For repair: the values at W = the current width, F = 1
    double basis = 0.0;
    double minW = 0.0;
    double maxW = 1e6;
};

struct GridTrackSpec {
    bool isFr = false;
    bool minIsAuto = true;  // for fr tracks: true = minmax(auto, Nfr), false = minmax(minPx, Nfr)
    double minPx = 0.0;     // explicit px minimum when !minIsAuto
    double value = 0.0;     // px, or the fr factor
};

struct ContainerModel {
    dom::Element* root = nullptr;
    std::string display;  // "flex" | "grid"
    bool isColumn = false;
    bool isReverse = false;
    bool flexWrap = false;
    std::string justifyContent;
    Lin inset;            // horizontal padding + border
    Lin padL, padR;
    double borderL = 0.0, borderR = 0.0;
    Lin colGap, rowGap;
    bool hasPercent = false;  // some size depends on W other than through the available width
    std::vector<FlexItemModel> items;   // in visual order (CSS `order`)
    std::vector<GridTrackSpec> colTracks;
    bool autoRepeatGrid = false;        // repeat(auto-fill|auto-fit, <single track>)
    bool autoRepeatFit = false;         // true = auto-fit (collapses empty tracks)
    GridTrackSpec autoRepeatTrack;
    std::string unsupported;  // why the container is outside the model ("" when inside it)
    Lin avail() const { return Lin{0.0, 1.0, 0.0} - inset; }
};

struct MediaRegimeSummary {
    double widthMin = 0.0;
    double widthMax = 0.0;
    bool proven = true;
    int violationCount = 0;
};

struct LayoutProveReport {
    bool proven = true;
    std::string display;
    int checkedItems = 0;
    int checkedContainers = 0;
    std::vector<LayoutViolation> violations;
    std::vector<LayoutUnsupported> unsupported;
    std::vector<MediaRegimeSummary> regimes;
};

struct StyleEdit {
    std::string selector;
    std::string property;
    std::string before;
    std::string after;
};

// ---- style helpers (host_verify_layout.cpp) ----------------------------------
std::string compStyle(const dom::Element* el, const char* prop);
double parsePx(const std::string& raw, double fallback = 0.0);
bool hasDirectText(const dom::Element* el);
bool isFlexOrGrid(const dom::Element* el);
void proveContrastSubtree(dom::Element* el, const LayoutProveConfig& cfg, std::vector<LayoutViolation>& out);
void applyInlineEdit(dom::Element* el, const std::string& prop, const std::string& value,
                     std::vector<StyleEdit>& edits);
std::string fmtPx(double v);

// ---- CSS track parsing (host_verify_layout_tree.cpp) -------------------------
bool parseGridTracks(const std::string& raw, ContainerModel& cm, std::string& why);

// ---- content widths by font scale (host_verify_layout_content.cpp) -------------
bool isFontUnit(const std::string& unit);   // em, rem, ch...
htmlayout::layout::LayoutNode* layoutNodeOf(const dom::Element* el);
// The min- and max-content of the element's content box as functions of F, over the range and 1.
// False with the reason when they are not linear, or not known to be.
bool contentWidths(dom::Element* el, const LayoutProveConfig& cfg, Lin& minC, Lin& maxC, std::string& why);
// The same of a text that is an item of its own: its widest word, and all of it on one line.
bool textItemWidths(dom::Element* container, const htmlayout::layout::LayoutNode* text, const LayoutProveConfig& cfg,
                    Lin& word, Lin& line, std::string& why);
// The element's own property along the line that is in ch, ex and the like ("" for none):
// computed style has it as px that do not say they go with the font.
std::string metricLengthOf(dom::Element* el);
// letter-spacing or word-spacing: px, or a share of the font. Sets `why` when it is neither.
Lin spacingOf(dom::Element* el, const char* prop, std::string& why);

// ---- the model at one point (host_verify_layout_model.cpp) -------------------
ContainerModel extractContainerModel(dom::Element* root, const LayoutProveConfig& cfg);
double loAt(const FlexItemModel& it, bool mainAxis, double W, double F);
double hiAt(const FlexItemModel& it, double W, double F);
double clampSize(double x, double lo, double hi);   // CSS: the minimum wins over the maximum
// Single-line flex: the smallest border-box width the item can be given (its frozen minimum).
double flexFloorAt(const FlexItemModel& it, double W, double F);
// Border-box widths of the items laid out at (W, F); lineCount for a wrapping container.
std::vector<double> layoutWidthsAt(const ContainerModel& cm, double W, double F, int* lineCount = nullptr,
                                   std::vector<int>* lineOf = nullptr);
// Grid column widths at (W, F) and each column's content-based minimum (its base size).
std::vector<double> gridTracksAt(const ContainerModel& cm, double W, double F,
                                 std::vector<double>* baseOut = nullptr);
double gridItemWidth(const FlexItemModel& it, double track, bool fixedTrack, double W, double F);
// A grid item's minimum contribution to an fr track's base size.
double gridContribution(const FlexItemModel& it, double W, double F);
// The vertices of the arrangement, over the box, of the lines where two forms of one group are
// equal: a function built by min and max from the forms of a group is linear on each cell, and
// so is a sum of such functions over groups, so its extremes over the box are at these points.
// Sets *truncated when there were too many to list.
std::vector<std::pair<double, double>> criticalPoints(const std::vector<std::vector<Lin>>& groups,
                                                      const LayoutProveConfig& cfg, bool* truncated);
std::vector<Lin> itemForms(const ContainerModel& cm, const FlexItemModel& it);

// ---- checks (host_verify_layout_checks.cpp) ----------------------------------
void proveSingleContainer(dom::Element* root, const LayoutProveConfig& cfg, int depth,
                          ContainerModel& outCm, LayoutProveReport& rep);

// ---- text, nesting, media (host_verify_layout_tree.cpp) ----------------------
void measureElementWordBounds(dom::Element* el, const LayoutProveConfig& cfg, FlexItemModel& it, std::string& why);
void proveNestedContainers(const ContainerModel& cm, const LayoutProveConfig& cfg,
                           int depth, LayoutProveReport& rep);
LayoutProveReport runProveLayoutFull(dom::Element* root, const LayoutProveConfig& cfg);

// ---- CEGIS minimal-perturbation continuous repair (host_verify_layout_cegis.cpp) ----
bool repairContainerCegis(dom::Element* container,
                          const LayoutProveConfig& cfg,
                          const std::vector<LayoutViolation>& cViols,
                          std::vector<std::pair<double, double>>& witnesses,
                          std::vector<StyleEdit>& edits,
                          double fidelityWeight = 0.05);

}  // namespace bro::bronze_host::verify_layout_detail
