#pragma once

// Per-Engine host context for bronze_host.
// Replaces process-global singletons across bronze_host with a single
// HostContext that holds common fields directly and provides O(1) type-erased
// state slots for subsystem-private structs (avoiding header coupling).

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace bro::dom { class Element; }
namespace bro::engine { class Engine; }

namespace bro::bronze_host {

enum class HostSlot : uint8_t {
    Frame = 0,       // dom_globals.cpp (rAF queue, clock)
    Timers,          // host_timers.cpp
    Brokit,          // host_brokit.cpp
    App,             // host_app.cpp
    WindowDesktop,   // native_window_desktop.cpp
    Settings,        // native_settings.cpp
    WebAnimations,   // host_web_animations_effect.cpp
    NodeSweep,       // host_node_sweep_groups.cpp
    Control,         // host_control.cpp
    ControlCtl,      // host_control_ctl.cpp
    Canvases,        // dom_canvas.cpp
    Menu,            // host_menu.cpp
    MatchMedia,      // host_matchmedia.cpp
    Parser,          // host_parser.cpp
    CustomElements,  // host_custom_element_registry.cpp
    WindowOpen,      // host_window_open.cpp
    Storage,         // dom_storage.cpp
    ObserverHooks,   // host_observer_hooks.cpp
    Eval,            // eval.cpp (dynFnCache)
    EvalJit,         // eval_jit.cpp (pagePendingModules, ahead, reloaded)
    Gc,              // host_gc.cpp (GC scheduler state)
    Remote,          // host_remote.cpp
    RemoteView,      // host_remote_view.cpp
    AppView,         // host_appview.cpp
    Gizmo,           // native_scene_gizmo.cpp
    HeadlessHooks,   // host_headless_test_hooks.cpp
    HtmlInterfaces,  // host_html_interfaces.cpp
    Compartments,    // host_compartment.cpp
    Count,
};

struct HostContext {
    engine::Engine* engine = nullptr;
    engine::Engine* coreApisEngine = nullptr;
    engine::Engine* tilesReportingEngine = nullptr;
    bool installed = false;
    int hdrOutputHolds = 0;
    int errorDispatchDepth = 0;
    std::vector<std::string> baselineGlobalProps;

    template <typename T>
    T& slot(HostSlot id) {
        auto& cell = slots_[static_cast<size_t>(id)];
        if (!cell) cell = std::make_shared<T>();
        return *static_cast<T*>(cell.get());
    }

    template <typename T>
    T* slotIfPresent(HostSlot id) const {
        const auto& cell = slots_[static_cast<size_t>(id)];
        return cell ? static_cast<T*>(cell.get()) : nullptr;
    }

    void resetSlot(HostSlot id) { slots_[static_cast<size_t>(id)].reset(); }

    void addTeardownHook(std::function<void()> fn);
    void runTeardownHooks();
    // The hooks, then every slot, the last first.
    void clear();

private:
    std::array<std::shared_ptr<void>, static_cast<size_t>(HostSlot::Count)> slots_{};
    std::vector<std::function<void()>> teardownHooks_;
};

// Active HostContext for the calling thread (falls back to the process
// HostContext when no thread-local HostContextScope is active).
HostContext& hostContext();

// Ends the process HostContext and all it holds, on its thread and while bronze
// lives, and starts another: the next Engine's.
void renewHostContext();

// RAII scope binding a specific HostContext on the calling thread
// (multi-Engine hosts and isolated native unit tests).
class HostContextScope {
public:
    explicit HostContextScope(HostContext& ctx);
    ~HostContextScope();
    HostContextScope(const HostContextScope&) = delete;
    HostContextScope& operator=(const HostContextScope&) = delete;

private:
    HostContext* prev_ = nullptr;
};

}  // namespace bro::bronze_host
