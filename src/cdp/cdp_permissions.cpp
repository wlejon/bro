// What a client grants a browser context, and where it says a page is. bro has
// no geolocation, so that one permission is the client's to give; the others
// are what the app was granted, which a client cannot change.

#include "cdp/cdp_host.h"

#include "bronze_host/host_permission_status.h"

#include <utility>

namespace bro::cdp {

namespace {

constexpr const char* kGeolocation = "geolocation";

std::map<std::string, std::string> g_places;  // coords as JSON, "null": unavailable; by page target
std::map<std::string, std::string> g_states;  // of geolocation, by browser context; none: "prompt"

std::string stateIn(const std::string& context) {
    const auto it = g_states.find(context);
    return it == g_states.end() ? std::string("prompt") : it->second;
}

void setState(Host& h, const std::string& context, const std::string& state) {
    if (state.empty()) g_states.erase(context);
    else g_states[context] = state;
    h.syncAgents();
}

std::string contextAsked(Host& h, const CallPtr& c) {
    return c->str("browserContextId", h.contextOf(h.sessionOf(c)->targetId));
}

// Every document is of the app's origin, which an opaque scheme's is "null" to
// a client that works it out itself.
bool ofApp(const CallPtr& c) {
    const std::string origin = c->str("origin");
    return origin.empty() || origin == "null" || origin == "bro://app" || origin == "bro://app/";
}

void setPlace(Host& h, const CallPtr& c) {
    std::string coords = "null";
    if (c->param("latitude").isNumber() && c->param("longitude").isNumber() && c->param("accuracy").isNumber()) {
        const double latitude = c->num("latitude"), longitude = c->num("longitude");
        if (latitude < -90 || latitude > 90 || longitude < -180 || longitude > 180 || c->num("accuracy") < 0)
            return h.fail(c, kInvalidParams, "Invalid geolocation");
        coords = object([&](JsonOut& j) {
            for (const char* name :
                 {"latitude", "longitude", "accuracy", "altitude", "altitudeAccuracy", "heading", "speed"})
                if (c->param(name).isNumber()) j.key(name).raw(number(c->num(name)));
        });
    }
    g_places[h.pageOf(c)] = std::move(coords);
    h.syncAgents();
    h.reply(c);
}

}  // namespace

std::string geolocationOf(Host& h, const std::string& page) {
    const auto it = g_places.find(page);
    if (it == g_places.end()) return "null";
    return "{\"state\":" + JsonOut::quoted(stateIn(h.contextOf(page))) + ",\"coords\":" + it->second + "}";
}

void syncPermissions(Host& h, uint64_t comp) {
    const std::string page = h.targetOf(comp), context = h.contextOf(page);
    const bool told = g_places.count(page) != 0 || g_states.count(context) != 0;
    bronze_host::overridePermissionStatus(comp, kGeolocation, told ? stateIn(context) : std::string());
}

void permissionsForget(const std::string& page) { g_places.erase(page); }

void permissionsForgetContext(const std::string& context) { g_states.erase(context); }

void permissionsReset() {
    g_places.clear();
    g_states.clear();
}

void registerPermissionMethods(Host& h) {
    h.on("Emulation.setGeolocationOverride", setPlace);
    h.on("Emulation.clearGeolocationOverride", [](Host& h, const CallPtr& c) {
        permissionsForget(h.pageOf(c));
        h.syncAgents();
        h.reply(c);
    });
    // Those it names are granted, and the rest refused.
    h.on("Browser.grantPermissions", [](Host& h, const CallPtr& c) {
        bool granted = false;
        for (const JsonValue& p : c->param("permissions").array) granted = granted || p.string == kGeolocation;
        if (ofApp(c)) setState(h, contextAsked(h, c), granted ? "granted" : "denied");
        h.reply(c);
    });
    h.on("Browser.setPermission", [](Host& h, const CallPtr& c) {
        const std::string setting = c->str("setting");
        if (setting != "granted" && setting != "denied" && setting != "prompt")
            return h.fail(c, kInvalidParams, "Invalid permission setting");
        if (c->param("permission").get("name").string == kGeolocation && ofApp(c))
            setState(h, contextAsked(h, c), setting);
        h.reply(c);
    });
    h.on("Browser.resetPermissions", [](Host& h, const CallPtr& c) {
        setState(h, contextAsked(h, c), {});
        h.reply(c);
    });
}

}  // namespace bro::cdp
