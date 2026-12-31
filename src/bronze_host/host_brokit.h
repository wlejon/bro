#pragma once

// brokit (host_brokit.cpp): the Node half — require, fs, path, os,
// child_process, process — and the web half — fetch, URL, Blob, encoding,
// base64, AbortController, WebSocket, streams, crypto, indexedDB, TreeWalker,
// EventTarget, MessageChannel. What it skips, and why, is at its top.

#include "embed/embed.h"

#include <string>

namespace bro::engine {
class Engine;
}  // namespace bro::engine

namespace bro::bronze_host {

namespace ev = bronze::embed;
using Value = bronze::Value;

void installBrokitGlobals(engine::Engine& engine);
void dropBrokitPumpsForCompartment(uint64_t compartmentId);
void cleanupBrokitForEngineEnd();

// Lazy installers invoked on first access by host_js_modules.cpp.
void installBrokitIndexedDbJsApi();
void installBrokitCompressionJsApi();
void installBrokitZlibJsApi();
void installBrokitSqliteJsApi();
void installBrokitNetJsApi();
void installBrokitCryptoJsApi();
void installBrokitDownloadJsApi();

// A brokit `File` read off disk (host_file_path.cpp): bytes, the MIME type
// its extension implies, `lastModified`, and the non-standard `.path` — the
// object a drop and an <input type=file> pick hand a page. `undefined` for
// a path that cannot be read. ALLOCATES.
Value makeFileFromPath(const std::string& path);

// The same, or for an unreadable path a plain `{name, path, size: 0, type}`
// so a file list never has a hole in it. ALLOCATES.
Value makeFileOrDescriptorFromPath(const std::string& path);
// The MIME type those two give a file of this name ("" for one they do not know).
std::string mimeTypeForFileName(const std::string& name);

// One pass over brokit's polled completions (`__brokit_fetch_tick` and its
// siblings). hostFrame runs it as a host-task step; headless advanceTime and
// flush run it so a pending fetch resolves inside the call a test makes.
void pumpBrokitTicks();

// A microtask checkpoint that also runs, as the tasks that follow the current
// one, the local fetches (file:, data:, blob:) whose bytes are at hand: drain microtasks, settle those, drain again, until none are left or
// the turn's budget is spent. So a `fetch('templates/x.html')` a script makes
// resolves before the frame instead of at the next frame's brokit pump, while
// a long chain of them still yields to the frame (the pump settles the rest).
// `always` drains even with no microtask queued: bronze reports unhandled
// rejections at the end of a drain, so the frame's own checkpoints (hostFrame
// 6 and 6c) must run one every frame or a bare Promise.reject is never heard.
// A file is read on a thread of its own; the turn waits for such reads up to
// `fileWaitMs` in all, and one that takes longer settles at a later pump.
void drainMicrotasksAndLocalFetches(bool always = false, double fileWaitMs = 8.0);

// Whether brokit has a fetch or an async fs call in flight — the realm is not
// idle while it does (host_gc.cpp, the DOM sweep). An open socket or fs.watch
// watcher is not work in flight: it may be open for the app's whole life.
bool brokitHasWorkInFlight();

}  // namespace bro::bronze_host
