#pragma once

#include "engine/system_document.h"

#include <string>
#include <vector>

namespace bro::layout { class ShapedTextMetrics; }

namespace bro::engine {

class Engine;

/// The system panels (system/*.html: the perf HUD, settings, menu bar,
/// inspector, splash, status): found at startup, each built the first time it
/// is shown, which of them is shown, and their documents' styles, layout and
/// animations. Engine draws them (recordSystemPanelLayers) and routes their input
/// (system_panels_input.cpp).
class SystemPanels {
public:
    explicit SystemPanels(Engine& engine);
    ~SystemPanels();
    SystemPanels(const SystemPanels&) = delete;
    SystemPanels& operator=(const SystemPanels&) = delete;

    // In order: the app's own system/ first, then the shared one, the splash
    // last (it draws over the rest, and is hit tested first).
    std::vector<SystemDocument>& docs() { return docs_; }
    const std::vector<SystemDocument>& docs() const { return docs_; }

    // Find every panel (none is built yet).
    void init();
    void destroy();
    // Build a panel: parse it, run its scripts, lay it out.
    void load(SystemDocument& doc);
    // Build the panels shown since the last call.
    void loadVisible();

    bool visible(const SystemDocument& doc) const;
    // Any panel is shown.
    bool anyVisible() const;
    // A panel's document while the panel is not shown. Its
    // requestAnimationFrame callbacks wait until it is, as a hidden page's do
    // on the web: a panel that animates a canvas nobody rasterizes would
    // otherwise record into it forever.
    bool isHidden(const dom::Document* doc) const;

    bool perfVisible() const { return perfVisible_; }
    bool settingsVisible() const { return settingsVisible_; }
    void togglePerf();
    void toggleSettings();
    /// Show the preferences at `panel` ("privacy"; "" for the one last shown).
    /// False, and nothing shown, when there is no such panel.
    bool openSettings(const std::string& panel);
    // Make `name` the shown panel of its group (a settings tab).
    void show(const std::string& name);
    const std::string& activePanel() const { return activePanel_; }

    // Top of a frame: build what was asked for, tick the splash, the shown
    // panels' animations, and deliver their events.
    void tick(double nowMs);
    // Hand the shown panels' canvases' commands to the raster thread.
    void stageCanvases();
    // Restyle and lay out the shown panels that changed.
    void layout(layout::ShapedTextMetrics& metrics);
    // The viewport changed: every built panel follows it, and hears
    // __onResize.
    void resize(int w, int h);
    // Call `window.<hook>()` in each built panel whose name or group is
    // `who` (every built panel for an empty `who`).
    void notify(const std::string& who, const char* hook);

    // The panels need drawing again.
    bool dirty() const { return dirty_; }
    void markDirty() { dirty_ = true; }
    void clearDirty() { dirty_ = false; }
    // For a control context, which raises it as its control changes.
    bool* dirtyFlag() { return &dirty_; }

private:
    void loadDir(const std::string& systemDir);
    void scanDir(const std::string& baseDir, const std::string& relPath);

    Engine& engine_;
    std::vector<SystemDocument> docs_;
    bool perfVisible_ = false;
    bool settingsVisible_ = false;
    std::string activePanel_;
    bool dirty_ = true;
};

} // namespace bro::engine
