// Page.captureScreenshot: what is on screen, cut to the clip and encoded on a
// thread of its own. A clip that reaches past the viewport is taken a
// viewport at a time, scrolling, and the page is put back where it was.

#include "cdp/cdp_host.h"

#include "engine/control.h"
#include "engine/control_helpers.h"
#include "engine/engine.h"
#include "util/string_utils.h"

#include <broimage/encode.h>
#include <broimage/geometric.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

namespace bro::cdp {

namespace {

constexpr int kLongestSide = 16384;
constexpr int kMostEncodes = 4;
std::mutex g_encodeMu;
std::condition_variable g_encodeCv;
int g_encodesActive = 0;

struct Shot {
    CallPtr call;
    uint64_t epoch = 0;
    bool jpeg = false;
    int quality = 80;
    double scale = 1;
    // The clip in document coordinates, CSS px.
    double x = 0, y = 0, width = 0, height = 0;
    double done = 0;        // of height, in the picture so far
    float scrolledFrom = 0;
    bool scrolls = false;
    std::vector<uint8_t> pixels;  // RGBA, `w` across
    int w = 0, h = 0;
};
using ShotPtr = std::shared_ptr<Shot>;

void encode(const ShotPtr& s) {
    struct Leave {
        ~Leave() {
            std::lock_guard<std::mutex> lk(g_encodeMu);
            if (--g_encodesActive == 0) g_encodeCv.notify_all();
        }
    } leave;
    Host& host = Host::get();
    if (host.epoch() != s->epoch) return;
    std::vector<uint8_t> file;
    const bool ok = encodePicture(s->pixels, s->w, s->h, s->scale, s->jpeg, s->quality, file);
    if (host.epoch() != s->epoch) return;
    if (!ok) return host.fail(s->call, kServerError, "Unable to capture screenshot");
    host.reply(s->call, "{\"data\":\"" + util::base64Encode(file.data(), file.size()) + "\"}");
}

void finish(const ShotPtr& s) {
    Host& host = Host::get();
    if (host.epoch() != s->epoch) return;
    if (s->scrolls && host.hasEngine()) host.engine().scrollViewportTo(s->scrolledFrom);
    if (s->h <= 0) return host.fail(s->call, kServerError, "Unable to capture screenshot");
    {
        std::lock_guard<std::mutex> lk(g_encodeMu);
        if (g_encodesActive >= kMostEncodes)
            return host.fail(s->call, kServerError, "Too many screenshots are being encoded; wait for one");
        ++g_encodesActive;
    }
    try {
        std::thread([s] { encode(s); }).detach();
    } catch (...) {
        {
            std::lock_guard<std::mutex> lk(g_encodeMu);
            if (--g_encodesActive == 0) g_encodeCv.notify_all();
        }
        host.fail(s->call, kServerError, "Unable to start screenshot encoder");
    }
}

// Adds what of the clip is on screen now below what is there already; false
// when that is nothing.
bool take(const ShotPtr& s, std::string* why) {
    engine::Engine& e = Host::get().engine();
    std::vector<uint8_t> screen;
    uint32_t sw = 0, sh = 0;
    if (!engine::controlGrabScreen(e, screen, sw, sh, why)) return false;
    const double toPx = e.viewportWidth() > 0 ? static_cast<double>(sw) / e.viewportWidth() : 1.0;
    const double scroll = e.viewportScrollY();
    const double left = std::clamp(s->x, 0.0, static_cast<double>(e.contentWidth()));
    const double right = std::clamp(s->x + s->width, 0.0, static_cast<double>(e.contentWidth()));
    const double top = std::clamp(s->y + s->done - scroll, 0.0, static_cast<double>(e.contentHeight()));
    const double bottom = std::clamp(s->y + s->height - scroll, 0.0, static_cast<double>(e.contentHeight()));
    const auto px = [&](double v, uint32_t most) {
        return std::clamp(static_cast<int>(std::lround(v * toPx)), 0, static_cast<int>(most));
    };
    const int x0 = px(left + e.contentLeft(), sw), x1 = px(right + e.contentLeft(), sw);
    const int y0 = px(top + e.contentTop(), sh), y1 = px(bottom + e.contentTop(), sh);
    if (x1 <= x0 || y1 <= y0) {
        if (why) *why = "the clip is not on the page";
        return false;
    }
    if (s->w == 0) s->w = x1 - x0;
    if (x1 - x0 != s->w) {
        if (why) *why = "the window changed size";
        return false;
    }
    const size_t row = static_cast<size_t>(s->w) * 4;
    for (int y = y0; y < y1 && s->h < kLongestSide; ++y, ++s->h) {
        const uint8_t* from = screen.data() + (static_cast<size_t>(y) * sw + x0) * 4;
        s->pixels.insert(s->pixels.end(), from, from + row);
    }
    s->done += bottom - top;
    return true;
}

void step(const ShotPtr& s) {
    Host& host = Host::get();
    if (s->scrolls) host.engine().scrollViewportTo(static_cast<float>(s->y + s->done));
    // Without a window the page as it is now is drawn for it, frame or none.
    if (host.engine().displayMode() == engine::DisplayMode::Headless) host.engine().flush();
    engine::controlWhenGrabbable(host.engine().control(), [s] {
        Host& h = Host::get();
        if (!h.hasEngine() || h.epoch() != s->epoch) return;
        std::string why;
        if (!take(s, &why)) {
            // Past the page's end, or nothing to see at all.
            if (s->h > 0) return finish(s);
            if (s->scrolls) h.engine().scrollViewportTo(s->scrolledFrom);
            return h.fail(s->call, kServerError, "Unable to capture screenshot: " + why);
        }
        if (s->scrolls && s->done + 0.5 < s->height && s->h < kLongestSide) return step(s);
        finish(s);
    });
}

// A secondary window's, in CSS px. It does not scroll: a clip is cut to it.
void captureWindow(Host& h, const WindowPage& page, const ShotPtr& s) {
    int w = 0, t = 0;
    std::vector<uint8_t> all = h.engine().captureWindowHost(page.window, w, t);
    if (w <= 0 || t <= 0 || all.size() < static_cast<size_t>(w) * t * 4)
        return h.fail(s->call, kServerError, "Unable to capture screenshot: the window has no picture");
    int x0 = 0, y0 = 0, x1 = w, y1 = t;
    if (const JsonValue& clip = s->call->param("clip"); clip.isObject()) {
        const auto edge = [&](const char* from, const char* size, int most) {
            const double at = clip.get(from).number + (size ? clip.get(size).number : 0);
            return static_cast<int>(std::lround(std::clamp(at, 0.0, static_cast<double>(most))));
        };
        x0 = edge("x", nullptr, w);
        x1 = edge("x", "width", w);
        y0 = edge("y", nullptr, t);
        y1 = edge("y", "height", t);
        if (clip.get("scale").isNumber()) s->scale = clip.get("scale").number;
        if (!(s->scale > 0)) return h.fail(s->call, kInvalidParams, "Invalid clip");
    }
    if (x1 <= x0 || y1 <= y0)
        return h.fail(s->call, kServerError, "Unable to capture screenshot: the clip is not on the page");
    s->w = x1 - x0;
    s->h = y1 - y0;
    const size_t row = static_cast<size_t>(s->w) * 4;
    s->pixels.reserve(row * s->h);
    for (int y = y0; y < y1; ++y) {
        const uint8_t* from = all.data() + (static_cast<size_t>(y) * w + x0) * 4;
        s->pixels.insert(s->pixels.end(), from, from + row);
    }
    finish(s);
}

void captureScreenshot(Host& h, const CallPtr& c) {
    const std::string format = c->str("format", "png");
    if (format != "png" && format != "jpeg")
        return h.fail(c, kInvalidParams, "Screenshots are png or jpeg, not " + format);
    {
        std::lock_guard<std::mutex> lk(g_encodeMu);
        if (g_encodesActive >= kMostEncodes)
            return h.fail(c, kServerError, "Too many screenshots are being encoded; wait for one");
    }
    engine::Engine& e = h.engine();
    auto s = std::make_shared<Shot>();
    s->call = c;
    s->epoch = h.epoch();
    s->jpeg = format == "jpeg";
    s->quality = std::clamp(c->integer("quality", 80), 1, 100);
    if (const WindowPage* own = h.windowOf(c)) return captureWindow(h, *own, s);
    if (e.document()) e.flushLayoutForRead(e.document());
    s->scrolledFrom = e.viewportScrollY();
    s->width = e.contentWidth();
    s->height = e.contentHeight();
    s->y = s->scrolledFrom;
    const double pageHeight = e.viewportMaxScrollY() + e.contentHeight();
    const bool beyond = c->flag("captureBeyondViewport");
    if (const JsonValue& clip = c->param("clip"); clip.isObject()) {
        const auto at = [&](const char* name, double fallback) {
            return clip.get(name).isNumber() ? clip.get(name).number : fallback;
        };
        s->x = at("x", 0);
        s->y = at("y", 0);
        s->width = at("width", 0);
        s->height = at("height", 0);
        s->scale = at("scale", 1);
        if (s->width <= 0 || s->height <= 0 || !(s->scale > 0))
            return h.fail(c, kInvalidParams, "Invalid clip");
    } else if (beyond) {
        s->y = 0;
        s->height = pageHeight;
    }
    if (s->y < 0) {
        s->height += s->y;
        s->y = 0;
    }
    s->height = std::min(s->height, pageHeight - s->y);
    if (s->height <= 0) return h.fail(c, kServerError, "Unable to capture screenshot: the clip is not on the page");
    const bool onScreen = s->y + 0.5 >= s->scrolledFrom &&
                          s->y + s->height <= s->scrolledFrom + e.contentHeight() + 0.5;
    s->scrolls = beyond && !onScreen;
    step(s);
}

}  // namespace

bool encodePicture(std::vector<uint8_t>& rgba, int w, int h, double scale, bool jpeg, int quality,
                   std::vector<uint8_t>& file) {
    if (scale != 1) {
        const int sw = std::clamp(static_cast<int>(std::lround(w * scale)), 1, kLongestSide);
        const int sh = std::clamp(static_cast<int>(std::lround(h * scale)), 1, kLongestSide);
        std::vector<uint8_t> out(static_cast<size_t>(sw) * sh * 4);
        broimage::resize_hwc_u8(rgba.data(), w, h, 4, out.data(), sw, sh,
                                sw < w ? broimage::Filter::Area : broimage::Filter::Bilinear, 0, 0);
        rgba = std::move(out);
        w = sw;
        h = sh;
    }
    if (!jpeg) return broimage::encode_png_memory(file, rgba.data(), w, h, 4);
    const size_t n = static_cast<size_t>(w) * h;
    std::vector<uint8_t> rgb(n * 3);
    for (size_t i = 0; i < n; ++i) std::memcpy(&rgb[i * 3], &rgba[i * 4], 3);
    return broimage::encode_jpeg_memory(file, rgb.data(), w, h, 3, quality);
}

void waitScreenshotEncodes() {
    std::unique_lock<std::mutex> lk(g_encodeMu);
    g_encodeCv.wait(lk, [] { return g_encodesActive == 0; });
}

void registerScreenshotMethods(Host& h) { h.on("Page.captureScreenshot", captureScreenshot); }

}  // namespace bro::cdp
