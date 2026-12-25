// The page's scripts as units (Engine::pageScriptUnits): the classic scripts
// combined into one (classic_scripts.h), each module its own.

#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/app_loader.h"
#include "engine/host_runtime_bridge.h"

#include <algorithm>
#include <string>
#include <vector>

namespace bro::engine {

void Engine::Impl::runClassicScripts(const std::string& code, const std::string& name) {
    const bool ok = classicScripts_.run(hostBridge(), code, name, [this](const std::string& c, const std::string& n) {
        return hostBridge().evalAppScript(engine_, c, n, false, ScriptGoal::ClassicScripts);
    });
    if (!ok) engine_.setTestFailure(true);
}

// Module scripts are deferred on the web — they run after the classic ones, in
// document order — and each is its own module with its own URL: an external
// one is named for its file, so import.meta.url and its relative imports
// resolve from where it lives rather than from index.html; an inline one is
// named for the page, whose URL is its base. An external module script IS the
// module instance for its file: it is published under its path, so a later
// `import` of that file — from a headless driver script, or another module
// script — binds the instance that ran rather than running the file again. Two
// tags with one src are one module, evaluated once (HTML's module map).
std::vector<Engine::PageScriptUnit> Engine::pageScriptUnits() const {
    std::vector<PageScriptUnit> units;
    if (impl_->displayMode_ == DisplayMode::Server && !impl_->manifest_.htmlPath.empty()) return units;
    ClassicScripts& classic = impl_->classicScripts_;
    classic = ClassicScripts(impl_->manifest_.scripts, impl_->manifest_.htmlPath);
    if (!classic.empty()) {
        std::string unitName = !impl_->manifest_.htmlPath.empty()
            ? impl_->manifest_.htmlPath
            : (!impl_->manifest_.scripts.empty() ? impl_->manifest_.scripts.front().path : impl_->appDir_);
        units.push_back({classic.unit(impl_->hostBridge()), unitName, false, classic.texts()});
    }
    std::vector<std::string> moduleFiles;
    for (const auto& script : impl_->manifest_.scripts) {
        if (!script.isModule) continue;
        if (!script.isInline()) {
            if (std::find(moduleFiles.begin(), moduleFiles.end(), script.path) != moduleFiles.end()) continue;
            moduleFiles.push_back(script.path);
        }
        std::string code = script.isInline() ? script.code : AppLoader::loadFile(script.path);
        if (code.empty()) continue;
        std::string unitName = script.isInline() ? impl_->manifest_.htmlPath : script.path;
        units.push_back({std::move(code), std::move(unitName), !script.isInline()});
    }
    return units;
}

} // namespace bro::engine
