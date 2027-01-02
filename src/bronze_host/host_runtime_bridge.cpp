#include "bronze_host/host_runtime_bridge.h"

#include "bronze_host/app_aot.h"
#include "bronze_host/code_cache_build.h"
#include "bronze_host/bronze_host.h"
#include "bronze_host/eval.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/host_anchor_download.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_close_watcher.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_form_submission.h"
#include "bronze_host/host_gc.h"
#include "bronze_host/host_headless.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_performance_entries.h"
#include "bronze_host/host_permissions.h"
#include "bronze_host/host_script_log.h"
#include "bronze_host/host_repeatable.h"
#include "bronze_host/host_popover.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_element_internals.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_service_worker.h"
#include "bronze_host/host_template.h"
#include "bronze_host/host_storage.h"
#include "bronze_host/host_window_open.h"
#include "bronze_host/native_window.h"
#include "bronze_host/script_pump.h"
#include "cdp/cdp.h"
#include "embed/embed.h"
#include "engine/host_runtime_bridge.h"
#include "util/remote_asset.h"

namespace bro::bronze_host {

// Defined in host_events.cpp / host_location.cpp (declared in host_events.h).
void hostFocusElement(dom::Element* el);
void hostFollowHyperlink(dom::Element* anchor);

namespace {

ScriptGoal toHostGoal(engine::ScriptGoal goal) {
    switch (goal) {
        case engine::ScriptGoal::Module: return ScriptGoal::Module;
        case engine::ScriptGoal::Unit: return ScriptGoal::Unit;
        case engine::ScriptGoal::ClassicScript: return ScriptGoal::ClassicScript;
        case engine::ScriptGoal::ClassicScripts: return ScriptGoal::ClassicScripts;
    }
    return ScriptGoal::Unit;
}

class BronzeHostRuntimeBridge final : public engine::HostRuntimeBridge {
public:
    bool buildAppAot(engine::Engine& engine,
                     const std::vector<engine::PageScriptUnit>& units,
                     const std::string& dir) override {
        return bro::bronze_host::buildAppAot(engine, units, dir);
    }
    bool buildAppCodeCache(engine::Engine& engine,
                           const std::vector<engine::PageScriptUnit>& units,
                           const engine::CodeCacheBuildConfig& cfg) override {
        return bro::bronze_host::buildAppCodeCache(engine, units, cfg);
    }
    void beginAotUnitRuns() override { bro::bronze_host::beginAotUnitRuns(); }
    bool evalAppScript(engine::Engine& engine, const std::string& code,
                       const std::string& filename, bool moduleFile,
                       engine::ScriptGoal goal) override {
        return bro::bronze_host::evalAppScript(engine, code, filename, moduleFile, toHostGoal(goal));
    }
    bool evalScript(engine::Engine& engine, const std::string& code,
                    const std::string& filename, engine::ScriptGoal goal) override {
        return bro::bronze_host::evalScript(engine, code, filename, toHostGoal(goal));
    }
    bool evalScriptFile(engine::Engine& engine, const std::string& filePath) override {
        return bro::bronze_host::evalScriptFile(engine, filePath);
    }
    bool startAppScriptCompile(engine::Engine& engine, const std::string& code,
                               const std::string& filename, bool moduleFile,
                               engine::ScriptGoal goal) override {
        return bro::bronze_host::startAppScriptCompile(engine, code, filename, moduleFile, toHostGoal(goal));
    }
    void discardAppScriptCompile() override { bro::bronze_host::discardAppScriptCompile(); }
    void stopBackgroundCompiles() override {
        bro::bronze_host::stopBackgroundCompiles();
        bronze::embed::setAtomicsWaitWakeCallback(nullptr, nullptr);
    }
    void flushAotHarvests(engine::Engine& engine) override {
        bronze::embed::writeInlineCacheHarvests();
        bro::bronze_host::settleAotHarvests(engine);
    }

    std::string classicScriptMarker(size_t index) override {
        return bro::bronze_host::classicScriptMarker(index);
    }
    std::string classicScriptEventCall(const char* type) override {
        return bro::bronze_host::classicScriptEventCall(type);
    }
    void setUnitSpans(const std::string& unit, const std::vector<UnitSpan>& spans) override {
        std::vector<bronze::runtime::SourceSpan> out;
        for (const UnitSpan& s : spans) out.push_back({s.line, s.file, s.fileLine, s.cols});
        // The debugger knows a unit by its path with forward slashes.
        std::string slashed = unit;
        for (char& c : slashed)
            if (c == '\\') c = '/';
        if (slashed != unit) bronze::embed::setSourceSpans(slashed, out);
        bronze::embed::setSourceSpans(unit, std::move(out));
    }
    void snapshotClassicScripts() override { bro::bronze_host::snapshotClassicScripts(); }
    void clearClassicScriptMarker() override { bro::bronze_host::clearClassicScriptMarker(); }
    int takeClassicScriptMarker() override { return bro::bronze_host::takeClassicScriptMarker(); }

    void beginEngine(const engine::Engine& engine) override { bro::bronze_host::beginEngine(engine); }
    void endEngine(const engine::Engine& engine, bool endsWithProcess) override {
        bro::bronze_host::endEngine(engine, endsWithProcess);
    }

    void installAccessPolicy() override { bro::bronze_host::installAccessPolicy(); }
    bool pageWaitsForRealm(engine::Engine& engine) override {
        return bro::bronze_host::hasServiceWorkers(engine);
    }
    void preparePage(engine::Engine& engine) override {
        bro::bronze_host::notePerformanceNavigation(engine.pageUrl());
        bro::bronze_host::prepareServiceWorkerPage(engine);
        bro::cdp::pageStarting(engine);
    }
    bool isWebHostGlobalsInstalled() override { return bro::bronze_host::isWebHostGlobalsInstalled(); }
    void installWebHostGlobals(engine::Engine& engine) override {
        bro::bronze_host::installWebHostGlobals(engine);
    }
    void runHostSubDocScripts(engine::Engine& engine, dom::Document* subDoc,
                              const std::vector<engine::ScriptEntry>& scripts,
                              const std::string& appDir, const std::string& basePath,
                              bool isChild) override {
        bro::bronze_host::runHostSubDocScripts(engine, subDoc, scripts, appDir, basePath, isChild);
    }
    bool runAsDocument(engine::Engine& engine, dom::Document* doc, const std::function<void()>& body) override {
        if (!bro::bronze_host::isWebHostGlobalsInstalled()) bro::bronze_host::installWebHostGlobals(engine);
        const CompartmentScope scope(compartmentForDocument(doc));
        if (!scope.entered()) return false;
        body();
        return true;
    }
    void drainMicrotasksIfPending() override {
        if (bronze::embed::microtasksPending()) bronze::embed::drainMicrotasks();
    }
    void runQueuedTasks() override { bro::bronze_host::drainHostTasks(); }
    void unloadAppModules(std::vector<uint64_t>& handles) override {
        for (uint64_t handle : handles) {
            if (handle != 0) bronze::embed::unloadModule(handle);
        }
        handles.clear();
        bro::bronze_host::clearAllReloadedModules();
    }
    void resetRealmForReload() override {
        bro::bronze_host::detachAllWorkersForReload();
        bro::bronze_host::endPageSharing();
        bro::bronze_host::resetBrokitForReload();
        bro::bronze_host::clearHostTimers();
        bro::bronze_host::resetGlobalExpandos();
        bro::bronze_host::clearHostMediaQueries();
        bro::bronze_host::clearHostCanvases();
        bro::bronze_host::clearAllElementListeners();
        bro::bronze_host::resetHostObservers();
        bro::bronze_host::resetCustomElementsRegistry();
        bro::bronze_host::clearParsedDocuments();
        bro::bronze_host::clearDynamicModules();
        bro::bronze_host::clearMenuHandlers();
        bro::bronze_host::clearAppInstanceListeners();
        bro::bronze_host::clearAppUpdateHandler();
        bro::bronze_host::shutdownCameraForReload();
        bro::bronze_host::shutdownPackApisForReload();
    }
    void clearModuleRegistry() override { bronze::embed::clearModuleRegistry(); }
    void teardownSubDocument(dom::Document* doc) override {
        if (!doc) return;
        bro::bronze_host::clearHostTimersForDocument(doc);
        bro::bronze_host::clearHostAnimationFramesForDocument(doc);
        bro::bronze_host::clearHostElementsForDocument(doc);
        bro::bronze_host::destroyCompartmentForDocument(doc);
        bro::bronze_host::clearHostDocument(doc);
    }
    void clearHostElementsForDocument(dom::Document* doc) override {
        bro::bronze_host::clearHostElementsForDocument(doc);
    }
    void destroyCompartmentForDocument(const dom::Document* doc) override {
        bro::bronze_host::destroyCompartmentForDocument(doc);
    }
    void clearHostAnimationFramesForDocument(dom::Document* doc) override {
        bro::bronze_host::clearHostAnimationFramesForDocument(doc);
    }

    void hostStartGcHelpers() override { bro::bronze_host::hostStartGcHelpers(); }
    void hostCollectGarbage() override { bro::bronze_host::hostCollectGarbage(); }
    uint32_t hostCollectBetweenFrames() override { return bro::bronze_host::hostCollectBetweenFrames(); }
    size_t releaseIdleJsHeap() override { return bro::bronze_host::releaseIdleJsHeap(); }
    size_t releaseIdleCompiledBodies() override { return bro::bronze_host::releaseIdleCompiledBodies(); }
    engine::JsMemoryStats jsMemoryStats() override {
        const JsMemoryStats s = bro::bronze_host::jsMemoryStats();
        return {s.heapUsed, s.heapCommitted, s.heapReserved, s.collections};
    }
    engine::CompiledBodyStats compiledBodyStats() override {
        const CompiledBodyStats s = bro::bronze_host::compiledBodyStats();
        return {s.built, s.released, s.liveBytes};
    }
    std::string loadedModuleGroups() override { return bro::bronze_host::loadedModuleGroups(); }
    std::string deferredModuleGroups() override { return bro::bronze_host::deferredModuleGroups(); }

    double hostTimerDueInMs() override { return bro::bronze_host::hostTimerDueInMs(); }
    double hostFrameDueInMs() override { return bro::bronze_host::hostFrameDueInMs(); }
    bool brokitHasWorkInFlight() override { return bro::bronze_host::brokitHasWorkInFlight(); }
    bool waitHostServerEvents(double timeoutMs) override {
        return bro::bronze_host::waitHostServerEvents(timeoutMs);
    }
    void wakeHostServerWait() override { bro::bronze_host::wakeHostServerWait(); }
    void startScriptPumpWatchdog() override { bro::bronze_host::startScriptPumpWatchdog(); }
    void stopScriptPumpWatchdog() override { bro::bronze_host::stopScriptPumpWatchdog(); }
    void terminateAllWorkers() override { bro::bronze_host::terminateAllWorkers(); }
    bool stopWorkers(double waitMs) override { return bro::bronze_host::stopWorkers(waitMs); }
    void flushHostStorage() override { bro::bronze_host::flushHostStorage(); }
    void releaseDynamicsWorlds() override { bro::bronze_host::releaseDynamicsWorlds(); }
    void deliverHostMediaQueryChanges() override { bro::bronze_host::deliverHostMediaQueryChanges(); }
    void buildingWork(std::vector<std::string>& out) override { bro::bronze_host::buildingWork(out); }

    void revealElement(dom::Element* el) override {
        bro::bronze_host::hostRevealElement(el);
    }
    void submitForm(dom::Element* form, dom::Element* submitter) override {
        bro::bronze_host::submitForm(form, submitter);
    }
    void resetCustomControl(dom::Element* el) override { bro::bronze_host::resetCustomControl(el); }
    bool runButtonCommand(dom::Element* button) override { return bro::bronze_host::runButtonCommand(button); }
    void dismissPopovers(dom::Document* doc, dom::Element* pressed) override { bro::bronze_host::dismissPopovers(doc, pressed); }
    dom::Element* interestTarget(dom::Element* invoker) override { return bro::bronze_host::interestTarget(invoker); }
    bool showInterest(dom::Element* invoker) override { return bro::bronze_host::showInterest(invoker); }
    bool loseInterest(dom::Element* invoker) override { return bro::bronze_host::loseInterest(invoker); }
    bool hasCloseWatchers(dom::Document* doc) override { return bro::bronze_host::hasCloseWatchers(doc); }
    bool askCloseWatchers(dom::Document* doc, bool aheadOfTopLayer) override {
        return bro::bronze_host::askCloseWatchers(doc, aheadOfTopLayer);
    }
    void hostFocusElement(dom::Element* el) override { bro::bronze_host::hostFocusElement(el); }
    bool runAnchorDownload(dom::Element* el) override { return bro::bronze_host::runAnchorDownload(el); }
    void hostFollowHyperlink(dom::Element* anchor) override { bro::bronze_host::hostFollowHyperlink(anchor); }
    std::string absoluteUrl(dom::Document* doc, const std::string& url) override {
        return util::resolveUrl(bro::bronze_host::documentBaseUrl(doc), url);
    }
    void dispatchWindowFocus(bool gained) override { bro::bronze_host::dispatchWindowFocus(gained); }
    void drainHostWindowMessages() override { bro::bronze_host::drainHostWindowMessages(); }
    void windowHostNotifyClosed(uint64_t id) override { bro::bronze_host::windowHostNotifyClosed(id); }
    void windowHostNotifyLoaded(uint64_t id) override { bro::bronze_host::windowHostNotifyLoaded(id); }
    void windowHostNotifyResized(uint64_t id, int w, int h) override {
        bro::bronze_host::windowHostNotifyResized(id, w, h);
    }
    void triggerPanelsReady(dom::Document* doc) override { bro::bronze_host::triggerPanelsReady(doc); }
    void triggerPanelHook(dom::Document* doc, const char* hook) override {
        bro::bronze_host::triggerPanelHook(doc, hook);
    }
    void triggerSplashDismiss(dom::Document* doc) override { bro::bronze_host::triggerSplashDismiss(doc); }

    void setScriptArgs(const std::vector<std::string>& args) override {
        bro::bronze_host::setScriptArgs(args);
    }
    void seedRandom(uint64_t seed) override { bro::bronze_host::seedRun(seed); }
    void startDateAt(double ms) override { bro::bronze_host::startDateAt(ms); }
    void setScriptLogPath(const std::string& path) override {
        bro::bronze_host::setScriptLogPath(path);
    }
    bool hasTestFailure() override { return bro::bronze_host::hasTestFailure(); }
    void clearTestFailure() override { bro::bronze_host::clearTestFailure(); }
    void setTestFailure(bool failed) override { bro::bronze_host::setTestFailure(failed); }
    bool wasTestSkipped() override { return bro::bronze_host::wasTestSkipped(); }
};

struct AutoReg {
    AutoReg() { registerHostRuntimeBridge(); }
};
static AutoReg g_autoReg;

} // namespace

void registerHostRuntimeBridge() {
    static BronzeHostRuntimeBridge instance;
    engine::setHostRuntimeBridge(&instance);
}

} // namespace bro::bronze_host
