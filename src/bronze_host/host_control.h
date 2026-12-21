#pragma once

namespace bro::engine {
class Engine;
}

namespace bro::bronze_host {

/// Registers the agent-control commands that need the JS realm (eval, dom,
/// inspect, style) on the engine's ControlServer, and the headless test
/// globals controlCommand / controlResult. host_control.cpp.
void installControlCommands(engine::Engine& engine);

/// Mounts the lazy `bro.ctl` persistent/pipelined control IPC namespace
/// (host_control_ctl.cpp, docs/ctl-api.js) onto `bro`.
void installCtlNamespace(engine::Engine& engine);

/// Registers closed-loop agent commands (prove-layout, repair-layout, snapshot,
/// timeline-track, branch, restore, diff, check-app) on the engine's ControlServer.
void registerControlLoopCommands(engine::Engine& engine);

}  // namespace bro::bronze_host
