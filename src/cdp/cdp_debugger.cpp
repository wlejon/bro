// Debugger: breakpoints, stepping, the stack and its scopes, over bronze's
// debugger (embed/embed_debug.h).
//
// Scripts are debuggable when they are compiled while a debugger is attached,
// and one is from the first Debugger.enable to the last session's end: a page
// already running is debugged once it is reloaded. A script made of others (a
// page's classic scripts are one, a source map names more) is shown as each of
// them, with the text of the file, and as itself.
//
// While the page is paused its thread stays in Debugger::paused, which goes on
// answering clients (Host::runPaused).

#include "cdp/cdp_host.h"
#include "cdp/cdp_text.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_runtime.h"
#include "embed/embed.h"
#include "embed/embed_coverage.h"
#include "embed/embed_debug.h"
#include "engine/engine.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <utility>

namespace bro::cdp {

namespace ev = bronze::embed;
namespace dbg = bronze::embed::debug;
namespace bh = bro::bronze_host;

namespace {

constexpr const char* kPausedGroup = "backtrace";  // Chrome's name for it
constexpr size_t kMostFrames = 200;

// bro's own scripts and those with no file: "<devtools agent>", "<Function>".
bool isHidden(const std::string& file) { return file.empty() || file[0] == '<'; }

struct Script {
    std::string id;      // CDP's: "12", or "12.0" for a file that is part of 12
    uint32_t unit = 0;   // bronze's
    std::string file;
    std::string url;
    bool part = false;
};

struct Break {
    std::string id;
    std::string file;  // or:
    std::optional<std::regex> urls;
    uint32_t line = 0, column = 0;  // from 1; column 0: the line's first
    std::string condition;
    std::map<std::string, uint32_t> set;  // file -> bronze's breakpoint
};

class Debugger final : public dbg::Delegate {
public:
    static Debugger& get() {
        // Never destroyed, as the Host is not.
        static auto* d = new Debugger();
        return *d;
    }

    // ---- bronze's side ------------------------------------------------------

    dbg::Resume paused(dbg::Paused& at) override;

    // On the compiling thread.
    void scriptLoaded(const dbg::ScriptInfo& script) override {
        std::lock_guard<std::mutex> lock(mu_);
        if (covering_ && !isHidden(script.file)) dbg::coverScript(script.id);
        loaded_.push_back(script);
        if (isHidden(script.file) || !active_) return;
        for (Break& b : breaks_) {
            if (!b.urls) continue;
            setWhereMatching(b, script.file);
            for (const std::string& source : script.sources) setWhereMatching(b, source);
        }
    }

    void logged(uint32_t, const dbg::Location& at, const std::string& text) override {
        std::lock_guard<std::mutex> lock(mu_);
        notes_.emplace_back(at, text);
    }

    void breakpointResolved(uint32_t id, const dbg::BreakpointStatus&) override {
        std::lock_guard<std::mutex> lock(mu_);
        resolved_.push_back(id);
    }

    // ---- the page thread's --------------------------------------------------

    bool isPaused() const { return at_ != nullptr; }
    uint64_t pausedIn() const { return comp_; }

    ev::CallResult evaluateOutermost(const std::string& source) {
        const std::vector<dbg::Frame>& frames = at_->frames();
        size_t last = 0;
        for (size_t i = 0; i < frames.size(); ++i)
            if (!frames[i].waiting) last = i;
        return at_->evaluate(source, last);
    }

    void tick(Host& h) {
        if (!attached_) return;
        flush(h);
        if (covering_ && !h.anyEnabled("Profiler")) endCoverage();
        if (at_ || covering_ || h.anyEnabled("Debugger")) return;
        // Nobody debugs any more.
        dbg::detach();
        attached_ = false;
        exceptions_ = "none";
        skip_ = false;
        boxed_.clear();
        boxedRanges_.clear();
        asyncStacks_ = true;
        std::lock_guard<std::mutex> lock(mu_);
        breaks_.clear();
        active_ = true;
        landing_ = 0;
    }

    // The page's scripts are gone; the breakpoints wait for the new ones.
    void pageStarting() {
        known_.clear();
        boxedRanges_.clear();
        std::lock_guard<std::mutex> lock(mu_);
        loaded_.clear();
        resolved_.clear();
        notes_.clear();
    }

    void enable(Host& h, const CallPtr& c);
    void startCoverage(Host& h, const CallPtr& c);
    void takeCoverage(Host& h, const CallPtr& c);
    void endCoverage() {
        std::lock_guard<std::mutex> lock(mu_);
        if (covering_) dbg::stopCoverage();
        covering_ = false;
    }
    void setByUrl(Host& h, const CallPtr& c);
    void setAt(Host& h, const CallPtr& c);
    void remove(Host& h, const CallPtr& c);
    void setActive(Host& h, const CallPtr& c);
    void setExceptions(Host& h, const CallPtr& c);
    void places(Host& h, const CallPtr& c);
    void source(Host& h, const CallPtr& c);
    void pause(Host& h, const CallPtr& c);
    void go(Host& h, const CallPtr& c, dbg::Resume how);
    void goTo(Host& h, const CallPtr& c);
    void evaluate(Host& h, const CallPtr& c);
    void setVariable(Host& h, const CallPtr& c);
    /// False: the object is no scope of a pause.
    bool scopeProperties(Host& h, const CallPtr& c);
    void skipAll(bool on) { skip_ = on; }
    void letGo() { resumed_ = true; }
    void setBoxed(Host& h, const CallPtr& c);
    void setBoxedRanges(Host& h, const CallPtr& c);
    void search(Host& h, const CallPtr& c);
    void setAsyncDepth(Host& h, const CallPtr& c) {
        asyncStacks_ = c->num("maxDepth") > 0;
        h.reply(c);
    }

private:
    Debugger() = default;

    /// Whether a client said to step past what is at `at` of `s`: a library.
    bool boxed(const Script& s, const dbg::Location& at) const;

    /// Attached from here on; false, and `c` answered, when it cannot be.
    bool attachFor(Host& h, const CallPtr& c);

    std::string urlOfFile(const std::string& file) const {
        if (isHidden(file) || file.rfind("devtools:", 0) == 0) return {};
        if (file.find("://") != std::string::npos) return file;
        const std::string path = slashes(file);
        if (startsWithPath(path, root_)) return "bro://app/" + encoded(path.substr(root_.size() + 1));
        if (path[0] == '/') return "file://" + encoded(path);
        if (path.size() > 1 && path[1] == ':') return "file:///" + encoded(path);
        return "bro://app/" + encoded(path);
    }

    // Under mu_.
    void setIn(Break& b, const std::string& file) {
        if (b.set.count(file)) return;
        dbg::BreakpointSpec spec;
        spec.file = file;
        spec.line = b.line;
        spec.column = b.column;
        spec.condition = b.condition;
        const uint32_t id = dbg::setBreakpoint(std::move(spec));
        b.set[file] = id;
        resolved_.push_back(id);
    }
    void setWhereMatching(Break& b, const std::string& file) {
        const std::string url = urlOfFile(file);
        if (!url.empty() && std::regex_search(url, *b.urls)) setIn(b, file);
    }
    void setNow(Break& b) {
        if (!b.urls) return setIn(b, b.file);
        for (const Script& s : known_) setWhereMatching(b, s.file);
    }
    static void unset(Break& b) {
        for (const auto& [file, id] : b.set) dbg::removeBreakpoint(id);
        b.set.clear();
    }

    void flush(Host& h);
    void know(Host& h, const dbg::ScriptInfo& info);
    std::string textOf(const Script& s) const { return s.part ? readText(s.file) : dbg::scriptText(s.unit); }
    std::string parsedJson(Host& h, const Script& s) const;
    const Script* byId(const std::string& id) const {
        for (const Script& s : known_)
            if (s.id == id) return &s;
        return nullptr;
    }
    // Where a frame is, in a script a client was told of.
    std::pair<const Script*, dbg::Location> placeOf(const dbg::Frame& f) const {
        const Script* unit = nullptr;
        for (const Script& s : known_) {
            if (s.unit != f.script) continue;
            if (!s.part) unit = &s;
            else if (s.file == f.location.file) return {&s, f.location};
        }
        return {unit, f.compiled};
    }
    const Script* byFile(const std::string& file) const {
        for (auto it = known_.rbegin(); it != known_.rend(); ++it)
            if (it->file == file) return &*it;
        return nullptr;
    }
    static std::string location(const Script& s, const dbg::Location& at) {
        return object([&](JsonOut& j) {
            j.key("scriptId").string(s.id).key("lineNumber").integer(at.line ? at.line - 1 : 0);
            j.key("columnNumber").integer(at.column ? at.column - 1 : 0);
        });
    }
    // The locations a breakpoint has found; under mu_.
    std::string locationsOf(const Break& b) const {
        std::string out;
        for (const auto& [file, id] : b.set) {
            const dbg::BreakpointStatus status = dbg::breakpointStatus(id);
            const Script* s = status.verified ? byFile(status.location.file) : nullptr;
            if (s) out += (out.empty() ? "" : ",") + location(*s, status.location);
        }
        return out;
    }
    bool add(Host& h, const CallPtr& c, Break b, std::string& locations);

    std::string wrap(Host& h, const ev::Persistent& value, const std::string& how) const {
        ev::Persistent json;
        if (!h.callAgent(comp_, "wrap", {value, ev::Persistent(ev::fromUtf8(how))}, &json) || !ev::isString(json.get()))
            return "{\"type\":\"undefined\"}";
        return ev::toUtf8(json.get());
    }
    std::string pausedJson(Host& h);
    std::string frameJson(Host& h, size_t index);
    std::string waitingJson(const std::vector<dbg::Frame>& frames) const;

    bool needsEnabled(Host& h, const CallPtr& c) {
        if (attached_ && h.sessionOf(c)->domains.count("Debugger")) return true;
        h.fail(c, kServerError, "Debugger agent is not enabled");
        return false;
    }
    bool needsPaused(Host& h, const CallPtr& c) {
        if (at_ && !resumed_) return true;
        h.fail(c, kServerError, "Can only perform operation while paused.");
        return false;
    }
    // "3.0": the first frame of the third pause.
    bool frameOf(const std::string& id, size_t& frame) const {
        const size_t dot = id.find('.');
        if (!at_ || dot == std::string::npos || std::strtoull(id.c_str(), nullptr, 10) != serial_) return false;
        frame = std::strtoull(id.c_str() + dot + 1, nullptr, 10);
        return frame < at_->frames().size();
    }

    std::mutex mu_;  // what scriptLoaded and its kin touch
    std::vector<dbg::ScriptInfo> loaded_;
    std::vector<uint32_t> resolved_;
    std::vector<std::pair<dbg::Location, std::string>> notes_;
    std::vector<Break> breaks_;
    bool active_ = true;  // Debugger.setBreakpointsActive
    bool covering_ = false;  // Profiler.startPreciseCoverage
    std::string root_;   // the app's directory

    // The page thread's own.
    bool attached_ = false;
    bool skip_ = false;
    std::string exceptions_ = "none";
    std::vector<Script> known_;
    uint32_t landing_ = 0;  // continueToLocation's breakpoint
    dbg::Paused* at_ = nullptr;
    uint64_t comp_ = 0;
    uint64_t serial_ = 0;
    bool resumed_ = false;
    dbg::Resume how_ = dbg::Resume::Continue;
    dbg::Resume last_ = dbg::Resume::Continue;  // how the page was last let go
    std::vector<std::regex> boxed_;             // of URLs
    std::map<std::string, std::vector<std::pair<uint32_t, uint32_t>>> boxedRanges_;  // by script id
    bool asyncStacks_ = true;
};

std::string how(const std::string& group, bool byValue, bool preview) {
    return object([&](JsonOut& j) {
        j.key("group").string(group).key("byValue").boolean(byValue).key("preview").boolean(preview);
    });
}

// ---------------------------------------------------------------------------
// Scripts
// ---------------------------------------------------------------------------

std::string Debugger::parsedJson(Host& h, const Script& s) const {
    const std::string text = textOf(s);
    const int64_t lines = std::count(text.begin(), text.end(), '\n');
    const size_t last = text.rfind('\n');
    const Context* ctx = h.contextNamed(0, {});
    char hash[17];
    std::snprintf(hash, sizeof hash, "%016llx", static_cast<unsigned long long>(std::hash<std::string>{}(text)));
    return object([&](JsonOut& j) {
        j.key("scriptId").string(s.id).key("url").string(s.url).key("startLine").integer(0).key("startColumn").integer(0);
        j.key("endLine").integer(lines);
        j.key("endColumn").integer(static_cast<int64_t>(last == std::string::npos ? text.size() : text.size() - last - 1));
        j.key("executionContextId").integer(ctx ? ctx->id : 0).key("hash").string(hash).key("buildId").string("");
        j.key("isLiveEdit").boolean(false).key("sourceMapURL").string("").key("hasSourceURL").boolean(false);
        j.key("isModule").boolean(false).key("length").integer(static_cast<int64_t>(text.size()));
        j.key("scriptLanguage").string("JavaScript");
    });
}

void Debugger::know(Host& h, const dbg::ScriptInfo& info) {
    if (isHidden(info.file)) return;
    for (const Script& s : known_)
        if (s.unit == info.id) return;
    const std::string id = std::to_string(info.id);
    const size_t first = known_.size();
    known_.push_back({id, info.id, info.file, urlOfFile(info.file), false});
    int part = 0;
    for (const std::string& source : info.sources)
        if (!isHidden(source))
            known_.push_back({id + "." + std::to_string(part++), info.id, source, urlOfFile(source), true});
    for (size_t i = first; i < known_.size(); ++i) h.event("Debugger.scriptParsed", parsedJson(h, known_[i]));
}

// What other threads left: scripts first, since the rest names them.
void Debugger::flush(Host& h) {
    std::vector<dbg::ScriptInfo> loaded;
    std::vector<uint32_t> resolved;
    std::vector<std::pair<dbg::Location, std::string>> notes;
    {
        std::lock_guard<std::mutex> lock(mu_);
        loaded.swap(loaded_);
        resolved.swap(resolved_);
        notes.swap(notes_);
    }
    for (const dbg::ScriptInfo& info : loaded) know(h, info);
    for (const uint32_t id : resolved) {
        const dbg::BreakpointStatus status = dbg::breakpointStatus(id);
        const Script* s = status.verified ? byFile(status.location.file) : nullptr;
        if (!s) continue;
        std::string name;
        {
            std::lock_guard<std::mutex> lock(mu_);
            for (const Break& b : breaks_)
                for (const auto& [file, set] : b.set)
                    if (set == id) name = b.id;
        }
        if (name.empty()) continue;
        h.event("Debugger.breakpointResolved",
                "{\"breakpointId\":" + JsonOut::quoted(name) + ",\"location\":" + location(*s, status.location) + "}");
    }
    for (const auto& [at, text] : notes) {
        h.event("Log.entryAdded", "{\"entry\":" + object([&](JsonOut& j) {
            j.key("source").string("javascript").key("level").string("warning").key("text").string(text);
            j.key("timestamp").raw(number(epochSeconds() * 1000)).key("url").string(urlOfFile(at.file));
            j.key("lineNumber").integer(at.line ? at.line - 1 : 0);
        }) + "}");
    }
}

bool Debugger::attachFor(Host& h, const CallPtr& c) {
    if (attached_) return true;
    {
        std::lock_guard<std::mutex> lock(mu_);
        root_ = slashes(h.engine().appDir());
        while (!root_.empty() && root_.back() == '/') root_.pop_back();
    }
    if (!dbg::attach(this)) {
        h.fail(c, kServerError, "Another debugger is attached to this program");
        return false;
    }
    dbg::nameThread("page");
    attached_ = true;
    return true;
}

// Precise coverage: which functions ran, not how often, of what is compiled
// from here on and what was while a debugger was attached.
void Debugger::startCoverage(Host& h, const CallPtr& c) {
    if (!h.sessionOf(c)->domains.count("Profiler")) return h.fail(c, kServerError, "Profiler is not enabled");
    if (!attachFor(h, c)) return;
    flush(h);
    {
        std::lock_guard<std::mutex> lock(mu_);
        covering_ = true;
        for (const Script& s : known_)
            if (!s.part) dbg::coverScript(s.unit);
    }
    h.reply(c, "{\"timestamp\":" + number(monotonicSeconds()) + "}");
}

void Debugger::takeCoverage(Host& h, const CallPtr& c) {
    if (!attached_ || !covering_) return h.fail(c, kServerError, "Precise coverage has not been started.");
    flush(h);
    std::string list;
    for (const Script& s : known_) {
        if (s.part) continue;
        const std::vector<dbg::FunctionRange> functions = dbg::functionCoverage(s.unit);
        if (functions.empty()) continue;
        // bronze's offsets are bytes of UTF-8, CDP's are UTF-16 units.
        const std::string text = dbg::scriptText(s.unit);
        std::vector<uint32_t> units(text.size() + 1);
        uint32_t n = 0;
        for (size_t i = 0; i < text.size(); ++i) {
            units[i] = n;
            const auto b = static_cast<unsigned char>(text[i]);
            if ((b & 0xC0) != 0x80) n += b >= 0xF0 ? 2 : 1;
        }
        units[text.size()] = n;
        const auto at = [&](uint32_t byte) { return int64_t{units[std::min<size_t>(byte, text.size())]}; };
        list += (list.empty() ? "" : ",") + object([&](JsonOut& j) {
            j.key("scriptId").string(s.id).key("url").string(s.url).key("functions").beginArray();
            for (const dbg::FunctionRange& f : functions) {
                j.beginObject().key("functionName").string(f.name).key("isBlockCoverage").boolean(false);
                j.key("ranges").beginArray().beginObject().key("startOffset").integer(at(f.begin));
                j.key("endOffset").integer(at(f.end)).key("count").integer(f.reached ? 1 : 0).endObject().endArray();
                j.endObject();
            }
            j.endArray();
        });
    }
    dbg::resetCoverage();  // each taking tells of what ran since the last
    h.reply(c, "{\"result\":[" + list + "],\"timestamp\":" + number(monotonicSeconds()) + "}");
}

void Debugger::enable(Host& h, const CallPtr& c) {
    if (!attachFor(h, c)) return;
    Session* s = h.sessionOf(c);
    const bool first = s->domains.insert("Debugger").second;
    h.reply(c, "{\"debuggerId\":\"bro\"}");
    if (first)
        for (const Script& script : known_) h.eventTo(*s, "Debugger.scriptParsed", parsedJson(h, script));
}

void Debugger::source(Host& h, const CallPtr& c) {
    const Script* s = byId(c->str("scriptId"));
    if (!s) return h.fail(c, kServerError, "No script for id: " + c->str("scriptId"));
    h.reply(c, "{\"scriptSource\":" + JsonOut::quoted(textOf(*s)) + "}");
}

// ---------------------------------------------------------------------------
// Breakpoints
// ---------------------------------------------------------------------------

bool Debugger::add(Host& h, const CallPtr& c, Break b, std::string& locations) {
    std::lock_guard<std::mutex> lock(mu_);
    for (const Break& other : breaks_) {
        if (other.id != b.id) continue;
        h.fail(c, kServerError, "Breakpoint at specified location already exists.");
        return false;
    }
    if (active_) setNow(b);
    locations = locationsOf(b);
    breaks_.push_back(std::move(b));
    return true;
}

void Debugger::setByUrl(Host& h, const CallPtr& c) {
    if (!needsEnabled(h, c)) return;
    const std::string url = c->str("url"), regex = c->str("urlRegex");
    if (!c->param("lineNumber").isNumber() || c->num("lineNumber") < 0)
        return h.fail(c, kInvalidParams, "Invalid parameters: lineNumber is a number");
    if (url.empty() == regex.empty())
        return h.fail(c, kInvalidParams, "Either url or urlRegex must be specified.");
    flush(h);
    Break b;
    b.line = static_cast<uint32_t>(std::max(0, c->integer("lineNumber"))) + 1;
    b.column = c->integer("columnNumber") > 0 ? static_cast<uint32_t>(c->integer("columnNumber")) + 1 : 0;
    b.condition = c->str("condition");
    b.id = (regex.empty() ? "1:" : "2:") + std::to_string(b.line - 1) + ":" +
           std::to_string(b.column ? b.column - 1 : 0) + ":" + (regex.empty() ? url : regex);
    if (regex.empty()) {
        b.file = h.engine().pathForAppUrl(url);
        if (b.file.empty()) b.file = url;  // bronze reads file:// itself
    } else {
        try {
            b.urls.emplace(regex, std::regex::ECMAScript);
        } catch (const std::regex_error&) {
            return h.fail(c, kInvalidParams, "Invalid parameters: urlRegex is not a regular expression");
        }
    }
    const std::string id = b.id;
    std::string locations;
    if (add(h, c, std::move(b), locations))
        h.reply(c, "{\"breakpointId\":" + JsonOut::quoted(id) + ",\"locations\":[" + locations + "]}");
}

void Debugger::setAt(Host& h, const CallPtr& c) {
    if (!needsEnabled(h, c)) return;
    const JsonValue& at = c->param("location");
    const Script* s = at.get("scriptId").isString() ? byId(at.get("scriptId").string) : nullptr;
    if (!s || !at.get("lineNumber").isNumber()) return h.fail(c, kServerError, "No script for the location");
    Break b;
    b.file = s->file;
    b.line = static_cast<uint32_t>(at.get("lineNumber").number) + 1;
    b.column = at.get("columnNumber").isNumber() && at.get("columnNumber").number > 0
                   ? static_cast<uint32_t>(at.get("columnNumber").number) + 1
                   : 0;
    b.condition = c->str("condition");
    b.id = "4:" + s->id + ":" + std::to_string(b.line - 1) + ":" + std::to_string(b.column ? b.column - 1 : 0);
    const std::string id = b.id, fallback = location(*s, {b.file, b.line, b.column});
    std::string locations;
    if (add(h, c, std::move(b), locations))
        h.reply(c, "{\"breakpointId\":" + JsonOut::quoted(id) +
                       ",\"actualLocation\":" + (locations.empty() ? fallback : locations) + "}");
}

void Debugger::remove(Host& h, const CallPtr& c) {
    if (!needsEnabled(h, c)) return;
    {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = std::find_if(breaks_.begin(), breaks_.end(),
                                     [&](const Break& b) { return b.id == c->str("breakpointId"); });
        if (it != breaks_.end()) {
            unset(*it);
            breaks_.erase(it);
        }
    }
    h.reply(c);
}

void Debugger::setActive(Host& h, const CallPtr& c) {
    if (!needsEnabled(h, c)) return;
    {
        std::lock_guard<std::mutex> lock(mu_);
        active_ = c->flag("active");
        for (Break& b : breaks_) {
            if (active_) setNow(b);
            else unset(b);
        }
    }
    h.reply(c);
}

void Debugger::setExceptions(Host& h, const CallPtr& c) {
    if (!needsEnabled(h, c)) return;
    const std::string state = c->str("state");
    if (state != "none" && state != "caught" && state != "uncaught" && state != "all")
        return h.fail(c, kInvalidParams, "Unknown pause on exceptions mode: " + state);
    exceptions_ = state;
    dbg::setExceptionMode(state == "none"       ? dbg::ExceptionMode::None
                          : state == "uncaught" ? dbg::ExceptionMode::Uncaught
                                                : dbg::ExceptionMode::All);
    h.reply(c);
}

void Debugger::places(Host& h, const CallPtr& c) {
    if (!needsEnabled(h, c)) return;
    const JsonValue &start = c->param("start"), &end = c->param("end");
    const Script* s = start.get("scriptId").isString() ? byId(start.get("scriptId").string) : nullptr;
    if (!s) return h.fail(c, kServerError, "Cannot retrive script context");
    const auto at = [](const JsonValue& v, const char* key) {
        const JsonValue& n = v.get(key);
        return n.isNumber() && n.number > 0 ? static_cast<uint32_t>(n.number) + 1 : 1u;
    };
    const uint32_t fromLine = at(start, "lineNumber"), fromColumn = at(start, "columnNumber");
    const bool bounded = end.isObject();
    const uint32_t toLine = bounded ? at(end, "lineNumber") : UINT32_MAX, toColumn = at(end, "columnNumber");
    std::string list;
    for (const dbg::Location& l : dbg::breakpointLocations(s->file, fromLine, toLine)) {
        if (l.line == fromLine && l.column < fromColumn) continue;
        if (bounded && l.line == toLine && l.column >= toColumn) continue;
        list += (list.empty() ? "" : ",") + location(*s, l);
    }
    h.reply(c, "{\"locations\":[" + list + "]}");
}

// ---------------------------------------------------------------------------
// Pausing
// ---------------------------------------------------------------------------

dbg::Resume Debugger::paused(dbg::Paused& at) {
    // A worker's thread, a system panel's script: not the page a client has.
    if (!bh::onPageRealmThread()) return dbg::Resume::Continue;
    Host& h = Host::get();
    const uint64_t comp = bh::currentCompartmentId();
    if (at_ || skip_ || !h.serving() || !h.hasEngine() || !h.anyEnabled("Debugger") || !h.hasAgent(comp))
        return dbg::Resume::Continue;
    flush(h);
    const std::vector<dbg::Frame>& frames = at.frames();
    if (frames.empty()) return dbg::Resume::Continue;
    // Stepped into a script of bro's own (an iframe's agent): out again.
    const auto top = placeOf(frames.front());
    if (!top.first) return at.reason() == dbg::PauseReason::Step ? dbg::Resume::StepOut : dbg::Resume::Continue;
    // In a library: a breakpoint stops there, nothing else does. A step in goes
    // on until it comes to the page's own code, as a callback of its is.
    if (at.reason() != dbg::PauseReason::Breakpoint && boxed(*top.first, top.second)) {
        if (at.reason() != dbg::PauseReason::Step && at.reason() != dbg::PauseReason::Requested)
            return dbg::Resume::Continue;
        return last_ == dbg::Resume::StepIn ? dbg::Resume::StepIn : dbg::Resume::StepOut;
    }
    if (at.reason() == dbg::PauseReason::Exception && exceptions_ == "caught" && at.uncaught())
        return dbg::Resume::Continue;
    if (landing_) {
        dbg::removeBreakpoint(landing_);
        landing_ = 0;
    }

    at_ = &at;
    comp_ = comp;
    ++serial_;
    resumed_ = false;
    how_ = dbg::Resume::Continue;
    h.event("Debugger.paused", pausedJson(h));
    h.runPaused("Debugger", [this] { return resumed_; }, [](const std::string& method) {
        // What reads, and what cannot run the page's own handlers.
        const size_t dot = method.find('.');
        const std::string domain = method.substr(0, dot);
        for (const char* d : {"Debugger", "Runtime", "Browser", "Target", "CSS", "Log", "Console", "Performance"})
            if (domain == d) return true;
        const std::string verb = dot == std::string::npos ? std::string() : method.substr(dot + 1);
        for (const char* v : {"get", "describe", "resolve", "request", "query", "push", "enable", "disable", "add",
                              "create", "setLifecycleEventsEnabled"})
            if (verb.rfind(v, 0) == 0) return true;
        // The page goes on, and is then loaded.
        if (method == "Page.reload" || method == "Page.navigate") Debugger::get().letGo();
        return false;
    });
    at_ = nullptr;
    h.callAgent(comp, "releaseGroup", {ev::Persistent(ev::fromUtf8(kPausedGroup))});
    h.event("Debugger.resumed", "{}");
    return last_ = how_;
}

bool Debugger::boxed(const Script& s, const dbg::Location& at) const {
    for (const std::regex& r : boxed_)
        if (std::regex_search(s.url, r)) return true;
    // Each position turns it on or off from there.
    const auto ranges = boxedRanges_.find(s.id);
    if (ranges == boxedRanges_.end()) return false;
    const std::pair<uint32_t, uint32_t> here{at.line, at.column};
    return std::count_if(ranges->second.begin(), ranges->second.end(), [&](const auto& p) { return p <= here; }) % 2 == 1;
}

void Debugger::setBoxed(Host& h, const CallPtr& c) {
    std::vector<std::regex> patterns;
    for (const JsonValue& p : c->param("patterns").array) {
        try {
            patterns.emplace_back(p.string, std::regex::ECMAScript);
        } catch (const std::regex_error&) {
            return h.fail(c, kServerError, "Pattern parser error: " + p.string);
        }
    }
    boxed_ = std::move(patterns);
    h.reply(c);
}

void Debugger::setBoxedRanges(Host& h, const CallPtr& c) {
    const std::string id = c->str("scriptId");
    if (!byId(id)) return h.fail(c, kServerError, "No script with passed id.");
    std::vector<std::pair<uint32_t, uint32_t>> places;
    for (const JsonValue& p : c->param("positions").array) {
        if (!p.get("lineNumber").isNumber() || !p.get("columnNumber").isNumber() || p.get("lineNumber").number < 0 ||
            p.get("columnNumber").number < 0)
            return h.fail(c, kServerError, "Position missing 'line' or 'line' < 0.");
        places.emplace_back(static_cast<uint32_t>(p.get("lineNumber").number) + 1,
                            static_cast<uint32_t>(p.get("columnNumber").number) + 1);
        if (places.size() > 1 && !(places[places.size() - 2] < places.back()))
            return h.fail(c, kServerError, "Input positions array is not sorted or contains duplicate values.");
    }
    if (places.empty()) boxedRanges_.erase(id);
    else boxedRanges_[id] = std::move(places);
    h.reply(c);
}

void Debugger::search(Host& h, const CallPtr& c) {
    const Script* s = byId(c->str("scriptId"));
    if (!s) return h.fail(c, kServerError, "No script for id: " + c->str("scriptId"));
    std::string list;
    if (!searchLines(textOf(*s), *c, list)) return h.fail(c, kServerError, "The query is not a regular expression");
    h.reply(c, "{\"result\":[" + list + "]}");
}

std::string Debugger::frameJson(Host& h, size_t index) {
    const dbg::Frame& f = at_->frames()[index];
    const auto place = placeOf(f);
    std::string scopes;
    size_t n = 0;
    bool local = false;
    for (const dbg::Scope& scope : at_->scopes(index)) {
        const char* type = "block";
        switch (scope.kind) {
        case bronze::DebugScope::Kind::Module: type = "module"; break;
        case bronze::DebugScope::Kind::Function:
            type = local ? "closure" : "local";
            local = true;
            break;
        case bronze::DebugScope::Kind::Block: type = "block"; break;
        case bronze::DebugScope::Kind::Catch: type = "catch"; break;
        case bronze::DebugScope::Kind::With: type = "with"; break;
        }
        // Its variables are read when a client opens it (scopeProperties).
        scopes += object([&](JsonOut& j) {
            j.key("type").string(type).key("object").beginObject().key("type").string("object");
            j.key("className").string("Object").key("description").string("Object");
            j.key("objectId").string("scope:" + std::to_string(serial_) + "." + std::to_string(index) + "." +
                                     std::to_string(n)).endObject();
        }) + ",";
        ++n;
    }
    ev::Persistent global;
    std::string globalJson = "{\"type\":\"object\"}";
    if (h.callAgent(comp_, "wrapGlobal", {ev::Persistent(ev::fromUtf8(how(kPausedGroup, false, false)))}, &global) &&
        ev::isString(global.get()))
        globalJson = ev::toUtf8(global.get());
    scopes += "{\"type\":\"global\",\"object\":" + globalJson + "}";
    const std::string self = wrap(h, ev::Persistent(at_->thisValue(index)), how(kPausedGroup, false, false));
    return object([&](JsonOut& j) {
        j.key("callFrameId").string(std::to_string(serial_) + "." + std::to_string(index));
        j.key("functionName").string(f.function).key("location").raw(location(*place.first, place.second));
        j.key("url").string(place.first->url).key("scopeChain").raw("[" + scopes + "]").key("this").raw(self);
        j.key("canBeRestarted").boolean(false);
    });
}

// The async functions that wait for the one that is paused.
std::string Debugger::waitingJson(const std::vector<dbg::Frame>& frames) const {
    std::string list;
    for (const dbg::Frame& f : frames) {
        if (!f.waiting) continue;
        const auto place = placeOf(f);
        const Script* script = place.first;
        const dbg::Location& at = place.second;
        if (!script) continue;
        list += (list.empty() ? "" : ",") + object([&](JsonOut& j) {
            j.key("functionName").string(f.function).key("scriptId").string(script->id).key("url").string(script->url);
            j.key("lineNumber").integer(at.line ? at.line - 1 : 0).key("columnNumber").integer(at.column ? at.column - 1 : 0);
        });
    }
    return list;
}

std::string Debugger::pausedJson(Host& h) {
    const std::vector<dbg::Frame>& frames = at_->frames();
    std::string list;
    for (size_t i = 0; i < frames.size() && i < kMostFrames; ++i) {
        if (frames[i].waiting || !placeOf(frames[i]).first) continue;
        list += (list.empty() ? "" : ",") + frameJson(h, i);
    }
    std::string hits;
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (const Break& b : breaks_)
            for (const auto& [file, id] : b.set)
                if (std::find(at_->breakpoints().begin(), at_->breakpoints().end(), id) != at_->breakpoints().end())
                    hits += (hits.empty() ? "" : ",") + JsonOut::quoted(b.id);
    }
    const bool exception = at_->reason() == dbg::PauseReason::Exception;
    std::string out = "{\"callFrames\":[" + list + "],\"reason\":" + (exception ? "\"exception\"" : "\"other\"") +
                      ",\"hitBreakpoints\":[" + hits + "]";
    if (exception) {
        std::string data = wrap(h, ev::Persistent(at_->value()), how(kPausedGroup, false, true));
        data.pop_back();  // the closing brace
        out += ",\"data\":" + data + ",\"uncaught\":" + (at_->uncaught() ? "true" : "false") + "}";
    }
    if (const std::string waiting = asyncStacks_ ? waitingJson(frames) : std::string(); !waiting.empty())
        out += ",\"asyncStackTrace\":{\"description\":\"await\",\"callFrames\":[" + waiting + "]}";
    return out + "}";
}

void Debugger::pause(Host& h, const CallPtr& c) {
    if (!needsEnabled(h, c)) return;
    if (!at_) {
        uint64_t page = 0;
        for (const dbg::ThreadInfo& t : dbg::threads())
            if (t.name == "page") page = t.id;
        last_ = dbg::Resume::StepIn;  // on through a library to the page's own code
        dbg::requestPause(page);
    }
    h.reply(c);
}

void Debugger::go(Host& h, const CallPtr& c, dbg::Resume how) {
    if (!needsPaused(h, c)) return;
    how_ = how;
    resumed_ = true;
    h.reply(c);
}

void Debugger::goTo(Host& h, const CallPtr& c) {
    if (!needsPaused(h, c)) return;
    const JsonValue& at = c->param("location");
    const Script* s = at.get("scriptId").isString() ? byId(at.get("scriptId").string) : nullptr;
    if (!s || !at.get("lineNumber").isNumber()) return h.fail(c, kServerError, "Cannot continue to specified location");
    dbg::BreakpointSpec spec;
    spec.file = s->file;
    spec.line = static_cast<uint32_t>(at.get("lineNumber").number) + 1;
    if (at.get("columnNumber").isNumber()) spec.column = static_cast<uint32_t>(at.get("columnNumber").number) + 1;
    landing_ = dbg::setBreakpoint(std::move(spec));
    go(h, c, dbg::Resume::Continue);
}

// ---------------------------------------------------------------------------
// Looking around
// ---------------------------------------------------------------------------

void Debugger::evaluate(Host& h, const CallPtr& c) {
    if (!needsPaused(h, c)) return;
    size_t frame = 0;
    if (!frameOf(c->str("callFrameId"), frame)) return h.fail(c, kServerError, "Invalid call frame id");
    if (c->flag("throwOnSideEffect")) return h.fail(c, kServerError, "bro cannot tell whether an expression has side effects");
    const ev::CallResult r = at_->evaluate(c->str("expression"), frame);
    const ev::Persistent value(r.value);
    const std::string wanted = how(c->str("objectGroup", kPausedGroup), c->flag("returnByValue"), c->flag("generatePreview"));
    ev::Persistent json;
    if (!h.callAgent(comp_, r.thrown ? "wrapThrown" : "wrapResult", {value, ev::Persistent(ev::fromUtf8(wanted))}, &json) ||
        !ev::isString(json.get()))
        return h.fail(c, kServerError, "Object couldn't be returned by value");
    h.reply(c, ev::toUtf8(json.get()));
}

void Debugger::setVariable(Host& h, const CallPtr& c) {
    if (!needsPaused(h, c)) return;
    size_t frame = 0;
    if (!frameOf(c->str("callFrameId"), frame)) return h.fail(c, kServerError, "Invalid call frame id");
    const auto scope = static_cast<size_t>(std::max(0, c->integer("scopeNumber")));
    if (scope >= at_->scopes(frame).size())
        return h.fail(c, kServerError, "Could not find scope with given number");
    ev::Persistent value;
    if (!h.callAgent(comp_, "argument", {ev::Persistent(ev::fromUtf8(c->text))}, &value))
        return h.fail(c, kServerError, "Could not find object with given id");
    const ev::CallResult r = at_->setVariable(frame, scope, c->str("variableName"), value.get());
    const ev::Persistent thrown(r.value);
    if (r.thrown) return h.fail(c, kServerError, dbg::describe(thrown.get()));
    h.reply(c);
}

bool Debugger::scopeProperties(Host& h, const CallPtr& c) {
    const std::string id = c->str("objectId");
    if (id.rfind("scope:", 0) != 0) return false;
    size_t frame = 0;
    const size_t dot = id.rfind('.');
    const size_t scope = std::strtoull(id.c_str() + dot + 1, nullptr, 10);
    if (!frameOf(id.substr(6, dot - 6), frame) || scope >= at_->scopes(frame).size()) {
        h.fail(c, kServerError, "Could not find object with given id");
        return true;
    }
    std::string list;
    if (!c->flag("accessorPropertiesOnly")) {
        const std::string wanted = how(kPausedGroup, false, c->flag("generatePreview"));
        for (const dbg::Variable& v : at_->variables(frame, scope)) {
            list += (list.empty() ? "" : ",") + object([&](JsonOut& j) {
                j.key("name").string(v.name).key("configurable").boolean(false).key("enumerable").boolean(true);
                j.key("isOwn").boolean(true).key("writable").boolean(!v.constant);
                j.key("value").raw(v.uninitialized ? std::string("{\"type\":\"undefined\"}") : wrap(h, v.value, wanted));
            });
        }
    }
    h.reply(c, "{\"result\":[" + list + "]}");
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// What the rest of the endpoint sees of it
// ---------------------------------------------------------------------------

bool debuggerPaused() { return Debugger::get().isPaused(); }

bool evaluatePaused(uint64_t comp, const std::string& source, ev::CallResult& result) {
    Debugger& d = Debugger::get();
    if (!d.isPaused()) return false;
    if (comp == d.pausedIn()) {
        result = d.evaluateOutermost(source);
    } else {
        result.value = ev::fromUtf8("The page is paused in another frame");
        result.thrown = true;
    }
    return true;
}

void tickDebugger(Host& h) { Debugger::get().tick(h); }
void debuggerPageStarting() { Debugger::get().pageStarting(); }

void registerDebuggerMethods(Host& h) {
    using Method = void (Debugger::*)(Host&, const CallPtr&);
    const std::pair<const char*, Method> methods[] = {
        {"Debugger.enable", &Debugger::enable},
        {"Profiler.startPreciseCoverage", &Debugger::startCoverage},
        {"Profiler.takePreciseCoverage", &Debugger::takeCoverage},
        {"Debugger.setBreakpointByUrl", &Debugger::setByUrl},
        {"Debugger.setBreakpoint", &Debugger::setAt},
        {"Debugger.removeBreakpoint", &Debugger::remove},
        {"Debugger.setBreakpointsActive", &Debugger::setActive},
        {"Debugger.setPauseOnExceptions", &Debugger::setExceptions},
        {"Debugger.getPossibleBreakpoints", &Debugger::places},
        {"Debugger.getScriptSource", &Debugger::source},
        {"Debugger.pause", &Debugger::pause},
        {"Debugger.continueToLocation", &Debugger::goTo},
        {"Debugger.evaluateOnCallFrame", &Debugger::evaluate},
        {"Debugger.setVariableValue", &Debugger::setVariable},
        {"Debugger.setBlackboxPatterns", &Debugger::setBoxed},
        {"Debugger.setBlackboxedRanges", &Debugger::setBoxedRanges},
        {"Debugger.searchInContent", &Debugger::search},
        {"Debugger.setAsyncCallStackDepth", &Debugger::setAsyncDepth}};
    for (const auto& [name, method] : methods)
        h.on(name, [method = method](Host& h, const CallPtr& c) { (Debugger::get().*method)(h, c); });
    const std::pair<const char*, dbg::Resume> steps[] = {{"Debugger.resume", dbg::Resume::Continue},
                                                         {"Debugger.stepOver", dbg::Resume::StepOver},
                                                         {"Debugger.stepInto", dbg::Resume::StepIn},
                                                         {"Debugger.stepOut", dbg::Resume::StepOut}};
    for (const auto& [name, step] : steps)
        h.on(name, [step = step](Host& h, const CallPtr& c) { Debugger::get().go(h, c, step); });
    // The last one's takes the debugger off, at the next pump.
    h.on("Debugger.disable", [](Host& h, const CallPtr& c) {
        h.sessionOf(c)->domains.erase("Debugger");
        h.reply(c);
    });
    h.on("Profiler.stopPreciseCoverage", [](Host& h, const CallPtr& c) {
        Debugger::get().endCoverage();
        h.reply(c);
    });
    h.on("Debugger.setSkipAllPauses", [](Host& h, const CallPtr& c) {
        Debugger::get().skipAll(c->flag("skip"));
        h.reply(c);
    });
    // Every frame says so too (canBeRestarted).
    h.on("Debugger.restartFrame", [](Host& h, const CallPtr& c) {
        h.fail(c, kServerError, "bronze cannot run a function again from its start while it is on the stack");
    });
    // A scope's variables are asked for as an object's properties.
    h.on("Runtime.getProperties", [](Host& h, const CallPtr& c) {
        if (Debugger::get().scopeProperties(h, c)) return;
        uint64_t comp = 0;
        std::string why;
        if (!h.compartmentOf(c, comp, why)) return h.fail(c, kServerError, why);
        h.toAgent(comp, c);
    });
}

}  // namespace bro::cdp
