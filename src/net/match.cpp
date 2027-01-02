#include "net/match.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::net {

namespace {

// A packet: magic, kind, body, and a sum over all of it. The sum is against
// damage; keeping strangers out is the connection's business.
constexpr uint8_t kMagic[4] = {'B', 'R', 'M', '1'};
enum Kind : uint8_t { kFrames = 1, kState = 2 };
enum Flag : uint8_t { kFromHost = 1, kNeedState = 2 };
constexpr size_t kSum = 8;
constexpr uint32_t kMostFrames = 240;     // of one player in one packet
constexpr uint32_t kKeptHashes = 64;
constexpr uint32_t kRepeatMs = 50;
constexpr uint32_t kStateWaitMs = 1000, kStateWaitMostMs = 8000;
constexpr uint32_t kHeardLatelyMs = 1000;
constexpr uint32_t kPostpone = 60;

uint64_t sumOf(std::span<const uint8_t> bytes) {
    uint64_t h = 1469598103934665603ull;
    for (uint8_t b : bytes) h = (h ^ b) * 1099511628211ull;
    return h;
}

struct Writer {
    std::vector<uint8_t> b;
    void num(uint64_t v, int bytes) { for (int i = 0; i < bytes; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i))); }
    void u8(uint32_t v) { num(v, 1); }
    void u16(uint32_t v) { num(v, 2); }
    void u32(uint32_t v) { num(v, 4); }
    void text(const std::string& s) { u8(static_cast<uint32_t>(s.size())); b.insert(b.end(), s.begin(), s.end()); }
};

struct Reader {
    std::span<const uint8_t> b;
    size_t at = 0;
    bool ok = true;
    uint64_t num(size_t bytes) {
        if (!ok || b.size() - at < bytes) { ok = false; return 0; }
        uint64_t v = 0;
        for (size_t i = 0; i < bytes; ++i) v |= static_cast<uint64_t>(b[at + i]) << (8 * i);
        at += bytes;
        return v;
    }
    uint32_t u8() { return static_cast<uint32_t>(num(1)); }
    uint32_t u16() { return static_cast<uint32_t>(num(2)); }
    uint32_t u32() { return static_cast<uint32_t>(num(4)); }
    std::string text() {
        const size_t n = u8();
        if (!ok || b.size() - at < n) { ok = false; return {}; }
        std::string s(reinterpret_cast<const char*>(b.data() + at), n);
        at += n;
        return s;
    }
};

Writer begin(Kind kind) {
    Writer w;
    w.b.assign(kMagic, kMagic + 4);
    w.u8(kind);
    return w;
}

std::vector<uint8_t> finish(Writer& w) {
    w.num(sumOf(w.b), kSum);
    return std::move(w.b);
}

// One player's settled or entered inputs in a row, equal ones counted together.
struct Run {
    uint32_t player = 0, first = 0;
    uint32_t real = 0;
    int32_t realValue = 0;
    std::vector<int32_t> values;
};

void writeRun(Writer& w, const Run& r) {
    w.u8(r.player); w.u32(r.first); w.u32(r.real); w.u32(static_cast<uint32_t>(r.realValue));
    w.u8(static_cast<uint32_t>(r.values.size()));
    for (size_t i = 0; i < r.values.size();) {
        size_t n = 1;
        while (i + n < r.values.size() && r.values[i + n] == r.values[i]) ++n;
        w.u8(static_cast<uint32_t>(n)); w.u32(static_cast<uint32_t>(r.values[i]));
        i += n;
    }
}

bool readRun(Reader& in, uint32_t players, Run& r) {
    r.player = in.u8(); r.first = in.u32(); r.real = in.u32(); r.realValue = static_cast<int32_t>(in.u32());
    const uint32_t count = in.u8();
    if (!in.ok || r.player >= players || r.first == 0 || count > kMostFrames || r.first > UINT32_MAX - kMostFrames) return false;
    while (r.values.size() < count) {
        const uint32_t n = in.u8();
        const auto v = static_cast<int32_t>(in.u32());
        if (!in.ok || n == 0 || n > count - r.values.size()) return false;
        r.values.insert(r.values.end(), n, v);
    }
    return true;
}

}  // namespace

Match::Match(const MatchConfig& config, MatchGame& game) : cfg_(config), game_(&game) {
    cfg_.players = std::clamp<uint32_t>(cfg_.players, 1, kMatchPlayers);
    cfg_.me = std::min(cfg_.me, cfg_.players - 1);
    cfg_.settle = std::max<uint32_t>(cfg_.settle, 1);
    cfg_.window = std::max(cfg_.window, 2 * cfg_.settle);
    cfg_.history = std::max(cfg_.history, 2 * cfg_.window);
    cfg_.delayMax = std::min(std::max(cfg_.delayMax, cfg_.delayMin), cfg_.window / 2);
    cfg_.delayMin = std::min(cfg_.delayMin, cfg_.delayMax);
    cfg_.catchUp = std::max<uint32_t>(cfg_.catchUp, 2);
    cfg_.hashEvery = std::max<uint32_t>(cfg_.hashEvery, 1);
    cfg_.frameMs = std::max(cfg_.frameMs, 1.0);
    delay_ = cfg_.delayMin;
    farBehind_ = 2 * cfg_.window;
    hashes_[0] = game_->keep(0);
}

void Match::addPeer(uint32_t peer) {
    links_[peer] = Link{};
    links_[peer].order = nextOrder_++;
}

void Match::removePeer(uint32_t peer) { links_.erase(peer); }

// --- inputs ---------------------------------------------------------------------

Match::Row& Match::row(uint32_t frame) {
    while (rowBase_ + rows_.size() <= frame) rows_.emplace_back();
    return rows_[frame - rowBase_];
}

const Match::Row* Match::findRow(uint32_t frame) const {
    return frame >= rowBase_ && frame - rowBase_ < rows_.size() ? &rows_[frame - rowBase_] : nullptr;
}

int32_t Match::guess(uint32_t player, uint32_t frame) const {
    return frame - real_[player] <= cfg_.hold ? realValue_[player] : 0;
}

int32_t Match::valueFor(uint32_t frame, uint32_t player) const {
    if (frame <= final_[player] || (player == cfg_.me && frame <= mineTop_)) {
        if (const Row* r = findRow(frame)) return r->value[player];
    }
    return guess(player, frame);
}

bool Match::inputAt(uint32_t frame, uint32_t player, int32_t& out) const {
    if (frame < rowBase_ || player >= cfg_.players) return false;
    out = valueFor(frame, player);
    return true;
}

uint32_t Match::allSettled() const {
    return *std::min_element(final_.begin(), final_.begin() + cfg_.players);
}

// --- running ----------------------------------------------------------------------

/// Runs `frame` on the state before it, which is live.
bool Match::run(uint32_t frame) {
    Row& r = row(frame);
    for (uint32_t p = 0; p < cfg_.players; ++p) r.used[p] = valueFor(frame, p);
    if (!game_->tick(std::span<const int32_t>(r.used.data(), cfg_.players), frame)) {
        game_->restore(frame - 1);
        now_ = frame - 1;
        failed_ = true;
        return false;
    }
    const std::string hash = game_->keep(frame);
    if (frame % cfg_.hashEvery == 0) hashes_[frame] = hash;
    now_ = frame;
    return true;
}

/// Runs again from the first frame that was run with an input it should not have had.
bool Match::repair() {
    failed_ = false;
    const uint32_t top = now_;
    for (uint32_t f = clean_ + 1; f <= top; ++f) {
        const Row& r = row(f);
        bool same = true;
        for (uint32_t p = 0; p < cfg_.players && same; ++p) same = r.used[p] == valueFor(f, p);
        if (same) continue;
        game_->restore(f - 1);
        ++rollbacks_;
        for (; f <= top; ++f) {
            if (!run(f)) break;
            ++rerun_;
        }
        break;
    }
    clean_ = std::max(clean_, std::min(allSettled(), now_));
    game_->forgetBefore(clean_);
    // Those not settled yet have still to be compared.
    while (hashes_.size() > kKeptHashes && hashes_.begin()->first < clean_) hashes_.erase(hashes_.begin());
    checkHash();
    const uint32_t keepFrom = cfg_.host ? (now_ > cfg_.history ? now_ - cfg_.history : 0) : clean_;
    while (rowBase_ < std::min(keepFrom, clean_) && !rows_.empty()) { rows_.pop_front(); ++rowBase_; }
    return !failed_;
}

std::string Match::settledHash(uint32_t frame) const {
    const auto it = hashes_.find(frame);
    return frame <= clean_ && it != hashes_.end() ? it->second : std::string();
}

/// Compares the host's hash once this side has the same frame settled.
void Match::checkHash() {
    if (hostHash_.empty() || hostHashFrame_ > clean_) return;
    const std::string mine = settledHash(hostHashFrame_);
    if (!mine.empty() && mine != hostHash_ && !need_) {
        need_ = true;
        divergedAt_ = hostHashFrame_;
        ++diverged_;
        events_.push_back({MatchEvent::Diverged, links_.empty() ? 0 : links_.begin()->first, hostHashFrame_});
    }
    hostHash_.clear();
}

/// The host has waited long enough for what frames before `next - settle` were:
/// they were what everybody played with.
void Match::settleSilent(uint32_t next) {
    if (next <= cfg_.settle) return;
    const uint32_t through = std::min(next - cfg_.settle, now_);
    for (uint32_t p = 0; p < cfg_.players; ++p) {
        while (final_[p] < through) {
            Row& r = row(++final_[p]);
            r.value[p] = r.used[p];
        }
    }
}

/// Steps may pass over an input that repeats the last one; a new one only when it keeps coming.
bool Match::mayDrop(int32_t input) {
    if (input == valueFor(mineTop_, cfg_.me) || ++postponed_ > kPostpone) {
        postponed_ = 0;
        return true;
    }
    return false;
}

uint32_t Match::framesToRun(int32_t input) {
    if (cfg_.host) return 1;
    const uint32_t most = clean_ + cfg_.window;
    if (!heardHost_ || now_ >= most) return 0;
    const double behind = static_cast<double>(nowMs_) / cfg_.frameMs + clockLead_ - now_;
    if (behind < -2.0 && mayDrop(input)) return 0;
    if (behind <= 3.0) return 1;
    return std::min({static_cast<uint32_t>(std::min(behind, 1e6)), cfg_.catchUp, most - now_});
}

/// Enters `input` for the frame it takes effect in, `delay` after the last one now run.
void Match::schedule(int32_t input, uint32_t frames) {
    const uint32_t last = now_ + frames, top = last + delay_;
    // With the delay just gone down there is an input for that frame already.
    if (mineTop_ >= top && !mayDrop(input)) row(++mineTop_).value[cfg_.me] = input;
    while (mineTop_ < top) {
        const uint32_t f = ++mineTop_;
        // Frames that are caught up with had no input of their own.
        const int32_t v = f < last ? guess(cfg_.me, f) : input;
        row(f).value[cfg_.me] = v;
    }
    if (cfg_.host) {
        final_[cfg_.me] = real_[cfg_.me] = mineTop_;
        realValue_[cfg_.me] = row(mineTop_).value[cfg_.me];
    }
}

double Match::rtt() const {
    double most = 0;
    for (const auto& [peer, l] : links_) {
        if (l.hasRtt && nowMs_ - l.heardMs <= kHeardLatelyMs) most = std::max(most, l.rttMs);
    }
    return most;
}

/// Half the way there and back is hidden behind the delay, within what is allowed.
void Match::adaptDelay() {
    if (now_ < delayAt_ + cfg_.delayEvery) return;
    const auto wanted = static_cast<uint32_t>(std::lround(std::min(rtt() / (2 * cfg_.frameMs), 1e6)));
    const uint32_t target = std::clamp(wanted, cfg_.delayMin, cfg_.delayMax);
    if (target == delay_) return;
    delay_ += target > delay_ ? 1 : -1;
    delayAt_ = now_;
}

uint32_t Match::step(int32_t input, uint64_t nowMs) {
    nowMs_ = nowMs;
    uint32_t ran = 0;
    if (repair()) {
        adaptDelay();
        const uint32_t frames = framesToRun(input);
        if (frames > 0) schedule(input, frames);
        for (; ran < frames; ++ran) {
            if (cfg_.host) settleSilent(now_ + 1);
            if (!run(now_ + 1)) break;
        }
    }
    waiting_ = ran == 0;
    sendAll();
    return ran;
}

void Match::poll(uint64_t nowMs) {
    nowMs_ = nowMs;
    repair();
    for (auto& [peer, l] : links_) {
        if (nowMs_ - l.sentMs >= kRepeatMs) send(peer, l);
    }
}

MatchStats Match::stats() const {
    return {now_, clean_, delay_, rtt(), waiting_, need_, rollbacks_, rerun_, diverged_, restored_, refused_};
}

// --- telling --------------------------------------------------------------------------

void Match::sendAll() {
    for (auto& [peer, l] : links_) send(peer, l);
}

void Match::send(uint32_t peer, Link& l) {
    Writer w = begin(kFrames);
    w.u8((cfg_.host ? kFromHost : 0) | (need_ ? kNeedState : 0));
    w.u8(cfg_.me);
    w.u8(cfg_.players);
    w.u32(now_);
    w.u32(static_cast<uint32_t>(nowMs_));
    w.u32(l.theirClock);
    w.u32(l.heard ? static_cast<uint32_t>(nowMs_ - l.heardMs) : UINT32_MAX);
    w.u32(cfg_.host ? l.restored : restored_);
    std::vector<Run> runs;
    const auto add = [&](uint32_t p, uint32_t from, uint32_t to) {
        Run r{p, std::max(from, rowBase_), real_[p], realValue_[p], {}};
        for (uint32_t f = r.first; f <= to && r.values.size() < kMostFrames; ++f) r.values.push_back(row(f).value[p]);
        if (!r.values.empty()) runs.push_back(std::move(r));
    };
    if (cfg_.host) {
        // The newest hash all of it is behind: `clean_` is settled, whoever has it.
        const uint32_t at = clean_ / cfg_.hashEvery * cfg_.hashEvery;
        w.u32(at);
        w.text(settledHash(at));
        if (l.heard) for (uint32_t p = 0; p < cfg_.players; ++p) add(p, l.has[p] + 1, final_[p]);
    } else {
        w.u32(divergedAt_);
        w.text("");
        for (uint32_t p = 0; p < cfg_.players; ++p) w.u32(final_[p]);
        add(cfg_.me, final_[cfg_.me] + 1, mineTop_);
    }
    w.u8(static_cast<uint32_t>(runs.size()));
    for (const Run& r : runs) writeRun(w, r);
    l.sentMs = nowMs_;
    out_.push_back({peer, false, finish(w)});
}

void Match::sendState(uint32_t peer, Link& l) {
    l.stateWaitMs = std::clamp(l.stateWaitMs * 2, kStateWaitMs, kStateWaitMostMs);
    l.stateAtMs = nowMs_ + l.stateWaitMs;
    Writer w = begin(kState);
    w.u8(cfg_.players);
    w.u32(clean_);
    for (uint32_t p = 0; p < cfg_.players; ++p) {
        // The last real input may be a later one than this state's.
        const uint32_t at = std::min(real_[p], clean_);
        const Row* r = findRow(at);
        w.u32(at);
        w.u32(static_cast<uint32_t>(r ? r->value[p] : at == real_[p] ? realValue_[p] : 0));
    }
    const std::vector<uint8_t> state = game_->pack(clean_);
    w.b.insert(w.b.end(), state.begin(), state.end());
    out_.push_back({peer, true, finish(w)});
}

// --- hearing --------------------------------------------------------------------------

bool Match::receive(uint32_t peer, std::span<const uint8_t> bytes, uint64_t nowMs) {
    nowMs_ = nowMs;
    const auto it = links_.find(peer);
    if (it == links_.end()) return false;
    bool good = false;
    if (bytes.size() > 5 + kSum && std::memcmp(bytes.data(), kMagic, 4) == 0) {
        Reader tail{bytes.subspan(bytes.size() - kSum)};
        const auto body = bytes.first(bytes.size() - kSum);
        if (tail.num(kSum) == sumOf(body)) {
            if (body[4] == kFrames) good = takeFrames(peer, it->second, body.subspan(5));
            if (body[4] == kState && !cfg_.host) good = takeState(peer, body.subspan(5));
        }
    }
    if (!good) ++refused_;
    return good;
}

bool Match::takeFrames(uint32_t peer, Link& l, std::span<const uint8_t> body) {
    Reader in{body};
    const uint32_t flags = in.u8(), player = in.u8(), players = in.u8(), theirNow = in.u32();
    const uint32_t clock = in.u32(), echo = in.u32(), echoAge = in.u32();
    const uint32_t restored = in.u32(), hashFrame = in.u32();
    const std::string hash = in.text();
    const bool fromHost = (flags & kFromHost) != 0;
    if (!in.ok || players != cfg_.players || player >= players || player == cfg_.me || fromHost == cfg_.host) return false;
    std::array<uint32_t, kMatchPlayers> has{};
    if (!fromHost) for (uint32_t p = 0; p < players; ++p) has[p] = in.u32();
    std::vector<Run> runs(in.u8());
    for (Run& r : runs) if (!readRun(in, players, r)) return false;
    if (!in.ok || in.at != body.size()) return false;

    // An old packet, or one twice, does no harm: it says less of the same.
    l.heard = true;
    l.player = player;
    l.heardMs = nowMs_;
    l.theirClock = clock;
    if (echoAge != UINT32_MAX) {
        const double sample = static_cast<double>(static_cast<uint32_t>(nowMs_) - echo) - echoAge;
        if (sample >= 0 && sample < 60000) {
            l.rttMs = l.hasRtt ? l.rttMs + 0.2 * (sample - l.rttMs) : sample;
            l.hasRtt = true;
        }
    }

    if (cfg_.host) {
        for (const auto& [other, o] : links_) {
            if (other != peer && o.heard && o.player == player && o.order > l.order) return true;
        }
        l.has = has;
        l.restored = restored;
        for (const Run& r : runs) {
            if (r.player != player || r.first > final_[player] + 1) continue;
            for (size_t i = 0; i < r.values.size(); ++i) {
                const uint32_t f = r.first + static_cast<uint32_t>(i);
                if (f <= final_[player]) continue;
                if (f > now_ + cfg_.window) break;
                row(f).value[player] = r.values[i];
                final_[player] = real_[player] = f;
                realValue_[player] = r.values[i];
            }
        }
        if (flags & kNeedState) {
            if (hashFrame && hashFrame != l.toldDiverged) {
                l.toldDiverged = hashFrame;
                ++diverged_;
                events_.push_back({MatchEvent::Diverged, peer, hashFrame});
            }
            if (nowMs_ >= l.stateAtMs) sendState(peer, l);
        } else {
            l.stateAtMs = 0;
            l.stateWaitMs = 0;
        }
        return true;
    }

    const double lead = theirNow + l.rttMs / (2 * cfg_.frameMs) - static_cast<double>(nowMs_) / cfg_.frameMs;
    if (!heardHost_ || std::abs(lead - clockLead_) > 8) clockLead_ = lead;
    else clockLead_ += 0.1 * (lead - clockLead_);
    heardHost_ = true;
    hostNow_ = std::max(hostNow_, theirNow);
    for (const Run& r : runs) {
        uint32_t& final = final_[r.player];
        if (r.first > final + 1) {
            // The host does not remember what is between, or has yet to hear that this side went back.
            if (restored == restored_) need_ = true;
            continue;
        }
        for (size_t i = 0; i < r.values.size(); ++i) {
            const uint32_t f = r.first + static_cast<uint32_t>(i);
            if (f <= final) continue;
            row(f).value[r.player] = r.values[i];
            final = f;
        }
        if (r.real <= final) { real_[r.player] = r.real; realValue_[r.player] = r.realValue; }
    }
    mineTop_ = std::max(mineTop_, final_[cfg_.me]);
    if (hostNow_ > now_ && hostNow_ - now_ > farBehind_) need_ = true;
    if (hostNow_ <= now_ + cfg_.window) farBehind_ = 2 * cfg_.window;
    // One that waits to be compared is not replaced, or a side that lags would never compare any.
    if (hostHash_.empty() && !hash.empty() && hashFrame > 0) { hostHash_ = hash; hostHashFrame_ = hashFrame; }
    return true;
}

/// Goes on from the host's settled state. This player's own inputs after it stand.
bool Match::takeState(uint32_t peer, std::span<const uint8_t> body) {
    if (!need_) return true;  // one that was asked for twice
    Reader in{body};
    const uint32_t players = in.u8(), frame = in.u32();
    std::array<uint32_t, kMatchPlayers> real{};
    Inputs value{};
    if (players != cfg_.players) return false;
    for (uint32_t p = 0; p < players; ++p) { real[p] = in.u32(); value[p] = static_cast<int32_t>(in.u32()); }
    if (!in.ok || frame == UINT32_MAX || !game_->unpack(body.subspan(in.at), frame)) return false;

    const uint64_t nextFrame = static_cast<uint64_t>(frame) + 1u;
    if (nextFrame > static_cast<uint64_t>(rowBase_) + rows_.size()) {
        rows_.clear();
        rowBase_ = static_cast<uint32_t>(nextFrame);
    }
    while (!rows_.empty() && rowBase_ <= frame) { rows_.pop_front(); ++rowBase_; }
    // A state older than what was settled here: the host tells those frames again, and what
    // was pressed since may not have reached it yet.
    if (static_cast<uint64_t>(rowBase_) > nextFrame &&
        static_cast<uint64_t>(rowBase_) - nextFrame > cfg_.history) {
        rows_.clear();
        rowBase_ = static_cast<uint32_t>(nextFrame);
        mineTop_ = frame;
    }
    while (static_cast<uint64_t>(rowBase_) > nextFrame) { rows_.emplace_front(); --rowBase_; }
    mineTop_ = std::max(mineTop_, frame);
    now_ = clean_ = frame;
    final_.fill(frame);
    real_ = real;
    realValue_ = value;
    hashes_.clear();
    const std::string hash = game_->keep(frame);
    if (frame % cfg_.hashEvery == 0) hashes_[frame] = hash;
    game_->forgetBefore(frame);
    hostHash_.clear();
    need_ = false;
    divergedAt_ = 0;
    // Getting it took this long, and would again.
    farBehind_ = 2 * std::max(cfg_.window, hostNow_ > frame ? hostNow_ - frame : 0);
    ++restored_;
    events_.push_back({MatchEvent::Restored, peer, frame});
    return true;
}

}  // namespace bro::net
