#pragma once

// What a <video> or <audio> with `controls` draws over itself: a bar with
// play, the time, a slider, the sound, the captions and full screen, and the
// menu of the captions. js/media_controls.js says what is shown and does what
// is pressed; where each part is, is said here, for both.

#include "render/renderer.h"

#include <string>
#include <vector>

namespace bro::layout {

class ElVideo;

class MediaControls {
public:
    /// As the script side numbers them.
    enum class Part : int { None, Bar, Play, Seek, Mute, Volume, Captions, Fullscreen, Row, Menu };

    struct Row {
        std::string label;
        bool on = false;
    };
    /// What the captions' menu has: none, and there is no button for it.
    std::vector<Row> rows;
    bool shown = true;       // else nothing is drawn, and nothing is there
    bool open = false;       // the menu
    bool sound = false;      // an <audio>: the bar is all there is
    Part over = Part::None;  // under the pointer
    int overRow = -1;
    int first = 0;           // the row at the top of the menu

    struct Hit {
        Part part = Part::None;
        /// How far along a slider, 0 to 1; the row; of the captions' button how
        /// many rows the menu has room for.
        double value = 0;
    };
    /// What is at (x, y) of a box of this size.
    Hit at(float x, float y, float width, float height, double duration) const;

    /// How much of the bottom of the box the bar covers.
    float covers(float height) const;

    void draw(render::Renderer& r, const ElVideo& video, float x, float y, float width, float height) const;

private:
    struct Rect {
        float x = 0, y = 0, w = 0, h = 0;
        bool has(float px, float py) const { return w > 0 && px >= x && px < x + w && py >= y && py < y + h; }
    };
    struct Places {
        Rect bar, play, time, seek, mute, volume, captions, full, menu;
        int visible = 0;   // rows of the menu
    };
    Places places(float width, float height, double duration) const;
};

}  // namespace bro::layout
