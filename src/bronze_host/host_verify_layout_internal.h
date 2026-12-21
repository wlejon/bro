#pragma once

// Internal declarations shared between host_verify_layout.cpp (LRA Simplex core & CEGIS repair)
// and host_verify_layout_tree.cpp (HarfBuzz text bounds, flex-wrap, nested trees, @media regimes).

#include "bronze_host/host_verify.h"
#include "dom/element.h"

#include <brothemes/color.h>

#include <cstdint>
#include <string>
#include <vector>

namespace bro::bronze_host::verify_layout_detail {

constexpr int64_t kScale = 1024;
inline int64_t toScaled(double v) { return static_cast<int64_t>(std::llround(v * static_cast<double>(kScale))); }
inline double fromScaled(double v) { return v / static_cast<double>(kScale); }

struct GridTrackSpec {
    bool isFr = false;
    double value = 0.0;
    double minContent = 0.0;
};

struct LayoutProveConfig {
    double widthMin = 320.0;
    double widthMax = 1440.0;
    double fontScaleMin = 1.0;
    double fontScaleMax = 1.0;
    double minItemWidth = 0.0;
    double minItemHeight = 0.0;
    double minApca = 0.0;
    double minWcag = 0.0;
    int maxWrapLines = 0;         // 0 = disabled
    bool checkOverflow = true;
    bool checkOverlap = true;
    bool checkTextOverflow = true;
    bool recursive = true;        // prove nested parent->child flex/grid containers
    bool checkMedia = true;       // partition [widthMin, widthMax] across @media breakpoints
    std::vector<double> extraBreakpoints;
};

struct LayoutViolation {
    std::string kind; // "overflow" | "min-width" | "min-height" | "overlap" | "contrast" | "text-overflow" | "wrap-lines"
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

struct FlexItemModel {
    dom::Element* el = nullptr;
    std::string selector;
    double basis = 0.0;
    bool scalesWithFont = false;
    double grow = 0.0;
    double shrink = 1.0;
    double minW = 0.0;
    double maxW = 1e6;
    double pbX = 0.0;
    double mLeft = 0.0, mRight = 0.0, mTop = 0.0, mBottom = 0.0;
    double height = 0.0;
    // Real HarfBuzz longest unbreakable word width at fontScaleMin and fontScaleMax
    bool hasWordMetrics = false;
    double wordWAtFMin = 0.0;
    double wordWAtFMax = 0.0;
    // Exact derived continuous width interval [derivedWMin, derivedWMax] from parent container
    double derivedWMin = 0.0;
    double derivedWMax = 0.0;
};

struct ContainerModel {
    dom::Element* root = nullptr;
    std::string display; // "flex" | "grid"
    bool isColumn = false;
    bool flexWrap = false;
    double padL = 0.0, padR = 0.0, padT = 0.0, padB = 0.0;
    double borderL = 0.0, borderR = 0.0;
    double colGap = 0.0, rowGap = 0.0;
    std::vector<FlexItemModel> items;
    std::vector<GridTrackSpec> colTracks;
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
    std::vector<MediaRegimeSummary> regimes;
};

struct StyleEdit {
    std::string selector;
    std::string property;
    std::string before;
    std::string after;
};

// Shared style helpers (host_verify_layout.cpp)
std::string compStyle(const dom::Element* el, const char* prop);
double parsePx(const std::string& raw, double fallback = 0.0);
bool hasDirectText(const dom::Element* el);
bool isFlexOrGrid(const dom::Element* el);
ContainerModel extractContainerModel(dom::Element* root, const LayoutProveConfig& cfg);
void proveSingleContainer(dom::Element* root, const LayoutProveConfig& cfg, int depth,
                          ContainerModel& outCm, LayoutProveReport& rep);
void applyInlineEdit(dom::Element* el, const std::string& prop, const std::string& value,
                     std::vector<StyleEdit>& edits);
std::string fmtPx(double v);

// HarfBuzz text bounds, flex-wrap, nested tree propagation, and @media regimes (host_verify_layout_tree.cpp)
void measureElementWordBounds(dom::Element* el, const LayoutProveConfig& cfg, FlexItemModel& it);
void proveFlexWrapContainer(const ContainerModel& cm, const LayoutProveConfig& cfg,
                            int depth, LayoutProveReport& rep);
void proveTextOverflowInSimplex(const ContainerModel& cm, const LayoutProveConfig& cfg,
                                int depth, LayoutProveReport& rep);
void computeItemWidthBounds(ContainerModel& cm, const LayoutProveConfig& cfg);
void proveNestedContainers(const ContainerModel& cm, const LayoutProveConfig& cfg,
                           int depth, LayoutProveReport& rep);
std::vector<double> extractMediaBreakpoints(dom::Element* root, const LayoutProveConfig& cfg);
LayoutProveReport runProveLayoutFull(dom::Element* root, const LayoutProveConfig& cfg);

}  // namespace bro::bronze_host::verify_layout_detail
