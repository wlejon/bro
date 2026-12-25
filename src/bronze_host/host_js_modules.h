#pragma once

// bro's own bronze-compiled JavaScript (host_js_modules.cpp), and the host
// hooks the observer module runs over (host_observer_hooks.cpp).

#include "embed/embed.h"

namespace bro::bronze_host {

namespace ev = bronze::embed;
using Value = bronze::Value;

// `__bro_observers`: the mutation-record take and the frame tick that
// js/observers.js builds MutationObserver, ResizeObserver and
// IntersectionObserver on. Registered by installObserversModule before the
// module's entry runs.
void installObserverHooks();
void installCssomHooks();
void installCssomModule();
// `__bro_dom_extras` (host_dom_extras.cpp), js/dom_extras.js over it
// (highlights, StaticRange, the caret from a point, EyeDropper),
// js/xpath.js and js/traversal.js (TreeWalker, NodeIterator). Runs after the Range, CSSOM and Attr modules.
void installDomExtrasHooks();
void installDomExtrasModule();
// document.startViewTransition: `__bro_view_transition` and
// js/view_transition.js over it (both host_view_transition.cpp). Runs after
// the document exists.
void installViewTransitionModule();
void installInterfaceTags();
void installAttrModule();
void installIntlLocaleModule();
// `__bro_geometry` (host_geometry_hooks.cpp) and js/geometry.js over it:
// DOMRect, DOMPoint, DOMMatrix and DOMQuad; then the SVG DOM, js/svg_dom.js and
// js/svg_dom_elements.js (host_svg_dom_hooks.h).
void installGeometryHooks();
void installGeometryModule();

// The observer module's per-frame pass (resize, then intersection), fired
// from the frame seam after requestAnimationFrame and its microtask
// checkpoint, in each compartment whose module registered its callback.
void fireHostObserverFrame();
// A reload: the page's Mutation/Resize/IntersectionObservers go (observers.js
// outlives the page), with the host's watches and queued notices.
void resetHostObservers();
// A compartment's watches, queued records and callbacks, at its teardown.
void dropObserverState(uint64_t compartmentId);

// Lift a value some compiled JS (or a sibling installer) ASSIGNED onto
// `globalThis` into bronze's host-global registry, so a compiled read of the
// bare name answers with the same object. A no-op for a name globalThis
// lacks. `kind` is what a page's write to it does (host_global_kinds.h).
void adoptGlobalProperty(const char* name, ev::GlobalKind kind = ev::GlobalKind::Replaceable);

// What js/rtc_*.js put on a page's globalThis (the net pack, host_rtc.cpp).
inline constexpr const char* kRtcGlobals[] = {
    "RTCPeerConnection", "RTCSessionDescription", "RTCIceCandidate", "RTCDataChannel", "RTCRtpSender",
    "RTCRtpReceiver", "RTCRtpTransceiver", "RTCDtlsTransport", "RTCSctpTransport", "RTCCertificate",
    "RTCStatsReport", "RTCError", "RTCErrorEvent", "RTCTrackEvent", "RTCDataChannelEvent",
    "RTCPeerConnectionIceEvent", "RTCIceTransport", "RTCDTMFSender", "RTCDTMFToneChangeEvent",
    "RTCRtpScriptTransform", "RTCEncodedVideoFrame", "RTCEncodedAudioFrame",
};
// And js/rtc_transform.js on a worker's.
inline constexpr const char* kRtcWorkerGlobals[] = {
    "RTCRtpScriptTransformer", "RTCTransformEvent", "RTCEncodedVideoFrame", "RTCEncodedAudioFrame",
};

void mountOnNamespace(const char* ns, const char* member, const char* global);

// `process.browser = true` on brokit's global `process`: a page or Worker is a
// browser that happens to carry a Node-style process object, and libraries
// that find a global `process` read process.browser (browserify's convention)
// before treating the host as Node (A-Frame skips its stylesheet otherwise).
void markProcessBrowser();

// Enter each compiled module and lift what it defined on globalThis into the
// host-global registry: MutationObserver/ResizeObserver/IntersectionObserver
// and their entry classes; the UI event classes (MouseEvent, KeyboardEvent,
// ...) over bronze's builtin Event; `__bro_net_sync` (a factory over the bro.net
// primitives); `__bro_image_gpu` (colormap, fbm2D).
void installObserversModule();
void installEventsModule();
// js/common_events.js: the event classes and DOMException codes of a page and
// a worker alike. The page's comes with installEventsModule.
void installCommonEventsModule();
// js/clipboard.js: ClipboardItem and navigator.clipboard.write/read.
void installClipboardModule();
// js/keyboard.js: navigator.keyboard and its interfaces.
void installKeyboardModule();
// js/notification.js: the web Notification API over bro.window.notify.
void installNotificationModule();
void installFontFaceModule();
// The global object's prototype chain (host_global_proto.cpp): globalThis ->
// <ctorName>.prototype -> EventTarget.prototype (Object.prototype without
// one), with Symbol.toStringTag = <ctorName>, and <ctorName> registered as
// a global whose `new` is an Illegal constructor TypeError. Without it the
// global object has no prototype and String(window) throws. "Window" for the
// page realm, "DedicatedWorkerGlobalScope" for a Worker's.
void installGlobalPrototype(const char* ctorName);
void installImageGpuModule();
// js/latex.js: bro.math.fromLatex.
void installMathLatexModule();
// The 3D family (terrain, tile_world, lighting,
// gizmo, animation, scene):
// each enters its module after installBroRoots and lifts the classes it defined.
// The sibling libraries' own APIs (bro.mesh, bro.lm,
// bro.stt, ...) are NOT here: installCoreApis (host_extensions.h) installs
// each exactly once per realm.
void installTerrainModule();
void installTileWorldModule();
void installAnimationModule();
void installSceneModule();

// The main realm's wrapper modules that most apps never touch, deferred
// until a program first does: the 3D family (terrain ... scene), net
// (net_sync + net), bro.image.gpu and bro.vision.wildlife. Each group
// registers its globals as lazy host globals (bronze registerLazyGlobal: the
// manifest lists them, the first read runs the group) and turns its `bro.<ns>`
// members into accessors that run the group and then read back the member it
// mounted. Worker realms still enter their modules eagerly
// (installWorkerBroRoot).
void installDeferredModules();
// The same for what documents and workers share (docs/service-worker-api.js):
// caches and navigator.locks, and in a document SharedWorker and
// navigator.serviceWorker. Runs after `navigator` is there.
void deferWebWorkerModules(bool worker);
// navigator.serviceWorker's module now: a service worker controls the realm.
void ensureServiceWorkerModule();
// Run the 3D group now: a SceneGraph made by getContext('scene') needs the
// prototypes js/scene*.js install.
void ensure3DModules();
void ensureTensorApi();
void ensureWebGLGlobals();
void ensureWebGPUGlobals();
void ensureMeshApi();
void ensureAudioApi();
void ensureNetApi();
void deferVisionWildlifeMember();
void deferEarLoadClapMember();

// Lazy core sibling JS installers (implemented in packs/core_*.cpp).
void installGameAiJsApi();
void installSearchJsApi();
void installTensorJsApi();
void installMeshJsApi();
void installThemesJsApi();
void installA11yJsApi();
void installAudioJsApi();

// A compartment's deferred groups, at its teardown.
void dropModuleGroups(uint64_t compartmentId);
// Whether `name` (a `bro.<ns>` member or a global) belongs to a group that
// has not run: markAvailableNamespaces skips it rather than run the group.
bool isDeferredName(const char* name);

}  // namespace bro::bronze_host
