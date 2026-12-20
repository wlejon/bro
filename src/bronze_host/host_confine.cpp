#include "bronze_host/host_confine.h"

#include "api/api.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_script_log.h"
#include "engine/app_permissions.h"

namespace bro::bronze_host {

namespace ev = bronze::embed;

namespace {

thread_local bool t_confined = false;
thread_local std::vector<std::string> t_roots;  // canonicalPath forms

}  // namespace

void confineThread(const std::vector<std::string>& roots) {
    t_roots.clear();
    for (const std::string& r : roots) {
        if (!r.empty()) t_roots.push_back(engine::canonicalPath(r));
    }
    t_confined = true;
}

bool threadConfined() { return t_confined; }

std::string confinedAccess(const ev::AccessRequest& r) {
    if (r.kind == ev::AccessKind::Read) {
        if (r.subject.empty() || r.subject.find('\0') != std::string_view::npos) {
            return "a confined Worker may not read a path containing an empty or NUL byte";
        }
        const ev::ResolvedAccessPath resolved = ev::resolveAccessPath(std::string(r.subject));
        if (resolved.loop) {
            return "a confined Worker may not read " + resolved.path + ": too many levels of symbolic links";
        }
        const std::string path = engine::canonicalPath(resolved.path);
        for (const std::string& root : t_roots)
            if (engine::pathWithin(path, root)) return {};
    }
    return std::string("a confined Worker may not ") + ev::accessKindName(r.kind) + " " + std::string(r.subject);
}

void installConfinedRealm() {
    namespace bk = brokit::api;
    bk::installModuleRegistry();
    bk::installConsole();
    installScriptLogSink();
    bk::installTimers();
    bk::installURL();
    bk::installCrypto();
    bk::installEncoding();
    bk::installAbortController();
    bk::installStructuredClone();
    bk::installBase64();
    bk::installEventTarget();
    bk::installMessageChannel();

    installConfinedBroRoot();
}

}  // namespace bro::bronze_host
