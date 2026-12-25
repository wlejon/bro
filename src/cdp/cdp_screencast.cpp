// Page.startScreencast: the page's picture each time it has changed, twenty
// times a second at most, encoded on a thread of its own. A client that does
// not acknowledge the frames it was sent gets no more.

#include "cdp/cdp_host.h"

#include "engine/control.h"
#include "engine/control_helpers.h"
#include "engine/engine.h"
#include "util/string_utils.h"
#include "util/time.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace bro::cdp {

namespace {

constexpr double kLeastMs = 50;
constexpr int kMostUnread = 2;

struct Cast {
    uint64_t conn = 0;
    std::string session;
    bool jpeg = false;
    int quality = 80;
    double maxWidth = 0, maxHeight = 0;  // 0: as it is
    double everyMs = kLeastMs;
    double last = 0;
    int unread = 0;
    int number = 0;
    size_t shown = 0;  // the hash of the last picture sent
    std::atomic<bool> busy{false};  // one is being taken or encoded
};
using CastPtr = std::shared_ptr<Cast>;

std::vector<CastPtr> g_casts;

bool running(const CastPtr& c) { return std::find(g_casts.begin(), g_casts.end(), c) != g_casts.end(); }

// The page's part of the screen as it is now; false when nothing was sent.
bool send(const CastPtr& cast) {
    Host& h = Host::get();
    if (!running(cast) || !h.hasEngine()) return false;
    engine::Engine& e = h.engine();
    std::vector<uint8_t> screen;
    uint32_t sw = 0, sh = 0;
    std::string why;
    if (!engine::controlGrabScreen(e, screen, sw, sh, &why)) return false;
    const double toPx = e.viewportWidth() > 0 ? static_cast<double>(sw) / e.viewportWidth() : 1.0;
    const auto px = [&](int v, uint32_t most) {
        return std::clamp(static_cast<int>(std::lround(v * toPx)), 0, static_cast<int>(most));
    };
    const int x0 = px(e.contentLeft(), sw), x1 = px(e.contentLeft() + e.contentWidth(), sw);
    const int y0 = px(e.contentTop(), sh), y1 = px(e.contentTop() + e.contentHeight(), sh);
    const int w = x1 - x0, t = y1 - y0;
    if (w <= 0 || t <= 0) return false;
    std::vector<uint8_t> picture;
    picture.reserve(static_cast<size_t>(w) * t * 4);
    for (int y = y0; y < y1; ++y) {
        const uint8_t* from = screen.data() + (static_cast<size_t>(y) * sw + x0) * 4;
        picture.insert(picture.end(), from, from + static_cast<size_t>(w) * 4);
    }
    const size_t hash = std::hash<std::string_view>{}(
        std::string_view(reinterpret_cast<const char*>(picture.data()), picture.size()));
    if (cast->number > 0 && hash == cast->shown) return false;
    cast->shown = hash;
    ++cast->unread;
    const int number = ++cast->number;
    double scale = 1;
    if (cast->maxWidth > 0) scale = std::min(scale, cast->maxWidth / w);
    if (cast->maxHeight > 0) scale = std::min(scale, cast->maxHeight / t);
    const std::string metadata = object([&](JsonOut& j) {
        j.key("offsetTop").integer(0).key("pageScaleFactor").integer(1);
        j.key("deviceWidth").integer(e.contentWidth()).key("deviceHeight").integer(e.contentHeight());
        j.key("scrollOffsetX").integer(0).key("scrollOffsetY").raw(cdp::number(e.viewportScrollY()));
        j.key("timestamp").raw(cdp::number(epochSeconds()));
    });
    std::thread([cast, picture = std::move(picture), w, t, scale, metadata, number]() mutable {
        std::vector<uint8_t> file;
        if (encodePicture(picture, w, t, scale, cast->jpeg, cast->quality, file)) {
            Session to;
            to.conn = cast->conn;
            to.id = cast->session;
            Host::get().eventTo(to, "Page.screencastFrame",
                                "{\"data\":\"" + util::base64Encode(file.data(), file.size()) + "\",\"metadata\":" +
                                    metadata + ",\"sessionId\":" + std::to_string(number) + "}");
        }
        cast->busy.store(false, std::memory_order_release);
    }).detach();
    return true;
}

void startCast(Host& h, const CallPtr& c) {
    const std::string format = c->str("format", "png");
    if (format != "png" && format != "jpeg")
        return h.fail(c, kInvalidParams, "Screencasts are png or jpeg, not " + format);
    if (h.windowOf(c)) return h.fail(c, kServerError, "bro casts the app's own window only");
    std::erase_if(g_casts, [&](const CastPtr& o) { return o->conn == c->conn && o->session == c->session; });
    auto cast = std::make_shared<Cast>();
    cast->conn = c->conn;
    cast->session = c->session;
    cast->jpeg = format == "jpeg";
    cast->quality = std::clamp(static_cast<int>(c->num("quality", 80)), 1, 100);
    cast->maxWidth = std::max(0.0, c->num("maxWidth"));
    cast->maxHeight = std::max(0.0, c->num("maxHeight"));
    cast->everyMs = std::max(kLeastMs, c->num("everyNthFrame", 1) * 1000 / 60);
    g_casts.push_back(std::move(cast));
    h.reply(c);
}

}  // namespace

bool screencasting() { return !g_casts.empty(); }

void tickScreencast(Host& h) {
    if (g_casts.empty()) return;
    std::erase_if(g_casts, [&](const CastPtr& c) { return h.session(c->conn, c->session) == nullptr; });
    const double now = util::currentTimeMs();
    const std::vector<CastPtr> casts = g_casts;
    for (const CastPtr& c : casts) {
        if (c->unread >= kMostUnread || now - c->last < c->everyMs || c->busy.load(std::memory_order_acquire)) continue;
        c->last = now;
        c->busy.store(true, std::memory_order_relaxed);
        if (h.engine().displayMode() == engine::DisplayMode::Headless) h.engine().flush();
        engine::controlWhenGrabbable(h.engine().control(), [c] {
            if (!send(c)) c->busy.store(false, std::memory_order_release);
        });
    }
}

void registerScreencastMethods(Host& h) {
    h.on("Page.startScreencast", startCast);
    h.on("Page.stopScreencast", [](Host& h, const CallPtr& c) {
        std::erase_if(g_casts, [&](const CastPtr& o) { return o->conn == c->conn && o->session == c->session; });
        h.reply(c);
    });
    h.on("Page.screencastFrameAck", [](Host& h, const CallPtr& c) {
        for (const CastPtr& o : g_casts)
            if (o->conn == c->conn && o->session == c->session) o->unread = std::max(0, o->unread - 1);
        h.reply(c);
    });
}

}  // namespace bro::cdp
