#pragma once

// A document's classic scripts as one unit (classic_scripts.cpp): the app's
// page's and every sub-document's.

#include "engine/app_loader.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bro::engine {

class HostRuntimeBridge;

class ClassicScripts {
public:
    // Runs `code`, a unit named `name`, as ScriptGoal::ClassicScripts; false
    // when it threw or did not compile (reported already).
    using Eval = std::function<bool(const std::string& code, const std::string& name)>;

    ClassicScripts() = default;
    // The classic ones of `scripts`, their files read here. `page` is the
    // document's file, which an inline script's lines are said to be in.
    ClassicScripts(const std::vector<ScriptEntry>& scripts, std::string page);

    // One text per script, an empty one included, so a script's index here is
    // its ordinal among the document's classic <script>s (the marker
    // document.currentScript reads).
    const std::vector<std::string>& texts() const { return texts_; }
    bool empty() const { return texts_.empty(); }

    // All of them as one unit.
    std::string unit(HostRuntimeBridge& bridge) const { return combine(bridge, texts_, 0); }
    // Runs that unit (`code`). A script's uncaught exception ends that script
    // only: the ones after it run, as a unit of their own. False when any
    // threw or did not compile.
    bool run(HostRuntimeBridge& bridge, const std::string& code, const std::string& name, const Eval& eval) const;

private:
    enum class Fetch : uint8_t { Inline, Fetched, Failed };

    std::string combine(HostRuntimeBridge& bridge, const std::vector<std::string>& texts, size_t first) const;
    void nameLines(HostRuntimeBridge& bridge, const std::vector<std::string>& texts, const std::string& code,
                   const std::string& name, size_t first) const;
    bool runFrom(HostRuntimeBridge& bridge, const std::vector<std::string>& texts, const std::string& code,
                 const std::string& name, const Eval& eval, size_t first) const;

    std::vector<ScriptEntry> scripts_;
    std::vector<std::string> texts_;
    std::vector<Fetch> fetch_;
    std::string page_;
};

} // namespace bro::engine
