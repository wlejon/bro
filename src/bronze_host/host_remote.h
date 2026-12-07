#pragma once
// bro.remote's host side: what broremote's JavaScript
// binding (broremote_api) reaches through its HostHooks. While a server is
// hosted it is fed every composited frame — under DRM the KMS scanout
// buffer itself, otherwise a CPU readback — and its viewers' input goes into
// the engine's own input path; with no server it costs one branch a frame.
// See host_remote.cpp.

namespace bro::engine {
class Engine;
}

namespace bro::bronze_host {

// Attaches broremote's host/viewer hooks, frame pump, and shutdown hook once
// per Engine without touching `bro.remote`.
void attachRemoteHost(engine::Engine& engine);

// Mounts bro.remote onto the current realm's `bro` object.
void installRemoteRealmJs();

// Mounts bro.remote on this realm and attaches engine hooks if not yet set.
void installRemoteHost(engine::Engine& engine);

}  // namespace bro::bronze_host
