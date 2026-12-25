// Network's other half: what the engine loads for a page (its documents,
// scripts, sheets, images, fonts), reported once each has loaded, and the
// settings the agents' fetch() follows. A page's own files keep no body: it is
// read again when asked for.

#include "cdp/cdp_host.h"

#include "bronze_host/host_compartment.h"
#include "bronze_host/host_cookies.h"
#include "engine/engine.h"
#include "util/string_utils.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

namespace bro::cdp {

namespace {

constexpr size_t kLoadsKept = 5000;

using Response = NetworkLoad;

void common(JsonOut& j, const NetworkLoad& r, double at) {
    j.key("requestId").string(r.id).key("timestamp").raw(number(at)).key("type").string(r.type);
}

const std::string& pageOf(Host& h, const NetworkLoad& r) { return r.target.empty() ? h.pageTarget() : r.target; }

// The events of a load that is over: what was asked, and how it went.
void report(Host& h, const NetworkLoad& r) {
    reportRequest(h, r);
    reportResponse(h, r);
}

}  // namespace

void reportRequest(Host& h, const NetworkLoad& r) {
    h.eventAt(pageOf(h, r), "Network.requestWillBeSent", object([&](JsonOut& j) {
        common(j, r, r.start);
        j.key("loaderId").string(r.loaderId).key("documentURL").string(r.documentUrl).key("frameId").string(r.frameId);
        j.key("request").beginObject().key("url").string(r.url).key("method").string("GET");
        j.key("headers").beginObject().endObject().key("initialPriority").string("Medium");
        j.key("referrerPolicy").string("no-referrer").endObject();
        j.key("wallTime").raw(number(epochSeconds() - (monotonicSeconds() - r.start)));
        j.key("initiator").beginObject().key("type").string(r.type == "Document" ? "other" : "parser").endObject();
        j.key("redirectHasExtraInfo").boolean(false).key("hasUserGesture").boolean(false);
    }));
}

void reportResponse(Host& h, const NetworkLoad& r) {
    if (r.failed) {
        h.eventAt(pageOf(h, r), "Log.entryAdded", object([&](JsonOut& j) {
            j.key("entry").beginObject().key("source").string("network").key("level").string("error");
            j.key("text").string("Failed to load resource: " + r.url).key("url").string(r.url);
            j.key("timestamp").raw(number(epochSeconds() * 1000)).key("networkRequestId").string(r.id).endObject();
        }));
    }
    if (r.failed) {
        h.eventAt(pageOf(h, r), "Network.loadingFailed", object([&](JsonOut& j) {
            common(j, r, r.end);
            j.key("errorText").string(r.error).key("canceled").boolean(false);
        }));
        return;
    }
    h.eventAt(pageOf(h, r), "Network.responseReceived", object([&](JsonOut& j) {
        common(j, r, r.end);
        j.key("loaderId").string(r.loaderId).key("frameId").string(r.frameId).key("hasExtraInfo").boolean(false);
        j.key("response").beginObject().key("url").string(r.url).key("status").integer(r.status);
        j.key("statusText").string(r.status == 200 ? "OK" : "").key("headers").beginObject().key("content-type").string(r.mime).endObject();
        j.key("mimeType").string(r.mime).key("charset").string("").key("connectionReused").boolean(false);
        j.key("connectionId").integer(0).key("encodedDataLength").integer(r.bytes);
        j.key("fromDiskCache").boolean(false).key("fromServiceWorker").boolean(false);
        j.key("fromPrefetchCache").boolean(false).key("protocol").string("bro").key("securityState").string("secure");
        j.endObject();
    }));
    h.eventAt(pageOf(h, r), "Network.loadingFinished", object([&](JsonOut& j) {
        j.key("requestId").string(r.id).key("timestamp").raw(number(r.end)).key("encodedDataLength").integer(r.bytes);
    }));
}

namespace {

bool readFile(const std::string& path, std::string& bytes) {
    std::ifstream in(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
    if (!in) return false;
    bytes.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return true;
}

// A load's file, or "" and the agent that made the request is asked.
void getResponseBody(Host& h, const CallPtr& c) {
    const std::string id = c->str("requestId");
    if (const Host::LoadedFile* file = h.loadedFile(id)) {
        std::string bytes = file->bytes;
        if (!file->given && !readFile(file->path, bytes)) return h.fail(c, kServerError, "No data found for resource with given identifier");
        const std::string& mime = file->mime;
        const bool text = mime.rfind("text/", 0) == 0 || mime == "application/json" || mime == "image/svg+xml";
        return h.reply(c, object([&](JsonOut& j) {
            j.key("body").string(text ? bytes
                                      : util::base64Encode(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
            j.key("base64Encoded").boolean(!text);
        }));
    }
    uint64_t comp = 0;
    std::string why;
    if (id.find('.') == std::string::npos || !h.compartmentOf(c, comp, why))
        return h.fail(c, kServerError, "No resource with given identifier found");
    h.toAgent(comp, c);
}

// An answer to a paused request goes to the frame that made it.
void toRequest(Host& h, const CallPtr& c) {
    if (answerIntercepted(h, c)) return;
    uint64_t comp = 0;
    std::string why;
    if (!h.compartmentOf(c, comp, why)) return h.fail(c, kInvalidParams, "Invalid InterceptionId.");
    h.toAgent(comp, c);
}

// ---- cookies ------------------------------------------------------------------
// The app's pages have an origin of their own, "app", and its cookies are the
// only ones: requests carry none. Each browser context has its own of them.

// The jar of the context the call names, or of its page's.
bool cookieJar(Host& h, const CallPtr& c, std::string& jar) {
    const std::string context = c->str("browserContextId", h.contextOf(h.sessionOf(c)->targetId));
    if (context == h.browserContext()) {
        const bronze_host::CompartmentScope realm(h.engine().document());
        jar = bronze_host::currentWebOrigin().key();
        return true;
    }
    if (const std::string* folder = contextFolder(context)) return jar = *folder, true;
    h.fail(c, kInvalidParams, "Failed to find browser context for id " + context);
    return false;
}

void getCookies(Host& h, const CallPtr& c) {
    std::string jar;
    if (!cookieJar(h, c, jar)) return;
    h.reply(c, object([&](JsonOut& j) {
        j.key("cookies").beginArray();
        for (const bronze_host::CookieRecord& k : bronze_host::originCookies(jar)) {
            j.beginObject().key("name").string(k.name).key("value").string(k.value).key("domain").string("app");
            j.key("path").string(k.path).key("expires").raw(k.expires < 0 ? std::string("-1") : number(k.expires / 1000));
            j.key("size").integer(static_cast<int64_t>(k.name.size() + k.value.size())).key("httpOnly").boolean(false);
            j.key("secure").boolean(k.secure).key("session").boolean(k.expires < 0);
            j.key("sameSite").string(k.sameSite == "strict" ? "Strict" : k.sameSite == "none" ? "None" : "Lax");
            j.key("priority").string("Medium").key("sourceScheme").string("Secure").key("sourcePort").integer(-1);
            j.endObject();
        }
        j.endArray();
    }));
}

// One cookie, or a list of them: all are checked before any is kept.
void setCookies(Host& h, const CallPtr& c) {
    const bool one = c->method == "Network.setCookie";
    std::vector<bronze_host::CookieRecord> made;
    const auto read = [&](const JsonValue& v) -> const char* {
        const auto text = [&](const char* key) { return v.get(key).isString() ? v.get(key).string : std::string(); };
        const std::string domain = text("domain"), url = text("url");
        if ((!domain.empty() && domain != "app" && domain != ".app") ||
            (!url.empty() && url.rfind("bro://app", 0) != 0))
            return "bro keeps cookies for the app's own page only (domain \"app\", url bro://app/)";
        if (v.get("httpOnly").boolean) return "bro has no HttpOnly cookies";
        bronze_host::CookieRecord k;
        k.name = text("name");
        k.value = text("value");
        if (k.name.empty() && k.value.empty()) return "Invalid cookie fields";
        for (const std::string* s : {&k.name, &k.value})
            for (const char ch : *s)
                if (static_cast<unsigned char>(ch) < 0x20 || ch == ';' || ch == 0x7F) return "Invalid cookie fields";
        if (const std::string path = text("path"); !path.empty()) k.path = path;
        if (k.path[0] != '/') return "Invalid cookie fields";
        if (v.get("expires").isNumber() && v.get("expires").number >= 0) k.expires = v.get("expires").number * 1000;
        k.secure = v.get("secure").boolean;
        const std::string site = text("sameSite");
        k.sameSite = site == "Strict" ? "strict" : site == "None" ? "none" : "lax";
        made.push_back(std::move(k));
        return nullptr;
    };
    if (one) {
        if (const char* why = read(c->params)) return h.fail(c, kInvalidParams, why);
    } else {
        for (const JsonValue& v : c->param("cookies").array)
            if (const char* why = read(v)) return h.fail(c, kInvalidParams, why);
    }
    std::string jar;
    if (!cookieJar(h, c, jar)) return;
    for (const bronze_host::CookieRecord& k : made) bronze_host::putOriginCookie(jar, k);
    h.reply(c, one ? "{\"success\":true}" : "{}");
}

// Those of a name, and a path when one is given; the clearing methods, all.
void deleteCookies(Host& h, const CallPtr& c) {
    const bool all = c->method != "Network.deleteCookies";
    const std::string name = c->str("name"), path = c->str("path");
    std::string jar;
    if (!cookieJar(h, c, jar)) return;
    for (bronze_host::CookieRecord& k : bronze_host::originCookies(jar)) {
        if (!all && (k.name != name || (!path.empty() && k.path != path))) continue;
        k.expires = 0;
        bronze_host::putOriginCookie(jar, k);
    }
    h.reply(c);
}

}  // namespace

// A document the frame has just begun: read from the app's files.
void Host::documentLoaded(const Frame& f) {
    Response r;
    r.id = r.loaderId = f.loaderId;
    r.frameId = f.id;
    r.target = f.target;
    r.documentUrl = r.url =f.url.substr(0, f.url.find('#'));
    r.type = "Document";
    r.mime = "text/html";
    r.start = r.end = monotonicSeconds();
    if (f.target == pageTarget_ && interceptsDocument(r.url)) return;  // told of as it is asked about
    std::string path = engine_->pathForAppUrl(r.url);
    std::error_code ec;
    if (!path.empty() && std::filesystem::is_directory(std::filesystem::path(std::u8string(path.begin(), path.end())), ec))
        path += "/index.html";
    if (!path.empty()) {
        const auto size = std::filesystem::file_size(std::filesystem::path(std::u8string(path.begin(), path.end())), ec);
        if (!ec) r.bytes = static_cast<int64_t>(size);
        loadedFiles_[r.id] = {path, r.mime};
    }
    report(*this, r);
}

void Host::pageLoaded(const Load& load) {
    if (!serving() || frames_.empty()) return;
    const Frame& f = frames_.front();
    Response r;
    r.loaderId = f.loaderId;
    r.frameId = f.id;
    r.documentUrl = f.url;
    r.url = load.url;
    r.type = load.type;
    r.mime = mimeOf(load.source.empty() ? load.url : load.source);
    r.start = load.startMs / 1000.0;
    r.end = load.endMs / 1000.0;
    r.bytes = static_cast<int64_t>(load.bytes);
    r.failed = load.bytes <= 0;
    LoadedFile file{load.source, r.mime, {}, false};
    const bool asked = takeIntercepted(load.source, r, file);
    if (!asked) r.id = newLoadId();
    if (loadedFiles_.size() >= kLoadsKept) loadedFiles_.clear();
    if (!load.source.empty() && !r.failed) loadedFiles_[r.id] = std::move(file);
    if (asked) reportResponse(*this, r);  // its request was told of before it was made
    else report(*this, r);
}

const Host::LoadedFile* Host::loadedFile(const std::string& requestId) const {
    const auto it = loadedFiles_.find(requestId);
    return it == loadedFiles_.end() ? nullptr : &it->second;
}

void registerNetworkMethods(Host& h) {
    h.on("Network.getResponseBody", getResponseBody);
    h.on("Network.getRequestPostData", toRequest);
    h.on("Network.setExtraHTTPHeaders", [](Host& h, const CallPtr& c) {
        h.networkAt[h.pageOf(c)].headers = object([&](JsonOut& j) {
            for (const auto& [name, value] : c->param("headers").object)
                if (value.isString()) j.key(name).string(value.string);
        });
        h.syncAgents();
        h.reply(c);
    });
    // Offline is all of the conditions there is: nothing slows a request.
    h.on("Network.emulateNetworkConditions", [](Host& h, const CallPtr& c) {
        if (c->num("latency") > 0 || c->num("downloadThroughput", -1) > 0 || c->num("uploadThroughput", -1) > 0)
            return h.fail(c, kServerError, "bro can take the page offline, not slow its network");
        h.networkAt[h.pageOf(c)].offline = c->flag("offline");
        h.syncAgents();
        h.reply(c);
    });
    h.accept({"Network.setCacheDisabled", "Network.setBypassServiceWorker", "Network.setAttachDebugStack",
              "Network.clearBrowserCache"});

    for (const char* name : {"Network.getCookies", "Network.getAllCookies", "Storage.getCookies"}) h.on(name, getCookies);
    for (const char* name : {"Network.setCookies", "Storage.setCookies"}) h.on(name, setCookies);
    h.on("Network.setCookie", setCookies);
    h.on("Network.deleteCookies", deleteCookies);
    for (const char* name : {"Network.clearBrowserCookies", "Storage.clearCookies"}) h.on(name, deleteCookies);

    h.on("Fetch.enable", [](Host& h, const CallPtr& c) {
        std::string list;
        for (const JsonValue& p : c->param("patterns").array) {
            list += (list.empty() ? "" : ",") + object([&](JsonOut& j) {
                for (const char* key : {"urlPattern", "resourceType", "requestStage"})
                    if (p.get(key).isString()) j.key(key).string(p.get(key).string);
            });
        }
        h.fetchAt[h.pageOf(c)] = "["+ (list.empty() ? std::string("{}") : list) + "]";
        h.sessionOf(c)->domains.insert("Fetch");
        h.syncAgents();
        h.reply(c);
    });
    h.on("Fetch.disable", [](Host& h, const CallPtr& c) {
        h.sessionOf(c)->domains.erase("Fetch");
        h.syncAgents();
        h.reply(c);
    });
    for (const char* name : {"Fetch.continueRequest", "Fetch.continueResponse", "Fetch.continueWithAuth",
                             "Fetch.failRequest", "Fetch.fulfillRequest", "Fetch.getResponseBody"})
        h.on(name, toRequest);
}

}  // namespace bro::cdp
