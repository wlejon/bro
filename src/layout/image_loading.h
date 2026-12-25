#pragma once

// An <img>'s load, off the page thread (render/image_store.h has the store).
//
// What it shows is chosen from its src, its srcset and sizes, and the
// <picture> it is in (layout/image_candidates.h). A change to any of those is
// noted (dom/image_choice.h) and acted on once, at the next microtask
// checkpoint, or by the layout pass or the read that comes first. The choice
// made, it resolves the URL (no I/O beyond a stat), takes the store's request
// for those bytes, and returns:
//   * a request already decoded (another element, the painter, or an earlier
//     load of the same file asked for it) makes the image available at once:
//     natural size, `complete`, and `load` queued as a task, as a browser's
//     list of available images does;
//   * a request still decoding leaves the image incomplete, its natural size
//     taken from the file's header where that is cheap (a file, inline bytes)
//     so layout gives the box its size before the pixels land; the pump below
//     settles it when the decoder is done;
//   * nothing to read (a missing file, a revoked blob:) is a broken image at
//     the next pump: zero size, `complete`, and `error` queued;
//   * a loading=lazy image that is not decoded already waits until it is
//     laid out near the viewport (checkImages).
// The painter draws nothing for an image still decoding and repaints when it
// lands (pumpImageLoads marks the documents' paint stale).
//
// Main thread only, all of it; the decoding is the store's.

#include <functional>
#include <string>

namespace bro::dom { class Document; class Element; }

namespace bro::layout {

// Runs `body` as `doc`'s own code would run, so that what an <img> names is
// asked of its document's grants (an appview's, not the page's) whoever
// begins the load: a checkpoint, a frame, a layout. False, and `body` not run,
// when the document's app was stopped: the image is broken. Null: as it is.
using ImageLoadScope = bool (*)(dom::Document* doc, const std::function<void()>& body);
void setImageLoadScope(ImageLoadScope scope);

// Choose what the <img> `el` shows and load it, if it is not that already or
// a change was noted.
void updateImageElement(dom::Element* el);

// A change was noted: `el` is updated by runImageUpdates. True for the first
// since the last run, which the caller is to arrange for.
bool queueImageUpdate(dom::Element* el);
void runImageUpdates();

// Once a frame: the lazy images that have come near the viewport are loaded,
// and those whose choice depends on the viewport or the screen's density
// chosen again if it changed. `flushLayout` lays a document out.
void checkImages(const std::function<void(dom::Document*)>& flushLayout);

// In the document, with nothing around it that is display:none, by the styles
// of the last layout.
bool isRenderedImage(const dom::Element* el);

// Settle every load whose decode finished: natural size, `complete`, the
// load / error event (a task), settle callbacks, and a repaint of every
// document (a background or border-image may have been waiting too). Cheap
// when nothing settled. Once a frame, and from headless flush(). True when
// anything settled since the last pump.
bool pumpImageLoads();

// A settle the next pump has to deliver: the main loop must not idle on it.
bool imageSettlesPending();

// Wait (at most `timeoutMs`) for the decodes in flight, then pump.
void settleImageLoads(double timeoutMs = 10000.0);

// Decodes queued or running, plus what the next checkpoint or pump will
// deliver: the settle state's `images` (perf.pendingWork).
size_t imageLoadsPending();

// `el` has a load in flight: its load / error event is still due, so its
// listeners must stay reachable (the detached-tree sweep asks).
bool imageLoadInFlight(const dom::Element* el);

// Run `cb(ok)` when `el`'s current load settles — on the pump that settles it
// (after its load / error event is queued), or now when it has no load in
// flight. A load superseded by another settles its waiters with false. One
// that was waiting for the viewport begins.
void whenImageSettled(dom::Element* el, std::function<void(bool ok)> cb);

// A frame's paint draws what is decoded and leaves the gap for the rest,
// repainting when it lands, in a window and in headless alike. A paint whose
// pixels are read back (a headless capture) waits for the decodes it needs
// instead, while a PaintWaitsHold is open (main thread; the paint it covers
// runs there).
struct PaintWaitsHold {
    PaintWaitsHold();
    ~PaintWaitsHold();
    PaintWaitsHold(const PaintWaitsHold&) = delete;
    PaintWaitsHold& operator=(const PaintWaitsHold&) = delete;
};
bool paintWaitsForImages();

}  // namespace bro::layout
