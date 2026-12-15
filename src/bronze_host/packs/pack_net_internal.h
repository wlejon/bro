#pragma once
// Internal helpers shared between pack_net.cpp, native_net.cpp, and host_steam.cpp.

namespace bro::engine {
class Engine;
}
namespace bro::net {
class NetService;
}
namespace bro::steam {
class SteamService;
}

namespace bro::bronze_host {

net::NetService* netServiceFor(engine::Engine& engine);
net::NetService* existingNetServiceFor(engine::Engine& engine);
steam::SteamService* steamServiceFor(engine::Engine& engine);
steam::SteamService* existingSteamServiceFor(engine::Engine& engine);

void pollNetPackImpl();
void releaseNetStatePackImpl();
void drainSteamEventsPackImpl();
void cleanupSteamBindingsPackImpl();

}  // namespace bro::bronze_host
