#pragma once

#include "bronze_host/host_canvas2d_settings.h"
#include "bronze_host/host_document.h"
#include "gfx/gpu.h"
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace bro::engine { class Engine; }
namespace bro::dom { class Element; class Node; }
namespace bro::render { struct DecodedImage; }

namespace bro::bronze_host {

// ---------------------------------------------------------------------------
// ImageBitmap & ImageData
// ---------------------------------------------------------------------------

// An ImageBitmap is immutable, so its pixels are a shared, read-only buffer:
// a clone (structured clone, createImageBitmap(bitmap) uncropped) shares it,
// a transfer moves the reference, and nothing on the page thread copies it.
// In the page realm a big bitmap also starts its texture upload the moment it
// exists (gfx::Gpu::preload), so the frame that first draws it finds
// the texture made.
struct HostImageBitmap {
    std::shared_ptr<const render::DecodedImage> pixels;  // straight-alpha RGBA8, width*height*4
    gfx::PreloadRef upload;      // page realm, big bitmaps only
    int width = 0;
    int height = 0;
    bool closed = false;
    bool straight = false;       // made with premultiplyAlpha: 'none', which a WebGL texture shows
    // What this bitmap told the collector it holds (ev::adjustExternalMemory):
    // its pixels, and its texture when it has one. Taken back on detach and
    // in the destructor.
    int64_t externalBytes = 0;

    ~HostImageBitmap();
    const uint8_t* rgba() const;  // null when closed / empty
    // The pixels to draw (no copy); null likewise. `deep`: HostImage::picture's.
    gfx::ImageRef image(bool deep = false) const;
    // close(), a transfer, transferFromImageBitmap: detached, and everything
    // it held let go now rather than when the wrapper is collected.
    void detach();
};

const HostImageBitmap* hostImageBitmapOf(Value v);
HostImageBitmap* hostImageBitmapOfMut(Value v);
Value wrapHostImageBitmap(const uint8_t* rgba, int w, int h);
// Over `pixels` as they are: a transferred bitmap arriving, or a bitmap whose
// pixels were made for it. No copy. `upload`: the texture upload its sender
// started (startTransferUpload), adopted in the page realm.
Value wrapHostImageBitmap(std::shared_ptr<const render::DecodedImage> pixels,
                          gfx::PreloadRef upload = nullptr, bool straight = false);
// A bitmap about to be transferred out of a worker: a big one starts its
// texture upload now, so it overlaps the message's hop to the page. Its own
// upload when it has one; null on the page thread or for a small bitmap.
gfx::PreloadRef startTransferUpload(const HostImageBitmap& bmp);
void installImageBitmapGlobals();
// structuredClone copies an ImageBitmap (sharing its pixels) and an ImageData.
// Once per realm, after both classes and brokit's structuredClone.
void registerImageClones();

// ImageData helpers. `space` is the one the pixels are in already.
Value makeImageDataValue(int width, int height, Value dataArr, CanvasColorSpace space = CanvasColorSpace::Srgb);
Value makeImageDataValue(int width, int height, const uint8_t* pixels, CanvasColorSpace space = CanvasColorSpace::Srgb);

// ---------------------------------------------------------------------------
// customElements
// ---------------------------------------------------------------------------

void installCustomElementsGlobals();
// (The rest of what a DOM call tells them is host_custom_elements.h.)
// Connect/disconnect walk the inserted subtree, shadow trees included: a
// registered element is upgraded when it comes into the document (parsed
// markup carries no constructor call) and every upgraded element in the
// subtree gets its lifecycle callback.
void onCustomElementConnected(dom::Element* el);
void onCustomElementDisconnected(dom::Element* el);
// moveBefore moved `el`: each upgraded element in it gets
// connectedMoveCallback, or without one the disconnected and connected pair.
void onCustomElementMoved(dom::Element* el);
// Upgrade the registered elements under `root` (root excluded) — the hook
// for HTML that arrives through a parser (innerHTML) rather than an insert.
// Elements already in the document also get connectedCallback.
void upgradeCustomElementsInSubtree(dom::Node* root);
void onCustomElementAttributeChanged(dom::Element* el, const std::string& name,
                                     const char* oldValue, const char* newValue);
// The HTMLElement constructor body. `newObject` is the receiver the
// `new` produced, which is what names the class when this is a direct
// `new MyElement()` rather than an upgrade.
Value constructCustomElementBase(Value newObject);
// Why `el` cannot have ElementInternals, or null: its class is defined and
// does not list "internals" in disabledFeatures.
const char* customElementRefusesInternals(dom::Element* el);
// Calls the lifecycle callback `name` of an upgraded custom element, when its
// class has one; what it throws is logged.
void callCustomElement(dom::Element* el, const char* name, std::span<const Value> args = {});
// Each compartment has its own registry; a closed frame's goes with it.
void clearCustomElementsForCompartment(uint64_t compartmentId);

// ---------------------------------------------------------------------------
// Worker
// ---------------------------------------------------------------------------

void installWorkerGlobals(engine::Engine& engine);
void drainWorkerMessages();
void terminateAllWorkers();

// ---------------------------------------------------------------------------
// Combined extensions installer
// ---------------------------------------------------------------------------

void installPlatformExtensions(engine::Engine& engine);

// ---------------------------------------------------------------------------
// sessionStorage
// ---------------------------------------------------------------------------
Value makeSessionStorageValue();

// ---------------------------------------------------------------------------
// window (dom_window.cpp)
// ---------------------------------------------------------------------------
void installWindowGlobal(engine::Engine* engine);
// Every window's addEventListener registrations (host_dom_events.cpp).
void clearWindowListeners();
// What document.open() takes off `doc` and its window: their listeners, and
// their on<type> handlers (host_event_handlers.cpp).
void eraseDocumentListeners(dom::Document* doc);
void eraseDocumentHandlers(dom::Document* doc);
// A compartment's window.name (0: every one).
void clearWindowName(uint64_t compartmentId = 0);

// ---------------------------------------------------------------------------
// Element cloning hook & document tracking
// ---------------------------------------------------------------------------
void fireElementCloned(dom::Document* doc, dom::Element* src, dom::Element* clone);
Value hostDocumentValue(dom::Document* doc);
// The app's document object, kept as registered (hostDocumentValue of the
// app's document while a sub-document's is the global).
void setAppDocumentValue(Value v);
void clearHostDocument(dom::Document* doc);
void clearHostTimersForDocument(dom::Document* doc);
void clearHostAnimationFramesForDocument(dom::Document* doc);
bool hasPendingAnimationFrames();
void resetWindowHostOpenState();
dom::Document* currentHostDocument();
void deliverHostMediaQueryChanges();

} // namespace bro::bronze_host
