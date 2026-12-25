#pragma once

// Printing on paper: the system's own print dialog, and pages sent to the
// printer chosen in it.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bro::platform {

class Window;

struct PrintJob {
    struct Page {
        float width = 0, height = 0;   // in points
    };
    /// Takes `rows` rows of a page from `top` on, RGBA and opaque, one after
    /// another without gaps. False when the printing has been given up.
    using Band = std::function<bool(int top, int rows, const uint8_t* rgba)>;

    std::string title;
    std::vector<Page> pages;
    /// Draws page `index` (from 0), `width` by `height` pixels, in bands from
    /// the top down. Called on the dialog's thread. False when it could not.
    std::function<bool(int index, int width, int height, const Band& band)> draw;
};

/// Opens the print dialog over `parent` (may be null) and returns; what is
/// chosen in it is printed on a thread of its own, while the app runs on. False
/// where the system has no such dialog.
#ifdef _WIN32
bool openPrintDialog(Window* parent, PrintJob job);
#else
inline bool openPrintDialog(Window*, PrintJob) { return false; }
#endif

} // namespace bro::platform
