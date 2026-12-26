#pragma once

// The page thread's half of the DevTools endpoint: sessions, targets, frames
// and execution contexts, and the table that says who answers a method.

#include "cdp/cdp.h"
#include "cdp/cdp_server.h"
#include "util/json_in.h"
#include "util/json_out.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::dom { class Document; class Element; }

namespace bro::cdp {

using util::JsonOut;
using util::JsonValue;

// CDP's error codes (JSON-RPC's, and Chrome's own -32000).
inline constexpr int kParseError = -32700;
inline constexpr int kInvalidRequest = -32600;
inline constexpr int kMethodNotFound = -32601;
inline constexpr int kInvalidParams = -32602;
inline constexpr int kServerError = -32000;
inline constexpr int kSessionNotFound = -32001;

/// A client attached to a target. A connection to /devtools/browser/<id> or
/// /devtools/page/<id> has one with an empty id; Target.attachToTarget and
/// auto-attach make the others, which share the connection (flattened).
struct Session {
    enum class Kind { Browser, Tab, Page };
    uint64_t conn = 0;
    std::string id;
    Kind kind = Kind::Browser;
    std::string targetId;
    std::string parent;      // the session that attached it
    std::set<std::string> domains;  // enabled
    bool lifecycle = false;  // Page.setLifecycleEventsEnabled
    bool discover = false;
    bool autoAttach = false;
    bool interceptFiles = false;  // Page.setInterceptFileChooserDialog
    bool interceptDrags = false;  // Input.setInterceptDrags
    struct FilterEntry {
        std::string type;    // empty: any
        bool exclude = false;
    };
    std::vector<FilterEntry> autoAttachFilter, discoverFilter;
};

/// One method call. Answer it exactly once, now or on a later frame.
struct Call {
    uint64_t conn = 0;
    std::string session;
    std::string id;       // the message's id, as JSON
    std::string method;
    JsonValue params;
    std::string text;     // the whole message, for the realm's agent to parse
    std::atomic<bool> done{false};

    const JsonValue& param(const char* name) const { return params.get(name); }
    bool has(const char* name) const { return params.find(name) != nullptr; }
    std::string str(const char* name, const std::string& fallback = {}) const;
    double num(const char* name, double fallback = 0) const;
    /// The same as a whole number: what no int holds is the nearest one that does, and NaN is the fallback.
    int integer(const char* name, int fallback = 0) const;
    bool flag(const char* name, bool fallback = false) const;
};
using CallPtr = std::shared_ptr<Call>;

/// A document shown in a page: the app's (compartment 0), a secondary
/// window's, an <iframe>'s or an <appview>'s.
struct Frame {
    uint64_t comp = 0;
    const dom::Element* host = nullptr;  // the element it is shown in; only compared
    std::string id, parent;
    std::string target;  // the page it is in
    std::string loaderId;
    std::string url;
    std::string name;
    std::string nextLoader;  // what Page.navigate said its next document's is
    // How far a child frame's document has come; the page's is the Host's own.
    bool domReady = false, loaded = false, idle = false;
};

/// An execution context. A named one is what CDP calls an isolated world;
/// here it is another name for the frame's one realm.
struct Context {
    int id = 0;
    std::string uniqueId;
    uint64_t comp = 0;
    std::string world;  // empty: the page's own
};

/// A page beside the app's: the document of a secondary window, whichever of a
/// client (Target.createTarget) or the app (window.open) opened it.
struct WindowPage {
    std::string id, tab;     // the page's target, and its tab's
    uint64_t window = 0;     // engine::WindowHost::id
    uint64_t comp = 0;       // its document's; 0 until there is one
    std::string title, url;
    std::string context;     // the browser context it is in; empty: the default one
    CallPtr asked;           // Target.createTarget, answered once it is there
    int width = 0, height = 0;  // before Emulation changed them; 0: it has not
};

class Host {
public:
    using Handler = std::function<void(Host&, const CallPtr&)>;

    static Host& get();
    static std::string newId();  // 32 hex digits, as Chrome's ids

    bool start(engine::Engine& engine, int port);
    void shutdown();
    bool serving() const { return server_.running(); }
    void pump();
    /// Waits for clients to say something, until `until` at the latest.
    bool waitArrived(std::chrono::steady_clock::time_point until) { return server_.waitArrived(until); }
    /// The page is about to be read again: what arrives waits for the new one.
    void pageLeaving();
    /// Holds the page thread where it is, in the middle of a script, and goes
    /// on answering clients, until `done`, or no session has `domain` enabled.
    /// A method `answers` refuses waits until the page goes on.
    void runPaused(const std::string& domain, const std::function<bool()>& done,
                   const std::function<bool(const std::string& method)>& answers);
    /// The same, until no session of the page target `page` ("": of any) has
    /// `domain` enabled.
    void runPaused(const std::string& page, const std::string& domain, const std::function<bool()>& done,
                   const std::function<bool(const std::string& method)>& answers);
    /// In runPaused: a script is under way, and no frame can be made.
    bool inScript() const { return inScript_; }

    engine::Engine& engine() { return *engine_; }
    bool hasEngine() const { return engine_ != nullptr; }
    /// Monotonically incremented on start() and shutdown() so background encode
    /// threads never reply onto a stopped or restarted server.
    uint64_t epoch() const { return epoch_.load(std::memory_order_acquire); }

    // ---- replies and events -------------------------------------------------
    void reply(const CallPtr& call, std::string_view resultJson = "{}");
    void fail(const CallPtr& call, int code, const std::string& message);
    /// To the app page's sessions with the method's domain enabled; Debugger's,
    /// to every page's, since one page thread stops for all of them.
    void event(const std::string& method, std::string_view params);
    void eventTo(const Session& s, const std::string& method, std::string_view params);
    /// True when a page session has `domain` enabled.
    bool anyEnabled(const std::string& domain) const;
    /// `fn` for each page session with `domain` enabled ("": for every one).
    void eachPageSession(const std::string& domain, const std::function<void(Session&)>& fn);
    Session* session(uint64_t conn, const std::string& id);
    Session* sessionOf(const CallPtr& call) { return session(call->conn, call->session); }

    // ---- methods --------------------------------------------------------------
    void on(const std::string& method, Handler handler) { methods_[method] = std::move(handler); }
    /// These are answered with {} : settings that change nothing in bro.
    void accept(std::initializer_list<const char*> methods);
    /// These are the realm's agent's to answer.
    void forward(std::initializer_list<const char*> methods);

    // ---- targets (cdp_target.cpp) -------------------------------------------
    void targetChanged();   // the app page's title or URL
    void connectionOpened(uint64_t conn, const std::string& path);
    void connectionClosed(uint64_t conn);
    void autoAttachFrom(Session& from);
    void detach(Session& s);
    const std::string& pageTarget() const { return pageTarget_; }
    const std::string& tabTarget() const { return tabTarget_; }
    const std::string& browserTarget() const { return browserId_; }
    const std::string& browserContext() const { return browserContext_; }
    /// The browser context a page or tab target is in.
    std::string contextOf(const std::string& targetId);

    // By target id: the browser's, a tab's or a page's.
    std::string targetInfo(const std::string& targetId) const;
    std::string attach(Session& from, const std::string& targetId);
    void targetChanged(const std::string& pageId);
    void windowAnnounce(const WindowPage& w);  // it is there: created, auto-attached
    void windowForget(const std::string& pageId);  // it is gone, and its sessions
    std::vector<WindowPage>& windows() { return windows_; }
    /// The window a page or tab target is, or the call's session is on; null
    /// for the app's page and the browser.
    WindowPage* windowOf(const std::string& targetId);
    WindowPage* windowOf(const CallPtr& call);
    /// The page target the call's session is on.
    std::string pageOf(const CallPtr& call);
    /// The page target that shows compartment `comp`.
    std::string targetOf(uint64_t comp);
    /// `event`, `anyEnabled` and `eachPageSession` of one page's sessions.
    void eventAt(const std::string& pageId, const std::string& method, std::string_view params);
    bool enabledAt(const std::string& pageId, const std::string& domain) const;
    void eachSessionAt(const std::string& pageId, const std::string& domain, const std::function<void(Session&)>& fn);

    // ---- secondary windows (cdp_windows.cpp) --------------------------------
    /// A window's realm is ready, before its scripts run.
    void windowReady(const bronze_host::Compartment& c);
    /// Windows closed since are forgotten.
    void pollWindows();

    // ---- frames and contexts (cdp_frames.cpp) -------------------------------
    std::vector<Frame>& frames() { return frames_; }
    Frame* frameOf(uint64_t comp);
    Frame* frameById(const std::string& id);
    std::string frameJson(const Frame& f) const;
    const std::vector<Context>& contexts() const { return contexts_; }
    const Context* context(int id) const;
    const Context* contextNamed(uint64_t comp, const std::string& world) const;
    int addContext(uint64_t comp, const std::string& world);
    std::string contextJson(const Context& c) const;
    void pollFrames();
    void pollDocument();
    void pageStarting();
    void documentOpened(uint64_t comp);
    void lifecycle(const char* name);  // of the page itself
    void lifecycle(const Frame& f, const char* name);
    void lifecycleTo(const Session& s, const Frame& f, const char* name);
    void replayLifecycle(const Session& s);
    /// The loader id `f`'s next document takes (Page.navigate's answer).
    std::string nextLoader(Frame& f);
    void fetchInFlight(int delta) { inFlight_ += delta; }

    // ---- the realms' agents (cdp_agent.cpp) -----------------------------------
    void realmReady(engine::Engine& engine, bronze_host::Compartment& c);
    void dropRealm(uint64_t comp, const char* why);
    /// Hands `call` to compartment `comp`'s agent.
    void toAgent(uint64_t comp, const CallPtr& call);
    /// Which compartment a call is about: its object, node, context or frame.
    bool compartmentOf(const CallPtr& call, uint64_t& comp, std::string& why);
    /// agent.fn(...args) of `comp`, whose realm is entered; false when there is
    /// none, or it threw.
    bool callAgent(uint64_t comp, const char* fn, const std::vector<bronze::embed::Persistent>& args,
                   bronze::embed::Persistent* result = nullptr);
    /// Calls the agent's function `fn` with JSON text (every agent, or one).
    void tellAgents(const char* fn, const std::string& json);
    bool tellAgent(uint64_t comp, const char* fn, const std::string& json, const std::string& extra = {});
    /// The agents' settings, from what the sessions have enabled.
    void syncAgents();
    void syncAgentContexts();
    void installBindings(uint64_t comp);
    void runNewDocumentScripts(uint64_t comp);
    void exceptionThrown(bronze::Value thrown, bool rejection);
    bool hasAgent(uint64_t comp) const { return agents_.count(comp) != 0; }
    /// The element a params' nodeId, backendNodeId or objectId names.
    dom::Element* elementOf(const CallPtr& call);
    /// An agent's answer to the call it was handed as `key`.
    void agentReply(uint64_t key, bool ok, int code, std::string text);

    // ---- the page's own loads (cdp_network.cpp) -------------------------------
    void pageLoaded(const Load& load);
    void documentLoaded(const Frame& f);
    struct LoadedFile {
        std::string path;
        std::string mime;
        std::string bytes;   // a client's answer, in the file's place:
        bool given = false;
    };
    const LoadedFile* loadedFile(const std::string& requestId) const;
    void keepLoaded(const std::string& requestId, LoadedFile file) { loadedFiles_[requestId] = std::move(file); }
    std::string newLoadId() { return "l" + std::to_string(nextLoad_++); }
    /// From a reload's or navigation's start to its document's end.
    bool pageLoading() const { return pageLoading_; }

    // What clients asked every document to have.
    struct Binding {
        std::string name;
        std::string world;  // where it was last added
    };
    struct NewDocumentScript {
        std::string id, source, world;
        uint64_t conn = 0;
        std::string session;
        std::string target;  // the page whose documents run it
    };
    std::vector<Binding> bindings;
    std::vector<NewDocumentScript> newDocumentScripts;
    int nextScriptId = 1;

    // Fetch.enable's patterns and Network's settings, as JSON for the agents.
    std::map<std::string, std::string> fetchAt;  // by page target; none: "null"
    std::string fetchPatternsOf(const std::string& pageId) const {
        const auto it = fetchAt.find(pageId);
        return it == fetchAt.end() || !enabledAt(pageId, "Fetch") ? std::string("null") : it->second;
    }
    struct PageNetwork {
        std::string headers = "{}";  // sent with its requests too
        bool offline = false;
        double latency = 0;          // ms before its requests go out
        double down = 0, up = 0;     // bytes a second; 0: as fast as they go
        std::vector<std::string> blocked;  // patterns of URLs that fail
    };
    std::map<std::string, PageNetwork> networkAt;  // by page target
    std::vector<std::string> blockedOf(const std::string& pageId) const {
        const auto it = networkAt.find(pageId);
        return it == networkAt.end() || !enabledAt(pageId, "Network") ? std::vector<std::string>{} : it->second.blocked;
    }

private:
    friend struct AgentNatives;
    struct Agent;

    Host();
    void handle(const Server::Message& m);
    void dispatch(const CallPtr& call);
    void publishTargets();
    void registerAll();
    void dropFrame(uint64_t comp);
    void pollChildDocuments();
    bool holding() const;  // clients' messages wait for a page

    engine::Engine* engine_ = nullptr;
    Server server_;
    std::atomic<uint64_t> epoch_{0};
    bool pumping_ = false;
    bool inScript_ = false;
    bool pageLeaving_ = false;     // from what asked for a new page to pageStarting
    bool pageLoading_ = false;     // from pageStarting to its document's end
    double loadingSince_ = 0;
    std::vector<Server::Message> held_;  // what arrived meanwhile

    std::map<std::string, Handler> methods_;
    std::vector<std::unique_ptr<Session>> sessions_;
    std::string browserId_, pageTarget_, tabTarget_, browserContext_;
    std::string title_, url_;

    std::vector<Frame> frames_;
    std::vector<WindowPage> windows_;
    std::vector<Context> contexts_;
    int nextContext_ = 1;
    bool domReady_ = false, loaded_ = false, almostIdle_ = false, idle_ = false;
    double quietSince_ = 0, almostQuietSince_ = 0;
    int inFlight_ = 0;

    std::map<uint64_t, std::unique_ptr<Agent>> agents_;
    std::unordered_map<uint64_t, CallPtr> waiting_;  // with an agent, by key
    std::unordered_map<uint64_t, uint64_t> waitingAt_;  // key -> compartment
    uint64_t nextKey_ = 1;
    std::unordered_map<uint32_t, uint64_t> nodeOwner_;  // node id -> compartment
    uint32_t nextNode_ = 1;

    std::map<std::string, LoadedFile> loadedFiles_;
    uint64_t nextLoad_ = 1;
};

// The domains, each in its file.
void registerTargetMethods(Host& h);
void registerPageMethods(Host& h);
void registerScreenshotMethods(Host& h);
void registerInputMethods(Host& h);
void registerEmulationMethods(Host& h);
void registerProfileMethods(Host& h);
void registerAgentMethods(Host& h);
void registerNetworkMethods(Host& h);
void registerDebuggerMethods(Host& h);
void registerDialogMethods(Host& h);
void registerTracingMethods(Host& h);
void registerPrintMethods(Host& h);
void registerStorageMethods(Host& h);

/// Every cookie of the browser context the call is about goes; false: there is
/// no such context, and the call is answered (cdp_network.cpp).
bool clearCookies(Host& h, const CallPtr& c);

/// `bytes` for a client to read with IO.read: the stream's handle. Binary ones
/// go in base64, others as the UTF-8 they are.
std::string openStream(std::string bytes, bool binary);

/// A capture nobody is left to ask for is thrown away: the trace of a closed
/// connection, and the profile once no client is there.
void tracingClosed(uint64_t conn);
void profilerClosed();

/// The debugger (cdp_debugger.cpp): once a pump, and when the page is read again.
void tickDebugger(Host& h);
void debuggerPageStarting();
/// The page thread is stopped at a statement.
bool debuggerPaused();
/// Then: `source` run in the outermost frame of the pause, with no microtask
/// checkpoint. False when nothing is paused.
bool evaluatePaused(uint64_t comp, const std::string& source, bronze::embed::CallResult& result);

/// `rgba`, `w` by `h`, scaled and as a file (cdp_screenshot.cpp). Any thread.
bool encodePicture(std::vector<uint8_t>& rgba, int w, int h, double scale, bool jpeg, int quality,
                   std::vector<uint8_t>& file);

/// One of the engine's loads as Network tells of it (cdp_network.cpp).
struct NetworkLoad {
    std::string id, loaderId, frameId, documentUrl, url, type, mime;
    double start = 0, end = 0;  // monotonic seconds
    int64_t bytes = 0;
    bool failed = false;
    std::string error = "net::ERR_FAILED";  // what a failed one says
    int status = 200;
    std::string target;  // the page told of it; empty: the app's
    bool blocked = false;  // by a client's Network.setBlockedURLs
};
void reportRequest(Host& h, const NetworkLoad& r);
void reportResponse(Host& h, const NetworkLoad& r);

/// Fetch over the engine's own loads (cdp_intercept.cpp). What the sessions
/// ask for, taken up again; once a pump; a page's start.
void syncInterception(Host& h);
void tickInterception(Host& h);
void interceptionPageStarting();
/// Whether a client's Network.setBlockedURLs keeps the app page from `url`.
bool blockedByClient(const std::string& url);
/// Whether a page's document is to be asked about, and so not told of yet.
bool interceptsDocument(const std::string& url);
/// A load that is over was asked about: `r` gets the id and status it had, and
/// `file` a client's answer.
bool takeIntercepted(const std::string& source, NetworkLoad& r, Host::LoadedFile& file);
/// Answers a Fetch method about one of these; false: it is not about one.
bool answerIntercepted(Host& h, const CallPtr& c);

void registerWindowMethods(Host& h);
/// Draws and lays out a frame when there is no window to do it, so that a
/// secondary window just opened, closed or navigated is (cdp_target.cpp).
void settleWindows(Host& h);
/// `url` as a page of the app (a file: URL in its folder becomes the app's
/// own), or the net:: error that says why it is none (cdp_page.cpp).
const char* appPageUrl(Host& h, std::string& url);
/// The same for a page in a window of its own, which about:blank and data:
/// URLs can be too.
const char* windowPageUrl(Host& h, std::string& url);
/// Loads such a page in `doc`'s place; false: it is not one.
bool showPage(Host& h, dom::Document* doc, const std::string& url);

/// The navigation history of each page target (cdp_history.cpp): it shows a new
/// document, its reload was asked for, its document `doc` is looked at again,
/// and it is gone.
void registerHistoryMethods(Host& h);
void historyDocument(const std::string& page, const std::string& url);
void historyReloading(const std::string& page);
void historySync(const std::string& page, dom::Document* doc);
void historyForget(const std::string& page);

/// Where a client says a page is, and whether the page may know
/// (cdp_permissions.cpp): `page`'s agents' setting, as JSON. Every document of
/// it is told of the permission too.
void registerPermissionMethods(Host& h);
std::string geolocationOf(Host& h, const std::string& page);
void syncPermissions(Host& h, uint64_t comp);
void permissionsForget(const std::string& page);
void permissionsForgetContext(const std::string& context);
void permissionsReset();

/// Browser contexts (cdp_contexts.cpp): the folder one keeps its pages' storage
/// in (null: there is no such context); those being closed go once their windows
/// have; a client that made some went; all of them go.
void registerContextMethods(Host& h);
const std::string* contextFolder(const std::string& id);
void sweepContexts(Host& h);
void contextsDetached(Host& h, uint64_t conn);
void contextsShutdown();

/// The screencasts (cdp_screencast.cpp): once a pump, whether any runs, and shutdown drain.
void registerScreencastMethods(Host& h);
void tickScreencast(Host& h);
bool screencasting();
void shutdownScreencasts();
/// Wait for all background screenshot encode threads to exit (cdp_screenshot.cpp).
void waitScreenshotEncodes();

/// What Emulation overrides, put on a new document, and taken off everything
/// (cdp_emulation.cpp).
void applyMediaEmulation(Host& h);
void resetEmulation(Host& h);
void emulationForget(const std::string& page);

/// `{"a":1}` from what `fill` writes between the braces.
std::string object(const std::function<void(JsonOut&)>& fill);
/// A number as JSON with all of its digits (JsonOut::number keeps three).
std::string number(double v);
/// CDP's clocks: Network.MonotonicTime and TimeSinceEpoch, in seconds.
double monotonicSeconds();
double epochSeconds();
/// The mime type a file's name says.
std::string mimeOf(const std::string& path);

}  // namespace bro::cdp
