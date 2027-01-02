#pragma once

// Engine-internal PIMPL definition. Include this only from src/engine/*.cpp,
// never from engine.h or external modules (bronze_host, eye, runtime).

#include "engine/engine.h"
#include "gfx/gpu.h"
#include "engine/engine_state.h"
#include "engine/host_runtime_bridge.h"
#include "engine/engine_drm.h"
#include "engine/frame_presenter.h"
#include "engine/scroll_layers.h"
#include "engine/canvas_scenes.h"
#include "engine/classic_scripts.h"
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
#include "engine/scene_audio_sync.h"
#include "engine/control.h"
#include "engine/frame_trace.h"
#include "engine/game_input.h"
#include "engine/gizmo.h"
#include "engine/inspector.h"
#include "engine/interest_invokers.h"
#include "engine/overlay.h"
#include "engine/source_watcher.h"
#include "engine/splash_status.h"
#include "engine/title_tooltip.h"
#include "engine/touch_input.h"
#include "engine/frame_composite.h"
#include "engine/dom_undo.h"
#include "engine/layout_pipeline.h"
#include "engine/terminal_layers.h"
#include "engine/view_transitions.h"
#include "audio_inference/audio_inference.h"
#include "a11y/a11y_bridge.h"
#include "dom/context_units.h"
#include "dom/css_transitions.h"
#include "dom/node_handle.h"
#include "dom/scroll_absorber.h"
#include "render/command_buffer.h"
#include "render/damage.h"
#include "render/recording_renderer.h"
#include "render/surface_renderer.h"
#include "render/vulkan_context.h"
#include "render/vulkan_presenter.h"
#include "render/vulkan_swapchain.h"
#include "layout/shaped_text_metrics.h"
#include "platform/event_loop.h"
#include <broaudio/engine.h>

#include <atomic>
#include <functional>
#include <map>
#include <optional>
#include <future>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace bro::dom { struct ClipboardFormats; }

namespace bro::engine {

struct PastedText;

struct Engine::Impl {
    explicit Impl(Engine& engine, const EngineConfig& config);
    ~Impl();

    Engine& engine_;
    HostRuntimeBridge* hostBridge_ = nullptr;
    HostRuntimeBridge& hostBridge() const {
        return hostBridge_ ? *hostBridge_ : hostRuntimeBridge();
    }
    // Holds the JavaScript half for this Engine: taken before the members below
    // are made and given up once they are gone.
    struct HostClaim {
        HostClaim(HostRuntimeBridge& bridge, const Engine& engine, bool endsWithProcess);
        ~HostClaim();
        HostClaim(const HostClaim&) = delete;
        HostClaim& operator=(const HostClaim&) = delete;
        HostRuntimeBridge& bridge;
        const Engine& engine;
        bool endsWithProcess;
    } hostClaim_;
    GraphicsConfig graphicsConfig_;
    std::shared_ptr<TerminalLayers> terminalLayers_;  // (terminal_layers.h)
    mutable ClassicScripts classicScripts_;  // the page's, as pageScriptUnits last read them
    std::vector<std::string> failedSheets_;
    bool pageHideFired_ = false;
    double lastBusySplashMs_ = 0.0;
    double busySplashCostMs_ = 0.0;  // how long its last draw took (presentBusySplash)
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
    std::unique_ptr<gfx::Gpu> gpu_;
    std::unique_ptr<dom::Document> document_;
    std::unique_ptr<a11y::AccessibilityBridge> a11yBridge_;
    dom::TransitionManager transitionManager_;
    dom::AnimationManager animationManager_;
    dom::WebAnimationManager webAnimationManager_;
    std::vector<LoadedFont> loadedFonts_;
    render::FontFaces fontFaces_;   // loadedFonts_ as the renderers take them
    mutable std::mutex loadedFontsMu_;   // over fontFaces_
    std::atomic<uint64_t> loadedFontsEpoch_{0};
    std::unordered_set<std::string> failedFonts_;   // @font-face rules none of whose sources loaded
    uint64_t nextFontId_ = 1;
    uint64_t fontsCascadeGeneration_ = 0;   // the cascade loadCustomFonts() last ran on
    std::unique_ptr<render::RecordingRenderer> recordingRenderer_;
    std::unique_ptr<layout::DrawTraversal> drawTraversal_;
    std::unique_ptr<layout::ShapedTextMetrics> textMetrics_;
    dom::StyleTextMetricsScope styleMetrics_;   // textMetrics_, for the styles' units
    std::unique_ptr<ViewTransitions> viewTransitions_;  // null until a page starts one
    std::unique_ptr<platform::EventLoop> eventLoop_;
    bool running_ = false;
    bool appReloading_ = false;
    bool shutdownDone_ = false;
    bool endsWithProcess_ = false;     // EngineConfig's
    bool workerLeftRunning_ = false;   // Engine::workerLeftRunning
    int viewportWidth_;
    int viewportHeight_;
    DeviceScale deviceScale_;
    AppManifest manifest_;
    bool manifestFresh_ = false;
    std::string appDir_;
    std::string appFolder_;   // Engine::appFolder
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
    struct LayerScrollAbsorber final : dom::ScrollAbsorber {
        Engine* engine;
        explicit LayerScrollAbsorber(Engine* e) : engine(e) {}
        bool absorbScroll(dom::Element* e, float scrollLeft, float scrollTop) override {
            return engine->impl().absorbLayerScroll(e, scrollLeft, scrollTop);
        }
    };
    LayerScrollAbsorber layerScrollAbsorber_;
    MenuBar menuBar_;
    std::unique_ptr<Inspector> inspector_;
    SettingsObserver settingsObserver_;
    std::unique_ptr<GizmoManager> gizmo_;
    std::unique_ptr<OverlayManager> overlayMgr_;
    std::unique_ptr<TitleTooltip> titleTooltip_;
    InterestInvokers interest_;
    std::unique_ptr<Settings> settings_;
    std::unique_ptr<broaudio::Engine> audioEngine_;
    std::unique_ptr<AudioTimeline> audioTimeline_;
    std::unique_ptr<WorldAudio> worldAudio_;
    SceneAudioSync sceneAudioSync_;
    Captions captions_;
    bool captionsShown_ = false;
    std::future<std::unique_ptr<broaudio::Engine>> audioWarm_;
    std::unique_ptr<AudioInference> audioInference_;
    struct AudioStartup {
        std::string appId, appName;
        bool realAudio = false;
    } audioStartup_;
    std::vector<std::function<void()>> framePumps_;
    std::vector<std::function<void()>> advanceEndHooks_;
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
    double cpuPassesFrom_ = 0.0;   // when cpuPasses() last took the frames
    EngineClock clock_;
    std::unique_ptr<SystemPanels> systemPanels_;
    std::unique_ptr<Iframes> iframes_;
    std::unique_ptr<WindowHosts> windowHosts_;
    bool pendingAppReload_ = false;
    bool driverScriptRunning_ = false;   // setDriverScriptRunning
    bool watchSources_ = true;
    std::unique_ptr<SourceWatcher> sourceWatcher_;  // the edit loop's (source_watcher.h)
    std::string appHtmlOverride_;
    std::string pageUrl_ = "bro://app/";
    std::unique_ptr<SplashStatus> splash_;   // the splash and status panels (splash_status.h)
    std::string aotDir_;
    bool aotRequired_ = false;
    std::string aotBuildDir_;
    CodeCacheBuildConfig codeCacheBuild_;
    bool isBuildOnly() const { return !aotBuildDir_.empty() || !codeCacheBuild_.outDir.empty(); }
    std::vector<uint64_t> appModuleHandles_;
    bool appAlwaysOnTop_ = false;           // the manifest's own
    double audioFrameCarry_ = 0.0;
    std::unique_ptr<ControlServer> control_;
    bool uiDirty_ = true;
    bool hasRenderedOnce_ = false;
    bool mediaEventsArmed_ = false;
    bool mediaHeldForStep_ = false;
    std::unique_ptr<TouchInput> touch_;
    std::unique_ptr<GameInput> gameInput_;
    std::unique_ptr<DomUndoHistories> editUndo_;
    float scrollY_ = 0.0f;
    float documentHeight_ = 0.0f;
    float wheelResidualY_ = 0.0f;
    /// A wheel or a dragged thumb moved `el` (null: the viewport).
    void noteUserScroll(dom::Element* el);
    TopLayerCloseRequestFn topLayerCloseRequest_;
    Scrollbar viewportScrollbar_;
    Scrollbar elementScrollbar_;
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
    static constexpr double kIdlePollMs = 16.0;

    // Domain state structs (engine/engine_state.h)
    using HtmlPoolState = EngineRasterState::HtmlPoolState;
    using PassTimes = EngineRasterState::PassTimes;
    EngineRemoteViewState remote_;
    EngineClickThroughState clickThrough_;
    EnginePowerState power_;
    EngineServerState server_;
    EngineHeadlessState headless_;
    EngineTraceState trace_;
    EngineRecordState record_;
    EngineRasterState raster_;
    EngineInputState input_;

    // --- Private Engine implementation methods ---
    void construct(const EngineConfig& config);
    void teardown();
    void removeModalEventWatch();
    FramePresenter::Snapshot buildRasterSnapshot() const;
    bool transparentFrames() const { return graphicsConfig_.transparent && (displayMode_ == DisplayMode::Windowed || displayMode_ == DisplayMode::Headless); }
    const ScrollLayerSet* scrollLayerSet(uint32_t pass) const { return pass == 0 ? &raster_.baseScrollLayers : &raster_.captureScrollLayers; }
    void noteHoverRecheck() { input_.hoverRecheckPending = true; }
    void markAppBaseDirty() { raster_.appBaseDirty = true; uiDirty_ = true; ++trace_.frameStats.baseInvalidations; }
    bool assistTakesKeys() const { return !input_.assistDelivering && input_.keyAssist && input_.inputAssist.keyboardActive(); }
    bool windowedPipeline() const { return displayMode_ == DisplayMode::Windowed || headless_.pipeline; }
    void updateCursorFromHover(dom::Element* target);
    scene::SceneGraph* findSceneGraphAt(float x, float y,
                                        float& outLocalX, float& outLocalY) const;
    // Whether the handles belong in `g`: its canvas has a box on the page.
    bool gizmoShownIn(const scene::SceneGraph* g) const;
    bool gizmoHandleMouseDown(float x, float y, int button);
    bool gizmoHandleMouseMove(float x, float y);
    bool gizmoHandleMouseUp(float x, float y, int button);
    void dispatchEvent(dom::Element* target, dom::Event& event);
    // `doc`: the document of the window the pointer is in; null, the app's.
    void dispatchPointerAlias(const char* type, dom::Element* target,
                              const dom::MouseEvent& src, const dom::Document* doc = nullptr);
    // The device, pressure and tilt of a pointer event of the mouse or pen.
    void describePointer(dom::MouseEvent& pe);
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
    // `beforeinput` of what the IME is about to put in `el`. False when a
    // listener took `el` away.
    bool tellComposition(dom::Element* el, const std::string& text);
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
    // The word before or after the caret of an editing host, or what is selected.
    bool editDeleteWord(bool backward);
    bool editInsertLineBreak();
    bool editInsertLineBreak(bool typed);
    bool editInsertParagraph();
    bool editInsertParagraph(bool typed);
    // Copy, cut, paste and a drop of text (edit_transfer.cpp). copySelection
    // gives the copied text, of any selection with `anywhere`, else of an
    // editable one; `stored`, when given, puts it on the clipboard and says
    // whether it took it.
    std::string copySelection(bool cut, bool anywhere, bool* stored);
    void paste(const PastedText& pasted, std::optional<std::vector<uint8_t>> png);
    // False where nothing is edited; `formats` is the event's dataTransfer in
    // an editing host.
    bool editPaste(const PastedText& pasted, const char* inputType,
                   const std::shared_ptr<dom::ClipboardFormats>& formats);
    bool editCut();
    // `beforeInsert` runs once the place is known, which is kept through what
    // it does to the document.
    bool editDrop(dom::Element* target, const PastedText& dropped, float x, float y,
                  const std::function<void()>& beforeInsert = nullptr);
    // The selected text as the source of a drag (selection_drag.cpp). A press
    // on it at (x, y) of the window arms the drag; one that ends where it
    // began puts the caret there.
    bool armSelectionDrag(dom::Element* target, float docX, float docY, float x, float y);
    void caretToPress(dom::Element* target, float docX, float docY);
    // The page left alone a drop on `target`; and the drag's text went to
    // another program, which took it as its own.
    void dropDragged(dom::Element* target, float x, float y);
    void deleteDragged(bool undo = true);
    void editInsertPlain(dom::Element* host, const std::string& text);
    bool editFormat(const std::string& command, const std::string& value);
    bool editBlocks(const std::string& command, const std::string& value);
    void editApplyBlocks(dom::Element* host, const std::vector<dom::Element*>& lines, const std::string& command,
                         const std::string& tag);
    void editDeleteSelected();
    bool editInsertHtml(const std::string& html, const char* inputType);
    std::string editState(const std::string& command, bool value);
    // Formats chosen at a caret, for what is typed there next (null: off).
    struct EditPending {
        dom::Node* node = nullptr;
        int offset = 0;
        std::map<std::string, std::optional<std::string>> formats;
    };
    EditPending editPending_;
    EditPending* editPendingAt(dom::Node* node, int offset);
    std::string editSeparator_ = "div";  // defaultParagraphSeparator
    // `typed`: a key's text, of which the page also hears `textInput`.
    bool editInsertTextAtSelection(const std::string& text, bool typed = false);
    bool editHistoryStep(bool redo);
    // Arrows, Home and End, with the modifiers that go by words and to the ends.
    bool caretKey(int keycode, int mod);
    void showCaret();  // scrolls it into view
    // The column that moves from line to line keep to, while the caret is where the last one left it.
    struct { dom::Node* node = nullptr; int offset = 0; float x = 0; } caretColumn_;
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
    /// Focus goes to `el`, as Tab and the arrow keys take it there: `change` on the one left, a caret at the end.
    void focusByKey(dom::Element* el);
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
    void replayPlacedPromoted(render::SurfaceRenderer* renderer, LayerBuffer& slot, HtmlPoolState& held,
                              int surfW, int surfH, float scale);
    render::Damage recordDamage(const render::CommandBuffer& older, const render::CommandBuffer& newer) const;
    void replayAppLayers(render::SurfaceRenderer* renderer,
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
    void replaySystemPanelLayers(render::SurfaceRenderer* renderer,
                                 const render::CommandBuffer& buffer,
                                 std::vector<render::LayerSurface>& pool,
                                 int& poolW, int& poolH,
                                 int vpW, int vpH,
                                 std::vector<UILayer>& outLayers);
    void ensureReplacedElements(dom::Element* elem);
    void initAppRealm();
    void fireLinkedSheetEvents();
    void runClassicScripts(const std::string& code, const std::string& name);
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
    void syncPageFonts();
    bool readFontFace(const htmlayout::css::FontFaceRule& ff, const std::string& path, LoadedFont& out);
    void setLoadedFonts(std::vector<LoadedFont> next);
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
    /// Lay an iframe's or a secondary window's document out at its box and
    /// record it, the frames in it first (sub_doc_layers.cpp).
    void recordHostedDoc(SubDocRef d);
    /// Whether a canvas the GPU draws in one of those has drawn since it was recorded.
    bool subDocLayersChanged() const;
    void replayIframeLayers(render::SurfaceRenderer* renderer);
    void quiesceRasterForCapture();
    dom::Element* iframeHitTest(IframeDoc* dp, float localX, float localY);
    bool iframeHandleMouseDown(dom::Element* frameEl, float docX, float docY,
                               int button, float movementX, float movementY, int mod);
    bool iframeHandleMouseUp(dom::Element* frameEl, float docX, float docY,
                             int button, float movementX, float movementY, int mod);
    bool iframeHandleMouseMove(dom::Element* frameEl, float docX, float docY,
                               float movementX, float movementY, int mod);
    /// The wheel over a frame, in the frame's own document first (deltas in px,
    /// +pxY up). False when nothing in it took it: the page scrolls then.
    bool iframeHandleWheel(dom::Element* frameEl, float docX, float docY,
                           float pxX, float pxY, int mod);
    bool systemHandleMouseMove(float x, float y);
    void setAppHover(dom::Element* target, float x, float y, float xrel, float yrel);
    dom::Element* iframeSetHover(dom::Element* frameEl, float docX, float docY);
    void iframeClearHover(dom::Element* frameEl);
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
    void updateSelectionPaint();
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
    void endShellDrag(const std::string& action);
    bool drawClientCursorIntoFrame();
    void releaseClientWindowFrames();
    bool createGpu();
    std::unique_ptr<render::SurfaceRenderer> makeSurfaceRenderer();
    OverlayContext overlayContextNow() const;
    void markOverlayLayerDirty(OverlayContext ctx);
    bool updateDeviceScale();
    void applyMediaResolution();
    void applyWindowIcon(const EngineConfig& config);
    bool absorbLayerScroll(dom::Element* e, float scrollLeft, float scrollTop);
    void tickTitleTooltip();
    void dismissTitleTooltip();
    void pressTitleTooltip();
    double titleTooltipDueInMs() const;
    dom::Element* restedOn();
    void tickInterest();
    double interestDueInMs() const;
    void applyCaptionSettings();
    void fireFrameCallbacks(double dtMs);
    dom::Element* liveElementOf(const SceneGraphEntry& entry) const;
    void pruneDetachedSceneGraphs();
    void clearSceneGraphs();
    // `scene` becomes `canvas`'s 2D bitmap: the compositor's to raster for the
    // app's document, its own document's for a sub-document's.
    canvas::CanvasScene* bindCanvasScene(dom::Element* canvas, std::unique_ptr<canvas::CanvasScene> scene);
    // What the GPU draws for `doc`, a sub-document about to go: its canvases'
    // contexts and displays, and its scenes.
    void releaseCanvasesOf(dom::Document* doc);
    void recordWindowHostLayers();
    void replayWindowHostLayers(render::SurfaceRenderer* renderer);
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
    // Moves this window's focus to `el`, its caret to the end of its text.
    void windowHostFocus(WindowHost& h, dom::Element* el);
    // The control's part of a script's focus() or blur() in a window's document
    // (Engine::handleProgrammaticFocus): the caller moves the focus itself.
    void windowHostScriptFocus(WindowHost& h, dom::Element* oldEl, dom::Element* newEl);
    // Dropped text goes into the text control under it.
    void windowHostInsertDropped(WindowHost& h, dom::Element* el, const std::string& text, float x, float y);
    void windowHostRepaint(WindowHost& h);
    // A key bound to one of the engine's own actions (F8, the perf panel).
    // handleGlobalHotkey runs it, after the page's keydown, which may cancel it.
    std::string globalHotkeyAction(int keycode, int mod, bool repeat) const;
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
    void paceUnseen();  // no window on screen: nothing to present, so nothing to pace on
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
