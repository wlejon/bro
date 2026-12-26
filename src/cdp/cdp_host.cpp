// The DevTools endpoint on the page thread: the pump that takes what clients
// sent, the sessions, and the method table (cdp_host.h).

#include "cdp/cdp_host.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_brokit.h"
#include "bronze_host/host_natives.h"  // pollNet
#include "engine/app_exe.h"
#include "engine/control.h"
#include "engine/engine.h"
#include "util/interrupt.h"
#include "util/log.h"
#include "util/page_pump.h"
#include "util/time.h"

#include <broaudio/api.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <random>
#include <thread>

namespace bro::cdp {

namespace {

bool g_requested = false;
bool g_pipe = false;  // over the pipe too

// A client's page load that never ends (its document could not be made) does
// not hold its messages back longer than this.
constexpr double kLoadingHoldMs = 30000;

// How long a windowed frame waits for a client's next call, and for all of them.
constexpr std::chrono::microseconds kNextCall{1000}, kWindowHold{4000};

// Chrome's domains that bro has nothing for. A client turns them on as it
// connects and lives without their events; their other methods are not found.
const std::set<std::string>& emptyDomains() {
    static const std::set<std::string> names = {
        "Animation",       "Audits",     "Autofill",       "BackgroundService", "BluetoothEmulation",
        "Cast",            "DOMDebugger", "DOMSnapshot",
        "Database",        "DeviceAccess", "DeviceOrientation", "EventBreakpoints", "Extensions",
        "FedCm",           "FileSystem", "HeadlessExperimental", "LayerTree",
        "Media",           "Memory",     "PWA",            "PerformanceTimeline", "Preload",
        "Schema",          "Tethering",  "WebAudio",       "WebAuthn",          "WebMCP"};
    return names;
}

std::string idText(const JsonValue& v) {
    if (v.isNumber()) return number(v.number);
    if (v.isString()) return JsonOut::quoted(v.string);
    return "null";
}

}  // namespace

// ---------------------------------------------------------------------------
// The switch, and the hooks the rest of bro calls
// ---------------------------------------------------------------------------

void request() { g_requested = true; }
bool requested() { return g_requested; }

bool requestPipe() {
    if (!Pipe::given()) return false;
    request();
    return g_pipe = true;
}

bool parsePort(const std::string& text, int& port) {
    if (text.empty() || text.size() > 5 || text.find_first_not_of("0123456789") != std::string::npos) return false;
    port = std::atoi(text.c_str());
    return port <= 65535;
}

bool start(engine::Engine& engine, int port) {
    request();
    return Host::get().start(engine, port);
}

// A frame as the headless driver's advanceRealtime runs one, and what a
// client asked to be loaded between them. What a client asks between frames is
// answered there and then.
void runUntilClosed(engine::Engine& engine) {
    using Clock = std::chrono::steady_clock;
    constexpr double kFrameMs = 1000.0 / 60.0, kLongestMs = 50.0;
    Clock::time_point last = Clock::now();
    while (!util::interrupted()) {
        const Clock::time_point next =
            last + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(kFrameMs));
        while (!util::interrupted() && Host::get().waitArrived(next)) {
            engine.control().pump();
            bronze_host::drainMicrotasksAndLocalFetches();
            if (engine.processPendingAppReload()) engine.control().pump();
        }
        if (util::interrupted()) break;
        const Clock::time_point now = Clock::now();
        const double ms = std::chrono::duration<double, std::milli>(now - last).count();
        last = now;
        engine.advanceTime(std::clamp(ms, 1.0, kLongestMs));
        broaudio::api::drainMicChunks();
        bronze_host::pumpBrokitTicks();
        bronze_host::pollNet();
        engine.control().pump();
        bronze_host::drainMicrotasksAndLocalFetches();
        engine.processPendingAppReload();
    }
}

void realmReady(engine::Engine& engine, bronze_host::Compartment& c) {
    if (g_requested) Host::get().realmReady(engine, c);
}

void pageStarting(engine::Engine& engine) {
    if (!g_requested) return;
    Host& h = Host::get();
    if (h.serving() && h.hasEngine() && &h.engine() == &engine) h.pageStarting();
}

void documentOpened(uint64_t id) {
    if (!g_requested) return;
    Host& h = Host::get();
    if (h.serving() && h.hasEngine()) h.documentOpened(id);
}

void exceptionThrown(bronze::Value thrown, bool rejection) {
    if (g_requested) Host::get().exceptionThrown(thrown, rejection);
}

void pageLoaded(const Load& load) {
    if (g_requested) Host::get().pageLoaded(load);
}

// ---------------------------------------------------------------------------
// Small things
// ---------------------------------------------------------------------------

std::string number(double v) {
    if (!std::isfinite(v)) return "null";
    char buf[40];
    if (v == std::floor(v) && std::fabs(v) < 9.0e15) std::snprintf(buf, sizeof buf, "%.0f", v);
    else std::snprintf(buf, sizeof buf, "%.17g", v);
    return buf;
}

std::string object(const std::function<void(JsonOut&)>& fill) {
    JsonOut j;
    j.beginObject();
    fill(j);
    j.endObject();
    return j.take();
}

double monotonicSeconds() { return util::currentTimeMs() / 1000.0; }

double epochSeconds() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

std::string mimeOf(const std::string& path) {
    static const std::map<std::string, const char*> kinds = {
        {"html", "text/html"},      {"htm", "text/html"},        {"js", "text/javascript"},
        {"mjs", "text/javascript"}, {"ts", "text/javascript"},   {"css", "text/css"},
        {"json", "application/json"}, {"png", "image/png"},      {"jpg", "image/jpeg"},
        {"jpeg", "image/jpeg"},     {"gif", "image/gif"},        {"webp", "image/webp"},
        {"avif", "image/avif"},     {"svg", "image/svg+xml"},    {"woff", "font/woff"},
        {"woff2", "font/woff2"},    {"ttf", "font/ttf"},         {"otf", "font/otf"},
        {"mp4", "video/mp4"},       {"webm", "video/webm"},      {"mp3", "audio/mpeg"},
        {"ogg", "audio/ogg"},       {"wav", "audio/wav"},        {"wasm", "application/wasm"},
        {"txt", "text/plain"},      {"xml", "text/xml"}};
    const std::string clean = path.substr(0, path.find_first_of("?#"));
    const size_t dot = clean.rfind('.');
    if (dot != std::string::npos) {
        std::string ext = clean.substr(dot + 1);
        for (char& c : ext) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        if (auto it = kinds.find(ext); it != kinds.end()) return it->second;
    }
    return "application/octet-stream";
}

std::string Call::str(const char* name, const std::string& fallback) const {
    const JsonValue& v = param(name);
    return v.isString() ? v.string : fallback;
}

double Call::num(const char* name, double fallback) const {
    const JsonValue& v = param(name);
    return v.isNumber() ? v.number : fallback;
}

int Call::integer(const char* name, int fallback) const {
    const double v = num(name, fallback);
    if (std::isnan(v)) return fallback;
    return static_cast<int>(std::clamp(v, double(std::numeric_limits<int>::min()), double(std::numeric_limits<int>::max())));
}

bool Call::flag(const char* name, bool fallback) const {
    const JsonValue& v = param(name);
    return v.type == JsonValue::Type::Bool ? v.boolean : fallback;
}

// ---------------------------------------------------------------------------
// Host
// ---------------------------------------------------------------------------

Host& Host::get() {
    // Never destroyed: it holds JS values, whose heap is gone by static
    // destruction. shutdown() empties it while the engine still stands.
    static Host* host = new Host();
    return *host;
}

std::string Host::newId() {
    static std::mt19937_64 random{std::random_device{}() ^ (uint64_t{std::random_device{}()} << 32)};
    char buf[40];
    std::snprintf(buf, sizeof buf, "%016llX%016llX", static_cast<unsigned long long>(random()),
                  static_cast<unsigned long long>(random()));
    return buf;
}

void Host::registerAll() {
    registerTargetMethods(*this);
    registerWindowMethods(*this);
    registerContextMethods(*this);
    registerPageMethods(*this);
    registerHistoryMethods(*this);
    registerScreenshotMethods(*this);
    registerScreencastMethods(*this);
    registerInputMethods(*this);
    registerEmulationMethods(*this);
    registerPermissionMethods(*this);
    registerProfileMethods(*this);
    registerAgentMethods(*this);
    registerNetworkMethods(*this);
    registerStorageMethods(*this);
    registerDialogMethods(*this);
    registerTracingMethods(*this);
    registerPrintMethods(*this);
    registerDebuggerMethods(*this);  // after the agents': it takes over one of theirs
}

bool Host::start(engine::Engine& engine, int port) {
    if (serving()) {
        LOG_ERROR("DevTools: already serving on port %d", server_.port());
        return false;
    }
    engine_ = &engine;
    epoch_.fetch_add(1, std::memory_order_acq_rel);
    if (methods_.empty()) registerAll();
    browserId_ = newId();
    pageTarget_ = newId();
    tabTarget_ = newId();
    browserContext_ = newId();
    // A page with no script of its own has no realm until something asks.
    if (!bronze_host::isWebHostGlobalsInstalled()) bronze_host::installWebHostGlobals(engine);

    // Its page is loaded by now, or as good as: the frames are found by the
    // first pump, and what a load would have announced is replayed to a
    // client that asks.
    pollFrames();
    pollDocument();

    std::string why;
    const std::string version = object([&](JsonOut& j) {
        // Clients read a Chrome version out of these; the user agent says bro.
        j.key("Browser").string("Chrome/140.0.0.0").key("Protocol-Version").string("1.3");
        j.key("User-Agent").string("Mozilla/5.0 bro/" + engine::engineVersion() + " Chrome/140.0.0.0");
        j.key("V8-Version").string("14.0.0").key("WebKit-Version").string("537.36");
        j.key("webSocketDebuggerUrl").string("ws://127.0.0.1:@PORT@/devtools/browser/" + browserId_);
    });
    if (port >= 0 && !server_.start(port, browserId_, version, &why)) {
        LOG_ERROR("DevTools: %s", why.c_str());
        engine_ = nullptr;
        return false;
    }
    if (g_pipe && !server_.openPipe()) {
        LOG_ERROR("DevTools: the pipe could not be opened");
        server_.stop();
        engine_ = nullptr;
        return false;
    }
    publishTargets();
    engine.control().addPump([this] { pump(); });
    engine.addShutdownHook([this] { shutdown(); });
    if (port < 0) return true;
    // As Chrome says it: a program that started bro reads the address here.
    std::fprintf(stderr, "\nDevTools listening on %s\n", server_.browserUrl().c_str());
    std::fflush(stderr);
    return true;
}

void Host::publishTargets() {
    if (!serving()) return;
    std::vector<Server::Target> targets = {{pageTarget_, "page", title_, url_.empty() ? "bro://app/" : url_}};
    for (const WindowPage& w : windows_)
        if (w.comp != 0) targets.push_back({w.id, "page", w.title, w.url});
    server_.setTargets(std::move(targets));
}

// Between frames, on the page thread. A compile a call starts can pump frames
// of its own (engine_compile_frame.cpp), which must not take the next message
// in the middle of this one.
void Host::pump() {
    if (!serving() || !engine_ || pumping_) return;
    struct Guard {
        bool& on;
        explicit Guard(bool& b) : on(b) { on = true; }
        ~Guard() { on = false; }
    } guard{pumping_};

    pollFrames();
    pollDocument();
    tickDebugger(*this);
    tickScreencast(*this);
    tickInterception(*this);
    // A client asks one thing after the other's answer: in a window, whose
    // next frame may be a screen's refresh away, the next is waited for a
    // moment. Without one the loop itself waits on clients (runUntilClosed).
    using Clock = std::chrono::steady_clock;
    const bool window = engine_->displayMode() == engine::DisplayMode::Windowed;
    const Clock::time_point most = Clock::now() + kWindowHold;
    for (bool any = true; any && engine_;) {
        for (Server::Message& m : server_.take()) held_.push_back(std::move(m));
        any = false;
        // A page half made answers nothing: what arrives waits for its
        // document, which the message before may have begun. A call that
        // pauses the page leaves the rest of the queue to runPaused.
        while (!held_.empty() && engine_ && !holding()) {
            const Server::Message m = std::move(held_.front());
            held_.erase(held_.begin());
            handle(m);
            any = true;
        }
        any = any && window && server_.waitArrived(std::min(most, Clock::now() + kNextCall));
    }
}

bool Host::holding() const {
    return (pageLeaving_ || pageLoading_) && util::currentTimeMs() - loadingSince_ < kLoadingHoldMs;
}

void Host::pageLeaving() {
    pageLeaving_ = true;
    loadingSince_ = util::currentTimeMs();
}

void Host::runPaused(const std::string& domain, const std::function<bool()>& done,
                     const std::function<bool(const std::string& method)>& answers) {
    runPaused({}, domain, done, answers);
}

void Host::runPaused(const std::string& page, const std::string& domain, const std::function<bool()>& done,
                     const std::function<bool(const std::string& method)>& answers) {
    struct Guard {
        bool& on;
        bool was;
        explicit Guard(bool& b) : on(b), was(b) { on = true; }
        ~Guard() { on = was; }
    } guard{pumping_}, script{inScript_};
    std::vector<Server::Message> later;
    std::set<uint64_t> closed;
    const auto attended = [&] {
        for (const auto& s : sessions_)
            if (s->kind == Session::Kind::Page && s->domains.count(domain) && !closed.count(s->conn) &&
                (page.empty() || s->targetId == page))
                return true;
        return false;
    };
    const auto step = [&](int ms) {
        for (Server::Message& m : server_.take()) held_.push_back(std::move(m));
        while (!held_.empty() && !done()) {
            Server::Message m = std::move(held_.front());
            held_.erase(held_.begin());
            JsonValue v;
            std::string error;
            if (m.kind == Server::Kind::Closed) {
                closed.insert(m.conn);
                later.push_back(std::move(m));
            } else if (m.kind == Server::Kind::Text && util::parseJson(m.text, v, &error) &&
                       v.get("method").isString() && !answers(v.get("method").string)) {
                later.push_back(std::move(m));
            } else {
                handle(m);
            }
        }
        if (done() || util::interrupted() || !serving() || !attended()) return true;
        server_.waitArrived(std::chrono::steady_clock::now() + std::chrono::milliseconds(ms < 0 ? 5 : std::min(ms, 5)));
        return false;
    };
    // The window's messages are let in meanwhile, and wait for a frame.
    util::waitPumpingUntil(step, util::PumpReason::Interrupt);
    held_.insert(held_.begin(), std::make_move_iterator(later.begin()), std::make_move_iterator(later.end()));
}

void Host::handle(const Server::Message& m) {
    if (m.kind == Server::Kind::Open) return connectionOpened(m.conn, m.text);
    if (m.kind == Server::Kind::Closed) {
        connectionClosed(m.conn);
        // The program that started this one for itself has gone, or is done with it.
        if (m.conn == Server::kPipeConn && !util::interrupted()) util::requestInterrupt();
        return;
    }
    auto call = std::make_shared<Call>();
    call->conn = m.conn;
    call->id = "null";
    JsonValue message;
    std::string error;
    if (!util::parseJson(m.text, message, &error)) return fail(call, kParseError, "Message must be a valid JSON");
    call->id = idText(message.get("id"));
    call->session = message.get("sessionId").isString() ? message.get("sessionId").string : std::string();
    if (!message.get("id").isNumber()) return fail(call, kInvalidRequest, "Message must have integer 'id' property");
    if (!message.get("method").isString())
        return fail(call, kInvalidRequest, "Message must have string 'method' property");
    call->method = message.get("method").string;
    if (message.get("params").isObject()) call->params = message.get("params");
    call->text = m.text;
    if (!session(call->conn, call->session)) return fail(call, kSessionNotFound, "Session with given id not found.");
    dispatch(call);
}

void Host::dispatch(const CallPtr& call) {
    auto it = methods_.find(call->method);
    const size_t dot = call->method.find('.');
    const std::string domain = call->method.substr(0, dot);
    if (it == methods_.end()) {
        const std::string name = dot == std::string::npos ? std::string() : call->method.substr(dot + 1);
        if ((name == "enable" || name == "disable") && emptyDomains().count(domain)) return reply(call);
        return fail(call, kMethodNotFound, "'" + call->method + "' wasn't found");
    }
    // What a page's session has is not the browser's: Chrome answers the same.
    const Session* s = sessionOf(call);
    if (s->kind != Session::Kind::Page && domain != "Browser" && domain != "Target" && domain != "Storage" &&
        domain != "Runtime" && domain != "Tracing" && domain != "IO" && domain != "SystemInfo")
        return fail(call, kMethodNotFound, "'" + call->method + "' wasn't found");
    try {
        it->second(*this, call);
    } catch (const std::exception& e) {
        fail(call, kServerError, call->method + ": " + e.what());
    }
}

void Host::reply(const CallPtr& call, std::string_view resultJson) {
    if (call->done.exchange(true, std::memory_order_acq_rel)) return;
    std::string text = "{\"id\":" + call->id + ",\"result\":";
    text.append(resultJson);
    if (!call->session.empty()) text += ",\"sessionId\":" + JsonOut::quoted(call->session);
    text += "}";
    server_.send(call->conn, text);
}

void Host::fail(const CallPtr& call, int code, const std::string& message) {
    if (call->done.exchange(true, std::memory_order_acq_rel)) return;
    std::string text = "{\"id\":" + call->id + ",\"error\":{\"code\":" + std::to_string(code) +
                       ",\"message\":" + JsonOut::quoted(message) + "}";
    if (!call->session.empty()) text += ",\"sessionId\":" + JsonOut::quoted(call->session);
    text += "}";
    server_.send(call->conn, text);
}

void Host::eventTo(const Session& s, const std::string& method, std::string_view params) {
    std::string text = "{\"method\":" + JsonOut::quoted(method) + ",\"params\":";
    text.append(params);
    if (!s.id.empty()) text += ",\"sessionId\":" + JsonOut::quoted(s.id);
    text += "}";
    server_.send(s.conn, text);
}

void Host::eachPageSession(const std::string& domain, const std::function<void(Session&)>& fn) {
    for (size_t i = 0; i < sessions_.size(); ++i) {
        Session& s = *sessions_[i];
        if (s.kind == Session::Kind::Page && (domain.empty() || s.domains.count(domain))) fn(s);
    }
}

void Host::event(const std::string& method, std::string_view params) {
    const std::string domain = method.substr(0, method.find('.'));
    eachPageSession(domain, [&](Session& s) {
        if (domain == "Debugger" || s.targetId == pageTarget_) eventTo(s, method, params);
    });
}

bool Host::anyEnabled(const std::string& domain) const {
    for (const auto& s : sessions_)
        if (s->kind == Session::Kind::Page && s->domains.count(domain)) return true;
    return false;
}

Session* Host::session(uint64_t conn, const std::string& id) {
    for (auto& s : sessions_)
        if (s->conn == conn && s->id == id) return s.get();
    return nullptr;
}

void Host::accept(std::initializer_list<const char*> methods) {
    for (const char* m : methods) on(m, [](Host& h, const CallPtr& c) { h.reply(c); });
}

void Host::forward(std::initializer_list<const char*> methods) {
    for (const char* m : methods) {
        on(m, [](Host& h, const CallPtr& c) {
            uint64_t comp = 0;
            std::string why;
            if (!h.compartmentOf(c, comp, why)) return h.fail(c, kServerError, why);
            h.toAgent(comp, c);
        });
    }
}

}  // namespace bro::cdp
