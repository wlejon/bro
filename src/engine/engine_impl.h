#pragma once

// Engine-internal PIMPL definition. Include this only from src/engine/*.cpp,
// never from engine.h or external modules (bronze_host, eye, runtime).

#include "engine/engine.h"
#include "engine/host_runtime_bridge.h"
#include "engine/engine_drm.h"
#include "engine/frame_presenter.h"
#include "engine/scroll_layers.h"
#include "engine/canvas_scenes.h"
#include "engine/drag_drop.h"
#include "engine/mouse_dispatch_state.h"
#include "engine/ui_layer.h"
#include "engine/gpu_canvases.h"
#include "engine/iframe.h"
#include "engine/window_host.h"
#include "engine/system_panels.h"
#include "engine/menu_bar.h"
#include "engine/audio_timeline.h"
#include "engine/audio_emitter_manager.h"
#include "engine/control.h"
#include "engine/frame_trace.h"
#include "engine/game_input.h"
#include "engine/gizmo.h"
#include "engine/inspector.h"
#include "engine/overlay.h"
#include "engine/source_watcher.h"
#include "engine/splash_status.h"
#include "engine/title_tooltip.h"
#include "engine/touch_input.h"
#include "engine/frame_composite.h"
#include "engine/dom_undo.h"
#include "engine/layout_pipeline.h"
#include "engine/terminal_layers.h"
#include "audio_inference/audio_inference.h"
#include "a11y/a11y_bridge.h"
#include "dom/css_transitions.h"
#include "dom/node_handle.h"
#include "dom/scroll_absorber.h"
#include "render/command_buffer.h"
#include "render/damage.h"
#include "render/recording_renderer.h"
#include "render/skia_backend.h"
#include "render/skia_image.h"
#include "render/vulkan_context.h"
#include "render/vulkan_presenter.h"
#include "render/vulkan_swapchain.h"
#include "layout/skia_text_metrics.h"
#include "platform/event_loop.h"
#include <broaudio/engine.h>

#include <atomic>
#include <future>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace bro::engine {

struct Engine::Impl {
    explicit Impl(Engine& engine, const EngineConfig& config);
    ~Impl();

    Engine& engine_;
    HostRuntimeBridge* hostBridge_ = nullptr;
    HostRuntimeBridge& hostBridge() const {
        return hostBridge_ ? *hostBridge_ : hostRuntimeBridge();
    }
    GraphicsConfig graphicsConfig_;
    InputConfig inputConfig_;
    std::shared_ptr<TerminalLayers> terminalLayers_;  // (terminal_layers.h)
    dom::ElementHandle terminalCapture_;               // the terminal a press is captured by
    RemoteViewHost* remoteViewHost_ = nullptr;
    uint64_t remotePointerGrab_ = 0;   // the view a held button went to
    uint32_t remotePointerButtons_ = 0;
    uint64_t remoteKeyboardView_ = 0;  // the captured view (keyboard grab on)
    uint64_t remoteLockedView_ = 0;    // the view holding relative mode
    std::vector<uint64_t> frameRemoteViews_;  // views composited this frame
    bool datalistPicking_ = false;  // a pick's own `input` must not reopen the list
    bool clickThrough_ = false;
    std::vector<platform::WindowRect> inputRegion_;
    bool inputRegionStale_ = false;    // a change not yet in the region (its budget)
    double inputRegionAtMs_ = 0.0;     // when, and how long, the last one took
    double inputRegionCostMs_ = 0.0;
    struct HtmlPoolState {
        uint64_t baseGen = 0;
        float scale = 0.0f;
        int htmlLayerIdx = 0;
        std::vector<UILayer> layers;
        // A partial pass's scratch surfaces, one per HTML surface it redraws.
        std::vector<render::LayerSurface> scratch;
        // Each promoted element the compositor places, by node id: a surface
        // the size of what it paints, where that is (device px), the
        // recording it holds and at what scale.
        struct Placed {
            render::LayerSurface surface;
            SkIRect bounds = SkIRect::MakeEmpty();
            render::CommandBuffer commands;
            float scale = 0.0f;
            bool seen = false;
        };
        std::unordered_map<uint64_t, Placed> placed;
    };
    enum : uint8_t { kScriptInline = 0, kScriptFetched = 1, kScriptFailed = 2 };
    mutable std::vector<uint8_t> classicScriptFetch_;
    std::vector<std::string> failedSheets_;
    bool pageHideFired_ = false;
    double lastBusySplashMs_ = 0.0;
    bool nestedPresent_ = false;
    bool pageResizePending_ = false;
    double comfortLastMs_ = -1.0;
    DisplayMode displayMode_;
    bool desktopShell_ = false;
    std::unique_ptr<platform::Window> window_;
    std::unique_ptr<render::Renderer> renderer_;
    std::unique_ptr<render::VulkanContext> vulkanContext_;
    std::unique_ptr<render::VulkanSwapchain> vulkanSwapchain_;
    std::unique_ptr<render::VulkanPresenter> vulkanPresenter_;
    std::unique_ptr<DrmPlatformContext> drmCtx_;
    std::unique_ptr<render::SkiaGpu> skiaGpu_;
    std::unique_ptr<dom::Document> document_;
    std::unique_ptr<a11y::AccessibilityBridge> a11yBridge_;
    dom::TransitionManager transitionManager_;
    dom::AnimationManager animationManager_;
    dom::WebAnimationManager webAnimationManager_;
    std::unordered_set<dom::Element*> promotedElements_;
    render::CommandBuffer baseCommands_;
    uint64_t baseGeneration_ = 1;
    render::CommandBuffer prevBaseCommands_;
    render::DamageHistory baseDamage_;
    render::CommandBuffer captureCommands_, capturePrevCommands_;
    uint64_t captureGeneration_ = 1;
    render::DamageHistory captureDamage_;
    int captureNext_ = 0;
    std::unordered_set<dom::Element*> basePromotedSet_;
    bool baseValid_ = false;
    bool appBaseDirty_ = false;
    float baseScrollY_ = 0.0f;
    int baseInsetTop_ = -1, baseInsetRight_ = -1, baseInsetBottom_ = -1;
    int lastLayoutContentW_ = -1, lastLayoutContentH_ = -1;
    std::vector<LoadedFont> loadedFonts_;
    mutable std::mutex loadedFontsMu_;
    std::atomic<uint64_t> loadedFontsEpoch_{0};
    std::unique_ptr<render::RecordingRenderer> recordingRenderer_;
    std::unique_ptr<layout::DrawTraversal> drawTraversal_;
    std::unique_ptr<layout::SkiaTextMetrics> textMetrics_;
    std::unique_ptr<platform::EventLoop> eventLoop_;
    SelectionSnapshot selectionSnapshot_;
    bool running_ = false;
    bool appReloading_ = false;
    bool shutdownDone_ = false;
    int viewportWidth_;
    int viewportHeight_;
    DeviceScale deviceScale_;
    std::string resolvedCursor_ = "default";
    AppManifest manifest_;
    bool manifestFresh_ = false;
    std::string appDir_;
    std::string titleOverride_;
    std::string fallbackTitle_ = "Bro";   // the window's title while the page has none
    std::function<void(Engine&)> installHostBindings_;
    std::function<void(Engine&)> installHostRootApis_;
    std::function<void()> installWorkerHostBindings_;
    std::function<void(uint64_t)> onDropCompartment_;
    std::function<void()> onShutdownForReload_;
    util::AssetMounts assetMounts_;
    CanvasScenes canvasScenes_;
    std::unique_ptr<GpuCanvases> gpuCanvases_;
    bool hdrOutput_ = false;   // setHdrOutput
    std::unique_ptr<FramePresenter> framePresenter_;
    std::unique_ptr<LayoutPipeline>  layoutPipeline_;
    std::atomic<bool> rasterReady_{false};
    std::thread       rasterThread_;
    std::vector<render::LayerSurface> htmlSurfacePool_[2];
    int htmlSurfacePoolW_[2] = {0, 0}, htmlSurfacePoolH_[2] = {0, 0};
    HtmlPoolState htmlPoolState_[2];
    ScrollLayerSet baseScrollLayers_{0};
    ScrollLayerSet captureScrollLayers_{1};
    struct LayerScrollAbsorber final : dom::ScrollAbsorber {
        Engine* engine;
        explicit LayerScrollAbsorber(Engine* e) : engine(e) {}
        bool absorbScroll(dom::Element* e, float scrollLeft, float scrollTop) override {
            return engine->impl().absorbLayerScroll(e, scrollLeft, scrollTop);
        }
    };
    LayerScrollAbsorber layerScrollAbsorber_;
    bool pipelinePresentedLast_ = false;
    std::vector<render::LayerSurface> systemSurfacePool_[2];
    int systemSurfacePoolW_[2] = {0, 0}, systemSurfacePoolH_[2] = {0, 0};
    std::vector<render::LayerSurface> screenshotHtmlPool_;
    int screenshotHtmlPoolW_ = 0, screenshotHtmlPoolH_ = 0;
    std::vector<render::LayerSurface> capturePool_[2];
    int capturePoolW_[2] = {0, 0}, capturePoolH_[2] = {0, 0};
    HtmlPoolState capturePoolState_[2];
    std::vector<render::LayerSurface> screenshotSystemPool_;
    int screenshotSystemPoolW_ = 0, screenshotSystemPoolH_ = 0;
    MenuBar menuBar_;
    std::unique_ptr<Inspector> inspector_;
    SettingsObserver settingsObserver_;
    std::unique_ptr<GizmoManager> gizmo_;
    std::unique_ptr<OverlayManager> overlayMgr_;
    std::unique_ptr<TitleTooltip> titleTooltip_;
    std::unique_ptr<Settings> settings_;
    std::unique_ptr<broaudio::Engine> audioEngine_;
    std::unique_ptr<AudioTimeline> audioTimeline_;
    std::unique_ptr<WorldAudio> worldAudio_;
    Captions captions_;
    bool captionsShown_ = false;
    std::future<std::unique_ptr<broaudio::Engine>> audioWarm_;
    std::unique_ptr<AudioInference> audioInference_;
    struct AudioStartup {
        std::string appId, appName;
        bool realAudio = false;
    } audioStartup_;
    std::vector<std::function<void()>> framePumps_;
    std::vector<std::function<void()>> shutdownHooks_;
    std::vector<std::function<void()>> backgroundStopHooks_;
    std::vector<std::pair<std::string, bool>> activePackSubsystems_;
    std::vector<std::string> enabledPacks_;
    bool packsRestricted_ = false;
    AudioOutputPolicy audioOutputPolicy_;
    int audioSoloGroup_ = -1;
    VideoOutputPolicy videoOutputPolicy_;
    std::vector<std::pair<uint64_t, PendingWorkSource>> pendingWorkSources_;
    uint64_t nextPendingWorkSource_ = 1;
    std::vector<std::function<void(double)>> frameCallbacks_;
    std::vector<SceneGraphEntry> sceneGraphs_;
    double lastFrameTimeMs_ = 0.0;
    EngineClock clock_;
    std::unique_ptr<SystemPanels> systemPanels_;
    std::unique_ptr<Iframes> iframes_;
    std::unique_ptr<WindowHosts> windowHosts_;
    bool pendingAppReload_ = false;
    bool driverScriptRunning_ = false;   // setDriverScriptRunning
    bool watchSources_ = true;
    std::unique_ptr<SourceWatcher> sourceWatcher_;  // the edit loop's (source_watcher.h)
    std::string appHtmlOverride_;
    std::vector<render::LayerSurface> layerSurfaceFrees_;
    std::string pageUrl_ = "bro://app/";
    std::string serverScript_;
    std::unique_ptr<SplashStatus> splash_;   // the splash and status panels (splash_status.h)
    std::string aotDir_;
    bool aotRequired_ = false;
    std::string aotBuildDir_;
    std::vector<uint64_t> appModuleHandles_;
    bool systemMouseConsumed_ = false;
    int panelGesture_ = 0;
    platform::PowerInfo power_;
    bool powerOverridden_ = false;
    bool powerSaver_ = false;
    double powerSaverFps_ = 0.0;
    double lastPowerPollMs_ = -1e9;
    bool appAlwaysOnTop_ = false;           // the manifest's own
    dom::ElementHandle systemHoverTarget_;
    SystemDocument* systemHoverDoc_ = nullptr;
    double lastUserActivityMs_ = -1.0;   // activityClockMs() of the last input; -1: none yet
    double audioFrameCarry_ = 0.0;
    double serverTickRate_ = 60.0;
    bool serverTickRateExplicit_ = false;
    double serverStartTime_ = 0.0;
    bool serverStopRequested_ = false;
    FrameStats frameStats_;
    std::unique_ptr<FrameTrace> frameTrace_;
    std::unique_ptr<ControlServer> control_;
    uint64_t frameNumber_ = 0;
    double lastTrimMs_ = -1.0;
    bool drawnSinceTrim_ = true;
    struct PassTimes {
        double styleMs = 0, layoutMs = 0, animTickMs = 0, rasterMs = 0;
        uint32_t activeAnimations = 0, promoted = 0;
        bool layoutPerformed = false;
    };
    PassTimes layoutPassTimes_, rasterPassTimes_;
    std::atomic<uint64_t> rasterPasses_{0}, rasterUs_{0};
    std::atomic<uint64_t> pagePartialMismatch_{0}, pagePartialRasters_{0};
    std::atomic<uint64_t> pageWholeHistory_{0}, pageWholeCover_{0}, pageWholeArea_{0};
    std::atomic<uint64_t> placedLayers_{0}, placedRasters_{0};
    uint64_t flipCountAtFrameStart_ = 0;
    double ptyOutputTraced_ = 0.0;  // the terminal output stamp the trace last reported
    uint64_t contentGenSignalled_ = 0, contentGenShown_ = 0;
    double contentTimeSignalled_ = 0.0, contentTimeShown_ = 0.0, layoutSignalTimeMs_ = 0.0;
    bool uiDirty_ = true;
    bool dropTextAfterKeyDown_ = false;
    dom::ElementHandle spaceActivation_;
    bool hasRenderedOnce_ = false;
    bool mediaEventsArmed_ = false;
    bool mediaHeldForStep_ = false;
    dom::ElementHandle hoveredElement_;
    bool pointerInWindow_ = false;
    bool hoverRecheckPending_ = false;
    uint64_t hoverScrollGen_ = 0;
    scene::HtmlNode*   hoveredHtmlNode_ = nullptr;
    dom::ElementHandle hoveredHtmlElement_;
    scene::HtmlNode*   htmlNodeMouseDownNode_ = nullptr;
    dom::ElementHandle htmlNodeMouseDownElement_;
    DragDrop dragDrop_;
    bool nativeDrag_ = false;  // the window system carries the page's drag (beginNativeDrag)
    float lastMouseX_ = 0.0f;
    float lastMouseY_ = 0.0f;
    bool cursorVisible_ = false;
    int deviceInputMods_ = 0;  // injectDeviceInput's modifier state, off DRM
    dom::ElementHandle lockedElement_;
    float lockedMouseX_ = 0.0f;
    float lockedMouseY_ = 0.0f;
    std::unordered_map<int, dom::ElementHandle> pointerCaptures_;
    std::unique_ptr<TouchInput> touch_;
    MouseDispatchState appMouseState_;
    int pressedButtons_ = 0;
    std::unique_ptr<GameInput> gameInput_;
    int heldModifierMask_ = 0;
    InputAssistConfig inputAssist_;
    std::unique_ptr<KeyboardAssist> keyAssist_;
    bool assistDelivering_ = false;
    bool selectionDragging_ = false;
    dom::TextNodeHandle selectionAnchorNode_;
    int selectionAnchorOffset_ = 0;
    float selectionPressX_ = 0.0f;
    float selectionPressY_ = 0.0f;
    bool  selectionPastThreshold_ = false;
    dom::ElementHandle controlDragElement_;
    bool controlDragIsPanel_ = false;
    EditableComposition editComp_;
    std::unique_ptr<DomUndoHistories> editUndo_;
    float scrollY_ = 0.0f;
    float documentHeight_ = 0.0f;
    float wheelResidualY_ = 0.0f;
    TopLayerCloseRequestFn topLayerCloseRequest_;
    Scrollbar viewportScrollbar_;
    Scrollbar elementScrollbar_;
    bool draggingViewportScrollbar_ = false;
    dom::ElementHandle scrollbarDragTarget_;
    dom::ElementHandle scrollbarHoveredElement_;
    SystemDocument* scrollbarDragSystemDoc_ = nullptr;
    double uiFrameIntervalMs_ = 8.0, lastUIRenderMs_ = 0.0, frameCapIntervalMs_ = 0.0;
    bool windowFocused_ = true, pageVisible_ = true;
    double unfocusedFps_ = 30.0;   // graphics.backgroundFps (0: not held back)
    double resizeHoldSinceMs_ = 0.0;
    static constexpr double kResizeHoldMaxMs = 250.0;
    static constexpr double kFrameWaitMaxMs = 100.0;
    static constexpr double kTerminalEchoWaitMs = 3.0;
    double lastGpuFrameMs_ = -1.0;
    bool sceneRenderPending_ = false;  // renderPendingScenes
    bool sceneDrawnForRead_ = false;   // a read drew the frame the last flush left: a capture shows that render
    bool inTimeStep_ = false;          // inside an advanceTime step
    bool testFailure_ = false;
    std::unique_ptr<FrameComposite> composite_;
    uint64_t heldFrame_ = 0;  // the last frame held (frameNumber_)
    const char* presentWhat_ = "frame";
    bool pollingEvents_ = false;    // the frame is in eventLoop_->pollEvents()
    bool inModalFrame_ = false;
    bool modalFramesRan_ = false;   // during this frame's pollEvents()
    bool headlessPipeline_ = false;         // inside runPipelineFrames
    bool headlessPipelineStarted_ = false;  // its threads are up
    double headlessRealtimeAudioLatencyMs_ = -1.0;
    double pipelineStepMs_ = 0.0;           // > 0: stepped clock
    double pipelineVblankMs_ = 0.0;         // the last emulated vblank
    double pipelineRefreshMs_ = 1000.0 / 60.0;  // its period; 0: presents not paced
    uint64_t pipelineVblankSeq_ = 0;
    PipelineRun pipelineRun_;
    bool idleHeld_ = false;       // this frame was held by windowIdle
    static constexpr double kIdlePollMs = 16.0;

    // --- Private Engine implementation methods ---
    void construct(const EngineConfig& config);
    void teardown();
    void removeModalEventWatch();
    void queueLayerSurfaceFree(render::LayerSurface&& surf);
    FramePresenter::Snapshot buildRasterSnapshot() const;
    bool transparentFrames() const { return graphicsConfig_.transparent && (displayMode_ == DisplayMode::Windowed || displayMode_ == DisplayMode::Headless); }
    const ScrollLayerSet* scrollLayerSet(uint32_t pass) const { return pass == 0 ? &baseScrollLayers_ : &captureScrollLayers_; }
    void noteHoverRecheck() { hoverRecheckPending_ = true; }
    void markAppBaseDirty() { appBaseDirty_ = true; uiDirty_ = true; ++frameStats_.baseInvalidations; }
    bool assistTakesKeys() const { return !assistDelivering_ && keyAssist_ && inputAssist_.keyboardActive(); }
    bool windowedPipeline() const { return displayMode_ == DisplayMode::Windowed || headlessPipeline_; }
    void updateCursorFromHover(dom::Element* target);
    scene::SceneGraph* findSceneGraphAt(float x, float y,
                                        float& outLocalX, float& outLocalY) const;
    bool gizmoHandleMouseDown(float x, float y, int button);
    bool gizmoHandleMouseMove(float x, float y);
    bool gizmoHandleMouseUp(float x, float y, int button);
    void dispatchEvent(dom::Element* target, dom::Event& event);
    void dispatchPointerAlias(const char* type, dom::Element* target,
                              const dom::MouseEvent& src);
    void pumpVideoEvents();
    layout::ElTerminal* focusedTerminal(dom::Element** elOut = nullptr);
    bool terminalKeyDown(int keycode, int scancode, int mod, bool repeat);
    bool terminalKeyUp(int keycode, int scancode, int mod, bool repeat);
    bool terminalTextInput(const std::string& text);
    bool terminalTextEditing(const std::string& text);
    bool terminalPaste(const std::string& text);
    void terminalMouseDown(dom::Element* target, float docX, float docY, int button, int mod, int clicks);
    void terminalMouseMove(dom::Element* target, dom::Element* prevHover, float docX, float docY);
    void terminalMouseUp(float docX, float docY, int button);
    bool terminalWheel(dom::Element* target, float docX, float docY, float dy);
    void pumpTerminals();  // once per frame / headless step: also installs ElTerminal::Host
    void awaitTerminalEcho(double frameStart);
    layout::ElRemoteView* capturedRemoteView();
    bool remoteKey(int scancode, int mod, bool pressed, bool repeat);
    void remotePointer(float x, float y, float xrel, float yrel, int button, bool pressed);
    bool remoteWheel(float x, float y, float dx, float dy);
    void pumpRemoteViews();  // once per frame: capture, keyboard grab, relative mode
    float overlayMouseY(float y) const;
    void applyKeyResult(dom::Element* el, const layout::KeyHandleResult& r);
    void updateDatalist(dom::Element* input, bool explicitOpen);
    void syncDatalist();
    void dispatchInputEvent(dom::Element* el, const std::string& data = "",
                            const std::string& inputType = "",
                            bool isComposing = false);
    bool compositionActive();
    void dispatchCompositionEvent(dom::Element* el, const char* type,
                                  const std::string& data);
    void commitActiveComposition();
    void updateTextInputArea();
    dom::TextNode* editableCompositionTarget();
    bool editableCompositionUpdate(const std::string& text, int cursorCp,
                                   bool& wasComposing, std::string& replacedSel,
                                   dom::Element*& hostOut);
    bool editableCompositionCommit(const std::string& text,
                                   dom::Element*& hostOut, bool cancel = false);
    bool editableCompositionCancel(dom::Element*& hostOut);
    bool editDeleteAtCaret(bool backward);
    bool editInsertLineBreak();
    bool editInsertTextAtSelection(const std::string& text);
    bool editHistoryStep(bool redo);
    bool editSelectAll();
    void dispatchFocusEvents(dom::Element* oldTarget, dom::Element* newTarget);
    void dispatchScrollEvent(dom::Element* el);
    scene::SceneGraph* sceneGraphForElement(const dom::Element* el) const;
    void materializeSceneHtml();
    void tickAccessibility();
    bool elementAbsoluteOrigin(dom::Element* el, float& outX, float& outY) const;
    bool pickHtmlNodeUnderMouse(dom::Element* canvasEl, float docX, float docY,
                                scene::HtmlNode*& outNode, dom::Element*& outEl,
                                float& outLocalPxX, float& outLocalPxY);
    void dispatchHtmlNodeMouseEvent(const std::string& type,
                                    dom::Element* target,
                                    float localPxX, float localPxY,
                                    int button, int pressedButtons, int mods,
                                    float movX, float movY, bool bubbles,
                                    dom::Element* relatedTarget = nullptr);
    void advanceFocus(bool reverse);
    void beginGpuFrame();
    void beginFrameComposite();
    void compositeLayers(const std::vector<UILayer>& layers, int offsetY = 0);
    bool presentCurrentFrame(bool mayHold = false);
    std::vector<uint8_t> readCompositedFrame(uint64_t* held = nullptr);
    std::vector<uint8_t> capturePixelsImpl(uint64_t* held);
    static void unpremultiplyRgba(std::vector<uint8_t>& rgba);
    void updateInputRegion();
    void renderAndPresentFrame(double frameStart, double now, double wallFrameDtMs,
                               bool layoutSignaled, bool baseWasDirty);
    void recordAppLayers(render::CommandBuffer& outBuffer,
                         int vpW, int vpH,
                         int insetTop, int insetRight, int insetBottom,
                         float scrollY,
                         const std::unordered_set<dom::Element*>* promotedSet = nullptr,
                         bool promotedOnly = false,
                         ScrollLayerSet* scrollLayers = nullptr);
    void replayPlacedPromoted(render::SkiaRenderer* renderer, LayerBuffer& slot, HtmlPoolState& held,
                              int surfW, int surfH, float scale);
    render::Damage recordDamage(const render::CommandBuffer& older, const render::CommandBuffer& newer) const;
    void replayAppLayers(render::SkiaRenderer* renderer,
                         const render::CommandBuffer& buffer,
                         std::vector<render::LayerSurface>& pool,
                         int& poolW, int& poolH,
                         int surfW, int surfH,
                         std::vector<UILayer>& outLayers,
                         const render::CommandBuffer* promotedBuffer = nullptr,
                         HtmlPoolState* held = nullptr, uint64_t baseGen = 0, float scale = 0.0f,
                         const render::DamageHistory* history = nullptr);
    void recordSystemPanelLayers(render::CommandBuffer& outBuffer,
                                 int vpW, int vpH);
    void replaySystemPanelLayers(render::SkiaRenderer* renderer,
                                 const render::CommandBuffer& buffer,
                                 std::vector<render::LayerSurface>& pool,
                                 int& poolW, int& poolH,
                                 int vpW, int vpH,
                                 std::vector<UILayer>& outLayers);
    void ensureReplacedElements(dom::Element* elem);
    void initAppRealm();
    std::vector<std::string> classicScriptTexts() const;
    std::string combineClassicScripts(const std::vector<std::string>& texts, size_t first = 0) const;
    void fireLinkedSheetEvents();
    void runClassicScripts(const std::vector<std::string>& texts, const std::string& code,
                           const std::string& name, size_t first = 0);
    void beginPageCompile();
    void beginAudioWarmup();
    broaudio::AudioDeviceConfig audioDeviceConfig() const;
    void performAppReload();
    void firePageHide();
    void writeAotHarvests();
    void showAppReloadFailure(const std::string& what);
    void resetMenuBarDefaults();
    void initDevLoopConfig(const EngineConfig& config);
    void initAppWatcher();
    void pollAppWatcher(double nowMs);
    void restyleInPlace();
    void loadCustomFonts();
    bool loadFontFace(const htmlayout::css::FontFaceRule& ff, const std::string& path);
    void drawSystemPanelDoc(render::Renderer* renderer,
                            layout::DrawTraversal& traversal,
                            SystemDocument& doc,
                            int vpW, int vpH);
    void renderSplashImmediate(bool advanceFrame = true);
    void syncBusyViewport();
    dom::Element* systemHitTest(SystemDocument& doc, float x, float y);
    bool systemHandleMouseDown(float x, float y, int button);
    bool systemHandleMouseUp(float x, float y, int button);
    void drainDocumentFrees();
    void recordIframeLayers();
    void replayIframeLayers(render::SkiaRenderer* renderer);
    void quiesceRasterForCapture();
    void drainLayerSurfaceFrees(render::SkiaRenderer* renderer);
    dom::Element* iframeHitTest(IframeDoc* dp, float localX, float localY);
    bool iframeHandleMouseDown(dom::Element* frameEl, float docX, float docY,
                               int button, float movementX, float movementY, int mod);
    bool iframeHandleMouseUp(dom::Element* frameEl, float docX, float docY,
                             int button, float movementX, float movementY, int mod);
    bool iframeHandleMouseMove(dom::Element* frameEl, float docX, float docY,
                               float movementX, float movementY, int mod);
    bool systemHandleMouseMove(float x, float y);
    void setAppHover(dom::Element* target, float x, float y, float xrel, float yrel);
    dom::Element* iframeSetHover(dom::Element* frameEl, float docX, float docY);
    void hostSetHover(WindowHost& h, dom::Element* target, float x, float y, float xrel, float yrel);
    dom::Element* systemHoverHit(float x, float y, SystemDocument*& doc);
    void systemSetHover(dom::Element* target, SystemDocument* doc, float x, float y);
    bool hoverRecheckDue() const;
    void recheckHover();
    bool systemHandleWheel(float x, float y, float dx, float dy);
    void drawWithElementScrollbars(layout::DrawTraversal& traversal, render::Renderer* renderer,
                                   dom::Element* root, float offsetX, float offsetY, float scale,
                                   ScrollLayerSet* layers, render::RecordingRenderer* recorder,
                                   const std::function<void()>& draw);
    void updateSelectionSnapshot();
    void drawSelectionHighlight(render::Renderer* renderer, float docOffsetY);
    bool systemHandleKeyDown(int keycode, int scancode, int mod, bool repeat);
    void updatePresentComfort();
    bool systemHandleTextInput(const std::string& text);
    dom::Element* systemFocusedField(SystemDocument*& docOut);
    void systemApplyFieldResult(SystemDocument& doc, dom::Element* el, const layout::KeyHandleResult& r);
    bool systemHandleKeyUp(int keycode, int scancode, int mod, bool repeat);
    void rasterThreadFunc();
    void runLayoutPass(const LayoutPassSnapshot& snap);
    void dispatchPendingCssEvents();
    void initDrm(const EngineConfig& config);
    void runDrm();
    void drmFrame();
    void drmPollPlatform();
    double drmTickWorld(double scaledFrameDtMs);  // returns the wall time it ticked panels at
    bool drmSignalLayout(bool baseWasDirty);
    void drmPaceNextFrame(double frameStart);
    double drmPresentTargetMs(double frameStart) const;
    bool drmDispatchBetweenFrames();
    void drmFlipLanded(double vblankMs, uint32_t sequence);
    void dispatchDrmInput(const platform::DrmInputEvent& ev);
    bool routeDrmKey(const platform::DrmInputEvent& ev);
    bool routeDrmPointer(const platform::DrmInputEvent& ev);
    void deliverDrmInputToShell(const platform::DrmInputEvent& ev);
    bool shellOwnsDrmPointerAt(float x, float y);
    bool drmPointerOnClient(float x, float y, uint64_t* frameWindow);
    void blurShellFocus();
    bool startShellCompositor(uint32_t width, uint32_t height, const std::string& socketName, bool xwayland);
    bool pollShellCompositor();
    void syncShellWindowFrames();
    void compositeRemainingClientWindows();
    void compositeDragIcon();  // engine_drm_cursor.cpp
    bool startShellDrag(const platform::DragSource& drag);
    bool routeShellDragPointer(const platform::DrmInputEvent& ev);  // engine_drm_input.cpp
    void finishShellDrags();
    bool drawClientCursorIntoFrame();
    void releaseClientWindowFrames();
    render::SkiaGpu* createSkiaGpu();
    OverlayContext overlayContextNow() const;
    void markOverlayLayerDirty(OverlayContext ctx);
    bool updateDeviceScale();
    void applyMediaResolution();
    void applyWindowIcon(const EngineConfig& config);
    bool absorbLayerScroll(dom::Element* e, float scrollLeft, float scrollTop);
    void tickTitleTooltip();
    void dismissTitleTooltip();
    double titleTooltipDueInMs() const;
    void applyCaptionSettings();
    void fireFrameCallbacks(double dtMs);
    dom::Element* liveElementOf(const SceneGraphEntry& entry) const;
    void pruneDetachedSceneGraphs();
    void clearSceneGraphs();
    void recordWindowHostLayers();
    void replayWindowHostLayers(render::SkiaRenderer* renderer);
    dom::Element* windowHostHitTest(WindowHost& h, float x, float y);
    ControlContext windowHostControlContext(WindowHost& h);
    void windowHostDispatch(WindowHost& h, dom::Element* el, dom::Event& evt);
    void windowHostDispatchInput(WindowHost& h, dom::Element* el,
                                 const std::string& data = "",
                                 const std::string& inputType = "",
                                 bool isComposing = false);
    void windowHostDispatchComposition(WindowHost& h, dom::Element* el,
                                       const char* type, const std::string& data);
    void windowHostDispatchFocus(WindowHost& h, dom::Element* oldEl,
                                 dom::Element* newEl);
    void windowHostApplyKeyResult(WindowHost& h, dom::Element* el,
                                  const layout::KeyHandleResult& r);
    void windowHostUpdateCursor(WindowHost& h, dom::Element* target);
    void windowHostUpdateTextInputArea(WindowHost& h);
    void windowHostAdvanceFocus(WindowHost& h, bool reverse);
    void windowHostCommitComposition(WindowHost& h);
    void windowHostDispatchDrop(WindowHost& h, float x, float y,
                                const std::vector<std::string>* paths, const std::string* text);
    void windowHostRepaint(WindowHost& h);
    bool handleGlobalHotkey(int keycode, int mod, bool repeat);
    static bool isPreferencesChord(int keycode, int mod);
    std::string pageSource() const;
    AppManifest loadPageManifest() const;
    bool applyKeptPlacement(platform::WindowConfig& wc);
    void applyWindowOnTop();
    void keepWindowPlacement();
    void traceFrameBegin(double frameStart);
    void traceLayoutSignalled();
    void traceLayoutClaimed();
    void traceRasterSignalled();
    void traceRasterConsumed();
    void traceKeyPress();
    void traceFrameEnd();
    void initInputAssist();
    void applyInputAssist();
    void tickInputAssist();
    void setViewportScrollY(float y);
    void updateDocumentHeight();
    float userScrollHeight() const;
    bool presentDirectScanout();
    bool holdUnchangedFrame();
    bool windowIdle() const;
    void idleWait();
    void installWindowEventHandlers();
    void startFramePipeline();
    void windowedFrame(bool modal = false);
    void modalFrame();
    double clickClockMs() const;   // input_mouse.cpp
    bool presentHeadlessPipelineFrame(const render::PresentFrame& frame);
    void installMainLoopWaker();
    void removeMainLoopWaker();
    bool drmPlaceHardwareCursor();
};

} // namespace bro::engine
