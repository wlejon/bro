// `__bro.{splash,viewport,perf,bronze,menu,settingsUI,inspector}` —
// the system panels' private surface (docs/system-panels.md), every member a
// read of engine state or a call into it. system/perf.html, nav.html,
// menu.html, splash.html, inspector.html and panel-runtime.js are the
// consumers.

#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_telemetry.h"
#include "embed/embed_bind.h"
#include "embed/embed_object_builder.h"
#include "engine/engine.h"
#include "engine/inspector.h"
#include "engine/settings.h"
#include "engine/splash_status.h"
#include "render/vulkan_presenter.h"
#include "scene/scene_renderer.h"

#include "dom/document.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <span>
#include <string>

namespace ev = bronze::embed;

namespace bro::bronze_host {

namespace {

// ---- splash / viewport -----------------------------------------------------

void splashDismiss() {
    if (auto* eng = hostEngine()) eng->splash().dismissSplash();
}

double viewportWidth() {
    auto* eng = hostEngine();
    return eng ? eng->viewportWidth() : 1920.0;
}

double viewportHeight() {
    auto* eng = hostEngine();
    return eng ? eng->viewportHeight() : 1080.0;
}

// ---- perf ------------------------------------------------------------------

double perfFps() { auto* eng = hostEngine(); return eng ? eng->perfFps() : 0.0; }
double perfFrameTime() { auto* eng = hostEngine(); return eng ? eng->perfFrameTimeMs() : 0.0; }
double perfJs() { auto* eng = hostEngine(); return eng ? eng->perfJsMs() : 0.0; }
double perfLayout() { auto* eng = hostEngine(); return eng ? eng->perfLayoutMs() : 0.0; }
double perfRaster() { auto* eng = hostEngine(); return eng ? eng->perfRasterMs() : 0.0; }
double perfGpu() { auto* eng = hostEngine(); return eng ? eng->perfGpuMs() : 0.0; }
double perfDraw() { auto* eng = hostEngine(); return eng ? eng->perfDrawMs() : 0.0; }
// The presenter's GPU ms (the layers onto the window, the picture pass's part).
render::VulkanPresenter::PresentTiming presentTiming() {
    auto* eng = hostEngine();
    auto* p = eng ? eng->vulkanPresenter() : nullptr;
    return p ? p->presentTiming() : render::VulkanPresenter::PresentTiming{};
}
double perfPresent() { return std::max(0.0, presentTiming().totalMs); }
double perfPicture() { return std::max(0.0, presentTiming().pictureMs); }

ev::Value perfWindowsGet() {
    ev::ArrayBuilder arr;
    if (auto* eng = hostEngine()) {
        for (const auto& w : eng->windowHosts().all()) {
            ev::ObjectBuilder o;
            o.set("id", static_cast<double>(w->id));
            o.set("title", w->opts.title);
            o.set("width", static_cast<double>(w->width));
            o.set("height", static_cast<double>(w->height));
            o.set("focused", w->focused);
            o.set("minimized", w->minimized);
            arr.push(o.build());
        }
    }
    return arr.build();
}

scene::CullStats cull() {
    auto* eng = hostEngine();
    return eng ? eng->sceneCullStats() : scene::CullStats{};
}

ev::Value perfSceneGet() {
    const scene::CullStats s = cull();
    ev::ObjectBuilder o;
    o.set("meshDrawn", static_cast<double>(s.meshDrawn));
    o.set("meshCulled", static_cast<double>(s.meshCulled));
    o.set("instancedDrawn", static_cast<double>(s.instancedDrawn));
    o.set("instancedCulled", static_cast<double>(s.instancedCulled));
    o.set("splatDrawn", static_cast<double>(s.splatDrawn));
    o.set("splatCulled", static_cast<double>(s.splatCulled));
    o.set("particlesDrawn", static_cast<double>(s.particlesDrawn));
    o.set("particlesCulled", static_cast<double>(s.particlesCulled));
    o.set("billboardsDrawn", static_cast<double>(s.billboardsDrawn));
    o.set("billboardsCulled", static_cast<double>(s.billboardsCulled));
    o.set("decalsDrawn", static_cast<double>(s.decalsDrawn));
    o.set("decalsCulled", static_cast<double>(s.decalsCulled));
    o.set("shadowDrawn", static_cast<double>(s.shadowDrawn));
    o.set("shadowCulled", static_cast<double>(s.shadowCulled));
    o.set("shadowPagesNeeded", static_cast<double>(s.shadowPagesNeeded));
    o.set("shadowPagesDrawn", static_cast<double>(s.shadowPagesDrawn));
    o.set("shadowPagesResident", static_cast<double>(s.shadowPagesResident));
    return o.build();
}

// ---- bronze (runtime telemetry) --------------------------------------------

double heapUsedBytes() { return static_cast<double>(getHostTelemetry().heapUsedBytes); }
double heapCommittedBytes() { return static_cast<double>(getHostTelemetry().heapCommittedBytes); }
double heapReservedBytes() { return static_cast<double>(getHostTelemetry().heapReservedBytes); }
double gcCollections() { return static_cast<double>(getHostTelemetry().gcCollections); }
double gcPauseNs() { return static_cast<double>(getHostTelemetry().gcPauseNs); }
double shapeTransitions() { return static_cast<double>(getHostTelemetry().shapeTransitions); }

// ---- menu ------------------------------------------------------------------

double menuHeight() {
    auto* eng = hostEngine();
    return eng ? eng->menuBar().height : 28.0;
}

ev::Value menuGetTree() {
    auto* eng = hostEngine();
    ev::CallResult r = ev::parseJson(eng ? eng->menuBar().toJSON() : std::string("[]"));
    return !r.thrown ? r.value : ev::makeArray();
}

ev::Value menuClickFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const std::string id = ev::toUtf8(args.empty() ? ev::undefined() : args[0]);
    if (auto* eng = hostEngine()) eng->triggerMenuAction(id.c_str());
    return ev::undefined();
}

// ---- settingsUI ------------------------------------------------------------

ev::Value settingsShowFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const std::string name = ev::toUtf8(args.empty() ? ev::undefined() : args[0]);
    if (auto* eng = hostEngine()) eng->systemPanels().show(name);
    return ev::undefined();
}

ev::Value settingsGetAllPanels() {
    ev::ArrayBuilder arr;
    if (auto* eng = hostEngine()) {
        for (const auto& d : eng->systemPanels().docs()) {
            if (d.tabLabel.empty()) continue;
            ev::ObjectBuilder o;
            o.set("name", d.name);
            o.set("tabLabel", d.tabLabel);
            arr.push(o.build());
        }
    }
    return arr.build();
}

// The settings the app declared (bro.settings.declare), each {key, spec}
// with the spec as the app gave it, and a generation that changes with them.
ev::Value settingsAppSettings() {
    ev::ObjectBuilder o;
    ev::ArrayBuilder items;
    auto* eng = hostEngine();
    auto* s = eng ? eng->settings() : nullptr;
    if (s) {
        for (const auto& d : s->declared()) {
            ev::ObjectBuilder it;
            it.set("key", d.key);
            ev::CallResult spec = ev::parseJson(d.spec);
            it.set("spec", spec.thrown ? ev::undefined() : spec.value);
            items.push(it.build());
        }
    }
    o.set("generation", s ? static_cast<double>(s->declaredGeneration()) : 0.0);
    o.set("items", items.build());
    return o.build();
}

// Preferences search: every settings panel's labels, group titles, tabs and
// choices whose text holds `query` (any case), [{panel, label, text}], at
// most 40. The panel then shows the match with reveal (panel-tabs.js).
std::string lowerAscii(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool hasClassToken(const std::string& cls, std::string_view token) {
    size_t i = 0;
    while (i < cls.size()) {
        while (i < cls.size() && cls[i] == ' ') ++i;
        size_t j = i;
        while (j < cls.size() && cls[j] != ' ') ++j;
        if (std::string_view(cls).substr(i, j - i) == token) return true;
        i = j;
    }
    return false;
}
ev::Value settingsSearchFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    ev::ArrayBuilder arr;
    const std::string q = lowerAscii(ev::toUtf8(args.empty() ? ev::undefined() : args[0]));
    auto* eng = hostEngine();
    if (!eng || q.size() < 2) return arr.build();
    static constexpr std::string_view kClasses[] = {"label", "slabel", "group-title", "tab", "pill", "group-hint"};
    const bool declared = eng->settings() && !eng->settings()->declared().empty();
    int n = 0;
    for (auto& d : eng->systemPanels().docs()) {
        if (d.group != "settings") continue;
        const bool appPanel = d.name == "settings/app";
        if (appPanel && !declared) continue;
        if (!d.loaded) eng->systemPanels().load(d);   // a panel not yet shown is built to be searched
        if (!d.document) continue;
        const std::string panelLabel = appPanel && !eng->appTitle().empty() ? eng->appTitle() : d.tabLabel;
        std::vector<std::string> seen;
        // The panel's tree as it stands (what is attached, in order).
        std::function<void(dom::Node*, const std::function<void(dom::Element*)>&)> walk =
            [&](dom::Node* node, const std::function<void(dom::Element*)>& fn) {
                if (!node) return;
                if (node->nodeType() == dom::NodeType::Element) fn(static_cast<dom::Element*>(node));
                for (dom::Node* c : node->childNodes()) walk(c, fn);
            };
        walk(d.document->documentElement(), [&](dom::Element* el) {
            if (n >= 40) return;
            const std::string& cls = el->className();
            bool match = false;
            for (auto c : kClasses) match = match || hasClassToken(cls, c);
            if (!match) return;
            std::string text = el->textContent();
            if (text.empty() || text.size() > 200 || lowerAscii(text).find(q) == std::string::npos) return;
            if (std::find(seen.begin(), seen.end(), text) != seen.end()) return;
            seen.push_back(text);
            ev::ObjectBuilder o;
            o.set("panel", d.name);
            o.set("label", panelLabel);
            o.set("text", text);
            arr.push(o.build());
            ++n;
        });
    }
    return arr.build();
}

// What a panel shown from a search should bring into view: set by the
// search, taken (once) by the panel it names.
std::string& pendingReveal() {
    static std::string text;
    return text;
}
std::string& pendingRevealPanel() {
    static std::string panel;
    return panel;
}
ev::Value settingsRevealFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    pendingRevealPanel() = ev::toUtf8(args.empty() ? ev::undefined() : args[0]);
    pendingReveal() = ev::toUtf8(args.size() > 1 ? args[1] : ev::undefined());
    return ev::undefined();
}
ev::Value settingsTakeRevealFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const std::string panel = ev::toUtf8(args.empty() ? ev::undefined() : args[0]);
    if (pendingReveal().empty() || panel != pendingRevealPanel()) return ev::fromUtf8("");
    std::string t = std::move(pendingReveal());
    pendingReveal().clear();
    pendingRevealPanel().clear();
    return ev::fromUtf8(t);
}

// Whether the app's clock follows the viewer's speed (bro.time.followsViewer).
bool settingsFollowsViewerSpeed() {
    auto* eng = hostEngine();
    return !eng || eng->clock().followsViewer();
}

double settingsAppSettingsGeneration() {
    auto* eng = hostEngine();
    auto* s = eng ? eng->settings() : nullptr;
    return s ? static_cast<double>(s->declaredGeneration()) : 0.0;
}

ev::Value settingsGetSettingsPanels() {
    ev::ArrayBuilder arr;
    if (auto* eng = hostEngine()) {
        // The app's own panel first, once it declares a setting, named after
        // the app; then the engine's.
        const bool declared = eng->settings() && !eng->settings()->declared().empty();
        for (int pass = 0; pass < 2; ++pass)
            for (const auto& d : eng->systemPanels().docs()) {
                if (d.group != "settings") continue;
                const bool appPanel = d.name == "settings/app";
                if (appPanel != (pass == 0) || (appPanel && !declared)) continue;
                ev::ObjectBuilder o;
                o.set("name", d.name);
                o.set("label", appPanel && !eng->appTitle().empty() ? eng->appTitle() : d.tabLabel);
                arr.push(o.build());
            }
    }
    return arr.build();
}

// The Preferences panel's scope for its writes ('all' or 'app', settings.h
// panelScope): what bro.settings.set(k, v, {scope: 'auto'}) follows.
std::string settingsGetScope() {
    auto* eng = hostEngine();
    auto* s = eng ? eng->settings() : nullptr;
    return s && s->panelScope() == engine::SettingsScope::App ? "app" : "all";
}
ev::Value settingsSetScopeFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    auto* eng = hostEngine();
    if (auto* s = eng ? eng->settings() : nullptr)
        s->setPanelScope(ev::toUtf8(args.empty() ? ev::undefined() : args[0]) == "app" ? engine::SettingsScope::App
                                                                                      : engine::SettingsScope::All);
    return ev::undefined();
}
// The running app's name, for "This app" in the panels.
std::string settingsAppName() {
    auto* eng = hostEngine();
    return eng ? eng->appTitle() : std::string();
}

// What sticky keys holds for the next key or click, as modifier bits
// (1 Shift, 64 Ctrl, 256 Alt, 1024 the system key).
ev::Value settingsStickyModifiers() {
    auto* eng = hostEngine();
    const auto [latched, locked] = eng ? eng->stickyModifiers() : std::pair<int, int>{0, 0};
    ev::ObjectBuilder o;
    o.set("latched", static_cast<double>(latched));
    o.set("locked", static_cast<double>(locked));
    return o.build();
}

std::string activePanel() {
    auto* eng = hostEngine();
    return eng ? eng->systemPanels().activePanel() : std::string();
}

void settingsToggle() { if (auto* eng = hostEngine()) eng->systemPanels().toggleSettings(); }
bool settingsIsVisible() { auto* eng = hostEngine(); return eng && eng->systemPanels().anyVisible(); }

ev::Value settingsGetViewport() {
    auto* eng = hostEngine();
    ev::ObjectBuilder o;
    o.set("width", viewportWidth());
    o.set("height", viewportHeight());
    o.set("contentTop", eng ? static_cast<double>(eng->contentTop()) : 0.0);
    return o.build();
}

// ---- inspector -------------------------------------------------------------

ev::Value inspGetLayout() {
    auto* eng = hostEngine();
    ev::ObjectBuilder o;
    o.set("visible", eng && eng->inspector().visible());
    o.set("dock", (eng && eng->inspector().dock() == engine::InspectorDock::Bottom) ? "bottom" : "right");
    o.set("width", eng ? static_cast<double>(eng->inspector().width()) : 320.0);
    o.set("height", eng ? static_cast<double>(eng->inspector().height()) : 280.0);
    o.set("pickerMode", eng && eng->inspector().pickerMode());
    o.set("viewportWidth", viewportWidth());
    o.set("viewportHeight", viewportHeight());
    o.set("menuTop", menuHeight());
    return o.build();
}

ev::Value inspGetAppTreeFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const int32_t maxDepth = (!args.empty() && !ev::isUndefined(args[0]))
        ? static_cast<int32_t>(ev::toDouble(args[0]))
        : 2;
    auto* eng = hostEngine();
    ev::CallResult r = ev::parseJson(eng ? eng->inspector().appTreeJson(maxDepth) : std::string("null"));
    return !r.thrown ? r.value : ev::null();
}

ev::Value inspGetAppChildren(int32_t id) {
    auto* eng = hostEngine();
    ev::CallResult r = ev::parseJson(eng ? eng->inspector().childrenJson(id) : std::string("[]"));
    return !r.thrown ? r.value : ev::makeArray();
}

ev::Value inspGetSelected() {
    auto* eng = hostEngine();
    ev::CallResult r = ev::parseJson(eng ? eng->inspector().selectedJson() : std::string("null"));
    return !r.thrown ? r.value : ev::null();
}

void inspSelect(int32_t id) {
    if (auto* eng = hostEngine()) eng->inspector().selectById(id);
}

ev::Value inspSetDockFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    const std::string dock = ev::toUtf8(args.empty() ? ev::undefined() : args[0]);
    if (auto* eng = hostEngine()) {
        eng->inspector().setDock(dock == "bottom" ? engine::InspectorDock::Bottom
                                                  : engine::InspectorDock::Right);
    }
    return ev::undefined();
}

void inspSetSize(double px) {
    if (auto* eng = hostEngine()) eng->inspector().setSize(static_cast<int>(px));
}

void inspSetPickerMode(bool on) {
    if (auto* eng = hostEngine()) eng->inspector().setPickerMode(on);
}

void inspToggle() {
    if (auto* eng = hostEngine()) eng->inspector().toggle();
}

}  // namespace

void installDunderCaptions(ev::Value captionsRoot);   // native_audio_captions.cpp
void installDunderPrivacy(ev::Value privacyRoot);     // native_dunder_privacy.cpp
void installDunderPower(ev::Value powerRoot);         // native_dunder_power.cpp

void installDunderBroApi(ev::Value dunderRoot) {
    ev::Persistent root(dunderRoot);

    if (ev::Value captions = ev::getProperty(root.get(), "captions"); ev::isObject(captions))
        installDunderCaptions(captions);
    if (ev::Value privacy = ev::getProperty(root.get(), "privacy"); ev::isObject(privacy))
        installDunderPrivacy(privacy);
    if (ev::Value power = ev::getProperty(root.get(), "power"); ev::isObject(power))
        installDunderPower(power);

    if (ev::Value splash = ev::getProperty(root.get(), "splash"); ev::isObject(splash)) {
        ev::bindNamespace(splash, "__bro.splash")
            .fn<&splashDismiss>("dismiss");
    }

    if (ev::Value viewport = ev::getProperty(root.get(), "viewport"); ev::isObject(viewport)) {
        ev::bindNamespace(viewport, "__bro.viewport")
            .prop<&viewportWidth>("width")
            .prop<&viewportHeight>("height");
    }

    if (ev::Value perf = ev::getProperty(root.get(), "perf"); ev::isObject(perf)) {
        ev::bindNamespace(perf, "__bro.perf")
            .prop<&perfFps>("fps")
            .prop<&perfFrameTime>("frameTime")
            .prop<&perfJs>("js")
            .prop<&perfLayout>("layout")
            .prop<&perfRaster>("raster")
            .prop<&perfGpu>("gpu")
            .prop<&perfDraw>("draw")
            .prop<&perfPresent>("present")
            .prop<&perfPicture>("picture")
            .prop<&perfWindowsGet>("windows")
            .prop<&perfSceneGet>("scene");
    }

    if (ev::Value bronze = ev::getProperty(root.get(), "bronze"); ev::isObject(bronze)) {
        ev::bindNamespace(bronze, "__bro.bronze")
            .prop<&heapUsedBytes>("heapUsedBytes")
            .prop<&heapCommittedBytes>("heapCommittedBytes")
            .prop<&heapReservedBytes>("heapReservedBytes")
            .prop<&gcCollections>("gcCollections")
            .prop<&gcPauseNs>("gcPauseNs")
            .prop<&shapeTransitions>("shapeTransitions");
    }

    if (ev::Value menu = ev::getProperty(root.get(), "menu"); ev::isObject(menu)) {
        ev::bindNamespace(menu, "__bro.menu")
            .fn<&menuHeight>("getHeight")
            .fn<&menuGetTree>("getTree")
            .rawFn("click", 1, &menuClickFn);
    }

    if (ev::Value settingsUI = ev::getProperty(root.get(), "settingsUI"); ev::isObject(settingsUI)) {
        ev::bindNamespace(settingsUI, "__bro.settingsUI")
            .rawFn("show", 1, &settingsShowFn)
            .fn<&settingsGetAllPanels>("getAllPanels")
            .fn<&settingsGetSettingsPanels>("getSettingsPanels")
            .fn<&activePanel>("getActivePanel")
            .fn<&settingsGetScope>("getScope")
            .rawFn("setScope", 1, &settingsSetScopeFn)
            .fn<&settingsAppName>("appName")
            .fn<&settingsAppSettings>("appSettings")
            .fn<&settingsAppSettingsGeneration>("appSettingsGeneration")
            .fn<&settingsFollowsViewerSpeed>("followsViewerSpeed")
            .rawFn("search", 1, &settingsSearchFn)
            .rawFn("reveal", 2, &settingsRevealFn)
            .rawFn("takeReveal", 1, &settingsTakeRevealFn)
            .fn<&settingsStickyModifiers>("stickyModifiers")
            .fn<&settingsToggle>("toggle")
            .fn<&settingsIsVisible>("isVisible")
            .fn<&settingsGetViewport>("getViewport");
    }

    if (ev::Value inspector = ev::getProperty(root.get(), "inspector"); ev::isObject(inspector)) {
        ev::bindNamespace(inspector, "__bro.inspector")
            .fn<&inspGetLayout>("getLayout")
            .rawFn("getAppTree", 1, &inspGetAppTreeFn)
            .fn<&inspGetAppChildren>("getAppChildren")
            .fn<&inspGetSelected>("getSelected")
            .fn<&inspSelect>("select")
            .rawFn("setDock", 1, &inspSetDockFn)
            .fn<&inspSetSize>("setSize")
            .fn<&inspSetPickerMode>("setPickerMode")
            .fn<&inspToggle>("toggle");
    }
}

}  // namespace bro::bronze_host
