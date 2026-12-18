#include "engine/engine_impl.h"

namespace bro::engine {

// --- Public accessors moved out-of-line for PIMPL isolation ---

float Engine::displayScale() const { return impl_->deviceScale_.ratio; }
float Engine::renderScale() const { return impl_->deviceScale_.render; }
int Engine::framePixelWidth() const { return impl_->deviceScale_.drawableW; }
int Engine::framePixelHeight() const { return impl_->deviceScale_.drawableH; }

render::VulkanContext* Engine::vulkanContext() const { return impl_->vulkanContext_.get(); }
render::SkiaGpu* Engine::skiaGpu() const { return impl_->skiaGpu_.get(); }
render::VulkanPresenter* Engine::vulkanPresenter() const { return impl_->vulkanPresenter_.get(); }

float Engine::pointerX() const { return impl_->lastMouseX_; }
float Engine::pointerY() const { return impl_->lastMouseY_; }

void Engine::setRemoteViewHost(RemoteViewHost* host) { impl_->remoteViewHost_ = host; }
RemoteViewHost* Engine::remoteViewHost() const { return impl_->remoteViewHost_; }

GameInput& Engine::gameInput() { return *impl_->gameInput_; }
const GameInput& Engine::gameInput() const { return *impl_->gameInput_; }
const InputAssistConfig& Engine::inputAssist() const { return impl_->inputAssist_; }
int Engine::pressedMouseButtons() const { return impl_->pressedButtons_; }
TouchInput& Engine::touch() { return *impl_->touch_; }

WindowHosts& Engine::windowHosts() { return *impl_->windowHosts_; }
const WindowHosts& Engine::windowHosts() const { return *impl_->windowHosts_; }

void Engine::requestPresent() { impl_->uiDirty_ = true; }

float Engine::getLastMouseX() const { return impl_->lastMouseX_; }
float Engine::getLastMouseY() const { return impl_->lastMouseY_; }
const std::string& Engine::resolvedCursor() const { return impl_->resolvedCursor_; }
bool Engine::isCursorVisible() const { return impl_->cursorVisible_; }
void Engine::setCursorVisible(bool v) { impl_->cursorVisible_ = v; }

bool Engine::hasPointerLock() const { return impl_->lockedElement_.get() != nullptr; }
dom::Element* Engine::pointerLockElement() const { return impl_->lockedElement_.get(); }
dom::Element* Engine::lockedElement() const { return impl_->lockedElement_.get(); }

bool Engine::pageVisible() const { return impl_->pageVisible_; }
bool Engine::isWindowFocused() const { return impl_->windowFocused_; }

dom::Document* Engine::document() const { return impl_->document_.get(); }
a11y::AccessibilityBridge* Engine::a11yBridge() const { return impl_->a11yBridge_.get(); }
render::Renderer* Engine::renderer() const { return impl_->renderer_.get(); }

void Engine::setTopLayerCloseRequestHandler(TopLayerCloseRequestFn fn) {
    impl_->topLayerCloseRequest_ = std::move(fn);
}

GpuCanvases& Engine::gpuCanvases() { return *impl_->gpuCanvases_; }
Iframes& Engine::iframes() { return *impl_->iframes_; }
const Iframes& Engine::iframes() const { return *impl_->iframes_; }

const std::string& Engine::pageUrl() const { return impl_->pageUrl_; }
void Engine::setDriverScriptRunning(bool on) { impl_->driverScriptRunning_ = on; }

void Engine::onFrame(std::function<void(double dtMs)> cb) {
    impl_->frameCallbacks_.push_back(std::move(cb));
}
void Engine::addFramePump(std::function<void()> pump) {
    impl_->framePumps_.push_back(std::move(pump));
}
void Engine::noteUserActivity() { impl_->lastUserActivityMs_ = activityClockMs(); }
double Engine::lastUserActivityMs() const { return impl_->lastUserActivityMs_; }
void Engine::addShutdownHook(std::function<void()> hook) {
    impl_->shutdownHooks_.push_back(std::move(hook));
}
void Engine::addBackgroundStopHook(std::function<void()> hook) {
    impl_->backgroundStopHooks_.push_back(std::move(hook));
}

const std::vector<std::string>& Engine::enabledPacks() const { return impl_->enabledPacks_; }
bool Engine::packsRestricted() const { return impl_->packsRestricted_; }

const broaudio::Engine* Engine::audioEngine() const { return impl_->audioEngine_.get(); }
broaudio::Engine* Engine::existingAudioEngine() const { return impl_->audioEngine_.get(); }
const AudioOutputPolicy& Engine::audioOutputPolicy() const { return impl_->audioOutputPolicy_; }
const VideoOutputPolicy& Engine::videoOutputPolicy() const { return impl_->videoOutputPolicy_; }
int Engine::soloedAudioGroup() const { return impl_->audioSoloGroup_; }
const AudioTimeline* Engine::existingAudioTimeline() const { return impl_->audioTimeline_.get(); }
WorldAudio* Engine::existingWorldAudio() const { return impl_->worldAudio_.get(); }
Captions& Engine::captions() { return impl_->captions_; }
bool Engine::panelGesture() const { return impl_->panelGesture_ > 0; }

const platform::PowerInfo& Engine::powerInfo() const { return impl_->power_; }
bool Engine::powerSaver() const { return impl_->powerSaver_; }
void Engine::setAppAlwaysOnTop(bool on) { impl_->appAlwaysOnTop_ = on; impl_->applyWindowOnTop(); }

const AudioInference* Engine::audioInference() const { return impl_->audioInference_.get(); }
AudioInference* Engine::existingAudioInference() const { return impl_->audioInference_.get(); }

SplashStatus& Engine::splash() { return *impl_->splash_; }
const SplashStatus& Engine::splash() const { return *impl_->splash_; }
SystemPanels& Engine::systemPanels() { return *impl_->systemPanels_; }
const SystemPanels& Engine::systemPanels() const { return *impl_->systemPanels_; }
Settings* Engine::settings() const { return impl_->settings_.get(); }
OverlayManager& Engine::overlays() { return *impl_->overlayMgr_; }

bool Engine::hasTestFailure() const { return impl_->testFailure_; }
void Engine::setTestFailure(bool f) { impl_->testFailure_ = f; }
void Engine::clearTestFailure() { impl_->testFailure_ = false; }

bool Engine::hdrOutput() const { return impl_->hdrOutput_; }

GizmoManager& Engine::gizmo() { return *impl_->gizmo_; }
const GizmoManager& Engine::gizmo() const { return *impl_->gizmo_; }
MenuBar& Engine::menuBar() { return impl_->menuBar_; }
const MenuBar& Engine::menuBar() const { return impl_->menuBar_; }

DisplayMode Engine::displayMode() const { return impl_->displayMode_; }
bool Engine::isDesktopShell() const { return impl_->desktopShell_; }

const std::vector<uint64_t>& Engine::appModuleHandles() const { return impl_->appModuleHandles_; }
void Engine::addAppModuleHandle(uint64_t handle) {
    if (handle) impl_->appModuleHandles_.push_back(handle);
}

platform::Window* Engine::window() const { return impl_->window_.get(); }
bool Engine::clickThrough() const { return impl_->clickThrough_; }
const std::vector<platform::WindowRect>& Engine::inputRegion() const { return impl_->inputRegion_; }

const std::string& Engine::appDir() const { return impl_->appDir_; }
const std::string& Engine::aotDir() const { return impl_->aotDir_; }
bool Engine::aotRequired() const { return impl_->aotRequired_; }
const std::string& Engine::aotBuildDir() const { return impl_->aotBuildDir_; }

const std::function<void(Engine&)>& Engine::installHostBindings() const { return impl_->installHostBindings_; }
const std::function<void(Engine&)>& Engine::installHostRootApis() const { return impl_->installHostRootApis_; }
const std::function<void()>& Engine::installWorkerHostBindings() const { return impl_->installWorkerHostBindings_; }
const std::function<void(uint64_t)>& Engine::onDropCompartment() const { return impl_->onDropCompartment_; }
const std::function<void()>& Engine::onShutdownForReload() const { return impl_->onShutdownForReload_; }

const util::AssetMounts& Engine::assetMounts() const { return impl_->assetMounts_; }
const AppManifest& Engine::manifest() const { return impl_->manifest_; }
dom::Element* Engine::hoveredElement() const { return impl_->hoveredElement_.get(); }

int Engine::viewportWidth() const { return impl_->viewportWidth_; }
int Engine::viewportHeight() const { return impl_->viewportHeight_; }
float Engine::viewportScrollY() const { return impl_->scrollY_; }
int Engine::contentWidth() const { auto i = contentInsets(); return impl_->viewportWidth_ - i.left - i.right; }
int Engine::contentHeight() const { auto i = contentInsets(); return impl_->viewportHeight_ - i.top - i.bottom; }

Inspector& Engine::inspector() { return *impl_->inspector_; }
const Inspector& Engine::inspector() const { return *impl_->inspector_; }

double Engine::perfFps() const { return impl_->frameStats_.statsFps; }
double Engine::perfFrameTimeMs() const { return impl_->frameStats_.statsFrameTimeMs; }
double Engine::perfJsMs() const { return impl_->frameStats_.phaseJsMs; }
double Engine::perfLayoutMs() const { return impl_->frameStats_.phaseLayoutMs; }
double Engine::perfRasterMs() const { return impl_->frameStats_.phaseRasterMs; }
double Engine::perfGpuMs() const { return impl_->frameStats_.phaseGpuMs; }
double Engine::perfDrawMs() const { return impl_->frameStats_.phaseDrawMs; }
const FrameStats& Engine::frameStats() const { return impl_->frameStats_; }

layout::PaintCacheStats Engine::paintCacheStats() const {
    return impl_->drawTraversal_ ? impl_->drawTraversal_->paintCacheStats() : layout::PaintCacheStats{};
}
layout::DrawTraversal::ScrollLayerStats Engine::scrollLayerStats() const {
    return impl_->drawTraversal_ ? impl_->drawTraversal_->scrollLayerStats() : layout::DrawTraversal::ScrollLayerStats{};
}
uint64_t Engine::scrollLayerRasters() const {
    return impl_->baseScrollLayers_.rasters() + impl_->captureScrollLayers_.rasters();
}
uint64_t Engine::pagePartialMismatch() const {
    return impl_->pagePartialMismatch_.load(std::memory_order_relaxed);
}
uint64_t Engine::pagePartialRasters() const {
    return impl_->pagePartialRasters_.load(std::memory_order_relaxed);
}
uint64_t Engine::placedLayers() const {
    return impl_->placedLayers_.load(std::memory_order_relaxed);
}
uint64_t Engine::placedRasters() const {
    return impl_->placedRasters_.load(std::memory_order_relaxed);
}
uint64_t Engine::pageWholeHistory() const {
    return impl_->pageWholeHistory_.load(std::memory_order_relaxed);
}
uint64_t Engine::pageWholeCover() const {
    return impl_->pageWholeCover_.load(std::memory_order_relaxed);
}
uint64_t Engine::pageWholeArea() const {
    return impl_->pageWholeArea_.load(std::memory_order_relaxed);
}
uint64_t Engine::rasterPassCount() const {
    return impl_->rasterPasses_.load(std::memory_order_relaxed);
}
double Engine::rasterPassMsTotal() const {
    return impl_->rasterUs_.load(std::memory_order_relaxed) / 1000.0;
}

FrameTrace& Engine::frameTrace() { return *impl_->frameTrace_; }
ControlServer& Engine::control() { return *impl_->control_; }
uint64_t Engine::frameNumber() const { return impl_->frameNumber_; }

void Engine::setSettingsObserver(SettingsObserver observer) {
    impl_->settingsObserver_ = std::move(observer);
}

EngineClock& Engine::clock() { return impl_->clock_; }
const EngineClock& Engine::clock() const { return impl_->clock_; }
dom::WebAnimationManager& Engine::webAnimationManager() { return impl_->webAnimationManager_; }

void Engine::requestServerStop() { impl_->serverStopRequested_ = true; }
double Engine::serverTickRate() const { return impl_->serverTickRate_; }
bool Engine::hasExplicitServerTickRate() const { return impl_->serverTickRateExplicit_; }
void Engine::setServerTickRate(double hz) {
    if (hz <= 0.0) {
        impl_->serverTickRateExplicit_ = false;
        impl_->serverTickRate_ = 60.0;
    } else {
        impl_->serverTickRateExplicit_ = true;
        impl_->serverTickRate_ = hz;
    }
}

layout::SkiaTextMetrics* Engine::textMetrics() const { return impl_->textMetrics_.get(); }
HostRuntimeBridge& Engine::hostBridge() const { return impl_->hostBridge(); }

} // namespace bro::engine
