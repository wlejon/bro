// Fetch over what the engine loads for a page: its documents, scripts, sheets,
// pictures, fonts and media, each offered to the clients before it is read
// (util/resource_interceptor.h).
//
// The page thread reads documents, scripts and sheets where it needs them, and
// is held there while clients are answered (Host::runPaused). Pictures and
// media are read on threads of their own, which leave their question for the
// page thread's next pump and wait. The page thread may itself be waiting for
// such a thread: when it has not been heard of for a while, the load goes on
// as if nobody had asked for it.

#include "cdp/cdp_host.h"

#include "bronze_host/host_performance_entries.h"
#include "engine/engine.h"
#include "util/log.h"
#include "util/main_loop_wake.h"
#include "util/remote_asset.h"
#include "util/resource_interceptor.h"
#include "util/string_utils.h"
#include "util/subresource_access.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <set>
#include <thread>

namespace bro::cdp {

namespace {

using util::InterceptedResource;
using util::ResourceKind;
using Clock = std::chrono::steady_clock;

constexpr std::chrono::milliseconds kPageThreadSilent{5000};
constexpr size_t kDoneKept = 5000;
const std::string kIdPrefix = "interception-";

struct Pattern {
    std::string url, type;
};

struct Decision {
    enum class Kind { Continue, Other, Fulfill, Fail } kind = Kind::Continue;
    std::string source;  // Other: the path or URL to read in its place
    std::string bytes, mime, error;
    int status = 200;
};

// One load asked about.
struct Item {
    std::string source;
    NetworkLoad load;
    bool pageDocument = false;
    bool announced = false;  // `load` is whole, and clients know of it
    std::optional<Decision> decision;
    Host::LoadedFile file;   // what a client gave
};
using ItemPtr = std::shared_ptr<Item>;

// Never destroyed: a decoder thread may be waiting in it at exit.
struct State {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<Pattern> patterns;
    std::vector<std::string> blocked;   // patterns of URLs that fail unasked
    engine::Engine* engine = nullptr;
    std::thread::id pageThread;
    Clock::time_point heard;            // of the page thread
    std::deque<ItemPtr> queue;          // other threads', not announced yet
    std::map<std::string, ItemPtr> asked;  // by request id
    std::unordered_map<std::string, std::deque<ItemPtr>> done;  // by source
    size_t doneCount = 0;

    // The page thread's alone.
    std::string patternText = "null";
    uint64_t generation = 0;
    bool documentNext = false;  // the page's own document is the next one read
    // A page's files are read more than once while it loads: asked about once.
    std::map<std::string, std::optional<InterceptedResource>> pageAnswers;
};

State& state() {
    static State* s = new State();
    return *s;
}

void hear(State& s) {
    std::lock_guard<std::mutex> lock(s.mutex);
    s.heard = Clock::now();
}

// CDP's patterns: '*' for any text, '?' for one character, '\' before either.
bool globMatches(const std::string& pattern, const std::string& text) {
    size_t p = 0, t = 0, star = std::string::npos, starText = 0;
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            starText = t;
            continue;
        }
        const bool escaped = p + 1 < pattern.size() && pattern[p] == '\\';
        const size_t at = escaped ? p + 1 : p;
        if (at < pattern.size() && ((!escaped && pattern[at] == '?') || pattern[at] == text[t])) {
            p = at + 1;
            ++t;
            continue;
        }
        if (star == std::string::npos) return false;
        p = star + 1;
        t = ++starText;
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

const char* typeOf(ResourceKind kind) {
    switch (kind) {
    case ResourceKind::Document: return "Document";
    case ResourceKind::Script: return "Script";
    case ResourceKind::Style: return "Stylesheet";
    case ResourceKind::Image: return "Image";
    case ResourceKind::Font: return "Font";
    case ResourceKind::Media: return "Media";
    }
    return "Other";
}

// With the state locked.
bool wanted(const State& s, const std::string& url, const std::string& type) {
    for (const Pattern& p : s.patterns)
        if ((p.type.empty() || p.type == type) && globMatches(p.url, url)) return true;
    return false;
}

// With the state locked.
bool blocks(const State& s, const std::string& url) {
    for (const std::string& pattern : s.blocked)
        if (globMatches(pattern, url)) return true;
    return false;
}

std::string netError(const std::string& reason) {
    static const std::map<std::string, const char*> names = {
        {"Aborted", "net::ERR_ABORTED"},
        {"AccessDenied", "net::ERR_ACCESS_DENIED"},
        {"AddressUnreachable", "net::ERR_ADDRESS_UNREACHABLE"},
        {"BlockedByClient", "net::ERR_BLOCKED_BY_CLIENT"},
        {"BlockedByResponse", "net::ERR_BLOCKED_BY_RESPONSE"},
        {"ConnectionAborted", "net::ERR_CONNECTION_ABORTED"},
        {"ConnectionClosed", "net::ERR_CONNECTION_CLOSED"},
        {"ConnectionFailed", "net::ERR_CONNECTION_FAILED"},
        {"ConnectionRefused", "net::ERR_CONNECTION_REFUSED"},
        {"ConnectionReset", "net::ERR_CONNECTION_RESET"},
        {"InternetDisconnected", "net::ERR_INTERNET_DISCONNECTED"},
        {"NameNotResolved", "net::ERR_NAME_NOT_RESOLVED"},
        {"TimedOut", "net::ERR_TIMED_OUT"}};
    const auto it = names.find(reason);
    return it == names.end() ? "net::ERR_FAILED" : it->second;
}

std::filesystem::path pathOf(const std::string& utf8) {
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

bool readSource(const std::string& source, std::string& bytes) {
    if (util::isHttpUrl(source)) {
        bytes = util::fetchRemoteCached(source);
        return !bytes.empty();
    }
    std::ifstream in(pathOf(source), std::ios::binary);
    if (!in) return false;
    bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// Tells the clients of a load that waits for them. On the page thread.
void announce(Host& h, const ItemPtr& item) {
    State& s = state();
    NetworkLoad& r = item->load;
    if (!h.frames().empty()) {
        const Frame& f = h.frames().front();
        r.frameId = f.id;
        r.loaderId = f.loaderId;
        r.documentUrl = f.url;
    }
    // A navigation's request is known by its document's loader.
    r.id = item->pageDocument ? r.loaderId : h.newLoadId();
    r.start = monotonicSeconds();
    const std::string id = kIdPrefix + r.id;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (item->decision) return;  // let go meanwhile
        item->announced = true;
        s.asked[id] = item;
    }
    reportRequest(h, r);
    h.event("Fetch.requestPaused", object([&](JsonOut& j) {
        j.key("requestId").string(id).key("networkId").string(r.id).key("frameId").string(r.frameId);
        j.key("resourceType").string(r.type).key("request").beginObject();
        j.key("url").string(r.url).key("method").string("GET").key("headers").beginObject().endObject();
        j.key("initialPriority").string("Medium").key("referrerPolicy").string("no-referrer").endObject();
    }));
}

void announceQueued(Host& h) {
    State& s = state();
    for (;;) {
        ItemPtr item;
        {
            std::lock_guard<std::mutex> lock(s.mutex);
            s.heard = Clock::now();
            if (s.queue.empty()) return;
            item = s.queue.front();
            s.queue.pop_front();
        }
        announce(h, item);
    }
}

// What was decided about `item`, which no client can answer any more.
Decision take(State& s, const ItemPtr& item) {
    std::lock_guard<std::mutex> lock(s.mutex);
    std::erase(s.queue, item);
    if (item->announced) s.asked.erase(kIdPrefix + item->load.id);
    if (!item->decision) item->decision = Decision{};
    return *item->decision;
}

// The loader's answer, and what Network is to say of it in `item`.
std::optional<InterceptedResource> carryOut(const ItemPtr& item, Decision d, ResourceKind kind) {
    if (d.kind == Decision::Kind::Continue) return std::nullopt;
    InterceptedResource answer;
    if (d.kind == Decision::Kind::Other) {
        if (!readSource(d.source, d.bytes)) {
            d.kind = Decision::Kind::Fail;
            d.error = "net::ERR_FAILED";
        }
        d.mime = mimeOf(d.source);
    }
    item->load.status = d.status;
    if (d.kind == Decision::Kind::Fail) {
        item->load.failed = answer.failed = true;
        item->load.error = d.error;
        return answer;
    }
    // An error's page is shown, and its picture; its script does not run.
    answer.failed = d.status >= 400 && kind != ResourceKind::Document && kind != ResourceKind::Image;
    answer.contentType = item->load.mime = d.mime;
    item->load.bytes = static_cast<int64_t>(d.bytes.size());
    item->file = {item->source, d.mime, d.bytes, true};
    answer.bytes = std::move(d.bytes);
    return answer;
}

// A document's load is told of here: nothing else reports one that was read.
void documentOver(Host& h, const ItemPtr& item) {
    NetworkLoad& r = item->load;
    if (!item->file.given && !r.failed) {
        std::error_code ec;
        const auto size = std::filesystem::file_size(pathOf(item->source), ec);
        r.failed = static_cast<bool>(ec);
        if (!ec) r.bytes = static_cast<int64_t>(size);
        item->file = {item->source, r.mime, {}, false};
    }
    r.end = monotonicSeconds();
    if (!r.failed) h.keepLoaded(r.id, item->file);
    reportResponse(h, r);
}

void keepDone(State& s, const ItemPtr& item) {
    std::lock_guard<std::mutex> lock(s.mutex);
    if (++s.doneCount > kDoneKept) {
        s.done.clear();
        s.doneCount = 1;
    }
    s.done[item->source].push_back(item);
}

// What is answered while the page thread waits in the middle of a load: the
// decisions, and what neither runs a script, lays out nor opens or closes a
// page. The rest waits for the load to go on.
bool answersMeanwhile(const std::string& method) {
    for (const char* domain : {"Fetch.", "IO.", "Schema.", "SystemInfo."})
        if (method.rfind(domain, 0) == 0) return true;
    static const std::set<std::string> safe = {
        "Browser.getVersion",      "Browser.getWindowForTarget", "Browser.getWindowBounds",
        "Browser.close",           "Browser.setDownloadBehavior", "Target.getTargets",
        "Target.getTargetInfo",    "Target.getBrowserContexts",  "Target.setDiscoverTargets",
        "Target.setAutoAttach",    "Target.attachToTarget",      "Target.attachToBrowserTarget",
        "Target.setRemoteLocations", "Target.activateTarget",    "Network.getCookies",
        "Network.getAllCookies",   "Storage.getCookies",         "Network.canEmulateNetworkConditions",
        "Network.canClearBrowserCache", "Network.canClearBrowserCookies"};
    return safe.count(method) != 0;
}

std::optional<InterceptedResource> askOnPageThread(const ItemPtr& item, ResourceKind kind) {
    State& s = state();
    Host& h = Host::get();
    if (!h.serving() || !h.enabledAt(h.pageTarget(), "Fetch")) return std::nullopt;
    announce(h, item);
    h.runPaused(h.pageTarget(), "Fetch", [&] {
        announceQueued(h);
        std::lock_guard<std::mutex> lock(s.mutex);
        return item->decision.has_value();
    }, answersMeanwhile);
    auto answer = carryOut(item, take(s, item), kind);
    if (kind == ResourceKind::Document) documentOver(h, item);
    else keepDone(s, item);
    return answer;
}

std::optional<InterceptedResource> askFromAnotherThread(const ItemPtr& item, ResourceKind kind) {
    State& s = state();
    {
        std::unique_lock<std::mutex> lock(s.mutex);
        s.queue.push_back(item);
        lock.unlock();
        util::wakeMainLoop();
        lock.lock();
        while (!item->decision) {
            s.changed.wait_for(lock, std::chrono::milliseconds(200));
            if (item->decision || Clock::now() - s.heard < kPageThreadSilent) continue;
            LOG_WARN("DevTools: '%s' loads unasked: the page is busy", item->load.url.c_str());
            break;
        }
    }
    auto answer = carryOut(item, take(s, item), kind);
    if (item->announced) keepDone(s, item);
    return answer;
}

std::optional<InterceptedResource> intercept(const std::string& source, ResourceKind kind) {
    State& s = state();
    engine::Engine* engine = nullptr;
    bool pageThread = false;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        engine = s.engine;
        pageThread = std::this_thread::get_id() == s.pageThread;
    }
    const bool text = kind == ResourceKind::Document || kind == ResourceKind::Script || kind == ResourceKind::Style;
    // Text is read elsewhere only to look ahead; the page's own read is asked about.
    if (!engine || (text && !pageThread)) return std::nullopt;

    const bool loading = pageThread && text && Host::get().pageLoading();
    if (loading) {
        if (const auto known = s.pageAnswers.find(source); known != s.pageAnswers.end()) return known->second;
    }
    auto item = std::make_shared<Item>();
    item->source = source;
    item->pageDocument = loading && kind == ResourceKind::Document && s.documentNext;
    if (item->pageDocument) {
        s.documentNext = false;
        const std::string& url = Host::get().frames().front().url;
        item->load.url = url.substr(0, url.find('#'));
    } else {
        item->load.url = bronze_host::loadedResourceUrl(source, engine);
    }
    item->load.type = typeOf(kind);
    item->load.mime = kind == ResourceKind::Document ? "text/html" : mimeOf(source);
    bool asks = false;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (kind != ResourceKind::Document && blocks(s, item->load.url)) {
            InterceptedResource none;
            none.failed = true;
            return none;  // told of as a load that failed (Host::pageLoaded)
        }
        asks = wanted(s, item->load.url, item->load.type);
        // Only what waits from now on counts the page thread's silence.
        if (asks && s.queue.empty() && s.asked.empty()) s.heard = Clock::now();
    }
    std::optional<InterceptedResource> answer;
    if (asks) answer = pageThread ? askOnPageThread(item, kind) : askFromAnotherThread(item, kind);
    if (loading) s.pageAnswers[source] = answer;
    return answer;
}

// Lets go of everything that waits.
void releaseAll(State& s) {
    std::lock_guard<std::mutex> lock(s.mutex);
    for (const ItemPtr& item : s.queue) item->decision = Decision{};
    for (const auto& [id, item] : s.asked)
        if (!item->decision) item->decision = Decision{};
    s.queue.clear();
    s.asked.clear();
    s.changed.notify_all();
}

// What Fetch.continueRequest's `url` names, or why it may not be read.
std::string otherSource(Host& h, const std::string& url, std::string& why) {
    const std::string source = util::isHttpUrl(url) ? url : h.engine().pathForAppUrl(url);
    if (source.empty()) why = "The request can go to an http(s) URL or a file of the app only";
    else why = util::subresourceRefusal(source);
    return source;
}

}  // namespace

void syncInterception(Host& h) {
    State& s = state();
    // The engine's loads are told of under the app's page, whichever they are for.
    const std::string text = h.hasEngine() ? h.fetchPatternsOf(h.pageTarget()) : std::string("null");
    std::vector<std::string> blocked = h.hasEngine() ? h.blockedOf(h.pageTarget()) : std::vector<std::string>{};
    std::string all = text;
    for (const std::string& pattern : blocked) all += "\n" + pattern;
    if (all == s.patternText) return;
    s.patternText = all;
    std::vector<Pattern> patterns;
    JsonValue list;
    std::string error;
    if (util::parseJson(text, list, &error)) {
        for (const JsonValue& p : list.array) {
            const auto field = [&](const char* key) { return p.get(key).isString() ? p.get(key).string : std::string(); };
            if (field("requestStage") == "Response") continue;
            const std::string url = field("urlPattern");
            patterns.push_back({url.empty() ? "*" : url, field("resourceType")});
        }
    }
    const bool asks = !patterns.empty(), on = asks || !blocked.empty();
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.patterns = std::move(patterns);
        s.blocked = std::move(blocked);
        s.engine = on ? &h.engine() : nullptr;
        s.pageThread = std::this_thread::get_id();
        s.heard = Clock::now();
    }
    util::setToolInterceptor(on ? &intercept : nullptr, on ? ++s.generation : 0);
    if (!asks) releaseAll(s);
}

bool blockedByClient(const std::string& url) {
    State& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    return blocks(s, url);
}

void tickInterception(Host& h) { announceQueued(h); }

void interceptionPageStarting() {
    State& s = state();
    s.pageAnswers.clear();
    s.documentNext = true;
    hear(s);
    // Pictures are kept by the interceptor's number: a new page asks for its own again.
    if (!s.engine) return;
    util::setToolInterceptor(&intercept, ++s.generation);
}

bool interceptsDocument(const std::string& url) {
    State& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.engine && wanted(s, url, "Document");
}

bool takeIntercepted(const std::string& source, NetworkLoad& r, Host::LoadedFile& file) {
    State& s = state();
    ItemPtr item;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto it = s.done.find(source);
        if (it == s.done.end()) return false;
        item = it->second.front();
        it->second.pop_front();
        if (it->second.empty()) s.done.erase(it);
        --s.doneCount;
    }
    r.id = item->load.id;
    r.loaderId = item->load.loaderId;
    r.status = item->load.status;
    r.error = item->load.error;
    if (item->load.failed) r.failed = true;
    if (item->file.given) {
        r.failed = false;
        r.mime = item->load.mime;
        r.bytes = item->load.bytes;
        file = item->file;
    }
    return true;
}

bool answerIntercepted(Host& h, const CallPtr& c) {
    State& s = state();
    const std::string id = c->str("requestId");
    if (id.rfind(kIdPrefix, 0) != 0) return false;
    ItemPtr item;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto it = s.asked.find(id);
        if (it != s.asked.end()) item = it->second;
    }
    if (!item) return h.fail(c, kInvalidParams, "Invalid InterceptionId."), true;

    Decision d;
    if (c->method == "Fetch.getResponseBody") {
        return h.fail(c, kServerError, "Can only get response body on requests captured after headers received."), true;
    } else if (c->method == "Fetch.failRequest") {
        d.kind = Decision::Kind::Fail;
        d.error = netError(c->str("errorReason"));
    } else if (c->method == "Fetch.fulfillRequest") {
        d.kind = Decision::Kind::Fulfill;
        d.status = static_cast<int>(c->num("responseCode", 200));
        if (d.status >= 300 && d.status < 400)
            return h.fail(c, kInvalidParams, "bro follows no redirect for a page's own load; continue it with another url"), true;
        d.mime = item->load.mime;
        for (const JsonValue& header : c->param("responseHeaders").array) {
            if (!header.get("name").isString() || !header.get("value").isString()) continue;
            if (util::toLower(header.get("name").string) != "content-type") continue;
            const std::string& value = header.get("value").string;
            d.mime = value.substr(0, value.find(';'));
        }
        const std::vector<uint8_t> body = util::base64Decode(c->str("body"));
        d.bytes.assign(body.begin(), body.end());
    } else if (const std::string url = c->str("url"); !url.empty() && url != item->load.url) {
        std::string why;
        d.kind = Decision::Kind::Other;
        d.source = otherSource(h, url, why);
        if (!why.empty()) return h.fail(c, kInvalidParams, why), true;
    }
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        item->decision = std::move(d);
        s.asked.erase(id);
        s.changed.notify_all();
    }
    h.reply(c);
    return true;
}

}  // namespace bro::cdp
