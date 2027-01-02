#include "bronze_host/host_headless_internal.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_anchor_download.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_telemetry.h"
#include "bronze_host/host_gc.h"
#include "bronze_host/host_node_sweep.h"
#include "engine/engine.h"
#include "engine/capture_path.h"
#include "engine/scroll_layers.h"
#include "canvas/canvas_scene.h"
#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "render/vulkan_presenter.h"
#include "scene/scene_renderer.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "dom/text_node.h"
#include "dom/node.h"
#include "dom/document.h"
#include "dom/shadow_root.h"
#include "broimage/encode.h"
#include "util/log.h"
#include "util/time.h"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

// Byte offset in capturePixels() of the device pixel at the centre of CSS
// pixel (x, y) — the frame is device px, viewport × the render scale.
size_t framePixelOffset(const engine::Engine& engine, int x, int y) {
    const int fw = engine.framePixelWidth(), fh = engine.framePixelHeight();
    const double sx = static_cast<double>(fw) / std::max(1, engine.viewportWidth());
    const double sy = static_cast<double>(fh) / std::max(1, engine.viewportHeight());
    int dx = std::clamp(static_cast<int>((x + 0.5) * sx), 0, fw - 1);
    int dy = std::clamp(static_cast<int>((y + 0.5) * sy), 0, fh - 1);
    return (static_cast<size_t>(dy) * fw + dx) * 4;
}

} // namespace

void installHeadlessFrame(engine::Engine& engine) {
    // getPixel(x, y)
    ev::registerGlobal("getPixel", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("getPixel(x, y) requires x and y");
            int x = satCast<int>(ev::toDouble(a[0]));
            int y = satCast<int>(ev::toDouble(a[1]));

            auto pixels = engine.capturePixels();
            int w = engine.contentWidth();
            int h = engine.contentHeight();

            ev::Persistent obj(ev::createObject());
            if (pixels.empty() || x < 0 || y < 0 || x >= w || y >= h) {
                obj.set(ev::setProperty(obj.get(), "r", ev::fromDouble(0)));
                obj.set(ev::setProperty(obj.get(), "g", ev::fromDouble(0)));
                obj.set(ev::setProperty(obj.get(), "b", ev::fromDouble(0)));
                obj.set(ev::setProperty(obj.get(), "a", ev::fromDouble(0)));
                return obj.get();
            }

            size_t offset = framePixelOffset(engine, x + engine.contentLeft(),
                                             y + engine.contentTop());
            if (offset + 3 >= pixels.size()) {
                obj.set(ev::setProperty(obj.get(), "r", ev::fromDouble(0)));
                obj.set(ev::setProperty(obj.get(), "g", ev::fromDouble(0)));
                obj.set(ev::setProperty(obj.get(), "b", ev::fromDouble(0)));
                obj.set(ev::setProperty(obj.get(), "a", ev::fromDouble(0)));
                return obj.get();
            }
            obj.set(ev::setProperty(obj.get(), "r", ev::fromDouble(pixels[offset])));
            obj.set(ev::setProperty(obj.get(), "g", ev::fromDouble(pixels[offset + 1])));
            obj.set(ev::setProperty(obj.get(), "b", ev::fromDouble(pixels[offset + 2])));
            obj.set(ev::setProperty(obj.get(), "a", ev::fromDouble(pixels[offset + 3])));
            return obj.get();
        }, 2, "getPixel"));

    // getPixels(x, y, w, h) -> { width, height, data: Uint8ClampedArray }
    //
    // A block of getPixel() probes from ONE composite. getPixel renders and
    // reads back the whole frame per call, which is what a single probe
    // wants and what a scan does not: a test sampling a band of a few
    // thousand pixels paid a few thousand full-window composites (24 s on an
    // M2, minutes on a CI VM's software device). Same space and sampling as
    // getPixel: document CSS px, each texel the device pixel at its centre,
    // and texels outside the document read as zeroes.
    ev::registerGlobal("getPixels", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 4)
                return ev::throwTypeError("getPixels(x, y, w, h) requires x, y, w and h");
            const int x0 = satCast<int>(ev::toDouble(a[0]));
            const int y0 = satCast<int>(ev::toDouble(a[1]));
            const int w = satCast<int>(ev::toDouble(a[2]));
            const int h = satCast<int>(ev::toDouble(a[3]));
            if (w <= 0 || h <= 0 || w > 16384 || h > 16384)
                return ev::throwRangeError("getPixels: w and h must be in 1..16384");

            auto pixels = engine.capturePixels();
            const int cw = engine.contentWidth(), ch = engine.contentHeight();
            std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4, 0);
            if (!pixels.empty()) {
                for (int j = 0; j < h; ++j) {
                    const int y = y0 + j;
                    if (y < 0 || y >= ch) continue;
                    for (int i = 0; i < w; ++i) {
                        const int x = x0 + i;
                        if (x < 0 || x >= cw) continue;
                        const size_t src = framePixelOffset(engine, x + engine.contentLeft(),
                                                            y + engine.contentTop());
                        if (src + 3 < pixels.size()) {
                            std::memcpy(&out[(static_cast<size_t>(j) * w + i) * 4],
                                        &pixels[src], 4);
                        }
                    }
                }
            }

            ObjectBuilder res;
            res.set("width", ev::fromDouble(w));
            res.set("height", ev::fromDouble(h));
            Value data = ev::createTypedArray(ev::elements::Uint8Clamped,
                                              static_cast<uint32_t>(out.size()));
            ev::fillTypedArray(data, std::span<const uint8_t>(out.data(), out.size()));
            res.set("data", data);
            return res.get();
        }, 4, "getPixels"));

    // frameImage() -> ImageData
    //
    // The whole composited frame, in device px (RGBA8): what screenshot()
    // writes, for a test that compares frames rather than files. Headless
    // only (it records and rasterizes the frame on the calling thread).
    ev::registerGlobal("frameImage", ev::makeFunction(
        [&engine](Value, std::span<const Value>) -> Value {
            auto pixels = engine.capturePixels();
            if (pixels.empty()) return ev::null();
            return makeImageDataValue(engine.framePixelWidth(), engine.framePixelHeight(), pixels.data());
        }, 0, "frameImage"));

    // presentedImage() -> ImageData | null
    //
    // The frame the windowed frame loop (runFrames) last presented, in
    // device px (RGBA8): what a window would show, compositor-only frames
    // included, where frameImage() records and rasters a frame of its own.
    ev::registerGlobal("presentedImage", ev::makeFunction(
        [&engine](Value, std::span<const Value>) -> Value {
            auto pixels = engine.headlessPresentedPixels();
            if (pixels.empty()) return ev::null();
            return makeImageDataValue(engine.framePixelWidth(), engine.framePixelHeight(), pixels.data());
        }, 0, "presentedImage"));

    // setPaintCache(on) -> the previous setting
    //
    // The paint span cache (layout/paint_cache.h) on or off for every pass
    // from here on: the A/B a pixel test compares a cached frame against a
    // full re-record with. Off records everything and
    // leaves the cache as it was.
    ev::registerGlobal("setPaintCache", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            const bool was = layout::DrawTraversal::paintCacheEnabled();
            if (!a.empty()) layout::DrawTraversal::setPaintCacheEnabled(ev::toBool(a[0]));
            return ev::fromBool(was);
        }, 1, "setPaintCache"));

    // setScrollLayerVerify(on) -> the previous setting
    //
    // After each partial raster of the page in the frame loop, the same
    // recording rastered whole beside it and compared pixel for pixel; the
    // pixels that differ count in perf.stats().paint.pagePartialMismatch.
    ev::registerGlobal("setScrollLayerVerify", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            const bool was = engine::ScrollLayerSet::verifyPartial();
            if (!a.empty()) engine::ScrollLayerSet::setVerifyPartial(ev::toBool(a[0]));
            return ev::fromBool(was);
        }, 1, "setScrollLayerVerify"));

    // getFramePixel(x, y)
    ev::registerGlobal("getFramePixel", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("getFramePixel(x, y) requires x and y");
            int x = satCast<int>(ev::toDouble(a[0]));
            int y = satCast<int>(ev::toDouble(a[1]));

            auto pixels = engine.capturePixels();
            int w = engine.viewportWidth();
            int h = engine.viewportHeight();

            ev::Persistent obj(ev::createObject());
            if (pixels.empty() || x < 0 || y < 0 || x >= w || y >= h) {
                obj.set(ev::setProperty(obj.get(), "r", ev::fromDouble(0)));
                obj.set(ev::setProperty(obj.get(), "g", ev::fromDouble(0)));
                obj.set(ev::setProperty(obj.get(), "b", ev::fromDouble(0)));
                obj.set(ev::setProperty(obj.get(), "a", ev::fromDouble(0)));
                return obj.get();
            }

            size_t offset = framePixelOffset(engine, x, y);
            obj.set(ev::setProperty(obj.get(), "r", ev::fromDouble(pixels[offset])));
            obj.set(ev::setProperty(obj.get(), "g", ev::fromDouble(pixels[offset + 1])));
            obj.set(ev::setProperty(obj.get(), "b", ev::fromDouble(pixels[offset + 2])));
            obj.set(ev::setProperty(obj.get(), "a", ev::fromDouble(pixels[offset + 3])));
            return obj.get();
        }, 2, "getFramePixel"));

    // presentedFrame([windowHandle]) -> ImageData | null
    //
    // What a windowed bro last put on screen: the main window's swapchain
    // image, or a bro.window.open() window's. Device px, RGBA8. Only under
    // BRO_CAPTURE_PRESENTS=1, where every present is also read back — the
    // windowed self-tests (tests/windowed) check the real presentation path
    // with it; null anywhere else (headless has no swapchain).
    ev::registerGlobal("presentedFrame", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            uint64_t hostId = 0;
            if (!a.empty() && ev::isObject(a[0])) {
                const Value id = ev::getProperty(a[0], "id");
                if (ev::isNumber(id)) hostId = static_cast<uint64_t>(ev::toDouble(id));
            }
            int w = 0, h = 0;
            auto pixels = engine.presentedPixels(hostId, w, h);
            if (pixels.empty()) return ev::null();
            return makeImageDataValue(w, h, pixels.data());
        }, 1, "presentedFrame"));

    // screenshot(path [, selector]) / screenshot(path, x, y, w, h)
    //
    // The rect form crops to a block of document CSS px, the space getPixels
    // reads (and the selector form's getBoundingClientRect box).
    ev::registerGlobal("screenshot", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.empty()) return ev::throwTypeError("screenshot() requires a path argument");
            std::string path = ev::toUtf8(a[0]);
            requireHarnessPathAccess(engine, path, true);  // the harness's, not the app's (host_access.h)
            bool ok = false;
            if (a.size() >= 2 && ev::isNumber(a[1])) {
                if (a.size() < 5 || !ev::isNumber(a[2]) || !ev::isNumber(a[3]) || !ev::isNumber(a[4]))
                    return ev::throwTypeError("screenshot(path, x, y, w, h) requires numeric x, y, w and h");
                const int x = satCast<int>(ev::toDouble(a[1]));
                const int y = satCast<int>(ev::toDouble(a[2]));
                const int w = satCast<int>(ev::toDouble(a[3]));
                const int h = satCast<int>(ev::toDouble(a[4]));
                if (w <= 0 || h <= 0) return ev::throwRangeError("screenshot: w and h must be positive");
                ok = engine.screenshot(path, x + engine.contentLeft(), y + engine.contentTop(), w, h);
            } else if (a.size() >= 2 && ev::isString(a[1])) {
                std::string selector = ev::toUtf8(a[1]);
                auto* el = engine.querySelector(selector);
                if (!el) {
                    return ev::throwTypeError(std::string("screenshot: element not found: ") + selector);
                }
                bro::dom::AbsoluteRect r = bro::dom::absoluteBorderBox(el);
                float ax = r.x + static_cast<float>(engine.contentLeft());
                float ay = r.y + static_cast<float>(engine.contentTop());
                int w = static_cast<int>(r.width);
                int h = static_cast<int>(r.height);
                ok = engine.screenshot(path, static_cast<int>(ax), static_cast<int>(ay), w, h);
            } else {
                ok = engine.screenshot(path);
            }
            if (!ok) {
                return ev::throwError(std::string("screenshot: could not write ") + path);
            }
            // (Said once: a picture without its shadows looks like a scene that casts none.)
            static bool said = false;
            if (!said)
                for (const std::string& r : engine.scenePendingWork()) {
                    if (r.rfind("exposure:", 0) == 0) continue;
                    LOG_WARN("screenshot: %s shows a 3D scene still at work (%s): perf.settle() first draws it finished", path.c_str(), r.c_str());
                    said = true;
                    break;
                }
            return ev::fromBool(true);
        }, 1, "screenshot"));

    // screenshotCanvas(path, selector)
    ev::registerGlobal("screenshotCanvas", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("screenshotCanvas(path, selector) requires both arguments");
            std::string path = ev::toUtf8(a[0]);
            std::string selector = ev::toUtf8(a[1]);
            requireHarnessPathAccess(engine, path, true);  // the harness's, not the app's (host_access.h)
            auto* el = engine.querySelector(selector);
            if (!el) {
                return ev::throwTypeError(std::string("screenshotCanvas: element not found: ") + selector);
            }
            if (el->sceneGraph() || el->webglContext() || el->webgpuContext()) {
                return ev::throwTypeError(
                    std::string("screenshotCanvas: element has an active 3D scene, WebGL or WebGPU context, not a plain 2D canvas: ") +
                    selector + " — use screenshot(path, selector) instead");
            }
            auto* cs = static_cast<canvas::CanvasScene*>(el->canvasScene());
            if (!cs) {
                return ev::throwTypeError(std::string("screenshotCanvas: element has no 2D canvas: ") + selector);
            }
            engine.flush();
            cs->flush();
            // The canvas's bitmap: its surface, or the ImageBitmap it adopted.
            if (!cs->displayImage()) return ev::throwError("screenshotCanvas: no surface");
            int w = cs->width();
            int h = cs->height();
            if (w <= 0 || h <= 0) return ev::throwError("screenshotCanvas: zero-size canvas");
            auto pixels = cs->getImageData(0, 0, w, h);
            if (pixels.empty()) return ev::throwError("screenshotCanvas: read failed");

            const bool ok = bro::writeCapture(path, pixels.data(), w, h);
            if (!ok) {
                return ev::throwError(std::string("screenshotCanvas: could not write ") + path);
            }
            return ev::fromBool(true);
        }, 2, "screenshotCanvas"));

    // writeFile(path, data)
    ev::registerGlobal("writeFile", ev::makeFunction(
        [&engine](Value, std::span<const Value> a) -> Value {
            if (a.size() < 2) return ev::throwTypeError("writeFile(path, data) requires both arguments");
            std::string path = ev::toUtf8(a[0]);
            requireHarnessPathAccess(engine, path, true);  // the harness's, not the app's (host_access.h)
            Value data = a[1];

            const uint8_t* bytes = nullptr;
            size_t len = 0;
            std::string text;
            if (auto info = ev::typedArrayInfo(data)) {
                bytes = info.data;
                len = info.byteLength;
            } else if (auto buf = ev::arrayBufferInfo(data)) {
                bytes = buf.data;
                len = buf.byteLength;
            } else if (ev::isObject(data)) {
                return ev::throwTypeError("writeFile: data must be a string, ArrayBuffer, or TypedArray");
            } else {
                text = ev::toUtf8(data);
                bytes = reinterpret_cast<const uint8_t*>(text.data());
                len = text.size();
            }

            std::error_code ec;
            std::filesystem::path p(path);
            if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);

            std::ofstream out(p, std::ios::binary | std::ios::trunc);
            if (!out) {
                return ev::throwError(std::string("writeFile: could not open ") + path);
            }
            if (len) {
                out.write(reinterpret_cast<const char*>(bytes), static_cast<std::streamsize>(len));
            }
            out.close();
            if (!out) {
                return ev::throwError(std::string("writeFile: could not write ") + path);
            }
            return ev::fromDouble(static_cast<double>(len));
        }, 2, "writeFile"));

    // lastDownload()
    ev::registerGlobal("lastDownload", ev::makeFunction(
        [](Value, std::span<const Value>) -> Value {
            const std::string& p = lastDownloadPath();
            return p.empty() ? ev::null() : ev::fromUtf8(p);
        }, 0, "lastDownload"));

    installHeadlessInspect(engine);

    // perf object
    ev::Persistent perf(ev::createObject());
    // The function is made (and rooted) in its own statement: in
    // setProperty(perf.get(), k, makeFunction(...)) the receiver may be read
    // before the allocation moves it.
    auto setPerfFn = [&perf](const char* name, uint32_t arity, ev::NativeFn fn) {
        ev::Persistent f(ev::makeFunction(std::move(fn), arity, name));
        perf.set(ev::setProperty(perf.get(), name, f.get()));
    };
    setPerfFn("now", 0,
        [](Value, std::span<const Value>) -> Value {
            auto now = std::chrono::steady_clock::now().time_since_epoch();
            double ms = std::chrono::duration<double, std::milli>(now).count();
            return ev::fromDouble(ms);
        });
    // The main thread's own CPU time: a measurement of the engine's work
    // that load on the machine (other processes holding the cores) does not
    // inflate the way it inflates wall time.
    setPerfFn("threadCpuMs", 0,
        [](Value, std::span<const Value>) -> Value {
            return ev::fromDouble(util::threadCpuTimeMs());
        });
    setPerfFn("reset", 0,
        [&engine](Value, std::span<const Value>) -> Value {
            if (engine.document()) engine.document()->resetPerf();
            return ev::undefined();
        });
    setPerfFn("stats", 0,
        [&engine](Value, std::span<const Value>) -> Value {
            if (!engine.document()) return ev::createObject();
            const auto& p = engine.document()->perf();
            ev::Persistent o(ev::createObject());
            auto num = [&](const char* k, double v) {
                o.set(ev::setProperty(o.get(), k, ev::fromDouble(v)));
            };
            num("styleMs", p.styleMs);
            num("cascadeMs", p.cascadeMs);
            num("styleDiffMs", p.styleDiffMs);
            num("styleManagersMs", p.styleManagersMs);
            num("genContentMs", p.genContentMs);
            num("pseudoResolves", static_cast<double>(p.pseudoResolves));
            num("buildMs", p.buildMs);
            num("invalidateMs", p.invalidateMs);
            num("layoutMs", p.layoutMs);
            num("layoutTreeMs", p.layoutTreeMs);
            num("layoutAbsMs", p.layoutAbsMs);
            num("layoutHitMs", p.layoutHitMs);
            num("syncMs", p.syncMs);
            num("totalMs", p.totalMs());
            num("passes", static_cast<double>(p.passes));
            num("treeRebuilds", static_cast<double>(p.treeRebuilds));
            num("layoutSubtreesKept", static_cast<double>(p.layoutSubtreesKept));
            num("elementsStyled", static_cast<double>(p.elementsStyled));
            num("stylesKept", static_cast<double>(p.stylesKept));
            num("stylesShared", static_cast<double>(p.stylesShared));
            num("stylesResolved", static_cast<double>(p.stylesResolved));
            num("nodesLaidOut", static_cast<double>(p.nodesLaidOut));
            num("nodeVisits", static_cast<double>(p.nodeVisits));
            num("nodeRevisitsSkipped", static_cast<double>(p.nodeRevisitsSkipped));
            num("nodesReused", static_cast<double>(p.nodesReused));
            num("flowSteps", static_cast<double>(p.flowSteps));
            num("flowBounds", static_cast<double>(p.flowBounds));
            num("boxesSynced", static_cast<double>(p.boxesSynced));
            num("measureCalls", static_cast<double>(p.measureCalls));
            num("styleLookups", static_cast<double>(p.styleLookups));
            num("reuseFailDirty", static_cast<double>(p.reuseFailDirty));
            num("reuseFailAvailW", static_cast<double>(p.reuseFailAvailW));
            num("reuseFailAvailH", static_cast<double>(p.reuseFailAvailH));
            num("reuseFailOverride", static_cast<double>(p.reuseFailOverride));
            {
                scene::CullStats s = engine.sceneCullStats();
                ev::Persistent sc(ev::createObject());
                auto snum = [&](const char* k, int v) {
                    sc.set(ev::setProperty(sc.get(), k, ev::fromDouble(v)));
                };
                snum("meshDrawn", s.meshDrawn);
                snum("meshCulled", s.meshCulled);
                snum("instancedDrawn", s.instancedDrawn);
                snum("instancedCulled", s.instancedCulled);
                snum("splatDrawn", s.splatDrawn);
                snum("splatCulled", s.splatCulled);
                snum("particlesDrawn", s.particlesDrawn);
                snum("particlesCulled", s.particlesCulled);
                snum("billboardsDrawn", s.billboardsDrawn);
                snum("billboardsCulled", s.billboardsCulled);
                snum("shadowDrawn", s.shadowDrawn);
                snum("shadowCulled", s.shadowCulled);
                snum("shadowPagesNeeded", s.shadowPagesNeeded);
                snum("shadowPagesResident", s.shadowPagesResident);
                snum("shadowPagesDrawn", s.shadowPagesDrawn);
                snum("shadowPagesWanted", s.shadowPagesWanted);
                snum("shadowPagesEvicted", s.shadowPagesEvicted);
                snum("shadowPagesBuilding", s.shadowPagesBuilding);
                snum("shadowViews", s.shadowViews);
                snum("worldBudgetMs", s.worldBudgetMs);
                snum("worldSpentMs", s.worldSpentMs);
                snum("worldJobs", s.worldJobs);
                snum("worldQueued", s.worldQueued);
                snum("worldWorstError", s.worldWorstError);
                o.set(ev::setProperty(o.get(), "scene", sc.get()));
            }
            {
                auto tel = getHostTelemetry();
                ev::Persistent bz(ev::createObject());
                auto bnum = [&](const char* k, double v) {
                    bz.set(ev::setProperty(bz.get(), k, ev::fromDouble(v)));
                };
                bnum("heapUsedBytes", static_cast<double>(tel.heapUsedBytes));
                bnum("heapCommittedBytes", static_cast<double>(tel.heapCommittedBytes));
                bnum("gcCollections", static_cast<double>(tel.gcCollections));
                bnum("gcPauseNs", static_cast<double>(tel.gcPauseNs));
                bnum("gcFullCollections", static_cast<double>(tel.gcFullCollections));
                const HostGcCycleStats cycles = hostGcCycleStats();
                bnum("gcCycles", static_cast<double>(cycles.finished));
                bnum("gcCycleFrames", static_cast<double>(cycles.lastFrames));
                bnum("gcCycleOpen", cycles.open ? 1.0 : 0.0);
                bnum("shapeTransitions", static_cast<double>(tel.shapeTransitions));
                const std::vector<CompartmentDiagnostics> comps = compartmentDiagnostics();
                uint64_t totalOverruns = 0;
                for (const auto& d : comps) totalOverruns += d.overruns;
                bnum("compartmentOverruns", static_cast<double>(totalOverruns));
                o.set(ev::setProperty(o.get(), "bronze", bz.get()));
                ev::Persistent arr(hostArrayOf(comps.size(), [&comps](size_t i) -> Value {
                    const auto& d = comps[i];
                    ObjectBuilder cobj;
                    cobj.set("id", ev::fromDouble(static_cast<double>(d.id)));
                    cobj.set("kind", ev::fromUtf8(compartmentKindName(d.kind)));
                    cobj.set("name", ev::fromUtf8(d.name));
                    cobj.set("responding", ev::fromBool(d.responding));
                    cobj.set("overruns", ev::fromDouble(static_cast<double>(d.overruns)));
                    cobj.set("longestOverrunMs", ev::fromDouble(d.longestOverrunMs));
                    cobj.set("longestOverrunSite", ev::fromUtf8(d.longestOverrunSite));
                    return cobj.get();
                }));
                o.set(ev::setProperty(o.get(), "compartments", arr.get()));
            }
            {
                const NodeRegistryStats rs = hostNodeRegistryStats();
                const DomSweepStats ss = hostDomSweepStats();
                ev::Persistent dm(ev::createObject());
                auto dnum = [&](const char* k, double v) {
                    dm.set(ev::setProperty(dm.get(), k, ev::fromDouble(v)));
                };
                dnum("nodes", static_cast<double>(ss.nodes));
                dnum("entries", static_cast<double>(rs.entries));
                dnum("live", static_cast<double>(rs.live));
                dnum("wrapped", static_cast<double>(rs.wrapped));
                dnum("passes", static_cast<double>(ss.passes));
                dnum("collections", static_cast<double>(ss.collections));
                dnum("treesFreed", static_cast<double>(ss.treesFreed));
                dnum("groupsDied", static_cast<double>(ss.groupsDied));
                dnum("groupsSurvived", static_cast<double>(ss.groupsSurvived));
                dnum("groupsPromoted", static_cast<double>(ss.groupsPromoted));
                dnum("lastPassMs", ss.lastPassMs);
                dnum("maxPassMs", ss.maxPassMs);
                dnum("lastCollectMs", ss.lastCollectMs);
                dnum("demotedTrees", static_cast<double>(ss.demotedTrees));
                dnum("groups", static_cast<double>(ss.groups));
                dnum("queued", static_cast<double>(ss.queued));
                o.set(ev::setProperty(o.get(), "dom", dm.get()));
                num("processBytes", static_cast<double>(ss.processBytes));
            }
            {
                // The paint span cache (layout/paint_cache.h): spans reused
                // and recorded since startup, and why each was recorded.
                const layout::PaintCacheStats pc = engine.paintCacheStats();
                ev::Persistent pt(ev::createObject());
                ev::Persistent why(ev::createObject());
                pt.set(ev::setProperty(pt.get(), "enabled",
                                       ev::fromBool(layout::DrawTraversal::paintCacheEnabled())));
                pt.set(ev::setProperty(pt.get(), "reused", ev::fromDouble(static_cast<double>(pc.reused))));
                pt.set(ev::setProperty(pt.get(), "reusedScrolled",
                                       ev::fromDouble(static_cast<double>(pc.reusedScrolled))));
                // The windowed frame loop's base records (record + diff, main
                // thread) and raster passes, since startup.
                pt.set(ev::setProperty(pt.get(), "records",
                                       ev::fromDouble(static_cast<double>(engine.frameStats().baseRecords))));
                pt.set(ev::setProperty(pt.get(), "recordMs", ev::fromDouble(engine.frameStats().baseRecordMs)));
                pt.set(ev::setProperty(pt.get(), "rasterPasses",
                                       ev::fromDouble(static_cast<double>(engine.rasterPassCount()))));
                pt.set(ev::setProperty(pt.get(), "rasterMs", ev::fromDouble(engine.rasterPassMsTotal())));
                // Pixels the page's partial raster drew otherwise than a whole
                // one, under setScrollLayerVerify (Engine::replayAppLayers).
                pt.set(ev::setProperty(pt.get(), "pagePartialMismatch",
                                       ev::fromDouble(static_cast<double>(engine.pagePartialMismatch()))));
                pt.set(ev::setProperty(pt.get(), "pagePartialRasters",
                                       ev::fromDouble(static_cast<double>(engine.pagePartialRasters()))));
                pt.set(ev::setProperty(pt.get(), "placedLayers",
                                       ev::fromDouble(static_cast<double>(engine.placedLayers()))));
                pt.set(ev::setProperty(pt.get(), "placedRasters",
                                       ev::fromDouble(static_cast<double>(engine.placedRasters()))));
                pt.set(ev::setProperty(pt.get(), "pageWholeHistory",
                                       ev::fromDouble(static_cast<double>(engine.pageWholeHistory()))));
                pt.set(ev::setProperty(pt.get(), "pageWholeArea",
                                       ev::fromDouble(static_cast<double>(engine.pageWholeArea()))));
                pt.set(ev::setProperty(pt.get(), "recorded", ev::fromDouble(static_cast<double>(pc.recorded))));
                for (size_t i = 0; i < static_cast<size_t>(layout::SpanMiss::Count); ++i)
                    why.set(ev::setProperty(why.get(), layout::spanMissName(static_cast<layout::SpanMiss>(i)),
                                            ev::fromDouble(static_cast<double>(pc.misses[i]))));
                pt.set(ev::setProperty(pt.get(), "misses", why.get()));
                // Scroll layers: scrollers composited as layers, and why the
                // others were painted in place, pass by pass.
                const auto sl = engine.scrollLayerStats();
                ev::Persistent slo(ev::createObject());
                ev::Persistent veto(ev::createObject());
                slo.set(ev::setProperty(slo.get(), "layers", ev::fromDouble(static_cast<double>(sl.layers))));
                // Of those, whose recording stood; and their surfaces rastered.
                slo.set(ev::setProperty(slo.get(), "reused", ev::fromDouble(static_cast<double>(sl.reused))));
                // Runs of their positioned descendants (pieces), and of those whose recording stood.
                slo.set(ev::setProperty(slo.get(), "pieces", ev::fromDouble(static_cast<double>(sl.pieces))));
                slo.set(ev::setProperty(slo.get(), "piecesReused",
                                        ev::fromDouble(static_cast<double>(sl.piecesReused))));
                slo.set(ev::setProperty(slo.get(), "rasters",
                                        ev::fromDouble(static_cast<double>(engine.scrollLayerRasters()))));
                for (size_t i = 1; i < static_cast<size_t>(layout::ScrollLayerVeto::Count); ++i)
                    veto.set(ev::setProperty(veto.get(),
                                             layout::scrollLayerVetoName(static_cast<layout::ScrollLayerVeto>(i)),
                                             ev::fromDouble(static_cast<double>(sl.vetoes[i]))));
                slo.set(ev::setProperty(slo.get(), "vetoes", veto.get()));
                pt.set(ev::setProperty(pt.get(), "scrollLayers", slo.get()));
                o.set(ev::setProperty(o.get(), "paint", pt.get()));
            }
            return o.get();
        });
    setPerfFn("gpuFrameMs", 0,
        [&engine](Value, std::span<const Value> a) -> Value {
            // ({ wait: false }): the oldest finished render not read yet,
            // without waiting for the newest.
            bool wait = true;
            if (!a.empty() && ev::isObject(a[0])) {
                const Value w = ev::getProperty(a[0], "wait");
                if (!ev::isUndefined(w)) wait = ev::toBool(w);
            }
            return ev::fromDouble(engine.gpuFrameMs(wait));
        });
    setPerfFn("presentMs", 0,
        [&engine](Value, std::span<const Value>) -> Value {
            // The newest finished present's GPU ms: { total, picture }, -1
            // each before one has finished (render/vulkan_presenter_timing.cpp).
            render::VulkanPresenter* p = engine.vulkanPresenter();
            const auto t = p ? p->presentTiming() : render::VulkanPresenter::PresentTiming{};
            ObjectBuilder o;
            o.set("total", t.totalMs);
            o.set("picture", t.pictureMs);
            return o.get();
        });
    setPerfFn("cpuPasses", 0,
        [&engine](Value, std::span<const Value>) -> Value {
            // The mean CPU ms of the frames since the last call: { frame:
            // {phase: ms}, scene: {step: ms} }, the steps of a scene render.
            std::vector<std::pair<std::string, double>> frame, scene;
            engine.cpuPasses(frame, scene);
            ev::Persistent o(ev::createObject());
            for (const auto& [key, list] : {std::pair{"frame", &frame}, std::pair{"scene", &scene}}) {
                ev::Persistent p(ev::createObject());
                for (const auto& [name, ms] : *list) p.set(ev::setProperty(p.get(), name.c_str(), ev::fromDouble(ms)));
                o.set(ev::setProperty(o.get(), key, p.get()));
            }
            return o.get();
        });
    setPerfFn("gpuPasses", 0,
        [&engine](Value, std::span<const Value>) -> Value {
            // The last timed scene render's GPU ms pass by pass, {name: ms},
            // its async compute stream's under `compute`. The first call
            // turns the stamps on: {} until a render after it is read.
            std::vector<std::pair<std::string, double>> passes, compute;
            bool computed = false;
            ev::Persistent o(ev::createObject());
            if (!engine.gpuPasses(passes, compute, computed)) return o.get();
            for (const auto& [name, ms] : passes)
                o.set(ev::setProperty(o.get(), name.c_str(), ev::fromDouble(ms)));
            if (computed) {
                ev::Persistent c(ev::createObject());
                for (const auto& [name, ms] : compute)
                    c.set(ev::setProperty(c.get(), name.c_str(), ev::fromDouble(ms)));
                o.set(ev::setProperty(o.get(), "compute", c.get()));
            }
            return o.get();
        });
    setPerfFn("kernelTimes", 0,
        [&engine](Value, std::span<const Value>) -> Value {
            // The GPU ms of the compute dispatches finished since the last
            // call, {kernel: {ms, dispatches}}. The first call turns the
            // stamps on: {} until dispatches after it finish.
            ev::Persistent o(ev::createObject());
            render::VulkanContext* ctx = engine.vulkanContext();
            if (!ctx) return o.get();
            render::VulkanCompute& compute = ctx->compute();
            if (!compute.timing()) {
                compute.setTiming(true);
                return o.get();
            }
            // (A kernel run in the background stream, a tile cache's
            // production, is listed apart, as "<kernel> (background)".)
            for (const render::ComputeTime& t : compute.takeTimes()) {
                ev::Persistent k(ev::createObject());
                k.set(ev::setProperty(k.get(), "ms", ev::fromDouble(t.ms)));
                k.set(ev::setProperty(k.get(), "dispatches", ev::fromDouble(t.dispatches)));
                if (t.background) k.set(ev::setProperty(k.get(), "background", ev::fromBool(true)));
                const std::string name = t.background ? t.label + " (background)" : t.label;
                o.set(ev::setProperty(o.get(), name.c_str(), k.get()));
            }
            return o.get();
        });
    installHeadlessScenePerf(engine, setPerfFn);
    ev::registerGlobal("perf", perf.get());
}

} // namespace bro::bronze_host
