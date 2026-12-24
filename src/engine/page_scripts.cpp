// The page's scripts as units (Engine::pageScriptUnits): the classic
// scripts combined into one, each module its own, and how a classic unit
// resumes after a script that threw (Engine::runClassicScripts).

#include "engine/engine.h"
#include "engine/engine_impl.h"
#include "engine/app_loader.h"
#include "engine/host_runtime_bridge.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace bro::engine {

// One text per classic script, an empty one included, so a script's index
// here is its ordinal among the page's classic <script>s (the marker
// document.currentScript reads).
std::vector<std::string> Engine::Impl::classicScriptTexts() const {
    std::vector<std::string> texts;
    classicScriptFetch_.clear();
    for (const auto& script : manifest_.scripts) {
        if (script.isModule) continue;
        if (script.isInline()) {
            texts.push_back(script.code);
            classicScriptFetch_.push_back(kScriptInline);
            continue;
        }
        std::optional<std::string> body = AppLoader::readFile(script.path);
        classicScriptFetch_.push_back(body ? kScriptFetched : kScriptFailed);
        texts.push_back(body ? std::move(*body) : std::string());
    }
    return texts;
}

// The page's classic scripts as one unit, compiled as classic scripts
// (ScriptGoal::ClassicScripts): each script's top-level var and
// function declarations become the global object's as that script starts,
// and let, const and class are the unit's, shared as the web's global lexical
// scope shares them. Each script is entered by a marker statement
// (bronze_host::classicScriptMarker), which is also where bronze splits the
// unit into its scripts, on a line the unit already has, so line numbers stay
// the scripts' own and a throw is known to be the script's it came out of
// (runClassicScripts). Markers count
// from `first`, the page ordinal of texts[0], so a resumed unit's scripts keep
// their numbers.
//
// An external script fires `load` at its element after it ran, on the line of
// the next marker, and one whose fetch failed (missing, refused, unreachable)
// fires `error` in place of its text, the page going on with the next script
// as after a network error on the web.
std::string Engine::Impl::combineClassicScripts(const std::vector<std::string>& texts, size_t first) const {
    auto fetch = [this](size_t ordinal) {
        return ordinal < classicScriptFetch_.size() ? classicScriptFetch_[ordinal] : kScriptInline;
    };
    auto loaded = [&](size_t ordinal) {
        return fetch(ordinal) == kScriptFetched ? hostBridge().classicScriptEventCall("load") : std::string();
    };
    std::string combined;
    for (size_t i = 0; i < texts.size(); ++i) {
        combined += i == 0 ? std::string() : "\n;" + loaded(first + i - 1);
        combined += hostBridge().classicScriptMarker(first + i);
        if (i > 0) combined += "\n";
        if (fetch(first + i) == kScriptFailed) combined += hostBridge().classicScriptEventCall("error");
        combined += texts[i];
    }
    if (!texts.empty()) {
        combined += "\n;" + loaded(first + texts.size() - 1) +
                    hostBridge().classicScriptMarker(first + texts.size()) + "\n";
    }
    return combined;
}

// Tells what file and line each line of the unit is (combineClassicScripts:
// a script's text starts on the line after its marker's, the first one's on
// the marker's own), so an error is said to be where its script has it.
void Engine::Impl::nameClassicScriptLines(const std::vector<std::string>& texts, const std::string& code,
                                          const std::string& name, size_t first) {
    std::vector<const ScriptEntry*> scripts;
    for (const ScriptEntry& s : manifest_.scripts)
        if (!s.isModule) scripts.push_back(&s);
    std::vector<HostRuntimeBridge::UnitSpan> spans;
    uint32_t line = 1 + static_cast<uint32_t>(std::min(code.find_first_not_of('\n'), code.size()));
    for (size_t i = 0; i < texts.size() && first + i < scripts.size(); ++i) {
        const ScriptEntry& s = *scripts[first + i];
        const auto cols = i == 0 ? static_cast<uint32_t>(hostBridge().classicScriptMarker(first).size()) : 0u;
        spans.push_back({line, s.isInline() ? manifest_.htmlPath : s.path, s.isInline() ? s.line : 1u, cols});
        line += static_cast<uint32_t>(std::count(texts[i].begin(), texts[i].end(), '\n')) + 2;
    }
    hostBridge().setUnitSpans(name, spans);
}

// A classic script's uncaught exception ends that script only: the error has
// been reported (window.onerror, the error event, the log) and the scripts
// after it run, as a unit of their own. A unit that did not compile runs its
// scripts one by one, so the one with the syntax error is the one that is
// lost.
void Engine::Impl::runClassicScripts(const std::vector<std::string>& texts, const std::string& code,
                               const std::string& name, size_t first) {
    if (first == 0) hostBridge().snapshotClassicScripts();
    hostBridge().clearClassicScriptMarker();
    nameClassicScriptLines(texts, code, name, first);
    if (hostBridge().evalAppScript(engine_, code, name, false, ScriptGoal::ClassicScripts)) {
        hostBridge().takeClassicScriptMarker();
        return;
    }
    engine_.setTestFailure(true);
    const int marked = hostBridge().takeClassicScriptMarker();
    const int reached = marked < 0 ? -1 : marked - static_cast<int>(first);
    if (reached >= static_cast<int>(texts.size())) return;  // ran to its end
    if (reached < 0) {
        if (texts.size() < 2) return;
        for (size_t i = 0; i < texts.size(); ++i) {
            std::vector<std::string> one{texts[i]};
            runClassicScripts(one, combineClassicScripts(one, first + i), name, first + i);
        }
        return;
    }
    std::vector<std::string> rest(texts.begin() + reached + 1, texts.end());
    if (rest.empty()) return;
    const size_t restFirst = first + static_cast<size_t>(reached) + 1;
    // Blank lines first, so the rest's scripts keep the lines they have in
    // this unit and an error names the same line either way.
    const size_t marker = code.find(hostBridge().classicScriptMarker(restFirst));
    const size_t lines = marker == std::string::npos
        ? 0 : static_cast<size_t>(std::count(code.begin(), code.begin() + static_cast<std::ptrdiff_t>(marker), '\n')) + 1;
    runClassicScripts(rest, std::string(lines, '\n') + combineClassicScripts(rest, restFirst), name, restFirst);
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
    std::vector<std::string> classic = impl_->classicScriptTexts();
    if (!classic.empty()) {
        std::string unitName = !impl_->manifest_.htmlPath.empty()
            ? impl_->manifest_.htmlPath
            : (!impl_->manifest_.scripts.empty() ? impl_->manifest_.scripts.front().path : impl_->appDir_);
        std::string code = impl_->combineClassicScripts(classic);
        units.push_back({std::move(code), unitName, false, std::move(classic)});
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
