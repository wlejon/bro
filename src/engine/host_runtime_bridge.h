#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bro::dom {
class Document;
class Element;
}

namespace bro::engine {

class Engine;
struct ScriptEntry;
struct PageScriptUnit;
struct CodeCacheBuildConfig;

enum class ScriptGoal { Module, Unit, ClassicScript, ClassicScripts };

inline ScriptGoal pageUnitGoal(const std::vector<std::string>& classicScripts) {
    return classicScripts.empty() ? ScriptGoal::Module : ScriptGoal::ClassicScripts;
}

struct JsMemoryStats {
    size_t heapUsed = 0;
    size_t heapCommitted = 0;
    size_t heapReserved = 0;
    uint64_t collections = 0;
};

struct CompiledBodyStats {
    uint64_t built = 0;
    uint64_t released = 0;
    size_t liveBytes = 0;
};

// Script compilation, evaluation, AOT, and realm/sub-document script lifecycle.
class ScriptHostBridge {
public:
    virtual ~ScriptHostBridge() = default;

    // Script compilation & execution
    virtual bool buildAppAot(Engine&, const std::vector<PageScriptUnit>&, const std::string&) { return false; }
    virtual bool buildAppCodeCache(Engine&, const std::vector<PageScriptUnit>&, const CodeCacheBuildConfig&) {
        return false;
    }
    virtual void beginAotUnitRuns() {}
    virtual bool evalAppScript(Engine&, const std::string&, const std::string&, bool, ScriptGoal) { return false; }
    virtual bool evalScript(Engine&, const std::string&, const std::string& = {}, ScriptGoal = ScriptGoal::Unit) { return false; }
    virtual bool evalScriptFile(Engine&, const std::string&) { return false; }
    virtual bool startAppScriptCompile(Engine&, const std::string&, const std::string&, bool, ScriptGoal) { return false; }
    virtual void discardAppScriptCompile() {}
    virtual void stopBackgroundCompiles() {}
    virtual void flushAotHarvests(Engine&) {}

    // Classic script splitting helpers
    virtual std::string classicScriptMarker(size_t) { return {}; }
    virtual std::string classicScriptEventCall(const char*) { return {}; }
    virtual void snapshotClassicScripts() {}
    // The files the lines of `unit` come from, so that an error's stack names
    // them: from `line` on, `file`'s from `fileLine` on; `cols` of that first
    // line are the unit's own.
    struct UnitSpan {
        uint32_t line;
        std::string file;
        uint32_t fileLine;
        uint32_t cols;
    };
    virtual void setUnitSpans(const std::string& /*unit*/, const std::vector<UnitSpan>&) {}
    virtual void clearClassicScriptMarker() {}
    virtual int takeClassicScriptMarker() { return -1; }

    // An Engine is made, before any of it exists: throws when another lives, as
    // the JavaScript half serves one at a time. endEngine is that Engine's last
    // word, once all of it is gone: its realm and all kept for it go with it,
    // unless the process does (EngineConfig::endsWithProcess).
    virtual void beginEngine(const Engine&) {}
    virtual void endEngine(const Engine&, bool /*endsWithProcess*/) {}

    // Globals, realm, reload & sub-document script lifecycle
    virtual void installAccessPolicy() {}
    // The page is not to be read ahead of the launch: a service worker, whose
    // thread needs the engine up, may answer for the page's own files.
    virtual bool pageWaitsForRealm(Engine&) { return false; }
    // The app's page is about to be read: launch, reload or navigation. (Twice
    // at a launch that waited for the realm.)
    virtual void preparePage(Engine&) {}
    virtual bool isWebHostGlobalsInstalled() { return false; }
    virtual void installWebHostGlobals(Engine&) {}
    virtual void runHostSubDocScripts(Engine&, dom::Document*, const std::vector<ScriptEntry>&,
                                      const std::string&, const std::string&, bool) {}
    /// Runs `body` as `doc`'s own code would run: what it reads is asked of that
    /// document's grants (an appview's, not the page's). False, and `body` not
    /// run, when the document's app has been stopped.
    virtual bool runAsDocument(Engine&, dom::Document*, const std::function<void()>& body) {
        body();
        return true;
    }
    virtual void drainMicrotasksIfPending() {}
    /// Runs the tasks queued so far (messages, inserted scripts, unhandled
    /// rejections): a page's own come before its `load`.
    virtual void runQueuedTasks() {}
    virtual void resetRealmForReload() {}
    virtual void clearModuleRegistry() {}
    virtual void unloadAppModules(std::vector<uint64_t>&) {}
    virtual void teardownSubDocument(dom::Document*) {}
    virtual void clearHostElementsForDocument(dom::Document*) {}
    virtual void destroyCompartmentForDocument(const dom::Document*) {}
    virtual void clearHostAnimationFramesForDocument(dom::Document*) {}
};

// GC, memory accounting, timers/event-loop pacing, workers, storage & background work.
class RuntimeHostBridge {
public:
    virtual ~RuntimeHostBridge() = default;

    // GC & memory reporting
    virtual void hostStartGcHelpers() {}
    virtual void hostCollectGarbage() {}
    virtual uint32_t hostCollectBetweenFrames() { return 0; }
    virtual size_t releaseIdleJsHeap() { return 0; }
    virtual size_t releaseIdleCompiledBodies() { return 0; }
    virtual JsMemoryStats jsMemoryStats() { return {}; }
    virtual CompiledBodyStats compiledBodyStats() { return {}; }
    virtual std::string loadedModuleGroups() { return {}; }
    virtual std::string deferredModuleGroups() { return {}; }

    // Timers, event loop, workers, storage & lifecycle
    virtual double hostTimerDueInMs() { return 0.0; }
    virtual double hostFrameDueInMs() { return 0.0; }
    virtual bool brokitHasWorkInFlight() { return false; }
    virtual bool waitHostServerEvents(double) { return false; }
    virtual void wakeHostServerWait() {}
    virtual void startScriptPumpWatchdog() {}
    virtual void stopScriptPumpWatchdog() {}
    virtual void terminateAllWorkers() {}
    // Has them end, and waits `waitMs` at most; false when one still runs.
    virtual bool stopWorkers(double /*waitMs*/) { return true; }
    virtual void flushHostStorage() {}
    virtual void releaseDynamicsWorlds() {}
    virtual void deliverHostMediaQueryChanges() {}
    virtual void buildingWork(std::vector<std::string>&) {}
};

// DOM focus/navigation, secondary windows, system panel hooks, splash & headless test flags.
class UiHostBridge {
public:
    virtual ~UiHostBridge() = default;

    // DOM / window / panel / splash notifications
    virtual void hostFocusElement(dom::Element*) {}
    /// A button's popovertarget or commandfor (host_popover.h); false when it has neither.
    virtual bool runButtonCommand(dom::Element*) { return false; }
    /// Scrolls `el` into view, no further than it takes.
    virtual void revealElement(dom::Element*) {}
    /// Submits a form that was checked and whose submit event was not cancelled:
    /// its entries go where its action and method say (host_form_submission.h).
    virtual void submitForm(dom::Element* form, dom::Element* submitter) { (void)form; (void)submitter; }
    /// The form of a form-associated custom element was reset.
    virtual void resetCustomControl(dom::Element*) {}
    /// A press on an element (null: on none) closes the popovers it is outside
    /// of, and a dialog whose closedby is any.
    virtual void dismissPopovers(dom::Document*, dom::Element*) {}
    /// What Escape closes besides the top layer (host_close_watcher.h): whether
    /// there is any, and asking the newest of them, `aheadOfTopLayer` only when
    /// nothing entered the top layer after it. False when none was asked.
    virtual bool hasCloseWatchers(dom::Document*) { return false; }
    virtual bool askCloseWatchers(dom::Document* doc, bool aheadOfTopLayer) { (void)doc; (void)aheadOfTopLayer; return false; }
    /// The element an invoker's interestfor names, and what comes of interest in
    /// it (interest_invokers.h): each false when the page prevented it.
    virtual dom::Element* interestTarget(dom::Element*) { return nullptr; }
    virtual bool showInterest(dom::Element*) { return false; }
    virtual bool loseInterest(dom::Element*) { return true; }
    virtual bool runAnchorDownload(dom::Element*) { return false; }
    virtual void hostFollowHyperlink(dom::Element*) {}
    /// An address written in the document, in full.
    virtual std::string absoluteUrl(dom::Document*, const std::string& url) { return url; }
    virtual void dispatchWindowFocus(bool) {}
    virtual void drainHostWindowMessages() {}
    virtual void windowHostNotifyClosed(uint64_t) {}
    virtual void windowHostNotifyLoaded(uint64_t) {}
    virtual void windowHostNotifyResized(uint64_t, int, int) {}
    virtual void triggerPanelsReady(dom::Document*) {}
    virtual void triggerPanelHook(dom::Document*, const char*) {}
    virtual void triggerSplashDismiss(dom::Document*) {}

    // Headless test & script state
    virtual void setScriptArgs(const std::vector<std::string>&) {}
    virtual void setScriptLogPath(const std::string&) {}
    /// Math.random starts from this, on this thread and in every Worker made.
    virtual void seedRandom(uint64_t) {}
    /// Date starts at this many ms since 1970 and moves as performance.now()
    /// does.
    virtual void startDateAt(double) {}
    virtual bool hasTestFailure() { return false; }
    virtual void clearTestFailure() {}
    virtual void setTestFailure(bool) {}
    virtual bool wasTestSkipped() { return false; }
};

// Combined abstraction seam keeping bro_engine free of bronze_host / bronze::embed links.
// bronze_host registers a default global implementation (registerHostRuntimeBridge);
// individual Engine instances may override it via EngineConfig::hostBridge without
// mutating the global registration.
class HostRuntimeBridge : public ScriptHostBridge,
                          public RuntimeHostBridge,
                          public UiHostBridge {
public:
    ~HostRuntimeBridge() override = default;
};

HostRuntimeBridge& hostRuntimeBridge();
void setHostRuntimeBridge(HostRuntimeBridge* bridge);
// False when no JavaScript half was linked in: hostRuntimeBridge() is then a stand-in that
// does nothing, and an app would run with none of its scripts.
bool hostRuntimeBridgeRegistered();

} // namespace bro::engine
