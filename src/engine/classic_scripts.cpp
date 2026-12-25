// A document's classic scripts as one unit, and how that unit resumes after a
// script that threw.
//
// Each script's top-level var and function declarations become the global
// object's as that script starts, and let, const and class are the unit's,
// shared as the web's global lexical scope shares them. Each script is entered
// by a marker statement (bronze_host::classicScriptMarker), which is also where
// bronze splits the unit into its scripts, on a line the unit already has, so
// line numbers stay the scripts' own and a throw is known to be the script's it
// came out of. Markers count from `first`, the ordinal of texts[0], so a
// resumed unit's scripts keep their numbers.
//
// An external script fires `load` at its element after it ran, on the line of
// the next marker, and one whose fetch failed (missing, refused, unreachable)
// fires `error` in place of its text, the document going on with the next
// script as after a network error on the web.

#include "engine/classic_scripts.h"
#include "engine/host_runtime_bridge.h"

#include <algorithm>
#include <optional>
#include <utility>

namespace bro::engine {

ClassicScripts::ClassicScripts(const std::vector<ScriptEntry>& scripts, std::string page) : page_(std::move(page)) {
    for (const ScriptEntry& script : scripts) {
        if (script.isModule) continue;
        scripts_.push_back(script);
        if (script.isInline()) {
            texts_.push_back(script.code);
            fetch_.push_back(Fetch::Inline);
            continue;
        }
        std::optional<std::string> body = AppLoader::readFile(script.path);
        fetch_.push_back(body ? Fetch::Fetched : Fetch::Failed);
        texts_.push_back(body ? std::move(*body) : std::string());
    }
}

std::string ClassicScripts::combine(HostRuntimeBridge& bridge, const std::vector<std::string>& texts,
                                    size_t first) const {
    const auto is = [this](size_t ordinal, Fetch f) { return ordinal < fetch_.size() && fetch_[ordinal] == f; };
    const auto loaded = [&](size_t ordinal) {
        return is(ordinal, Fetch::Fetched) ? bridge.classicScriptEventCall("load") : std::string();
    };
    std::string combined;
    for (size_t i = 0; i < texts.size(); ++i) {
        if (i > 0) combined += "\n;" + loaded(first + i - 1);
        combined += bridge.classicScriptMarker(first + i);
        if (i > 0) combined += "\n";
        if (is(first + i, Fetch::Failed)) combined += bridge.classicScriptEventCall("error");
        combined += texts[i];
    }
    if (!texts.empty()) {
        combined += "\n;" + loaded(first + texts.size() - 1) + bridge.classicScriptMarker(first + texts.size()) + "\n";
    }
    return combined;
}

// Tells what file and line each line of the unit is (combine: a script's text
// starts on the line after its marker's, the first one's on the marker's own),
// so an error is said to be where its script has it.
void ClassicScripts::nameLines(HostRuntimeBridge& bridge, const std::vector<std::string>& texts,
                               const std::string& code, const std::string& name, size_t first) const {
    std::vector<ScriptHostBridge::UnitSpan> spans;
    uint32_t line = 1 + static_cast<uint32_t>(std::min(code.find_first_not_of('\n'), code.size()));
    for (size_t i = 0; i < texts.size() && first + i < scripts_.size(); ++i) {
        const ScriptEntry& s = scripts_[first + i];
        const auto cols = i == 0 ? static_cast<uint32_t>(bridge.classicScriptMarker(first).size()) : 0u;
        spans.push_back({line, s.isInline() ? page_ : s.path, s.isInline() ? s.line : 1u, cols});
        line += static_cast<uint32_t>(std::count(texts[i].begin(), texts[i].end(), '\n')) + 2;
    }
    bridge.setUnitSpans(name, spans);
}

bool ClassicScripts::run(HostRuntimeBridge& bridge, const std::string& code, const std::string& name,
                         const Eval& eval) const {
    if (texts_.empty()) return true;
    bridge.snapshotClassicScripts();
    return runFrom(bridge, texts_, code, name, eval, 0);
}

// A unit that did not compile runs its scripts one by one, so the one with the
// syntax error is the one that is lost.
bool ClassicScripts::runFrom(HostRuntimeBridge& bridge, const std::vector<std::string>& texts, const std::string& code,
                             const std::string& name, const Eval& eval, size_t first) const {
    bridge.clearClassicScriptMarker();
    nameLines(bridge, texts, code, name, first);
    if (eval(code, name)) {
        bridge.takeClassicScriptMarker();
        return true;
    }
    const int marked = bridge.takeClassicScriptMarker();
    const int reached = marked < 0 ? -1 : marked - static_cast<int>(first);
    if (reached >= static_cast<int>(texts.size())) return false;  // ran to its end
    if (reached < 0) {
        if (texts.size() < 2) return false;
        for (size_t i = 0; i < texts.size(); ++i) {
            const std::vector<std::string> one{texts[i]};
            runFrom(bridge, one, combine(bridge, one, first + i), name, eval, first + i);
        }
        return false;
    }
    const std::vector<std::string> rest(texts.begin() + reached + 1, texts.end());
    if (rest.empty()) return false;
    const size_t restFirst = first + static_cast<size_t>(reached) + 1;
    // Blank lines first, so the rest's scripts keep the lines they have in
    // this unit and an error names the same line either way.
    const size_t marker = code.find(bridge.classicScriptMarker(restFirst));
    const size_t lines =
        marker == std::string::npos
            ? 0
            : static_cast<size_t>(std::count(code.begin(), code.begin() + static_cast<std::ptrdiff_t>(marker), '\n')) + 1;
    runFrom(bridge, rest, std::string(lines, '\n') + combine(bridge, rest, restFirst), name, eval, restFirst);
    return false;
}

} // namespace bro::engine
