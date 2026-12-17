#include "terminal/term_session.h"
#include "terminal/term_session_host.h"  // the delegate's complete type, for ~TermSession

#include "util/main_loop_wake.h"
#include "util/time.h"

#include <algorithm>
#include <cstdlib>

namespace bro::terminal {

double TermSession::nowMs() { return util::currentTimeMs(); }

namespace {

using Clock = std::chrono::steady_clock;

constexpr size_t kReadChunk = 16u << 10;

// The end of a synchronized update: DECRST 2026. Spelled with other modes in
// the same sequence (CSI ? 25;2026 l) it is not seen here, which only costs
// that update its early presentation: the end-of-slice check still sees the
// mode reset and publishes.
constexpr std::string_view kEsu = "\x1b[?2026l";

SpawnGate& spawnGate() {
    static SpawnGate g;
    return g;
}

} // namespace

void setSpawnGate(SpawnGate gate) { spawnGate() = std::move(gate); }

std::string checkSpawnGate(const std::string& what) {
    const SpawnGate& g = spawnGate();
    return g ? g(what) : std::string();
}

std::string defaultShell() {
#if defined(_WIN32)
    if (const char* c = std::getenv("COMSPEC"); c && *c) return c;
    return "cmd.exe";
#else
    if (const char* s = std::getenv("SHELL"); s && *s) return s;
    return "/bin/sh";
#endif
}

TermSession::TermSession(int cols, int rows, size_t scrollbackRows)
    : session_([&] {
          bropty::TerminalOptions o;
          o.cols = std::clamp(cols, 1, 1000);
          o.rows = std::clamp(rows, 1, 1000);
          o.scrollback_rows = scrollbackRows;
          return o;
      }()),
      readBuf_(std::make_unique<char[]>(kReadChunk)),
      cols_(std::clamp(cols, 1, 1000)),
      rows_(std::clamp(rows, 1, 1000)) {
    localView_ = std::make_unique<bropty::TerminalView>(session_.terminal());
    view_ = localView_.get();
    src_ = &view_->source();
    host_ = makeHost();
    session_.set_delegate(hostDelegate());
    // A first frame before the thread exists, so a terminal that never gets a
    // process still paints its (empty) screen.
    if (view_->publish(channel_)) framesPublished_.fetch_add(1, std::memory_order_relaxed);
    thread_ = std::thread([this] { threadMain(); });
}

TermSession::~TermSession() {
    stop_.store(true, std::memory_order_release);
    wake();
    if (thread_.joinable()) thread_.join();
    // A persistent session is let go, not stopped: it runs on in its server.
    detach();
    {
        std::lock_guard<std::mutex> g(mu_);
        mux_.reset();
    }
    // Outside every lock: teardown is bounded but may take the grace periods,
    // and the PTY's threads call wake() until they are joined.
    std::shared_ptr<bropty::IPtyProcess> pty;
    {
        std::lock_guard<std::mutex> g(mu_);
        pty = pty_;
    }
    if (pty) pty->terminate();
    std::lock_guard<std::mutex> g(mu_);
    session_.set_delegate(nullptr);
}

bool TermSession::spawn(const SpawnOptions& opts, std::string* error) {
    if (std::string refused = checkSpawnGate("start " + (opts.command.empty() ? defaultShell() : opts.command) +
                                             " in a terminal");
        !refused.empty()) {
        if (error) *error = refused;
        return false;
    }
    std::shared_ptr<bropty::IPtyProcess> pty;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (pty_ || mux_) {
            if (error) *error = "this terminal already has a process";
            return false;
        }
        bropty::PtyConfig cfg;
        cfg.command = opts.command.empty() ? defaultShell() : opts.command;
        cfg.args = opts.args;
        cfg.cwd = opts.cwd;
        cfg.env = opts.env;
        const bropty::Terminal& t = session_.terminal();
        cfg.size.cols = t.cols();
        cfg.size.rows = t.rows();
        cfg.size.pixel_width = t.cols() * std::max(0, t.cell_pixel_width());
        cfg.size.pixel_height = t.rows() * std::max(0, t.cell_pixel_height());
        pty = bropty::create_pty();
        pty->set_wakeup([this] { wake(); });
        if (!pty->spawn(cfg)) {
            if (error) *error = pty->last_error();
            return false;
        }
        pty_ = pty;
        session_.attach_pty(pty);
        pid_.store(pty->pid(), std::memory_order_relaxed);
        spawned_.store(true, std::memory_order_release);
    }
    wake();
    return true;
}

std::optional<int> TermSession::exitCode() const {
    if (!haveExitCode_.load(std::memory_order_acquire)) return std::nullopt;
    return exitCode_.load(std::memory_order_relaxed);
}

void TermSession::kill() {
    std::shared_ptr<bropty::IPtyProcess> pty;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (mux_) muxKill();
        pty = pty_;
    }
    if (pty) pty->terminate();
    wake();
}

bool TermSession::write(std::string_view bytes) {
    bool sent;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (mux_) sent = muxWrite(bytes);
        else if (!pty_ || exited()) return false;
        else sent = pty_->write(bytes) == bytes.size();
    }
    if (sent) noteInput();
    return sent;
}

void TermSession::feed(std::string_view output) {
    {
        std::lock_guard<std::mutex> g(mu_);
        if (mux_) {  // into the server's emulator (protocol 2.1)
            muxFeed(output);
            return;
        }
        feedSplitting(output, Clock::now());
        bytesParsed_.fetch_add(output.size(), std::memory_order_relaxed);
    }
    wake();
}

// Input that reached the program brings a scrolled-back view home (when
// scrollOnInput is on): called under mu_, returns whether the view moved.
bool TermSession::snapOnInput(bool sent) {
    if (!sent || !scrollOnInput_.load(std::memory_order_relaxed) || view_->at_bottom()) return false;
    view_->scroll_to_bottom();
    return true;
}

bool TermSession::sendKey(const bropty::KeyEvent& ev) {
    bool sent, moved;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (mux_) sent = muxSendKey(ev);
        else if (!pty_ || exited()) return false;
        else sent = session_.send_key(ev);
        moved = snapOnInput(sent);
    }
    if (sent) noteInput();  // wakes the parser, which presents a moved view too
    else if (moved) wake();
    return sent;
}

bool TermSession::sendText(std::string_view text) {
    bool sent, moved;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (mux_) sent = muxSendText(text, /*paste=*/false);
        else if (!pty_ || exited()) return false;
        else sent = session_.send_text(text);
        moved = snapOnInput(sent);
    }
    if (sent) noteInput();
    else if (moved) wake();
    return sent;
}

bool TermSession::paste(std::string_view text) {
    bool sent, moved;
    {
        std::lock_guard<std::mutex> g(mu_);
        if (mux_) sent = muxSendText(text, /*paste=*/true);
        else if (!pty_ || exited()) return false;
        else sent = session_.paste(text);
        moved = snapOnInput(sent);
    }
    if (sent) noteInput();
    else if (moved) wake();
    return sent;
}

bool TermSession::focus(bool focused) {
    std::lock_guard<std::mutex> g(mu_);
    if (mux_) return muxFocus(focused);
    if (!pty_ || exited()) return false;
    return session_.focus(focused);
}

bool TermSession::resize(int cols, int rows, int cellPxW, int cellPxH) {
    cols = std::clamp(cols, 1, 1000);
    rows = std::clamp(rows, 1, 1000);
    if (cellPxW > 0) cellPxW = std::min(cellPxW, 1024);
    if (cellPxH > 0) cellPxH = std::min(cellPxH, 1024);
    bool changed = false;
    {
        std::lock_guard<std::mutex> g(mu_);
        bropty::Terminal& t = session_.terminal();
        if (cols != t.cols() || rows != t.rows()) {
            session_.resize(cols, rows);
            changed = true;
        }
        // Only on a change: the pixel size reaches the PTY's window size too,
        // and the element calls this every frame.
        if (cellPxW > 0 && cellPxH > 0 && (cellPxW != cellPxW_ || cellPxH != cellPxH_)) {
            session_.set_cell_pixel_size(cellPxW, cellPxH);
            cellPxW_ = cellPxW;
            cellPxH_ = cellPxH;
        }
        cols_.store(t.cols(), std::memory_order_relaxed);
        rows_.store(t.rows(), std::memory_order_relaxed);
        // A persistent session's grid is the server's: ask for this size.
        if (mux_ && (changed || cellPxW_ != muxCellW_ || cellPxH_ != muxCellH_ || !muxSized_)) {
            muxResize(t.cols(), t.rows(), cellPxW_, cellPxH_);
            muxCellW_ = cellPxW_;
            muxCellH_ = cellPxH_;
            muxSized_ = true;
        }
    }
    if (changed) wake();
    return changed;
}

std::string TermSession::screenText() const {
    std::lock_guard<std::mutex> g(mu_);
    const bropty::RowSource& s = *src_;
    std::vector<std::string> lines;
    lines.reserve(size_t(s.rows()));
    for (int y = 0; y < s.rows(); ++y) lines.push_back(s.row_at(s.screen_top_row() + y).text());
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i) out.push_back('\n');
        out += lines[i];
    }
    return out;
}

std::string TermSession::scrollbackText() const {
    std::lock_guard<std::mutex> g(mu_);
    if (mux_) return muxScrollbackText();
    const bropty::Terminal& t = session_.terminal();
    std::string out;
    const size_t n = t.history_rows();
    for (size_t i = 0; i < n; ++i) {
        if (i) out.push_back('\n');
        out += t.history_text(i);
    }
    return out;
}

bropty::CursorState TermSession::cursor() const {
    std::lock_guard<std::mutex> g(mu_);
    return src_->cursor();
}

bropty::Modes TermSession::modes() const {
    std::lock_guard<std::mutex> g(mu_);
    return src_->modes();
}

std::string TermSession::title() const {
    std::lock_guard<std::mutex> g(mu_);
    if (mux_) return muxTitle();
    return session_.terminal().title();
}

uint32_t TermSession::kittyKeyboardFlags() const {
    std::lock_guard<std::mutex> g(mu_);
    if (mux_) return muxKittyFlags();
    return session_.terminal().kitty_keyboard_flags();
}

std::string TermSession::selectionText() const {
    std::lock_guard<std::mutex> g(mu_);
    const bropty::Selection& sel = view_->selection();
    return sel.active() ? sel.text() : std::string();
}

void TermSession::select(bropty::RowRange range) {
    {
        std::lock_guard<std::mutex> g(mu_);
        if (range.empty()) view_->selection().clear();
        else view_->selection().select_range(range);
    }
    wake();
}

std::shared_ptr<const bropty::Frame> TermSession::acquireFrame() {
    auto f = channel_.acquire();
    // After the take, against maybePublish's store of the debt (it checks
    // the channel again after storing it).
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (publishOwed_.exchange(false, std::memory_order_acq_rel)) wake();
    return f;
}

bool TermSession::settle(std::chrono::milliseconds budget) {
    const uint64_t want = wakesAsked_.load();
    std::unique_lock<std::mutex> lk(wakeMu_);
    return servedCv_.wait_for(lk, budget,
                              [&] { return wakesServed_ >= want || stop_.load(std::memory_order_acquire); });
}

TermSession::Stats TermSession::stats() const noexcept {
    Stats s;
    s.bytesParsed = bytesParsed_.load(std::memory_order_relaxed);
    s.framesPublished = framesPublished_.load(std::memory_order_relaxed);
    s.syncHolds = syncHolds_.load(std::memory_order_relaxed);
    s.syncTimeouts = syncTimeouts_.load(std::memory_order_relaxed);
    s.lastInputMs = lastInputMs_.load(std::memory_order_relaxed);
    s.lastPublishMs = lastPublishMs_.load(std::memory_order_relaxed);
    return s;
}

// ---------------------------------------------------------------------------
// The parser thread

void TermSession::wake() {
    // The PTY's reader calls this for every chunk it buffers: coalesce, so a
    // flood costs one notification per drain rather than one per read.
    wakesAsked_.fetch_add(1);
    if (wakePending_.exchange(true)) return;
    {
        std::lock_guard<std::mutex> g(wakeMu_);
        wakeFlag_ = true;
    }
    wakeCv_.notify_one();
}

void TermSession::threadMain() {
    Clock::time_point foregroundAt{};
    auto earliest = [](Clock::time_point& until, Clock::time_point t) {
        if (t != Clock::time_point{} && (until == Clock::time_point{} || t < until)) until = t;
    };
    while (!stop_.load(std::memory_order_acquire)) {
        // Sleep until woken, until a held synchronized update times out,
        // until an image animation's next frame is due, or until the
        // foreground process is next to be checked.
        Clock::time_point until{};
        {
            std::lock_guard<std::mutex> g(mu_);
            if (syncActive_ && !syncTimedOut_) until = syncSince_ + kSyncTimeout;
            earliest(until, advanceAnimations(Clock::now()));
        }
        earliest(until, foregroundAt);
        {
            std::unique_lock<std::mutex> lk(wakeMu_);
            auto ready = [this] { return wakeFlag_ || stop_.load(std::memory_order_acquire); };
            if (until != Clock::time_point{}) wakeCv_.wait_until(lk, until, ready);
            else wakeCv_.wait(lk, ready);
            wakeFlag_ = false;
        }
        wakePending_.store(false);
        if (stop_.load(std::memory_order_acquire)) break;
        const uint64_t parsedBefore = bytesParsed_.load(std::memory_order_relaxed);

        // Drain in slices, letting go of the lock between them so input and
        // resizes from the main thread get in.
        for (;;) {
            // Every wake asked for by now is served by this slice: it parses
            // and publishes after it (settle()). One coalesced into a wake
            // already pending found wakePending_ set before the store above,
            // so it is counted here.
            const uint64_t serving = wakesAsked_.load();
            bool published = false;
            bool more;
            {
                std::lock_guard<std::mutex> g(mu_);
                more = parseSlice(Clock::now(), published);
                // A search works back through history in budgeted steps,
                // between slices of output, until it has matched it all.
                bropty::Search& search = view_->search();
                if (search.active() && !search.complete() && !search.waiting()) {
                    if (search.step(kSearchStep) && !search.complete()) more = true;
                    maybePublish(Clock::now(), /*onlyIfConsumed=*/true);
                }
            }
            {
                std::lock_guard<std::mutex> g(wakeMu_);
                wakesServed_ = serving;
            }
            servedCv_.notify_all();
            if (!more || stop_.load(std::memory_order_acquire)) break;
            std::this_thread::yield();
        }
        // Exited, every byte parsed: the PTY is let go now, not when the
        // element is (a removed <terminal> waits for collection, and each one
        // kept a master and a kqueue: macOS's 511 ran out). terminate() on an
        // exited child signals nothing; outside mu_, as it joins the PTY's
        // threads, which wake() this one. Not on Windows, where terminate()
        // also ends the child's job, and what it started lives as long as
        // the session.
#if !defined(_WIN32)
        if (exited() && !ptyReleased_) {
            ptyReleased_ = true;
            std::shared_ptr<bropty::IPtyProcess> pty;
            {
                std::lock_guard<std::mutex> g(mu_);
                pty = pty_;
            }
            if (pty) pty->terminate();
        }
#endif
        const bool activity = fgPoke_.exchange(false, std::memory_order_relaxed) ||
                              bytesParsed_.load(std::memory_order_relaxed) != parsedBefore;
        foregroundAt = pollForeground(Clock::now(), activity);
    }
}

Clock::time_point TermSession::advanceAnimations(Clock::time_point now) {
    bropty::Terminal& t = session_.terminal();
    const uint64_t before = t.change_count();
    const uint64_t nowMs =
        uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
    const uint64_t wait = t.advance_animations(nowMs);
    // A frame changed: show it (once the renderer has taken the last frame,
    // like output; what is owed is paid when it does).
    if (t.change_count() != before) maybePublish(now, /*onlyIfConsumed=*/true);
    if (wait == UINT64_MAX) return {};
    return now + std::chrono::milliseconds(std::min<uint64_t>(wait, 60000));
}

TermSession::ImageStats TermSession::imageStats() const {
    std::lock_guard<std::mutex> g(mu_);
    if (mux_) return muxImageStats();
    const bropty::Terminal& t = session_.terminal();
    ImageStats s;
    for (bool alt : {false, true}) {
        const bropty::ImageLayer& l = t.images(alt);
        s.images += l.image_count();
        s.placements += l.placements().size();
    }
    s.bytes = t.image_bytes();
    s.limit = t.graphics_options().storage_limit;
    return s;
}

void TermSession::setImageMemoryLimit(size_t bytes) {
    {
        std::lock_guard<std::mutex> g(mu_);
        session_.terminal().set_image_storage_limit(bytes);
    }
    wake();
}

bool TermSession::parseSlice(Clock::time_point now, bool& published) {
    if (mux_) return muxPump(now, published);
    const Clock::time_point deadline = now + kSliceTime;
    bool pending = false;
    if (pty_) {
        // Moves a paste larger than the PTY's input queue along (bropty
        // keeps the rest in the Session's outbox); reads nothing.
        bropty::Session::UpdateBudget flushOnly;
        flushOnly.max_bytes = 0;
        session_.update(flushOnly);

        size_t total = 0;
        for (;;) {
            const size_t n = pty_->read_nonblocking(readBuf_.get(), kReadChunk);
            if (n == 0) break;
            feedSplitting(std::string_view(readBuf_.get(), n), now);
            total += n;
            if (Clock::now() >= deadline) break;
        }
        bytesParsed_.fetch_add(total, std::memory_order_relaxed);
        pending = pty_->available() > 0;
    }
    // Publish only once the renderer has taken the last frame: a flood then
    // builds at most one frame per frame drawn, not one per slice (which
    // spent most of the parser's time building frames nobody saw). What is
    // not published now is owed, and paid as soon as the renderer takes the
    // frame it has (acquireFrame), so the final state is never left behind.
    published = maybePublish(Clock::now(), /*onlyIfConsumed=*/true);

    // Exited = all output parsed AND the status collected. On POSIX the pty's
    // EOF (every slave descriptor closed) can come before bropty's waiter has
    // the child's status; the PTY's wakeup fires again when it does.
    if (pty_ && !pending && !exited() && pty_->eof()) {
        if (auto code = pty_->exit_code()) {
            exitCode_.store(*code, std::memory_order_relaxed);
            haveExitCode_.store(true, std::memory_order_release);
            exited_.store(true, std::memory_order_release);
        }
    }
    return pending;
}

void TermSession::feedSplitting(std::string_view chunk, Clock::time_point now) {
    (void)now;
    size_t start = 0;
    for (size_t i = 0; i < chunk.size(); ++i) {
        const char c = chunk[i];
        if (c == kEsu[size_t(esuMatch_)]) {
            if (++esuMatch_ == int(kEsu.size())) {
                esuMatch_ = 0;
                const bool wasSync = src_->modes().synchronized_output;
                const std::string_view piece = chunk.substr(start, i + 1 - start);
                const bool hadBsu = wasSync || piece.find("\x1b[?2026h") != std::string_view::npos;
                session_.feed(piece);
                start = i + 1;
                // Only bypass frame throttling when this sequence actually
                // closed an active DEC 2026 synchronized-output block.
                if (hadBsu && !src_->modes().synchronized_output) {
                    maybePublish(Clock::now(), /*onlyIfConsumed=*/false);
                }
            }
        } else {
            esuMatch_ = (c == kEsu[0]) ? 1 : 0;
        }
    }
    if (start < chunk.size()) session_.feed(chunk.substr(start));
}

bool TermSession::maybePublish(Clock::time_point now, bool onlyIfConsumed) {
    // Detached, the view is not the session's any more: the last frame stays.
    if (detached()) return false;
    const bool sync = src_->modes().synchronized_output;
    if (sync) {
        if (!syncActive_) {
            syncActive_ = true;
            syncTimedOut_ = false;
            syncSince_ = now;
            syncHolds_.fetch_add(1, std::memory_order_relaxed);
        }
        if (now - syncSince_ < kSyncTimeout) return false;
        if (!syncTimedOut_) {
            syncTimedOut_ = true;
            syncTimeouts_.fetch_add(1, std::memory_order_relaxed);
        }
    } else {
        syncActive_ = false;
        syncTimedOut_ = false;
    }
    if (onlyIfConsumed && channel_.has_new()) {
        // The renderer has not taken the last frame yet: building another
        // now would only replace it unseen. Owe it instead; acquireFrame()
        // wakes this thread to pay once the renderer takes the one it has.
        publishOwed_.store(true, std::memory_order_relaxed);
        // The renderer may have taken it between the check and the store,
        // and found nothing owed: then nobody would pay, and the newest
        // state would wait for the next output (a fed image that stayed on
        // the screen). Look again after the store; acquireFrame() looks at
        // the debt after its take, so one of the two sees the other.
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (channel_.has_new()) return false;
    }
    publishOwed_.store(false, std::memory_order_relaxed);
    if (!view_->publish(channel_)) return false;
    lastPublishMs_.store(nowMs(), std::memory_order_relaxed);
    framesPublished_.fetch_add(1, std::memory_order_relaxed);
    util::wakeMainLoop();
    return true;
}

} // namespace bro::terminal
