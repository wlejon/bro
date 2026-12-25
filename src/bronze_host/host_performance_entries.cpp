// What the engine measures of the app's page, as performance entries
// (host_performance_entries.h).

#include "bronze_host/host_performance_entries.h"

#include "api/api.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_worker_scope.h"
#include "cdp/cdp.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/node_handle.h"
#include "dom/shadow_root.h"
#include "dom/text_node.h"
#include "engine/engine.h"
#include "engine/frame_trace.h"
#include "render/image_store.h"
#include "util/load_timing.h"
#include "util/remote_asset.h"
#include "util/time.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

extern "C" void bro_performance_entries_main();

namespace bro::bronze_host {

namespace {

constexpr double kLongMs = 50.0;       // Long Tasks' and Long Animation Frames' threshold
constexpr double kEventMs = 16.0;      // Event Timing's least durationThreshold
constexpr size_t kWaiting = 1000;      // entries kept for a page that has not asked yet
constexpr size_t kScanElements = 5000;

struct Box {
    double x = 0, y = 0, w = 0, h = 0;
    double area() const { return w * h; }
};

struct Moved {
    dom::ElementHandle node;
    Box from, to;
};

struct Script {
    const char* invoker = "";
    const char* type = "";
    double start = 0, duration = 0;
};

struct Entry {
    std::string type, name;
    double start = 0, duration = 0;
    std::vector<std::pair<const char*, double>> numbers;
    std::vector<std::pair<const char*, std::string>> texts;
    std::vector<std::pair<const char*, bool>> flags;
    const char* elementAs = nullptr;  // the property `element` is
    dom::ElementHandle element;
    std::vector<Moved> moved;
    std::vector<Script> scripts;
};

struct Input {
    std::string type;
    dom::ElementHandle target;
    double clock = 0, processing = 0;
    bool cancelable = false;
    double interaction = 0;
    bool first = false;
};

struct PageTiming {
    std::vector<Entry> waiting;

    // The seam now running, or the last one run.
    uint64_t frame = 0;
    bool framed = false;
    double clock = 0;                  // its hostClockMs
    double seamStart = 0, mark = 0;    // util::currentTimeMs
    std::vector<Script> scripts;
    double longTasks = 0;              // over kLongMs, summed, since the frame before

    // Input.
    std::vector<Input> inputs;
    std::map<std::string, double> counts;
    double interactions = 0, interaction = 0;
    bool hadFirstInput = false;
    double lastInput = -1e9;

    // What is laid out.
    const dom::Document* document = nullptr;
    uint64_t passes = ~0ull;
    bool imagesPending = false;
    bool painted = false, contentPainted = false, contentSettled = false;
    double largest = 0;
    bool watchesShifts = false;
    bool haveBoxes = false;
    std::unordered_map<const dom::Element*, Box> boxes;

    // The navigation.
    bool prepared = false, loaded = false;
    std::string url;
    const char* navigationType = "navigate";
    double navClock = 0, navWall = util::currentTimeMs();
    std::vector<std::pair<std::string, double>> milestones;
    double documentStart = 0, documentEnd = 0, documentBytes = 0;

    // A time of util::currentTimeMs on performance.now()'s clock.
    double toClock(double wall) const {
        return std::max(0.0, hostClockMs() - (util::currentTimeMs() - wall));
    }
};

// The page's thread only, and never destroyed: its handles outlive nothing.
PageTiming& page() {
    static auto* p = new PageTiming();
    return *p;
}

void add(Entry e) {
    PageTiming& p = page();
    if (p.waiting.size() < kWaiting) p.waiting.push_back(std::move(e));
}

// Whether the app's realm has js/performance_entries.js running. The seam is
// not in any compartment, which is the app's.
bool someoneListens() { return hasRealmHook("performance"); }

// ---- events and loading -----------------------------------------------------

// Event Timing's set: what a person does, less what comes in a stream.
bool timedEvent(const std::string& type) {
    static const char* const kTypes[] = {
        "auxclick", "click", "contextmenu", "dblclick", "mousedown", "mouseenter", "mouseleave", "mouseout",
        "mouseover", "mouseup", "pointerover", "pointerenter", "pointerdown", "pointerup", "pointercancel",
        "pointerout", "pointerleave", "gotpointercapture", "lostpointercapture", "touchstart", "touchend",
        "touchcancel", "keydown", "keypress", "keyup", "beforeinput", "input", "compositionstart",
        "compositionupdate", "compositionend", "dragstart", "dragend", "dragenter", "dragleave", "dragover", "drop"};
    return std::any_of(std::begin(kTypes), std::end(kTypes), [&](const char* t) { return type == t; });
}

void noteEvent(const dom::ElementHandle& target, const dom::Event& event, double beginMs, double endMs) {
    PageTiming& p = page();
    const double took = endMs - beginMs;
    if (took > kLongMs) {
        Entry e;
        e.type = "longtask";
        e.name = "self";
        e.start = hostClockMs();
        e.duration = took;
        p.longTasks += took - kLongMs;
        add(std::move(e));
    }
    const std::string& type = event.type();
    if (type == "wheel") p.contentSettled = true;
    if (!timedEvent(type)) return;
    p.counts[type] += 1;
    const bool press = type == "pointerdown" || type == "keydown";
    if (press) {
        p.interaction = ++p.interactions;
        p.lastInput = hostClockMs();
        p.contentSettled = true;
    }
    Input in;
    in.type = type;
    in.target = target;
    in.clock = hostClockMs();
    in.processing = took;
    in.cancelable = event.cancelable();
    if (press || type == "pointerup" || type == "click" || type == "keyup") in.interaction = p.interaction;
    if (!p.hadFirstInput && (press || type == "mousedown" || type == "click")) p.hadFirstInput = in.first = true;
    if (p.inputs.size() < 256) p.inputs.push_back(std::move(in));
}

void noteLoading(dom::Document* doc, const char* milestone) {
    engine::Engine* eng = hostEngine();
    PageTiming& p = page();
    if (!eng || eng->document() != doc || p.loaded) return;
    p.url = eng->pageUrl();  // a launch had none yet when it was prepared
    p.milestones.emplace_back(milestone, p.navClock + util::currentTimeMs() - p.navWall);
    p.loaded = std::string_view(milestone) == "loadEventEnd";
}

// ---- loads --------------------------------------------------------------------

std::string encoded(const std::string& path) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    for (const char c : path) {
        const auto u = static_cast<unsigned char>(c);
        if (u <= 0x20 || u >= 0x7f || c == '%' || c == '#' || c == '?' || c == '"' || c == '<' || c == '>') {
            out += '%';
            out += kHex[u >> 4];
            out += kHex[u & 15];
        } else {
            out += c;
        }
    }
    return out;
}

std::string normalPath(const std::string& utf8) {
    std::u8string text(utf8.begin(), utf8.end());
    std::replace(text.begin(), text.end(), u8'\\', u8'/');
    const std::u8string normal = std::filesystem::path(text).lexically_normal().generic_u8string();
    return std::string(normal.begin(), normal.end());
}

// The URL of what a loader read.
std::string urlOf(const std::string& source, const engine::Engine* eng) {
    if (util::isHttpUrl(source) || source.find("://") != std::string::npos) return source;
    const std::string normal = normalPath(source);
    std::string root = eng ? normalPath(eng->appDir()) : std::string();
    while (!root.empty() && root.back() == '/') root.pop_back();
    if (!root.empty() && normal.size() > root.size() && normal.compare(0, root.size(), root) == 0 &&
        normal[root.size()] == '/')
        return "bro://app/" + encoded(normal.substr(root.size() + 1));
    const bool drive = normal.size() > 1 && normal[1] == ':';
    if (!drive && !normal.empty() && normal[0] != '/') return "bro://app/" + encoded(normal);
    return (normal[0] == '/' ? "file://" : "file:///") + encoded(normal);
}

const char* initiatorOf(util::ResourceKind kind) {
    switch (kind) {
    case util::ResourceKind::Document: return "iframe";
    case util::ResourceKind::Script: return "script";
    case util::ResourceKind::Style: return "link";
    case util::ResourceKind::Image: return "img";
    case util::ResourceKind::Font: return "css";
    case util::ResourceKind::Media: return "video";
    }
    return "other";
}

// The same as a DevTools client names it. Documents are not told from here:
// their frames say when one begins (cdp_frames.cpp).
void tellDevTools(const util::LoadTiming& load, const engine::Engine* eng) {
    if (!cdp::requested() || load.kind == util::ResourceKind::Document) return;
    const char* type = "Other";
    switch (load.kind) {
    case util::ResourceKind::Document: break;
    case util::ResourceKind::Script: type = "Script"; break;
    case util::ResourceKind::Style: type = "Stylesheet"; break;
    case util::ResourceKind::Image: type = "Image"; break;
    case util::ResourceKind::Font: type = "Font"; break;
    case util::ResourceKind::Media: type = "Media"; break;
    }
    cdp::pageLoaded({urlOf(load.source, eng), load.source, type, load.startMs, load.endMs, static_cast<double>(load.bytes)});
}

void takeLoads(const engine::Engine* eng) {
    PageTiming& p = page();
    for (const util::LoadTiming& load : util::takeLoadTimings()) {
        tellDevTools(load, eng);
        const double start = p.toClock(load.startMs), end = p.toClock(load.endMs);
        // The first document read is the page itself: its navigation's.
        if (load.kind == util::ResourceKind::Document && p.documentEnd == 0) {
            p.documentStart = start;
            p.documentEnd = end;
            p.documentBytes = static_cast<double>(load.bytes);
            continue;
        }
        Entry e;
        e.type = "resource";
        e.name = urlOf(load.source, eng);
        e.start = start;
        e.duration = end - start;
        const double bytes = static_cast<double>(load.bytes);
        e.numbers = {{"responseStart", end},      {"responseEnd", end},       {"transferSize", bytes},
                     {"encodedBodySize", bytes}, {"decodedBodySize", bytes}, {"responseStatus", load.bytes ? 200.0 : 0.0}};
        e.texts.emplace_back("initiatorType", initiatorOf(load.kind));
        add(std::move(e));
    }
}

// A worker's own entries, the fetches it made: on its thread, and its clock.
thread_local std::vector<Entry> t_workerWaiting;

void noteFetch(const brokit::api::FetchTiming& t) {
    const bool worker = !onPageRealmThread();
    if (worker && !hasWorkerClock()) return;
    Entry e;
    e.type = "resource";
    e.name = urlOf(t.url, hostEngine());
    const double now = worker ? workerClockMs() : hostClockMs();
    e.start = std::max(0.0, now - t.totalMs);
    e.duration = t.totalMs;
    // A phase curl did not have is where the one before it ended.
    double at = e.start;
    auto phase = [&](double ms) { return at = std::max(at, ms > 0 ? e.start + ms : at); };
    const double lookupStart = at, lookupEnd = phase(t.lookupMs);
    const double connectStart = at;
    const double tcpEnd = phase(t.connectMs);
    const double secureStart = t.tlsMs > 0 ? tcpEnd : 0.0;
    const double connectEnd = phase(t.tlsMs);
    const double requestStart = phase(t.requestMs), responseStart = phase(t.responseMs);
    e.numbers = {{"domainLookupStart", lookupStart},
                 {"domainLookupEnd", lookupEnd},
                 {"connectStart", connectStart},
                 {"secureConnectionStart", secureStart},
                 {"connectEnd", connectEnd},
                 {"requestStart", requestStart},
                 {"responseStart", responseStart},
                 {"responseEnd", e.start + e.duration},
                 {"transferSize", t.transferred},
                 {"encodedBodySize", t.transferred},
                 {"decodedBodySize", t.decoded},
                 {"responseStatus", static_cast<double>(t.status)}};
    e.texts.emplace_back("initiatorType", "fetch");
    e.texts.emplace_back("nextHopProtocol", t.protocol);
    if (!worker) add(std::move(e));
    else if (t_workerWaiting.size() < kWaiting) t_workerWaiting.push_back(std::move(e));
}

// ---- paint and layout ---------------------------------------------------------

Box visiblePart(Box b, double vw, double vh) {
    const double x0 = std::clamp(b.x, 0.0, vw), x1 = std::clamp(b.x + b.w, 0.0, vw);
    const double y0 = std::clamp(b.y, 0.0, vh), y1 = std::clamp(b.y + b.h, 0.0, vh);
    return {x0, y0, x1 - x0, y1 - y0};
}

bool hasText(const dom::Element* el) {
    for (const dom::Node* n : el->childNodes()) {
        if (n->nodeType() != dom::NodeType::Text) continue;
        const std::string& s = static_cast<const dom::TextNode*>(n)->data();
        if (s.find_first_not_of(" \t\r\n\f") != std::string::npos) return true;
    }
    return false;
}

struct Seen {
    dom::Element* largest = nullptr;
    double area = 0;
    bool content = false;
    std::string url;
};

template <typename Visit>
void eachLaidOut(dom::Document& doc, Visit visit) {
    std::vector<dom::Node*> stack;
    if (doc.documentElement()) stack.push_back(doc.documentElement());
    size_t left = kScanElements;
    while (!stack.empty() && left > 0) {
        dom::Node* n = stack.back();
        stack.pop_back();
        if (n->nodeType() == dom::NodeType::Element) {
            --left;
            auto* el = static_cast<dom::Element*>(n);
            visit(el);
            if (dom::ShadowRoot* root = el->shadowRoot()) stack.push_back(root);
        }
        const auto& children = n->childNodes();
        for (auto it = children.rbegin(); it != children.rend(); ++it)
            if ((*it)->nodeType() == dom::NodeType::Element) stack.push_back(*it);
    }
}

// What the last frame showed, for the paint entries.
Seen lookForContent(dom::Document& doc, double vw, double vh) {
    PageTiming& p = page();
    p.imagesPending = false;
    Seen seen;
    eachLaidOut(doc, [&](dom::Element* el) {
        const auto& box = el->layoutBox().contentRect;
        const bool image = el->tagName() == "IMG" || el->tagName() == "IMAGE";
        std::string url;
        if (image) {
            const auto& request = el->imageRequest();
            if (request && !request->settled()) p.imagesPending = true;
            if (!request || !request->ready()) return;
            url = el->getAttribute(el->tagName() == "IMG" ? "src" : "href");
        } else if (el->tagName() == "CANVAS" || el->tagName() == "SVG" || el->tagName() == "VIDEO") {
            seen.content = seen.content || (box.width > 0 && box.height > 0);
            if (el->tagName() != "VIDEO") return;
        } else if (box.width <= 0 || box.height <= 0 || !hasText(el)) {
            return;
        }
        const dom::AbsoluteRect r = dom::absoluteBorderBox(el);
        const double area =
            visiblePart({r.x - doc.viewportScrollX(), r.y - doc.viewportScrollY(), r.width, r.height}, vw, vh).area();
        if (area <= 0) return;
        seen.content = true;
        if (area > seen.area) {
            seen.area = area;
            seen.largest = el;
            seen.url = std::move(url);
        }
    });
    return seen;
}

void notePaints(dom::Document& doc, double vw, double vh) {
    PageTiming& p = page();
    auto paint = [&](const char* name) {
        Entry e;
        e.type = "paint";
        e.name = name;
        e.start = p.clock;
        add(std::move(e));
    };
    if (!p.painted) {
        p.painted = true;
        paint("first-paint");
    }
    if (p.contentPainted && p.contentSettled) return;
    Seen seen = lookForContent(doc, vw, vh);
    if (seen.content && !p.contentPainted) {
        p.contentPainted = true;
        paint("first-contentful-paint");
    }
    if (!seen.largest || seen.area <= p.largest || p.contentSettled) return;
    p.largest = seen.area;
    Entry e;
    e.type = "largest-contentful-paint";
    e.start = p.clock;
    e.numbers = {{"renderTime", p.clock}, {"size", std::round(seen.area)}};
    e.texts.emplace_back("id", seen.largest->id());
    e.texts.emplace_back("url", seen.url.empty() ? std::string() : urlOf(seen.url, hostEngine()));
    e.elementAs = "element";
    e.element.assign(&doc, seen.largest);
    add(std::move(e));
}

// The area the boxes cover together.
double coveredArea(const std::vector<Box>& boxes) {
    std::vector<double> xs;
    for (const Box& b : boxes) {
        xs.push_back(b.x);
        xs.push_back(b.x + b.w);
    }
    std::sort(xs.begin(), xs.end());
    double area = 0;
    std::vector<std::pair<double, double>> spans;
    for (size_t i = 1; i < xs.size(); ++i) {
        const double width = xs[i] - xs[i - 1];
        if (width <= 0) continue;
        spans.clear();
        for (const Box& b : boxes)
            if (b.x <= xs[i - 1] && b.x + b.w >= xs[i]) spans.emplace_back(b.y, b.y + b.h);
        std::sort(spans.begin(), spans.end());
        double end = -1e300;
        for (const auto& [y0, y1] : spans) {
            if (y1 <= end) continue;
            area += (y1 - std::max(y0, end)) * width;
            end = y1;
        }
    }
    return area;
}

// Layout Instability: where each box is laid out in its parent now against
// where it was. That leaves out scrolling and transforms, which are not
// layout, and a box that only went along with its parent.
void noteShifts(dom::Document& doc, double vw, double vh) {
    PageTiming& p = page();
    std::unordered_map<const dom::Element*, Box> now;
    std::vector<Moved> moved;
    eachLaidOut(doc, [&](dom::Element* el) {
        const auto& content = el->layoutBox().contentRect;
        if (content.width <= 0 || content.height <= 0) return;
        now.emplace(el, Box{content.x, content.y, content.width, content.height});
        const auto before = p.boxes.find(el);
        if (!p.haveBoxes || before == p.boxes.end()) return;
        const double dx = content.x - before->second.x, dy = content.y - before->second.y;
        if (std::abs(dx) < 3 && std::abs(dy) < 3) return;
        const dom::AbsoluteFrame frame = dom::computeAbsoluteFrame(el);
        const Box box{frame.ox - doc.viewportScrollX(), frame.oy - doc.viewportScrollY(), content.width, content.height};
        const Box from = visiblePart({box.x - dx, box.y - dy, before->second.w, before->second.h}, vw, vh);
        const Box to = visiblePart(box, vw, vh);
        if (from.area() <= 0 && to.area() <= 0) return;
        moved.push_back({dom::ElementHandle(&doc, el), from, to});
    });
    p.boxes = std::move(now);
    p.haveBoxes = true;
    if (moved.empty()) return;

    std::vector<Box> region;
    double distance = 0;
    for (const Moved& m : moved) {
        if (region.size() < 256) {
            region.push_back(m.from);
            region.push_back(m.to);
        }
        distance = std::max({distance, std::abs(m.to.x - m.from.x), std::abs(m.to.y - m.from.y)});
    }
    const double value = coveredArea(region) / (vw * vh) * std::min(1.0, distance / std::max(vw, vh));
    if (value <= 0) return;
    std::sort(moved.begin(), moved.end(), [](const Moved& a, const Moved& b) {
        return std::max(a.from.area(), a.to.area()) > std::max(b.from.area(), b.to.area());
    });
    if (moved.size() > 5) moved.resize(5);
    Entry e;
    e.type = "layout-shift";
    e.start = p.clock;
    e.numbers = {{"value", value}, {"lastInputTime", std::max(0.0, p.lastInput)}};
    e.flags.emplace_back("hadRecentInput", p.clock - p.lastInput < 500);
    e.moved = std::move(moved);
    add(std::move(e));
}

bool looksAtLayout(const PageTiming& p) {
    return !p.painted || !p.contentPainted || !p.contentSettled || p.watchesShifts;
}

void lookAtLayout(engine::Engine& eng) {
    PageTiming& p = page();
    dom::Document* doc = eng.document();
    if (!doc || !doc->layoutRoot() || !eng.pageVisible()) return;
    if (p.document == doc && p.passes == doc->perf().passes && !p.imagesPending) return;
    if (p.document != doc) {
        p.boxes.clear();
        p.haveBoxes = false;
    }
    p.document = doc;
    p.passes = doc->perf().passes;
    if (!looksAtLayout(p)) return;
    const double vw = doc->mediaContext().viewportWidth, vh = doc->mediaContext().viewportHeight;
    if (vw <= 0 || vh <= 0) return;
    notePaints(*doc, vw, vh);
    if (p.watchesShifts) noteShifts(*doc, vw, vh);
}

// ---- frames --------------------------------------------------------------------

void noteLongFrame(engine::Engine& eng) {
    PageTiming& p = page();
    const engine::FrameRecord* r = eng.frameTrace().last();
    if (!r || r->frame != p.frame) return;
    // The waits (for the vblank, the GPU, the flip) are no work of the frame.
    const double before = r->eventsMs + r->controlMs + r->miscMs + r->inputMs + r->tickMs;
    const double work = before + r->layoutWaitMs + r->recordMs + r->compositeMs;
    if (work <= kLongMs) return;
    Entry e;
    e.type = "long-animation-frame";
    e.name = "long-animation-frame";
    e.start = p.clock;
    e.duration = work;
    double render = p.clock + before;
    for (const Script& s : p.scripts)
        if (std::string_view(s.type) == "user-callback" && std::string_view(s.invoker) == "FrameRequestCallback")
            render = std::min(render, s.start);
    e.numbers = {{"renderStart", render},
                 {"styleAndLayoutStart", p.clock + before},
                 {"blockingDuration", std::max(p.longTasks, work - kLongMs)},
                 {"firstUIEventTimestamp", p.inputs.empty() ? 0.0 : p.inputs.front().clock}};
    e.scripts = p.scripts;
    add(std::move(e));
}

void answerInputs() {
    PageTiming& p = page();
    const double now = hostClockMs();
    for (Input& in : p.inputs) {
        // From the event to the end of the frame that shows what it did, in
        // steps of 8 ms.
        const double took = std::round(std::max(in.processing, now - in.clock) / 8.0) * 8.0;
        if (took < kEventMs && !in.first) continue;
        Entry e;
        e.type = "event";
        e.name = in.type;
        e.start = in.clock;
        e.duration = took;
        e.numbers = {{"processingStart", in.clock},
                     {"processingEnd", in.clock + in.processing},
                     {"interactionId", in.interaction}};
        e.flags.emplace_back("cancelable", in.cancelable);
        e.elementAs = "target";
        e.element = in.target;
        if (in.first) {
            Entry first = e;
            first.type = "first-input";
            add(std::move(first));
        }
        if (took >= kEventMs) add(std::move(e));
    }
    p.inputs.clear();
}

// ---- to JavaScript --------------------------------------------------------------

Value boxValue(const Box& b) {
    ObjectBuilder o;
    o.set("x", ev::fromDouble(b.x));
    o.set("y", ev::fromDouble(b.y));
    o.set("width", ev::fromDouble(b.w));
    o.set("height", ev::fromDouble(b.h));
    return o.get();
}

Value elementOrNull(const dom::ElementHandle& h) {
    dom::Element* el = h.get();
    return el ? hostElementValue(el) : ev::null();
}

Value entryValue(const Entry& e) {
    ObjectBuilder o;
    o.set("entryType", ev::fromUtf8(e.type));
    o.set("name", ev::fromUtf8(e.name));
    o.set("startTime", ev::fromDouble(e.start));
    o.set("duration", ev::fromDouble(e.duration));
    for (const auto& [name, v] : e.numbers) o.set(name, ev::fromDouble(v));
    for (const auto& [name, v] : e.texts) o.set(name, ev::fromUtf8(v));
    for (const auto& [name, v] : e.flags) o.set(name, ev::fromBool(v));
    if (e.elementAs) o.set(e.elementAs, elementOrNull(e.element));
    if (e.type == "layout-shift") {
        o.set("sources", hostArrayOf(e.moved.size(), [&e](size_t i) -> Value {
                  ObjectBuilder s;
                  s.set("node", elementOrNull(e.moved[i].node));
                  s.set("previousRect", boxValue(e.moved[i].from));
                  s.set("currentRect", boxValue(e.moved[i].to));
                  return s.get();
              }));
    }
    if (e.type == "long-animation-frame") {
        o.set("scripts", hostArrayOf(e.scripts.size(), [&e](size_t i) -> Value {
                  const Script& script = e.scripts[i];
                  ObjectBuilder s;
                  s.set("invoker", ev::fromUtf8(script.invoker));
                  s.set("invokerType", ev::fromUtf8(script.type));
                  s.set("startTime", ev::fromDouble(script.start));
                  s.set("executionStart", ev::fromDouble(script.start));
                  s.set("duration", ev::fromDouble(script.duration));
                  return s.get();
              }));
    }
    return o.get();
}

// The entries made since the last call. The app's page has them, and a worker.
Value takeEntries(Value, std::span<const Value>) {
    std::vector<Entry> entries;
    if (hasWorkerClock()) entries.swap(t_workerWaiting);
    else if (currentCompartmentId() == 0) entries.swap(page().waiting);
    return hostArrayOf(entries.size(), [&entries](size_t i) { return entryValue(entries[i]); });
}

Value navigationValue(Value, std::span<const Value>) {
    const PageTiming& p = page();
    if (currentCompartmentId() != 0) return ev::null();
    engine::Engine* eng = hostEngine();
    ObjectBuilder o;
    o.set("name", ev::fromUtf8(eng ? eng->pageUrl() : std::string()));
    o.set("type", ev::fromUtf8(p.navigationType));
    o.set("startTime", ev::fromDouble(p.navClock));
    o.set("requestStart", ev::fromDouble(p.documentStart));
    o.set("responseStart", ev::fromDouble(p.documentEnd));
    o.set("responseEnd", ev::fromDouble(p.documentEnd));
    o.set("transferSize", ev::fromDouble(p.documentBytes));
    o.set("encodedBodySize", ev::fromDouble(p.documentBytes));
    o.set("decodedBodySize", ev::fromDouble(p.documentBytes));
    double end = 0;
    for (const auto& [name, at] : p.milestones) {
        o.set(name, ev::fromDouble(at));
        end = at;
    }
    o.set("duration", ev::fromDouble(p.loaded ? end - p.navClock : 0.0));
    o.set("loaded", ev::fromBool(p.loaded));
    return o.get();
}

Value eventCounts(Value, std::span<const Value>) {
    ObjectBuilder o;
    if (currentCompartmentId() == 0)
        for (const auto& [type, n] : page().counts) o.set(type, ev::fromDouble(n));
    return o.get();
}

}  // namespace

void startPerformanceTiming() {
    if (!onPageRealmThread()) return;
    page();
    dom::setDispatchObserver({&noteEvent, &noteLoading});
    brokit::api::setFetchObserver(&noteFetch);
}

std::string loadedResourceUrl(const std::string& source, const engine::Engine* engine) { return urlOf(source, engine); }

void notePerformanceNavigation(const std::string& url) {
    PageTiming& p = page();
    // A launch says so twice when the page had to wait for the realm.
    if (p.prepared && p.milestones.empty()) return;
    const bool again = p.prepared && p.url == url;
    p = PageTiming();
    p.prepared = true;
    p.url = url;
    p.navigationType = again ? "reload" : "navigate";
    p.navClock = hostClockMs();
    // The loads still to be taken are the old page's.
    if (again) util::takeLoadTimings();
}

void beginFrameTiming() {
    engine::Engine* eng = hostEngine();
    if (!eng) return;
    PageTiming& p = page();
    takeLoads(eng);
    if (p.framed) {
        noteLongFrame(*eng);
        answerInputs();
        lookAtLayout(*eng);
    }
    p.framed = true;
    p.frame = eng->frameTrace().current().frame;
    p.clock = hostClockMs();
    p.scripts.clear();
    p.longTasks = 0;
    p.seamStart = p.mark = util::currentTimeMs();
    if (p.waiting.empty() || !someoneListens()) return;
    runEntry(compartmentById(0), EntryKind::Async, [] { callRealmHook("performance", {}); });
}

void markFrameTiming(FrameSpan span) {
    PageTiming& p = page();
    if (!p.framed) return;
    const double now = util::currentTimeMs(), took = now - p.mark;
    const double start = p.clock + (p.mark - p.seamStart);
    p.mark = now;
    if (took < 5.0) return;  // Long Animation Frames lists none shorter
    Script s;
    s.start = start;
    s.duration = took;
    s.type = "user-callback";
    switch (span) {
    case FrameSpan::Tasks: s.type = "event-listener"; s.invoker = "Tasks"; break;
    case FrameSpan::Timers: s.invoker = "TimerHandler"; break;
    case FrameSpan::Animation: s.invoker = "FrameRequestCallback"; break;
    case FrameSpan::Observers: s.invoker = "ObserverCallback"; break;
    }
    p.scripts.push_back(s);
}

void endFrameTiming() {
    PageTiming& p = page();
    if (!p.framed) return;
    const double took = util::currentTimeMs() - p.seamStart;
    if (took <= kLongMs) return;
    p.longTasks += took - kLongMs;
    Entry e;
    e.type = "longtask";
    e.name = "self";
    e.start = p.clock;
    e.duration = took;
    add(std::move(e));
}

bool performanceFrameDue() {
    if (!someoneListens()) return false;
    const PageTiming& p = page();
    if (!p.waiting.empty() || !p.inputs.empty()) return true;
    engine::Engine* eng = hostEngine();
    const dom::Document* doc = eng ? eng->document() : nullptr;
    return doc && doc->layoutRoot() && eng->pageVisible() && looksAtLayout(p) &&
           (p.document != doc || p.passes != doc->perf().passes);
}

void tellWorkerPerformance() {
    if (!t_workerWaiting.empty()) callRealmHook("performance", {});
}

void installPerformanceEntriesModule() {
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook("performance", argAt(a, 0));
        return ev::undefined();
    });
    native.def("take", 0, takeEntries);
    if (hasWorkerClock()) {
        native.set("worker", ev::fromBool(true));
        native.def("navigation", 0, [](Value, std::span<const Value>) -> Value { return ev::null(); });
        ev::setProperty(global.get(), "__bro_performance", native.get());
        ev::runEntry(bro_performance_entries_main);
        ev::deleteProperty(global.get(), "__bro_performance");
        for (const char* name : kWorkerPerformanceGlobals) adoptGlobalProperty(name);
        return;
    }
    native.def("navigation", 0, navigationValue);
    native.def("eventCounts", 0, eventCounts);
    native.def("interactions", 0, [](Value, std::span<const Value>) -> Value {
        return ev::fromDouble(currentCompartmentId() == 0 ? page().interactions : 0.0);
    });
    native.def("watchShifts", 0, [](Value, std::span<const Value>) -> Value {
        if (currentCompartmentId() != 0 || page().watchesShifts) return ev::undefined();
        // Where the boxes are now is what the next layout is held against.
        page().watchesShifts = true;
        engine::Engine* eng = hostEngine();
        dom::Document* doc = eng ? eng->document() : nullptr;
        if (doc && doc->layoutRoot()) {
            const double vw = doc->mediaContext().viewportWidth, vh = doc->mediaContext().viewportHeight;
            if (vw > 0 && vh > 0) noteShifts(*doc, vw, vh);
        }
        return ev::undefined();
    });
    ev::setProperty(global.get(), "__bro_performance", native.get());
    ev::runEntry(bro_performance_entries_main);
    ev::deleteProperty(global.get(), "__bro_performance");
    for (const char* name :
         {"PerformanceObserver", "PerformanceObserverEntryList", "PerformanceEntry", "PerformanceMark",
          "PerformanceMeasure", "PerformanceResourceTiming", "PerformanceNavigationTiming", "PerformancePaintTiming",
          "LargestContentfulPaint", "PerformanceLongTaskTiming", "TaskAttributionTiming",
          "PerformanceLongAnimationFrameTiming", "PerformanceScriptTiming", "PerformanceEventTiming", "LayoutShift",
          "LayoutShiftAttribution", "EventCounts"})
        adoptGlobalProperty(name);
}

}  // namespace bro::bronze_host
