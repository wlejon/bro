#pragma once

// ElTerminal: the replaced-element controller behind <terminal>.
//
// bro paints the element itself; script drives it (HTMLTerminalElement,
// docs/terminal-api.js). The emulator, its child process and the thread that
// joins them are a terminal::TermSession (src/terminal), and the drawing is a
// terminal::TermPainter. This header names neither, so dom/ and every other
// includer compile cleanly without pulling in terminal internals.
//
// The implementation is split by concern: el_terminal.cpp (font, layout,
// the child, keys, the per-frame pump), el_terminal_layer.cpp (the paint,
// recorded into the terminal's own compositor layer), el_terminal_mouse.cpp
// (selection, mouse reports, the wheel, links, the pointer shape),
// el_terminal_view.cpp (scrollback, search, selection and the other script
// calls), el_terminal_events.cpp (what the program says, as DOM events),
// el_terminal_theme.cpp (palette and colours from CSS and script) and
// el_terminal_park.cpp (a session parked across a reload, then adopted).
//
// Threads: everything here runs on the main thread except getContentSize(),
// which layout may call from its own thread (it only reads the font metrics,
// under a lock), and the layer's replay (raster thread; see TermLayer).

#include "dom/replaced_control.h"
#include "layout/box.h"
#include "render/renderer.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::dom { class Element; }
namespace bro::render { class CommandBuffer; class SkiaRenderer; }

namespace bro::layout {

struct TermLayer;

class ElTerminal : public dom::ReplacedControl {
public:
    explicit ElTerminal(render::Renderer* renderer);
    ~ElTerminal() override;

    dom::ControlKind kind() const override { return dom::ControlKind::Terminal; }
    void intrinsicSize(float& w, float& h, float /*maxWidth*/) override {
        getContentSize(w, h);
    }
    ElTerminal(const ElTerminal&) = delete;
    ElTerminal& operator=(const ElTerminal&) = delete;

    // Terminal support compiled in (always true).
    static bool available();

    void setElement(dom::Element* el) { elem_ = el; }
    dom::Element* element() const { return elem_; }

    // Intrinsic size: the `cols` x `rows` attributes (default 80 x 24) in
    // cells of the element's font. CSS width/height override it as for any
    // replaced element; the grid then follows the box (pump()).
    void getContentSize(float& w, float& h);

    // ---- the paint: the terminal's own layer (el_terminal_layer.cpp) --------
    // Process-unique, never recycled: what the layer break DrawTraversal
    // records names (render::TerminalLayerSource), resolved through byId().
    uint64_t layerId() const { return layerId_; }
    static ElTerminal* byId(uint64_t id);
    // The layer's shared state (command buffer, surfaces, published image).
    // The raster thread holds a reference while it replays, so a terminal
    // destroyed meanwhile leaves it valid until then.
    std::shared_ptr<TermLayer> layer() const;
    // Main thread: record the paint into the layer's command buffer when
    // anything shown changed since the last recording. True when it did.
    bool recordLayer(float scale);
    // Paints recorded so far (tests: a page change must not re-record a terminal).
    uint64_t layerRecords() const;
    // Every terminal's recordings, ever (bro.terminal.stats()).
    static uint64_t totalLayerRecords();
    // Draw straight into `renderer`, the content box at (x, y) (no layer:
    // sub-documents, system panels, promoted subtrees).
    void draw(render::Renderer* renderer, float x, float y, float w, float h);

    // ---- what the terminal asks of its host ---------------------------------
    // Installed once by the engine: the page's clipboard (the one
    // navigator.clipboard uses, headless too) and the OS opener (headless
    // never opens a link).
    struct Host {
        // `primary`: the X11 primary selection rather than the clipboard.
        std::function<bool(const std::string& text, bool primary)> writeClipboard;
        std::function<std::string(bool primary)> readClipboard;
        std::function<void(const std::string& target, const std::string& kind)> openLink;
        // Each pump first lets the session's parser thread catch up with what
        // it was handed (TermSession::settle), so a frame shows output fed,
        // scrolls and settings made before it. For headless runs on virtual
        // time, whose frames would otherwise race that thread.
        bool settleFrames = false;
    };
    static void setHost(Host host);
    static const Host& host();

    // ---- the child --------------------------------------------------------
    struct SpawnSpec {
        std::string command;  // empty: the platform's default shell
        std::vector<std::string> args;
        std::string cwd;
        std::vector<std::pair<std::string, std::string>> env;
        // In a bromux server's session that outlives this element (see
        // attach); `server` names the server (empty: the per-user default),
        // `name` is the session's display name.
        bool persistent = false;
        std::string server;
        std::string name;
    };
    // One process per element; after a detach, the element takes a new one
    // (the screen starts over).
    bool spawn(const SpawnSpec& spec, std::string* error);

    // ---- persistent sessions (el_terminal_mux.cpp) ------------------------
    // Attach to a session by id (from spawn({persistent}) here or anywhere,
    // or sessions()). Removing the element from the document, reloading the
    // page or destroying the element detaches; the program runs on.
    bool attach(uint64_t sessionId, const std::string& server, std::string* error);
    void detach();
    uint64_t sessionId() const;  // 0: not attached to a persistent session
    struct SessionInfo {
        uint64_t id = 0;
        std::string name, command, title, cwd;
        int64_t pid = 0;
        bool running = false;
        int exitCode = -1;
        int cols = 0, rows = 0;
        uint32_t clients = 0;
        double createdMs = 0;
    };
    static std::optional<std::vector<SessionInfo>> sessions(const std::string& server, std::string* error);
    static bool closeSession(const std::string& server, uint64_t id, std::string* error);
    static bool killServer(const std::string& server, std::string* error);
    static bool persistentAvailable();

    // ---- keeping a session across a reload (el_terminal_park.cpp) ---------
    // park(key) hands this element's session (its child, screen, scrollback,
    // selection, search, and the program's events not yet dispatched) to a
    // process-wide table under `key`, and leaves the element as if detached:
    // a fresh, empty session that may spawn, attach or adopt. The child runs
    // on and its output keeps being parsed. Meant for a `pagehide` handler.
    // False (with *error) when there is nothing to park or `key` is taken.
    bool park(const std::string& key, std::string* error);
    // adopt(key) takes the session parked under `key`, sized to this element,
    // which from then on is its terminal exactly as if it had spawned it.
    // False with *error empty: nothing is parked under `key`; with *error set:
    // this element runs a process, or the spawn gate refused.
    bool adopt(const std::string& key, std::string* error);
    // A parked session nobody adopts is ended (as a destroyed element's is)
    // at the first sweep that finds it has waited at least kParkGraceFrames
    // frames and kParkGraceMs since it was parked or, when a reload came
    // after that, since the reload's new page booted (restartParkedGrace).
    // Both, so a page restoring its terminals after an await or two in a
    // fast loop, or after a slow first frame, still finds them.
    static constexpr int kParkGraceFrames = 2;
    static constexpr double kParkGraceMs = 2000.0;
    static void sweepParked(double nowMs);  // once per frame (the engine's terminal pump)
    static void restartParkedGrace();        // the reload's new page has booted
    static void dropParked();                // engine shutdown: end every parked session
    static size_t parkedCount();
    bool write(std::string_view bytes);  // raw bytes to the child's input
    void feed(std::string_view output);  // bytes into the emulator, as if the child wrote them
    void kill();
    // The host took back the grant the program runs under (the app's
    // `spawn`): a `permissionrevoked` event ({ message }) and the message on
    // the screen, then the program is killed (its `exit` follows).
    void revoke(const std::string& message);
    int64_t pid() const;
    // The flight recorder's latency stamps (CLOCK_MONOTONIC ms, 0 = none
    // yet): when input last went to the program, and when the output in the
    // frame this terminal shows was parsed.
    double lastInputMs() const;
    double shownOutputMs() const;
    // When the newest frame not yet taken was published; 0 when there is none.
    double pendingOutputMs() const;
    bool running() const;
    bool exited() const;
    std::optional<int> exitCode() const;
    // The process that owns the terminal now (the shell at its prompt, the
    // program it runs): empty before spawn and after exit. A
    // "foregroundchange" event follows each change.
    struct ProcessInfo {
        int64_t pid = 0;
        std::string name;         // what it goes by ("vim", "cmd.exe")
        std::string path;         // its executable, "" when unreadable
        std::string commandLine;
    };
    std::optional<ProcessInfo> foregroundProcess() const;

    // ---- reads ------------------------------------------------------------
    int cols() const;
    int rows() const;
    std::string screenText() const;      // the live screen, trailing blank rows dropped
    std::string scrollbackText() const;  // history, oldest first
    std::string frameText() const;       // what is presented (the frame last drawn / to draw)
    std::string title() const;
    std::string cwd() const;             // OSC 7, as a path (terminal/term_cwd.h); "" before any
    std::string cwdUri() const;          // OSC 7 as the program sent it
    bool bracketedPaste() const;         // the program set mode 2004
    struct CursorInfo {
        int row = 0, col = 0;
        bool visible = true;
        bool blink = true;
        std::string shape = "block";  // "block" | "underline" | "bar"
    };
    CursorInfo cursor() const;
    // What spawn() runs with no command (%COMSPEC% / $SHELL).
    static std::string defaultShell();
    struct Metrics {
        float cellWidth = 0, cellHeight = 0;  // CSS px (snapped to device px)
        float baseline = 0;
        int pixelWidth = 0, pixelHeight = 0;  // one cell in device px
        float scale = 1;                      // the device scale they were measured at
    };
    Metrics metrics() const;

    // ---- input (the engine routes these while the element is focused) ----
    // A key press / release. True when the terminal took it (it was sent, or
    // is held for the text input that follows it); false leaves it to the
    // engine (it is nothing a terminal encodes).
    bool keyDown(int keycode, int scancode, int sdlMod, bool repeat);
    bool keyUp(int keycode, int scancode, int sdlMod);
    // The page cancelled a keydown: the text input it would make is not typed.
    void keyCancelled();
    // Committed text (typing, an IME commit).
    bool textInput(std::string_view text);
    // The IME composition (empty: none), drawn at the cursor.
    void setPreedit(std::string_view text);
    bool composing() const { return !preedit_.empty(); }
    bool paste(std::string_view text);   // bracketed when the program asked for it
    std::string selectionText() const;
    // The cursor cell in viewport coordinates (window CSS px), for the IME
    // candidate window. False before the first draw.
    bool caretRect(float& x, float& y, float& w, float& h) const;

    // ---- the mouse (el_terminal_mouse.cpp) -----------------------------------
    // Positions are in document CSS px (the element's absolute content box
    // is the grid's origin). `sdlMod` the held modifiers, `clicks` the
    // press's click count (2 = double click). True when the terminal used
    // the event (a selection gesture, a report to the program, a scroll).
    // Copy-on-select goes through Host::writeClipboard and a link click
    // raises `linkactivate` here; a middle-click paste is left to the engine
    // (its `paste` event), which reads the text from `pasteText`.
    struct MouseResult {
        bool handled = false;
        bool capture = false;        // keep routing moves and the release here
        std::optional<std::string> pasteText;  // middle click: paste this
    };
    MouseResult mouseDown(float docX, float docY, int button, int sdlMod, int clicks);
    MouseResult mouseMove(float docX, float docY, int sdlMod);
    MouseResult mouseUp(float docX, float docY, int button, int sdlMod);
    // `notches` > 0 scrolls up (towards history), the wheel's sign.
    bool wheel(float docX, float docY, float notches, int sdlMod);
    void mouseLeave();
    // The CSS cursor the pointer shows over the element right now.
    std::string pointerCursor(int sdlMod) const;
    // The program changed the pointer shape since the last call (OSC 22).
    bool takeCursorChanged();

    // ---- the view: scrollback, selection, search, links (el_terminal_view.cpp)
    struct Range {
        int64_t startRow = 0;
        int startCol = 0;
        int64_t endRow = 0;  // [start, end) between cell boundaries, absolute rows
        int endCol = 0;
    };
    struct ViewInfo {
        int64_t topRow = 0, firstRow = 0, screenTopRow = 0;
        int rows = 0;
        bool atBottom = true, altScreen = false;
    };
    ViewInfo viewInfo() const;
    enum class ScrollOp { Lines, Pages, Top, Bottom, ToRow, PreviousPrompt, NextPrompt };
    bool scroll(ScrollOp op, int64_t amount = 0);
    void selectRange(const Range& r);
    void selectAll();
    void clearSelection();
    bool selectOutput(std::optional<std::pair<int64_t, int>> cell);
    std::optional<Range> selectionRange() const;
    struct SearchQuery {
        std::string pattern;
        bool regex = false;
        std::string caseMode = "smart";  // "smart" | "sensitive" | "insensitive"
        bool wholeWord = false;
    };
    bool search(const SearchQuery& q, std::string* error);
    void clearSearch();
    std::optional<Range> searchNext(bool backward);
    struct SearchInfo {
        bool active = false, complete = false;
        size_t count = 0;
        std::optional<size_t> current;
        std::optional<Range> currentRange;
        std::string pattern;
    };
    SearchInfo searchInfo() const;
    struct Link {
        Range range;
        std::string kind, target, text;
    };
    std::optional<Link> linkAt(int64_t row, int col) const;
    std::string rangeText(const Range& r) const;
    struct Command {
        std::pair<int64_t, int> prompt;
        std::optional<std::pair<int64_t, int>> input, output, end;
        std::optional<int> exitCode;
        bool finished = false;
        std::string commandLine;
    };
    std::vector<Command> commands() const;
    // Inline images held (kitty graphics, sixel, iTerm2), both screens.
    struct ImageInfo {
        double count = 0, placements = 0, bytes = 0, limit = 0;
    };
    ImageInfo images() const;

    // ---- program requests answered by the page ------------------------------
    bool answerClipboard(uint64_t request, std::string_view text);
    bool denyClipboard(uint64_t request);
    std::string pointerShape() const;  // OSC 22, "" for none

    // ---- options and theme (el_terminal_theme.cpp) -----------------------------
    struct Options {
        bool copyOnSelect = false;
        bool middleClickPaste = false;   // default true on Linux (the X11 habit)
        bool scrollOnInput = true;
        bool boldIsBright = false;
        float minimumContrast = 1.0f;
        bool ligatures = false;
        std::string clipboard = "write";  // "deny" | "write" | "read-write"
        int wheelLines = 3;
        double imageMemoryLimit = 320.0 * 1024 * 1024;  // decoded image bytes (bropty's quota)
        double scrollback = 10000;        // history rows (bropty's scrollback_rows)
        // The cursor style the program's DECSCUSR 0 returns to.
        std::string cursorStyle = "block";  // "block" | "underline" | "bar"
        bool cursorBlink = true;
    };
    const Options& options() const { return options_; }
    void setOptions(const Options& o);
    // Colours as "#rrggbb" ("" = not set). What script sets wins over the
    // CSS custom properties (--terminal-foreground, --terminal-color-0 ...),
    // which win over the element's `color` / `background-color`.
    struct Theme {
        std::string foreground, background, cursor;
        std::string selection, match, currentMatch;  // overlays, any CSS colour with alpha
        std::array<std::string, 256> ansi;  // the 16 ANSI colours, then the 256-colour table
    };
    Theme theme() const;        // the resolved colours in effect
    // The palette the program sees: the theme's foreground, background,
    // cursor and ansi with the program's OSC 4 / 10 / 11 / 12 over them (the
    // overlay slots are left empty).
    Theme palette() const;
    void setTheme(const Theme& t);  // what script set ("" leaves a slot to CSS)
    const Theme& scriptTheme() const { return scriptTheme_; }

    // ---- the main loop ------------------------------------------------------
    // Once per frame on the main thread: follow the box (resize the grid and
    // the PTY, `resize` event), the focus (focus reports, the hollow cursor),
    // the newest frame, the blink phase, the program's events and the child's
    // exit (`exit` event). `scale` is the render scale (DeviceScale::render).
    // Returns whether the terminal's layer must be re-recorded.
    bool pump(double nowMs, bool focused, float scale);
    // How long after `nowMs` the terminal next repaints on its own (the
    // cursor's blink, a selection drag scrolling): +infinity when only new
    // output or input would change it.
    double nextRepaintInMs(double nowMs) const;

    // Every live controller (main thread).
    static void forEach(const std::function<void(ElTerminal&)>& fn);

    struct Impl;  // el_terminal_impl.h

private:
    void refreshFont();
    // Resize the grid (and the PTY) to the laid-out content box.
    void fitToBox();
    void refreshTheme();
    void flushDeferredKey();
    void dispatchEvents();
    void dispatchActivity();  // `activity`: the program's output since the last pump
    void autoScroll(double nowMs);
    // Ready the session for a spawn / attach: false (with *error) while one
    // runs, and for a spawn after a process ran here unless it was a
    // detached session; otherwise a used session is replaced by a fresh one
    // with this element's options and theme (el_terminal_mux.cpp).
    bool readySession(bool attaching, std::string* error);
    // The state that follows the session, reset for the one just installed
    // in Impl::session (a fresh one, or an adopted one); the element's
    // options and theme go to it.
    void resetForNewSession();
    // The element left the document: let go of a persistent session.
    void detachIfRemoved();

    render::Renderer* renderer_;
    dom::Element* elem_ = nullptr;
    std::unique_ptr<Impl> impl_;
    std::string preedit_;
    Options options_;
    Theme scriptTheme_;
    uint64_t layerId_ = 0;
};

} // namespace bro::layout
