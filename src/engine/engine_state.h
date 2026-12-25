#pragma once

// Engine-internal domain state structs composed by Engine::Impl.
// Private to src/engine/ (fenced off from external modules via CMake).

#include "dom/node_handle.h"
#include "render/surface.h"
#include "engine/drag_drop.h"
#include "engine/engine.h"
#include "engine/frame_stats.h"
#include "engine/frame_trace.h"
#include "engine/input_assist.h"
#include "engine/mouse_dispatch_state.h"
#include "engine/pointer_track.h"
#include "engine/scroll_layers.h"
#include "engine/ui_layer.h"
#include "layout/selection_paint.h"
#include "platform/pointer_sample.h"
#include "render/command_buffer.h"
#include "render/damage.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::engine {

struct EngineRemoteViewState {
    RemoteViewHost* host = nullptr;
    uint64_t pointerGrab = 0;         // the view a held button went to
    uint32_t pointerButtons = 0;
    uint64_t keyboardView = 0;        // the captured view (keyboard grab on)
    uint64_t lockedView = 0;          // the view holding relative mode
    std::vector<uint64_t> frameViews; // views composited this frame
};

struct EngineClickThroughState {
    bool enabled = false;
    std::vector<platform::WindowRect> inputRegion;
    bool inputRegionStale = false;    // a change not yet in the region (its budget)
    double inputRegionAtMs = 0.0;     // when, and how long, the last one took
    double inputRegionCostMs = 0.0;
};

struct EnginePowerState {
    platform::PowerInfo info;
    bool overridden = false;
    bool saver = false;
    double saverFps = 0.0;
    double lastPollMs = -1e9;
};

struct EngineServerState {
    std::string script;
    double tickRate = 60.0;
    bool tickRateExplicit = false;
    double startTime = 0.0;
    bool stopRequested = false;
};

struct EngineHeadlessState {
    bool pipeline = false;                  // inside runPipelineFrames
    bool pipelineStarted = false;           // its threads are up
    bool pipelinePresentedLast = false;
    double realtimeAudioLatencyMs = -1.0;
    double pipelineStepMs = 0.0;            // > 0: stepped clock
    double pipelineVblankMs = 0.0;          // the last emulated vblank
    double pipelineRefreshMs = 1000.0 / 60.0; // its period; 0: presents not paced
    uint64_t pipelineVblankSeq = 0;
    Engine::PipelineRun pipelineRun;
    bool idleHeld = false;                  // this frame was held by windowIdle
};

struct EngineTraceState {
    FrameStats frameStats;
    std::unique_ptr<FrameTrace> frameTrace;
    uint64_t frameNumber = 0;
    double lastTrimMs = -1.0;
    bool drawnSinceTrim = true;
    uint64_t flipCountAtFrameStart = 0;
    double ptyOutputTraced = 0.0;           // the terminal output stamp the trace last reported
    uint64_t contentGenSignalled = 0;
    uint64_t contentGenShown = 0;
    double contentTimeSignalled = 0.0;
    double contentTimeShown = 0.0;
    double layoutSignalTimeMs = 0.0;
    double lastBootFrameMs = 0.0;
    double lastBusyDrawMs = 0.0;
};

struct EngineRecordState {
    std::shared_ptr<void> active;
    std::shared_ptr<void> inlineRec;
};

struct EngineRasterState {
    struct HtmlPoolState {
        uint64_t baseGen = 0;
        float scale = 0.0f;
        int htmlLayerIdx = 0;
        std::vector<UILayer> layers;
        // Each promoted element the compositor places, by node id: a surface
        // the size of what it paints, where that is (device px), the
        // recording it holds and at what scale.
        struct Placed {
            render::LayerSurface surface;
            gfx::IRect bounds;
            render::CommandBuffer commands;
            float scale = 0.0f;
            bool seen = false;
        };
        std::unordered_map<uint64_t, Placed> placed;
    };

    struct PassTimes {
        double styleMs = 0, layoutMs = 0, animTickMs = 0, rasterMs = 0;
        uint32_t activeAnimations = 0, promoted = 0;
        bool layoutPerformed = false;
    };

    std::unordered_set<dom::Element*> promotedElements;
    render::CommandBuffer baseCommands;
    uint64_t baseGeneration = 1;
    render::CommandBuffer prevBaseCommands;
    render::DamageHistory baseDamage;
    render::CommandBuffer captureCommands, capturePrevCommands;
    uint64_t captureGeneration = 1;
    render::DamageHistory captureDamage;
    int captureNext = 0;
    std::unordered_set<dom::Element*> basePromotedSet;
    bool baseValid = false;
    bool appBaseDirty = false;
    float baseScrollY = 0.0f;
    int baseInsetTop = -1, baseInsetRight = -1, baseInsetBottom = -1;
    int lastLayoutContentW = -1, lastLayoutContentH = -1;

    std::atomic<bool> ready{false};
    std::thread thread;

    std::vector<render::LayerSurface> htmlSurfacePool[2];
    int htmlSurfacePoolW[2] = {0, 0}, htmlSurfacePoolH[2] = {0, 0};
    HtmlPoolState htmlPoolState[2];
    ScrollLayerSet baseScrollLayers{0};
    ScrollLayerSet captureScrollLayers{1};
    std::vector<render::LayerSurface> systemSurfacePool[2];
    int systemSurfacePoolW[2] = {0, 0}, systemSurfacePoolH[2] = {0, 0};
    std::vector<render::LayerSurface> screenshotHtmlPool;
    int screenshotHtmlPoolW = 0, screenshotHtmlPoolH = 0;
    std::vector<render::LayerSurface> capturePool[2];
    int capturePoolW[2] = {0, 0}, capturePoolH[2] = {0, 0};
    HtmlPoolState capturePoolState[2];
    std::vector<render::LayerSurface> screenshotSystemPool;
    int screenshotSystemPoolW = 0, screenshotSystemPoolH = 0;

    PassTimes layoutPassTimes, rasterPassTimes;
    std::atomic<uint64_t> passes{0}, us{0};
    std::atomic<uint64_t> pagePartialMismatch{0}, pagePartialRasters{0};
    std::atomic<uint64_t> pageWholeHistory{0}, pageWholeArea{0};
    std::atomic<uint64_t> placedLayers{0}, placedRasters{0};
};

struct EngineInputState {
    InputConfig config;
    dom::ElementHandle terminalCapture;
    bool datalistPicking = false;
    layout::SelectionPaint selectionPaint;
    std::string resolvedCursor = "default";
    bool systemMouseConsumed = false;
    int panelGesture = 0;
    dom::ElementHandle systemHoverTarget;
    SystemDocument* systemHoverDoc = nullptr;
    double lastUserActivityMs = -1.0;
    bool dropTextAfterKeyDown = false;
    dom::ElementHandle spaceActivation;
    dom::ElementHandle hoveredElement;
    bool pointerInWindow = false;
    bool hoverRecheckPending = false;
    uint64_t hoverScrollGen = 0;
    scene::HtmlNode* hoveredHtmlNode = nullptr;
    dom::ElementHandle hoveredHtmlElement;
    scene::HtmlNode* htmlNodeMouseDownNode = nullptr;
    dom::ElementHandle htmlNodeMouseDownElement;
    DragDrop dragDrop;
    bool nativeDrag = false;
    float lastMouseX = 0.0f;
    float lastMouseY = 0.0f;
    bool cursorVisible = false;
    int deviceInputMods = 0;
    dom::ElementHandle lockedElement;
    float lockedMouseX = 0.0f;
    float lockedMouseY = 0.0f;
    std::unordered_map<int, dom::ElementHandle> pointerCaptures;
    // The mouse or pen (EventLoop::onPointerSamples): what it last reported,
    // and every report since its last event.
    platform::PointerSample pointerNow;
    std::vector<platform::PointerSample> pointerSamples;
    PointerTrack pointerTrack;
    MouseDispatchState appMouseState;
    int pressedButtons = 0;
    int heldModifierMask = 0;
    InputAssistConfig inputAssist;
    std::unique_ptr<KeyboardAssist> keyAssist;
    bool assistDelivering = false;
    bool selectionDragging = false;
    dom::TextNodeHandle selectionAnchorNode;
    int selectionAnchorOffset = 0;
    float selectionPressX = 0.0f;
    float selectionPressY = 0.0f;
    bool selectionPastThreshold = false;
    dom::ElementHandle controlDragElement;
    bool controlDragIsPanel = false;
    EditableComposition editComp;
    bool draggingViewportScrollbar = false;
    dom::ElementHandle scrollbarDragTarget;
    dom::ElementHandle scrollbarHoveredElement;
    SystemDocument* scrollbarDragSystemDoc = nullptr;
};

} // namespace bro::engine
