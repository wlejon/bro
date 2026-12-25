#pragma once

// Subtitles over a video: text with its styles (js/cue_display.js), set in
// lines, placed as WebVTT places a cue, and drawn. Every length is made of the
// size the video is drawn at, so a cue is laid out again when that changes.

#include "render/renderer.h"

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace bro::layout {

/// Text of one style. A size is `sizeTimes` times a cue's own (a twentieth of
/// the video's height) and `sizePx` more.
struct CueRun {
    std::string text;
    int ruby = 0;             // k > 0: base k, -k: the text over it
    float sizeTimes = 1.0f, sizePx = 0.0f;
    std::string family;
    int weight = 400;
    bool italic = false;
    bromath::Color color{1, 1, 1, 1};
    float opacity = 1.0f;
    bool hidden = false, underline = false, through = false, over = false;
    std::string shadow;       // a text-shadow list
    bromath::Color back{0, 0, 0, 0};
};

struct Cue {
    enum class Vertical : uint8_t { None, RightToLeft, LeftToRight };
    enum class Side : uint8_t { Auto, Start, Center, End, Left, Right };
    static constexpr double kAuto = std::numeric_limits<double>::quiet_NaN();

    double serial = 0;        // says which cue it is from one show to the next
    int region = -1;
    Vertical vertical = Vertical::None;
    bool snapToLines = true;
    double line = kAuto;      // a line's number, or percent
    Side lineAlign = Side::Start;
    double position = kAuto;  // percent
    Side positionAlign = Side::Auto;   // Left and Right are line-left and line-right
    double size = 100;        // percent
    Side align = Side::Center;
    int before = 0;           // showing tracks before its own
    bromath::Color back{0, 0, 0, 0.8f};
    float lineTimes = 0, linePx = 0;   // line-height; both 0: the font's
    bool wrap = true, keepSpaces = false;
    bool balance = true;               // lines of about one length, where there are several
    float outlineTimes = 0, outlinePx = 0;   // how thick; both 0: none
    bromath::Color outline{1, 1, 1, 1};
    std::vector<CueRun> runs;          // the first is empty: the cue's own font
};

struct CueRegion {
    double width = 100, lines = 3;
    double anchorX = 0, anchorY = 100, viewX = 0, viewY = 100;
    bool scroll = false;
    bromath::Color back{0, 0, 0, 0.8f};
};

class CueOverlay {
public:
    std::vector<Cue> cues;
    std::vector<CueRegion> regions;

    /// A cue that was shown by `old` stays where it was.
    void follow(const CueOverlay& old) {
        kept_ = old.kept_;
        regionKept_ = old.regionKept_;
    }

    /// The video's time, by which the lines of a region with `scroll` slide.
    /// Paused, all of them are where they end.
    void setTime(double seconds, bool playing = true) {
        now_ = seconds;
        playing_ = playing;
    }

    /// So much of the bottom is covered by the controls: the cues go above it,
    /// and back once it is free.
    void keepClear(float covered) {
        if (covered == covered_) return;
        covered_ = covered;
        w_ = -1;   // laid out again
    }

    void draw(render::Renderer& r, float x, float y, float width, float height);

private:
    /// A stretch of a line, drawn at once.
    struct Piece {
        std::string text;
        size_t run = 0;
        render::bidi::Level level = 0;
        bool upright = false;       // a character standing in a vertical line
        int ruby = 0;
        float at = 0, width = 0;
    };
    struct Over { std::string text; size_t run = 0; float at = 0, width = 0; };   // ruby text
    struct Line {
        std::vector<Piece> pieces;
        std::vector<Over> over;
        float left = 0, width = 0;  // of what is in it
        float height = 0, base = 0; // the baseline, from its top
        float overBase = 0;
        bool rtl = false;
    };
    struct Rect { float x = 0, y = 0, w = 0, h = 0; };
    struct Placed {
        const Cue* cue = nullptr;
        std::vector<Line> lines;
        float along = 0, extent = 0;   // where its lines begin, and how long they are
        float at = 0;                  // where it begins, across the lines
        float thick = 0;               // all the lines
    };
    /// Where a cue was, and what it was then.
    struct Kept { double serial = 0; float w = 0, h = 0, along = 0, extent = 0, thick = 0, at = 0; double line = 0; bool snap = true; float covered = 0; };

    /// Lines that came up by `by`, since `from`.
    struct Slide { float by = 0; double from = 0; };
    /// Where a cue in a region was, from the region's bottom.
    struct RegionKept { double serial = 0; float w = 0, h = 0, at = 0; Slide slide; };
    /// How much of it is still to go.
    float slideLeft(const Slide& s) const;
    void startSlides(const std::vector<float>& full);
    void drawCue(render::Renderer& r, const Placed& p, const std::vector<Rect>& boxes, bool outline) const;

    void layOut(render::Renderer& r);
    void setLines(render::Renderer& r, Placed& p) const;
    void addLine(render::Renderer& r, Placed& p, const std::string& text, size_t from, size_t to,
                 const std::vector<uint32_t>& runOf, const std::vector<render::bidi::Level>& levels, bool rtl) const;
    void place(Placed& p, std::vector<Rect>& taken) const;
    std::vector<Rect> rects(const Placed& p, float at) const;
    void drawLine(render::Renderer& r, const Cue& cue, const Line& line, float x, float y) const;
    void drawOutline(render::Renderer& r, const Cue& cue, const Line& line, float x, float y) const;
    void drawPiece(render::Renderer& r, const CueRun& run, const Piece& piece, float x, float base) const;
    void drawText(render::Renderer& r, const CueRun& run, const std::string& text, float x, float y, float size,
                  render::TextDirection direction) const;
    float sizeOf(const CueRun& run) const { return run.sizeTimes * h_ * 0.05f + run.sizePx; }
    render::FontRef fontOf(const CueRun& run) const;

    float w_ = -1, h_ = -1;
    float covered_ = 0;
    uint64_t fonts_ = 0;
    std::vector<Placed> laid_;
    std::vector<Kept> placed_, kept_;
    double now_ = 0;
    bool playing_ = true;
    std::vector<Slide> slides_;          // of each region
    std::vector<RegionKept> regionKept_;
};

}  // namespace bro::layout
