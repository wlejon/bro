#pragma once

// A confined Worker (`new Worker(url, {confined: true})`, docs/worker-api.js):
// a realm for code the app did not write. Two things hold it, each on its own:
//
//   - what it is given. Its realm is built from a list of its own
//     (installConfinedRealm) rather than cut down from a Worker's, so files,
//     processes, sockets, models and the desktop are not in it under any name.
//   - what it may reach. The access gate (embed/embed_access.h) refuses its
//     thread everything but reading the app's own folder and asset mounts,
//     whatever the app itself was granted, so a native that is there and
//     takes a path (Mesh.load) is held too.

#include <string>
#include <vector>

#include "embed/embed_access.h"

namespace bro::bronze_host {

/// The realm's globals and `bro`, on the calling worker's thread.
void installConfinedRealm();

/// From here on the calling thread reads under `roots` and reaches nothing
/// else. There is no way back.
void confineThread(const std::vector<std::string>& roots);
bool threadConfined();

/// What the gate answers a confined thread: "" or the refusal.
std::string confinedAccess(const bronze::embed::AccessRequest& r);

}  // namespace bro::bronze_host
