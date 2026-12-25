#include "bronze_host/host_worker_scope.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_js_modules.h"
#include "embed/embed_bind.h"
#include "embed/embed_repeatable.h"
#include <api/api.h>

#include <chrono>
#include <filesystem>
#include <span>
#include <system_error>

extern "C" void bro_worker_scope_main();

namespace bro::bronze_host {

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

thread_local std::optional<Clock::time_point> t_start;

double clockNow() noexcept { return workerClockMs(); }

fs::path pathOf(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string encoded(const fs::path& path) {
    static const char* const kHex = "0123456789ABCDEF";
    std::string out;
    for (const char8_t c : path.generic_u8string()) {
        const auto u = static_cast<unsigned char>(c);
        if (u <= 0x20 || u >= 0x7f || u == '%' || u == '#' || u == '?' || u == '"' || u == '<' || u == '>') {
            out += '%';
            out += kHex[u >> 4];
            out += kHex[u & 15];
        } else {
            out += static_cast<char>(u);
        }
    }
    return out;
}

}  // namespace

bool hasWorkerClock() { return t_start.has_value(); }

double workerClockMs() {
    if (!t_start) return 0.0;
    return std::chrono::duration<double, std::milli>(Clock::now() - *t_start).count();
}

void installWorkerClock() {
    t_start = Clock::now();
    const ev::GlobalValue target = ev::globalValue("EventTarget");
    const ev::CallResult made = target.found ? ev::construct(target.value, {}) : ev::CallResult{};
    const bool isTarget = target.found && !made.thrown && ev::isObject(made.value);
    ObjectBuilder b(ev::bindNamespace(isTarget ? made.value : ev::createObject(), "performance")
                        .fn<&clockNow>("now")
                        .get());
    b.set("timeOrigin", ev::fromDouble(ev::wallClockMs()));
    registerHostGlobal("performance", b.get());
    ev::setGlobalFunction("__brokit_now", 0,
                          [](Value, std::span<const Value>) -> Value { return ev::fromDouble(workerClockMs()); });
}

void installWorkerScope(const std::string& url, const std::optional<std::string>& name, bool confined) {
    installCommonEventsModule();
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder n;
    n.set("url", ev::fromUtf8(url));
    if (name) n.set("name", ev::fromUtf8(*name));
    n.set("navigator", ev::fromBool(!confined));
    ev::setProperty(global.get(), "__bro_worker_scope", n.get());
    ev::runEntry(bro_worker_scope_main);
    ev::deleteProperty(global.get(), "__bro_worker_scope");
    adoptGlobalProperty("location", ev::GlobalKind::Readonly);
    for (const char* adopted : {"name", "origin", "WorkerLocation", "WorkerNavigator"}) adoptGlobalProperty(adopted);
}

std::string workerScriptUrl(const std::string& path, const std::string& appDir, const std::string& given) {
    std::string tail;
    if (given.find("://") != std::string::npos) {
        const size_t at = given.find_first_of("?#");
        if (at != std::string::npos) tail = given.substr(at);
    }
    std::error_code ec;
    const fs::path full = fs::weakly_canonical(fs::absolute(pathOf(path), ec), ec);
    if (!appDir.empty()) {
        const fs::path inside = full.lexically_relative(fs::weakly_canonical(fs::absolute(pathOf(appDir), ec), ec));
        if (!inside.empty() && *inside.begin() != "..") return "bro://app/" + encoded(inside) + tail;
    }
    const std::string text = encoded(full);
    return (!text.empty() && text[0] == '/' ? "file://" : "file:///") + text + tail;
}

}  // namespace bro::bronze_host
