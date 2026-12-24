// The promises of bro::net::Match, tried on the code itself:
//
//   same game       with everybody's inputs in, all players are in one state
//   nothing lost    an input reaches the game, whatever the network drops
//   nothing made up a guess gives way to the input that was entered
//   never apart     games that come to differ are found, told of and joined again
//   not too far     a game keeps within what it can go back over
//   recovers        when the network does, everybody plays on, nobody asked
//   delay goes      what a slow network added to the delay is taken off again
//   joins exact     a late player gets the game the others have
//   no harm         damaged, repeated, late or foreign packets change nothing
//   nobody waits    a player who is away holds up nobody else
//   steady          nothing is run again, asked for or added that need not be
//
// Every run ends in the same way: the network is made good, everybody plays on
// for a while, and then all of it has to be true. An independent game replays
// the inputs the host settled, frame by frame, and says what the state must be.
//
//   bro_match_promises [part [seed]]    a part by its name, or all of them

#include "net/match.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>

using namespace bro::net;

namespace {

std::string gWhere;

[[noreturn]] void broken(const std::string& promise, const std::string& how) {
    std::printf("BROKEN  %s: %s\n        in %s\n", promise.c_str(), how.c_str(), gWhere.c_str());
    std::fflush(stdout);
    std::_Exit(1);
}
#define PROMISE(name, cond, how) do { if (!(cond)) broken(name, how); } while (0)
std::string s(uint64_t v) { return std::to_string(v); }

uint64_t nextState(uint64_t x, const int32_t* in, uint32_t players, uint32_t frame) {
    for (uint32_t p = 0; p < players; ++p) x = (x ^ (static_cast<uint32_t>(in[p]) + 0x9e37u * (p + 1))) * 1099511628211ull;
    return x + frame;
}

// The smallest game whose state tells every input and its order.
struct Game final : MatchGame {
    uint64_t live = 7;
    uint32_t at = 0;
    std::map<uint32_t, uint64_t> kept;
    int failIn = -1;
    bool tick(std::span<const int32_t> in, uint32_t frame) override {
        PROMISE("same game", frame == at + 1, "frame " + s(frame) + " was run on the state of " + s(at));
        if (failIn >= 0 && failIn-- == 0) { live ^= 0xbad; return false; }
        live = nextState(live, in.data(), static_cast<uint32_t>(in.size()), frame);
        at = frame;
        return true;
    }
    std::string keep(uint32_t frame) override { kept[frame] = live; at = frame; return s(live); }
    void restore(uint32_t frame) override {
        const auto it = kept.find(frame);
        PROMISE("not too far", it != kept.end(), "went back to frame " + s(frame) + ", which is not kept");
        live = it->second;
        at = frame;
    }
    void forgetBefore(uint32_t frame) override { kept.erase(kept.begin(), kept.lower_bound(frame)); }
    std::vector<uint8_t> pack(uint32_t frame) override {
        const auto it = kept.find(frame);
        PROMISE("joins exact", it != kept.end(), "asked for the state of " + s(frame) + ", which is not kept");
        std::vector<uint8_t> b(8);
        std::memcpy(b.data(), &it->second, 8);
        return b;
    }
    bool unpack(std::span<const uint8_t> b, uint32_t frame) override {
        if (b.size() != 8) return false;
        std::memcpy(&live, b.data(), 8);
        at = frame;
        return true;
    }
};

struct Flying { std::vector<uint8_t> bytes; bool reliable; uint64_t due; };

struct Side {
    Game game;
    Match match;
    std::map<uint32_t, int32_t> entered;  // what was pressed, by the frame it was first run in
    uint32_t told = 0, restored = 0;
    Side(const MatchConfig& c) : match(c, game) {}
    // `match` points at `game`, so a copy would play the original's game.
    Side(const Side&) = delete;
};

// Peer ids: a client's is 100 + its place, the host's is 1.
struct Play {
    MatchConfig cfg;
    std::vector<std::unique_ptr<Side>> sides;
    std::map<std::pair<size_t, size_t>, std::deque<Flying>> net;
    uint64_t ms = 1000;
    uint32_t truthAt = 0;
    uint64_t truth = 7;

    Play(MatchConfig c, uint32_t playing) : cfg(c) { for (uint32_t p = 0; p < playing; ++p) join(p); }

    size_t join(uint32_t player) {
        MatchConfig c = cfg;
        c.me = player;
        c.host = sides.empty();
        sides.push_back(std::make_unique<Side>(c));
        const size_t i = sides.size() - 1;
        if (i > 0) { sides[0]->match.addPeer(100 + static_cast<uint32_t>(i)); sides[i]->match.addPeer(1); }
        return i;
    }

    uint32_t statesSent = 0;
    bool clientsLied = false;  // to the clients, so nothing is asked of them
    void collect(size_t i, uint64_t delay = 0) {
        for (auto& p : sides[i]->match.takePackets()) statesSent += p.reliable, net[{i, i == 0 ? p.peer - 100 : 0}].push_back({std::move(p.bytes), p.reliable, ms + delay});
        for (const auto& e : sides[i]->match.takeEvents()) ++(e.kind == MatchEvent::Diverged ? sides[i]->told : sides[i]->restored);
        check(i);
    }

    uint32_t step(size_t i, int32_t input) {
        Side& a = *sides[i];
        const uint32_t before = a.match.stats().frame;
        const uint32_t ran = a.match.step(input, ms);
        for (uint32_t f = before + 1; f <= a.match.stats().frame; ++f) {
            int32_t v = 0;
            if (a.match.inputAt(f, a.match.config().me, v)) a.entered.emplace(f, v);
        }
        collect(i);
        return ran;
    }

    bool give(size_t to, size_t from, const std::vector<uint8_t>& b) {
        const bool took = sides[to]->match.receive(from == 0 ? 1 : 100 + static_cast<uint32_t>(from), b, ms);
        collect(to);
        return took;
    }

    /// What has to hold at every moment.
    void check(size_t i) {
        if (clientsLied && i > 0) return;
        const Match& m = sides[i]->match;
        const MatchStats st = m.stats();
        PROMISE("not too far", st.frame <= st.settled + cfg.window, "frame " + s(st.frame) + " with " + s(st.settled) + " settled");
        PROMISE("not too far", sides[i]->game.kept.size() <= cfg.window + 1, s(sides[i]->game.kept.size()) + " states kept");
        PROMISE("same game", sides[i]->game.at == st.frame, "the live state is another frame's");
        if (i == 0) {
            // The host's settled inputs give the one true game.
            for (; truthAt < st.settled; ++truthAt) {
                int32_t in[kMatchPlayers] = {};
                for (uint32_t p = 0; p < cfg.players; ++p) PROMISE("same game", m.inputAt(truthAt + 1, p, in[p]), "the host forgot a settled input");
                truth = nextState(truth, in, cfg.players, truthAt + 1);
            }
            const auto it = sides[0]->game.kept.find(st.settled);
            PROMISE("same game", it != sides[0]->game.kept.end() && it->second == truth, "the host's settled state is not what its inputs give, frame " + s(st.settled));
            return;
        }
        const Match& host = sides[0]->match;
        for (uint32_t p = 0; p < cfg.players; ++p) {
            const uint32_t have = m.settledFor(p);
            PROMISE("nothing made up", have <= host.settledFor(p), "a player has more settled than the host");
            int32_t mine = 0, theirs = 0;
            if (have && m.inputAt(have, p, mine) && host.inputAt(have, p, theirs)) PROMISE("nothing made up", mine == theirs, "settled input differs at " + s(have));
        }
    }

    /// The network turns good, and everybody plays on. `was`: what they press.
    void settleDown(uint32_t frames, const std::function<int32_t(size_t)>& press, const std::function<bool(size_t)>& away = [](size_t) { return false; }) {
        for (uint32_t n = 0; n < frames; ++n) {
            ms += 16 + n % 3 / 2;
            for (size_t i = 0; i < sides.size(); ++i) if (!away(i)) step(i, press(i));
            for (auto& [way, q] : net) {
                auto now = std::exchange(q, {});
                if (!away(way.second)) for (auto& f : now) give(way.second, way.first, f.bytes);
            }
        }
    }

    /// Everybody is in one game and nobody waits. Without `hurt`, no input may differ from what was entered.
    void closing(bool hurt, uint32_t from = 0) {
        const MatchStats h = sides[0]->match.stats();
        for (size_t i = 0; i < sides.size(); ++i) {
            const Match& m = sides[i]->match;
            const MatchStats st = m.stats();
            const std::string who = "player " + s(i);
            PROMISE("recovers", !st.restoring && !st.waiting, who + " still " + (st.waiting ? "waits" : "restores") + " at " + s(st.frame) + " of " + s(h.frame));
            PROMISE("recovers", st.frame + 6 >= h.frame && st.frame <= h.frame + 6, who + " is at " + s(st.frame) + ", the host at " + s(h.frame));
            PROMISE("recovers", st.settled + 8 >= st.frame, who + " has settled " + s(st.settled) + " of " + s(st.frame));
            const uint32_t f = std::min(st.settled, h.settled) / cfg.hashEvery * cfg.hashEvery;
            PROMISE("same game", !m.settledHash(f).empty() && m.settledHash(f) == sides[0]->match.settledHash(f), who + " is in another game at " + s(f));
            PROMISE("steady", st.diverged == sides[i]->told && st.restored == sides[i]->restored, who + " counts other than it was told");
            if (hurt) continue;
            PROMISE("never apart", st.diverged == 0, who + " was told of a difference that was not there");
            for (const auto& [frame, v] : sides[i]->entered) {
                int32_t got = 0;
                if (frame < from || frame > h.settled || !sides[0]->match.inputAt(frame, m.config().me, got)) continue;
                PROMISE("nothing lost", got == v, who + " pressed " + std::to_string(v) + " in frame " + s(frame) + ", the game had " + std::to_string(got));
            }
        }
    }
};

MatchConfig small() {
    MatchConfig c;
    c.window = 6; c.settle = 3; c.hold = 2; c.history = 12; c.delayMax = 2; c.delayEvery = 2; c.catchUp = 3; c.hashEvery = 2;
    return c;
}

// --- every order of a few things ------------------------------------------------------

// From several beginnings, every sequence of `depth` things that can happen to two
// players, each followed by the good ending. What can happen: a step of either with
// either input, and for either way the oldest packet arriving, being lost, or
// arriving twice with the newest first.
void everyOrder(uint32_t depth) {
    static constexpr uint32_t kThings = 10;
    uint64_t runs = 0, total = 1;
    for (uint32_t i = 0; i < depth; ++i) total *= kThings;
    for (int beginning = 0; beginning < 5; ++beginning) {
        for (uint64_t code = 0; code < total; ++code) {
            Play g(small(), 2);
            gWhere = "every order, beginning " + s(beginning) + ", sequence " + s(code);
            const auto still = [](size_t) { return 0; };
            if (beginning == 1) g.settleDown(5, [](size_t i) { return static_cast<int32_t>(i); });
            if (beginning == 2) { g.settleDown(4, still); for (int k = 0; k < 7; ++k) { g.ms += 16; g.step(0, k & 1); } g.net.clear(); }
            if (beginning == 3) { g.settleDown(4, still); for (int k = 0; k < 9; ++k) { g.ms += 16; g.step(1, k & 1); } g.net.clear(); }
            if (beginning == 4) { for (int k = 0; k < 16; ++k) { g.ms += 16; g.step(0, k & 1); } g.net.clear(); }
            uint64_t c = code;
            for (uint32_t d = 0; d < depth; ++d, c /= kThings) {
                const auto thing = static_cast<uint32_t>(c % kThings);
                g.ms += 5;
                if (thing < 4) { g.ms += 11; g.step(thing & 1, thing >> 1); continue; }
                const size_t from = thing & 1;
                auto& q = g.net[{from, 1 - from}];
                if (q.empty()) continue;
                const uint32_t how = (thing - 4) / 2;
                const Flying f = how == 2 ? q.back() : q.front();
                if (how == 2) q.pop_back(); else q.pop_front();
                if (how != 1) g.give(1 - from, from, f.bytes);
                if (how == 2) g.give(1 - from, from, f.bytes);
            }
            g.settleDown(30, [](size_t i) { return static_cast<int32_t>(i + 1); });
            g.closing(true);
            ++runs;
        }
    }
    std::printf("ok  every order: %llu runs\n", static_cast<unsigned long long>(runs));
}

// --- long games on bad networks ---------------------------------------------------------

struct Weather { double loss = 0, twice = 0, damage = 0; uint32_t delay = 0, jitter = 0; };

/// One frame of everybody's time. `cut(i)`: nothing passes to or from player i now.
void frame(Play& g, std::mt19937_64& rng, const Weather& w, const std::function<bool(size_t)>& cut,
           const std::function<bool(size_t)>& away, const std::function<int32_t(size_t)>& press) {
    const auto chance = [&](double p) { return static_cast<double>(rng() % 1000000) < p * 1e6; };
    g.ms += 16 + rng() % 2;
    for (size_t i = 0; i < g.sides.size(); ++i) if (!away(i)) g.step(i, press(i));
    for (auto& [way, q] : g.net) {
        const size_t player = std::max(way.first, way.second);
        std::vector<Flying> now;
        std::deque<Flying> later;
        for (auto& f : q) {
            if (f.due <= g.ms - 0 && f.due < 1ull << 40) {  // just sent: the network decides its fate
                if (!f.reliable && (cut(player) || chance(w.loss))) continue;
                f.due = (1ull << 40) + g.ms + w.delay + (w.jitter ? rng() % w.jitter : 0);
                if (chance(w.twice)) later.push_back({f.bytes, f.reliable, f.due + 20});
            }
            if (f.due <= (1ull << 40) + g.ms && !(f.reliable && cut(player)) && !away(way.second)) now.push_back(std::move(f));
            else later.push_back(std::move(f));
        }
        q = std::move(later);
        for (auto& f : now) {
            if (chance(w.damage)) {
                auto bad = f.bytes;
                if (rng() & 1) bad.resize(rng() % bad.size());
                else bad[rng() % bad.size()] ^= static_cast<uint8_t>(1u << (rng() % 8));
                PROMISE("no harm", !g.give(way.second, way.first, bad), "a damaged packet was taken");
            }
            g.give(way.second, way.first, f.bytes);
        }
    }
}

const auto kNever = [](size_t) { return false; };

MatchConfig usual(std::mt19937_64& rng, uint32_t players) {
    MatchConfig c;
    c.players = players;
    c.hashEvery = rng() % 3 == 0 ? 1 : 15;
    if (rng() & 1) { c.window = 32; c.settle = 12; c.hold = 6; c.history = 200; }
    return c;
}

/// What a person's hands do: a button held for a while, sometimes a tap of one frame.
struct Hands {
    std::mt19937_64* rng;
    std::vector<int32_t> held = std::vector<int32_t>(kMatchPlayers, 0);
    int32_t operator()(size_t i) {
        if ((*rng)() % 12 == 0) held[i] = static_cast<int32_t>((*rng)() % 5) - 1;
        return (*rng)() % 40 == 0 ? 77 : held[i];
    }
};

void badNetwork(uint64_t seed) {
    std::mt19937_64 rng(seed);
    const uint32_t players = 2 + rng() % 3;
    MatchConfig c = usual(rng, players);
    c.window = 128; c.settle = 64; c.history = 3600;
    Play g(c, players);
    Hands hands{&rng};
    Weather w{(rng() % 30) / 100.0, 0.05, 0.02, static_cast<uint32_t>(rng() % 60), static_cast<uint32_t>(rng() % 40)};
    // Drops shorter than the host's patience: not one input may go missing.
    const uint64_t cutFrom = 60 + rng() % 200, cutFor = rng() % 40;
    uint64_t n = 0;
    for (; n < 500; ++n) frame(g, rng, w, [&](size_t i) { return i == 1 && n >= cutFrom && n < cutFrom + cutFor; }, kNever, std::ref(hands));
    g.settleDown(60, std::ref(hands));
    g.closing(false);
    for (size_t i = 1; i < g.sides.size(); ++i) PROMISE("recovers", g.sides[i]->restored == 0, "needed the whole state after a short drop");
}

void longSilence(uint64_t seed) {
    std::mt19937_64 rng(seed);
    const uint32_t players = 3;
    const MatchConfig c = usual(rng, players);
    Play g(c, players);
    Hands hands{&rng};
    const Weather w{(rng() % 15) / 100.0, 0.05, 0.02, static_cast<uint32_t>(rng() % 40), static_cast<uint32_t>(rng() % 30)};
    const uint64_t from = 60 + rng() % 60, length = 60 + rng() % 900;
    const bool asleep = rng() & 1;  // the whole computer, or just its network
    uint32_t waited = 0;
    for (uint64_t n = 0; n < from + length + 100; ++n) {
        const bool out = n >= from && n < from + length;
        const uint32_t was = g.sides[2]->match.stats().frame;
        frame(g, rng, w, [&](size_t i) { return i == 1 && out && !asleep; }, [&](size_t i) { return i == 1 && out && asleep; }, std::ref(hands));
        if (n > 50) waited = g.sides[2]->match.stats().frame == was ? waited + 1 : 0;
        PROMISE("nobody waits", waited < 12, "a player stood still while another was away, frame " + s(was));
        PROMISE("nobody waits", g.sides[0]->match.stats().frame == n + 1, "the host stood still");
        if (n == from + length - 1 && length > c.settle + c.hold + 10) {
            int32_t v = 1;
            g.sides[0]->match.inputAt(static_cast<uint32_t>(n), 1, v);
            PROMISE("nothing made up", v == 0, "a player long away still presses something");
        }
    }
    g.settleDown(40, std::ref(hands));
    g.closing(true);
    const auto& back = *g.sides[1];
    int32_t mine = 0;
    const uint32_t f = back.match.stats().settled;
    g.sides[0]->match.inputAt(f, 1, mine);
    PROMISE("recovers", back.entered.count(f) && back.entered.at(f) == mine, "who came back is not heard");
}

void lateJoin(uint64_t seed) {
    std::mt19937_64 rng(seed);
    const MatchConfig c = usual(rng, 3);
    Play g(c, 2);
    Hands hands{&rng};
    const Weather w{(rng() % 15) / 100.0, 0.05, 0.02, static_cast<uint32_t>(rng() % 40), static_cast<uint32_t>(rng() % 30)};
    const uint64_t before = 1 + rng() % 700;
    for (uint64_t n = 0; n < before; ++n) frame(g, rng, w, kNever, kNever, std::ref(hands));
    g.join(2);
    if (rng() & 1) g.join(1);  // and one whose computer was started again, for the player it was
    const bool again = g.sides.size() == 4;
    for (uint64_t n = 0; n < 300; ++n) frame(g, rng, w, kNever, [&](size_t i) { return again && i == 1; }, std::ref(hands));
    if (again) { g.sides[0]->match.removePeer(101); g.sides.erase(g.sides.begin() + 1); }
    if (again) {
        // Places moved down by one, and with them who is who on the wire.
        for (size_t i = 1; i < 3; ++i) { g.sides[0]->match.removePeer(101 + static_cast<uint32_t>(i)); }
        for (size_t i = 1; i < 3; ++i) { g.sides[0]->match.addPeer(100 + static_cast<uint32_t>(i)); g.sides[i]->match.removePeer(1); g.sides[i]->match.addPeer(1); }
        g.net.clear();
    }
    g.settleDown(80, std::ref(hands));
    g.closing(true);
}

void apart(uint64_t seed) {
    std::mt19937_64 rng(seed);
    const MatchConfig c = usual(rng, 2);
    Play g(c, 2);
    Hands hands{&rng};
    const Weather w{(rng() % 15) / 100.0, 0.05, 0.02, static_cast<uint32_t>(rng() % 40), static_cast<uint32_t>(rng() % 30)};
    const uint64_t at = 40 + rng() % 200;
    for (uint64_t n = 0; n < 420; ++n) {
        // A game that is not the same everywhere: every state it could go back to is another one.
        if (n == at) { auto& game = g.sides[1]->game; game.live ^= 1; for (auto& [f, v] : game.kept) v ^= 1; }
        frame(g, rng, w, kNever, kNever, std::ref(hands));
    }
    PROMISE("never apart", g.sides[0]->told == 1 && g.sides[1]->told == 1, "told " + s(g.sides[0]->told) + " and " + s(g.sides[1]->told) + " times of one difference");
    PROMISE("never apart", g.sides[1]->restored == 1, "restored " + s(g.sides[1]->restored) + " times");
    g.settleDown(60, std::ref(hands));
    g.closing(true);
    // The network was good enough all along: being sent the state costs nobody a press.
    for (size_t i = 0; i < 2; ++i) for (const auto& [f, v] : g.sides[i]->entered) {
        int32_t got = 0;
        if (f <= g.sides[0]->match.stats().settled && g.sides[0]->match.inputAt(f, static_cast<uint32_t>(i), got)) PROMISE("nothing lost", got == v, "a press in frame " + s(f) + " was lost with the state that was sent");
    }
}

void failingFrame(uint64_t seed) {
    std::mt19937_64 rng(seed);
    Play g(usual(rng, 2), 2);
    Hands hands{&rng};
    const Weather w{0.05, 0, 0, 20, 10};
    for (uint64_t n = 0; n < 200; ++n) {
        if (n > 20 && rng() % 20 == 0) g.sides[rng() % 2]->game.failIn = static_cast<int>(rng() % 3);
        frame(g, rng, w, kNever, kNever, std::ref(hands));
    }
    for (auto& side : g.sides) side->game.failIn = -1;
    g.settleDown(80, std::ref(hands));
    g.closing(true);
}

void delayGoes(uint64_t seed) {
    std::mt19937_64 rng(seed);
    MatchConfig c;
    Play g(c, 2);
    Hands hands{&rng};
    for (int n = 0; n < 400; ++n) frame(g, rng, {0.02, 0, 0, 80, 10}, kNever, kNever, std::ref(hands));
    for (auto& side : g.sides) PROMISE("delay goes", side->match.stats().delay >= 3, "a slow network added no delay: " + s(side->match.stats().delay));
    g.settleDown(500, std::ref(hands));
    g.closing(false);
    for (size_t i = 0; i < 2; ++i) {
        PROMISE("delay goes", g.sides[i]->match.stats().delay == 0, "still " + s(g.sides[i]->match.stats().delay));
        const uint32_t before = g.sides[i]->match.stats().frame;
        g.ms += 16;
        g.step(i, 1234 + static_cast<int32_t>(i));
        int32_t v = 0;
        const uint32_t now = g.sides[i]->match.stats().frame;
        g.sides[i]->match.inputAt(now, static_cast<uint32_t>(i), v);
        PROMISE("delay goes", now == before || v == 1234 + static_cast<int32_t>(i), "an input does not take effect at once");
    }
}

/// Every single damage to a real packet is noticed, and strangers' packets do nothing.
void damaged(uint64_t seed) {
    std::mt19937_64 rng(seed);
    Play g(small(), 2);
    Hands hands{&rng};
    g.settleDown(8, std::ref(hands));
    g.step(0, 3); g.step(1, 4);
    for (const bool state : {false, true}) {
        if (state) { g.net.clear(); for (int k = 0; k < 40; ++k) { g.ms += 16; g.step(0, k); } g.net.clear(); g.settleDown(1, std::ref(hands)); }
        for (auto& [way, q] : g.net) for (auto& f : q) {
            for (size_t bit = 0; bit < f.bytes.size() * 8; ++bit) {
                auto bad = f.bytes;
                bad[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
                PROMISE("no harm", !g.give(way.second, way.first, bad), "bit " + s(bit) + " was wrong and it was taken");
            }
            for (size_t n = 0; n < f.bytes.size(); ++n) PROMISE("no harm", !g.give(way.second, way.first, {f.bytes.begin(), f.bytes.begin() + n}), "half a packet was taken");
            PROMISE("no harm", !g.sides[way.second]->match.receive(55, f.bytes, g.ms), "a stranger was listened to");
        }
    }
    g.settleDown(60, std::ref(hands));
    g.closing(true);
}

/// A good network, held buttons: nothing is ever run twice. Then one player goes
/// quiet: everybody holds their last input for `hold` frames, then none, and has
/// nothing to run again for it. One who joins meanwhile sees the same.
void quiet(uint64_t seed) {
    std::mt19937_64 rng(seed);
    const MatchConfig c = usual(rng, 4);
    Play g(c, 3);
    const auto press = [](size_t i) { return static_cast<int32_t>(5 + i); };
    g.settleDown(60, press);
    uint32_t before[3];
    for (size_t i = 0; i < 3; ++i) before[i] = g.sides[i]->match.stats().rollbacks;
    const auto away = [](size_t i) { return i == 1; };
    g.settleDown(5 + rng() % 30, press);
    for (size_t i = 0; i < 3; ++i) PROMISE("steady", g.sides[i]->match.stats().rollbacks == before[i], "went back with nothing new");
    const uint32_t last = g.sides[0]->match.settledFor(1);
    g.settleDown(3, press, away);
    const uint32_t real = std::max(last, g.sides[0]->match.settledFor(1));
    for (size_t i = 0; i < 3; ++i) before[i] = g.sides[i]->match.stats().rollbacks;
    const uint32_t joinAt = static_cast<uint32_t>(rng() % (c.settle * 2));
    for (uint32_t n = 0; n < c.settle * 2 + c.hold; ++n) {
        if (n == joinAt) g.join(3);
        g.settleDown(1, press, away);
    }
    PROMISE("nobody waits", g.sides[2]->match.stats().rollbacks <= before[2] + 10 && g.sides[0]->match.stats().rollbacks <= before[0] + 10,
        "an absence is paid for over and over: " + s(g.sides[2]->match.stats().rollbacks - before[2]) + " and " + s(g.sides[0]->match.stats().rollbacks - before[0]));
    for (size_t i : {size_t{0}, size_t{2}, size_t{3}}) for (uint32_t f = real - 2; f <= real + c.hold + 5; ++f) {
        int32_t v = 0;
        if (!g.sides[i]->match.inputAt(f, 1, v) || f > g.sides[i]->match.stats().settled) continue;
        PROMISE("nothing made up", v == (f <= real + c.hold ? 6 : 0), "frame " + s(f) + ", " + s(real) + " being the last heard, has " + std::to_string(v));
    }
    g.settleDown(40, press);
    g.closing(true);
}

/// Everybody stops at once and the last packets are lost. Asking now and then is enough.
void lastWords(uint64_t seed) {
    std::mt19937_64 rng(seed);
    Play g(usual(rng, 3), 3);
    Hands hands{&rng};
    g.settleDown(50 + rng() % 40, std::ref(hands));
    for (uint32_t n = 0, last = 1 + rng() % 10; n < last; ++n) { g.ms += 16; for (size_t i = 0; i < 3; ++i) g.step(i, hands(i)); g.net.clear(); }
    size_t sent = 0;
    for (int n = 0; n < 60; ++n) {
        g.ms += 10;
        for (size_t i = 0; i < 3; ++i) { g.sides[i]->match.poll(g.ms); g.collect(i); }
        for (auto& [way, q] : g.net) { auto now = std::exchange(q, {}); sent += now.size(); if (n > 12) for (auto& f : now) g.give(way.second, way.first, f.bytes); }
    }
    PROMISE("steady", sent <= 4 * 13, "said the same " + s(sent) + " times in 0.6 s");
    uint32_t least = UINT32_MAX;
    for (auto& side : g.sides) least = std::min(least, side->match.stats().frame);
    for (size_t i = 0; i < 3; ++i) PROMISE("nothing lost", g.sides[i]->match.stats().settled >= least, "the last inputs never came: " + s(g.sides[i]->match.stats().settled) + " of " + s(least));
    for (size_t i = 0; i < 3; ++i) for (const auto& [f, v] : g.sides[i]->entered) {
        int32_t got = 0;
        if (f <= least && g.sides[0]->match.inputAt(f, static_cast<uint32_t>(i), got)) PROMISE("nothing lost", got == v, "a last input is another");
    }
}

/// Taps of one frame while the delay goes up and down: each is in the game.
void taps(uint64_t seed) {
    std::mt19937_64 rng(seed);
    MatchConfig c;
    Play g(c, 2);
    int32_t next = 1000;
    std::vector<int32_t> pressed[2];
    uint32_t delay[2] = {}, at[2] = {};
    for (int n = 0; n < 900; ++n) {
        const bool slow = n / 150 % 2 == 0;
        frame(g, rng, {0.02, 0, 0, slow ? 70u : 0u, 0}, kNever, kNever, [&](size_t i) {
            if (n < 40 || n > 850 || rng() % 9) return 0;
            pressed[i].push_back(++next);
            return next;
        });
        for (size_t i = 0; i < 2; ++i) {
            const MatchStats st = g.sides[i]->match.stats();
            if (st.delay == delay[i]) continue;
            PROMISE("delay goes", (st.delay > delay[i] ? st.delay - delay[i] : delay[i] - st.delay) == 1 && (at[i] == 0 || st.frame + c.catchUp >= at[i] + c.delayEvery), "the delay jumps");
            delay[i] = st.delay;
            at[i] = st.frame;
        }
    }
    g.settleDown(60, [](size_t) { return 0; });
    g.closing(false);
    for (uint32_t p = 0; p < 2; ++p) {
        std::map<int32_t, int> got;
        for (uint32_t f = 1; f <= g.sides[0]->match.stats().settled; ++f) { int32_t v = 0; g.sides[0]->match.inputAt(f, p, v); ++got[v]; }
        for (int32_t v : pressed[p]) PROMISE("nothing lost", got.count(v), "player " + s(p) + "'s tap " + std::to_string(v) + " never reached the game");
    }
}

/// A connection for a player who has one already takes their place, and one
/// with a used number is a new one, whatever is still under way from before.
void takesOver(uint64_t seed) {
    std::mt19937_64 rng(seed);
    const MatchConfig c = usual(rng, 2);
    Play g(c, 2);
    Hands hands{&rng};
    const Weather w{0.05, 0.05, 0, 30, 60};
    const uint64_t before = 60 + rng() % 300;
    for (uint64_t n = 0; n < before; ++n) frame(g, rng, w, kNever, kNever, std::ref(hands));
    if (rng() & 1) {
        MatchConfig mine = c;
        mine.me = 1;
        g.sides[1] = std::make_unique<Side>(mine);
        g.sides[1]->match.addPeer(1);
        g.sides[0]->match.removePeer(101);
        g.sides[0]->match.addPeer(101);
        for (int n = 0; n < 200; ++n) frame(g, rng, w, kNever, kNever, std::ref(hands));
        PROMISE("joins exact", g.sides[1]->restored <= 1, "given the state " + s(g.sides[1]->restored) + " times");
        g.settleDown(60, std::ref(hands));
        g.closing(true);
        return;
    }
    // The old one's computer goes on for a while.
    const size_t now = g.join(1);
    std::map<uint32_t, int32_t> meant;
    for (int n = 0; n < 200; ++n) {
        frame(g, rng, w, kNever, kNever, [&](size_t i) { return i == now ? 500 : i == 1 ? 900 : 0; });
    }
    for (uint32_t f = g.sides[0]->match.stats().settled - 20; f < g.sides[0]->match.stats().settled; ++f) {
        int32_t v = 0;
        g.sides[0]->match.inputAt(f, 1, v);
        PROMISE("joins exact", v == 500, "the player who came back has " + std::to_string(v) + " pressed, frame " + s(f));
    }
}

/// A state that takes long to send is not sent again and again.
void slowState(uint64_t seed) {
    std::mt19937_64 rng(seed);
    MatchConfig c;
    Play g(c, 1);
    const auto none = [](size_t) { return 0; };
    g.settleDown(400, none);
    g.join(1);
    const uint64_t takes = 100 + rng() % 9000;
    std::vector<std::pair<uint64_t, Flying>> slow;
    for (int n = 0; n < 900; ++n) {
        g.ms += 16;
        for (size_t i = 0; i < 2; ++i) g.step(i, 0);
        for (auto& [way, q] : g.net) for (auto& f : std::exchange(q, {})) {
            if (f.reliable) slow.push_back({g.ms + takes, f}); else g.give(way.second, way.first, f.bytes);
        }
        for (auto& [due, f] : slow) if (due && due <= g.ms) { due = 0; g.give(1, 0, f.bytes); }
    }
    PROMISE("steady", g.statesSent <= 2 + takes / 2000, "sent the state " + s(g.statesSent) + " times, taking " + s(takes) + " ms");
    g.settleDown(60, none);
    PROMISE("steady", g.sides[1]->restored == 1, "restored " + s(g.sides[1]->restored) + " times");
    g.closing(true);
}

/// One slow player who left does not keep the others' delay up.
void slowOneGone(uint64_t seed) {
    std::mt19937_64 rng(seed);
    Play g(MatchConfig{}, 2);
    for (int n = 0; n < 300; ++n) frame(g, rng, {0, 0, 0, 90, 5}, kNever, kNever, [](size_t) { return 0; });
    PROMISE("delay goes", g.sides[0]->match.stats().delay >= 4, "no delay for a slow player");
    g.net.clear();
    for (int n = 0; n < 400; ++n) { g.ms += 16; g.step(0, 0); g.net.clear(); }
    PROMISE("delay goes", g.sides[0]->match.stats().delay == 0, "still waits for one who is gone");
}

/// Whole packets with nonsense in them: nobody crashes, and the host's game stays its own.
void nonsense(uint64_t seed) {
    std::mt19937_64 rng(seed);
    Play g(small(), 2);
    Hands hands{&rng};
    g.clientsLied = true;
    g.settleDown(10, std::ref(hands));
    for (int n = 0; n < 60; ++n) {
        g.ms += 16;
        g.step(0, hands(0)); g.step(1, hands(1));
        for (auto& [way, q] : g.net) for (auto& f : std::exchange(q, {})) {
            auto b = f.bytes;
            b.resize(b.size() - 8);
            for (uint64_t k = 0, times = 1 + rng() % 3; k < times; ++k) {
                const size_t at = 4 + rng() % (b.size() - 4);
                if (rng() % 4 == 0) b.insert(b.begin() + static_cast<long>(at), static_cast<uint8_t>(rng()));
                else b[at] = rng() & 1 ? 0xff : static_cast<uint8_t>(rng());
            }
            uint64_t h = 1469598103934665603ull;
            for (uint8_t x : b) h = (h ^ x) * 1099511628211ull;
            for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(h >> (8 * i)));
            if (way.second == 0) g.give(0, way.first, b);
            else { Side& one = *g.sides[1]; one.match.receive(1, b, g.ms); one.match.takePackets(); one.match.takeEvents(); }
        }
        if (n % 10 == 9) { g.sides[1] = std::make_unique<Side>([&] { MatchConfig c = small(); c.me = 1; return c; }()); g.sides[1]->match.addPeer(1); g.net.clear(); }
    }
}

/// Settings that make no sense are made to: a game is still played, and caught up with.
void settings(uint64_t seed) {
    std::mt19937_64 rng(seed);
    static constexpr uint32_t kOdd[] = {0, 1, 2, 5, 40};
    const auto odd = [&] { return kOdd[rng() % 5]; };
    MatchConfig c;
    c.window = odd(); c.settle = odd(); c.hold = odd(); c.history = odd(); c.delayMin = odd(); c.delayMax = odd();
    c.delayEvery = odd(); c.catchUp = odd(); c.hashEvery = odd();
    if (rng() % 4 == 0) c.frameMs = 0;
    Play g(c, 2);
    g.cfg = g.sides[0]->match.config();
    PROMISE("delay goes", g.sides[0]->match.stats().delay >= g.cfg.delayMin && g.cfg.delayMin == std::min(c.delayMin, g.cfg.window / 2), "does not start at the least delay asked for");
    Hands hands{&rng};
    g.settleDown(100, std::ref(hands));
    for (int n = 0; n < 60; ++n) { g.ms += 16; g.step(0, 1); g.net.clear(); }
    g.settleDown(200, std::ref(hands));
    const MatchStats a = g.sides[0]->match.stats(), b = g.sides[1]->match.stats();
    PROMISE("recovers", a.frame == 360 && b.frame + g.cfg.window + 8 >= a.frame, "the other is at " + s(b.frame) + " of " + s(a.frame));
    const uint32_t f = std::min(a.settled, b.settled) / g.cfg.hashEvery * g.cfg.hashEvery;
    PROMISE("same game", f > 200 && !g.sides[0]->match.settledHash(f).empty() && g.sides[0]->match.settledHash(f) == g.sides[1]->match.settledHash(f), "not one game at " + s(f));

    MatchConfig many;
    many.players = rng() & 1 ? 0 : 99;
    many.me = 50;
    many.host = true;
    Side alone(many);
    const MatchConfig got = alone.match.config();
    PROMISE("no harm", got.players >= 1 && got.players <= kMatchPlayers && got.me < got.players, "a player who is not in the game");
    PROMISE("no harm", alone.match.step(1, 10) == 1, "a game alone does not run");
}

/// What is told of a match is what happened in it.
void numbers(uint64_t seed) {
    std::mt19937_64 rng(seed);
    MatchConfig c;
    c.hashEvery = 1;
    Play g(c, 2);
    Hands hands{&rng};
    g.settleDown(20, std::ref(hands));
    Match& host = g.sides[0]->match;
    g.sides[0]->game.failIn = 0;
    g.ms += 16;
    PROMISE("steady", g.step(0, 0) == 0 && host.failed() && host.stats().waiting, "a failed frame is not told of");
    PROMISE("steady", g.step(0, 0) == 1 && !host.failed() && !host.stats().waiting, "a failed frame is told of for ever");
    for (int n = 0; n < 300; ++n) frame(g, rng, {0, 0, 0, 60, 0}, kNever, kNever, std::ref(hands));
    for (auto& side : g.sides) {
        const MatchStats st = side->match.stats();
        PROMISE("steady", st.rollbacks > 0 && st.framesRerun >= st.rollbacks, "went back and does not say so");
        PROMISE("steady", st.refused == 0, "refused a good packet");
        PROMISE("steady", side->match.settledHash(1).empty(), "keeps every hash for ever");
    }
    const std::vector<uint8_t> noise(40, 1);
    g.give(0, 1, noise);
    PROMISE("steady", host.stats().refused == 1, "does not count what it refused");
}

/// On a slow line held buttons are guessed right: nothing is run twice, for one who joins either.
void slowLine(uint64_t seed) {
    std::mt19937_64 rng(seed);
    MatchConfig c;
    c.players = 3;
    c.delayMax = 0;
    Play g(c, 2);
    const Weather w{0, 0, 0, static_cast<uint32_t>(30 + rng() % 40), 0};
    const auto press = [](size_t i) { return static_cast<int32_t>(5 + i); };
    const auto go = [&](int frames) { for (int n = 0; n < frames; ++n) frame(g, rng, w, kNever, kNever, press); };
    const auto steady = [&](const std::string& when) {
        std::vector<uint32_t> before;
        for (auto& side : g.sides) before.push_back(side->match.stats().rollbacks);
        go(100);
        for (size_t i = 0; i < g.sides.size(); ++i) PROMISE("steady", g.sides[i]->match.stats().rollbacks == before[i], "player " + s(i) + " went back with nothing new, " + when);
    };
    go(100);
    steady("two playing");
    g.join(2);
    go(100);
    const uint32_t cost = g.sides[2]->match.stats().rollbacks;
    PROMISE("steady", cost <= 4, "joining cost the new player " + s(cost) + " rollbacks");
    steady("three playing");
}

/// A state so slow that the host forgot what came after it: another is asked for.
void forgotten(uint64_t seed) {
    std::mt19937_64 rng(seed);
    MatchConfig c;
    c.history = 256;
    Play g(c, 1);
    const auto none = [](size_t) { return 0; };
    g.settleDown(300, none);
    g.join(1);
    const uint64_t takes = 4500 + rng() % 4000;
    uint64_t due = 0;
    std::vector<uint8_t> first;
    for (int n = 0; n < 2200; ++n) {
        g.ms += 16;
        for (size_t i = 0; i < 2; ++i) g.step(i, 0);
        for (auto& [way, q] : g.net) for (auto& f : std::exchange(q, {})) {
            if (!f.reliable || (first.size() && !due)) g.give(way.second, way.first, f.bytes);
            else if (first.empty()) { first = f.bytes; due = g.ms + takes; }
        }
        if (due && due <= g.ms) { due = 0; g.give(1, 0, first); }
    }
    g.settleDown(60, none);
    PROMISE("steady", g.sides[1]->restored == 2, "restored " + s(g.sides[1]->restored) + " times");
    g.closing(true);
}

/// Packets well made by somebody who means harm: what cannot be so is refused.
void forged(uint64_t seed) {
    std::mt19937_64 rng(seed);
    Play g(small(), 2);
    Hands hands{&rng};
    g.settleDown(10 + rng() % 10, std::ref(hands));
    g.net.clear();
    for (int k = 0; k < 2; ++k) { g.ms += 16; g.step(1, 3); }
    g.step(0, 1);
    const auto body = [&](size_t from) { auto b = g.net[{from, 1 - from}].back().bytes; b.resize(b.size() - 8); return b; };
    const auto sealed = [](std::vector<uint8_t> b) {
        uint64_t h = 1469598103934665603ull;
        for (uint8_t x : b) h = (h ^ x) * 1099511628211ull;
        for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(h >> (8 * i)));
        return b;
    };
    for (size_t from : {size_t{0}, size_t{1}}) {
        const std::vector<uint8_t> good = body(from);
        const auto refused = [&](std::vector<uint8_t> b, const std::string& what) { PROMISE("no harm", !g.give(1 - from, from, sealed(std::move(b))), what + " was taken, from " + s(from)); };
        auto b = good;
        b.push_back(0);
        refused(b, "a packet with more behind it");
        for (size_t n = 5; n < good.size(); ++n) refused({good.begin(), good.begin() + static_cast<long>(n)}, "a packet that ends early");
        b = good; b[5] ^= 1; refused(b, "a client as host or the other way");
        b = good; b[6] = static_cast<uint8_t>(1 - from); refused(b, "one who is this player");
        b = good; b[6] = 2; refused(b, "a player there is no place for");
        b = good; b[7] = 3; refused(b, "a game of another size");
    }
    // A client's packet: 41 bytes of head, how many runs, then the run: player, first, real, value, count, pairs.
    Match& host = g.sides[0]->match;
    auto b = body(1);
    PROMISE("no harm", b.size() > 56 && b[41] == 1 && b[42] == 1, "the packet is not laid out as this check has it");
    const uint32_t had = host.settledFor(1);
    const auto put = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) b[at + static_cast<size_t>(i)] = static_cast<uint8_t>(v >> (8 * i)); };
    put(43, had + 2);
    g.give(0, 1, sealed(b));
    PROMISE("no harm", host.settledFor(1) == had, "inputs with a gap before them were taken");
    b.resize(55);  // up to the count
    put(43, had + 1);
    b.push_back(240);
    b.push_back(240);
    for (int x : {9, 0, 0, 0}) b.push_back(static_cast<uint8_t>(x));
    g.give(0, 1, sealed(b));
    PROMISE("no harm", host.settledFor(1) > had, "the forged inputs were not even read");
    PROMISE("no harm", host.settledFor(1) <= host.stats().frame + g.cfg.window, "inputs of far ahead were taken");
}

struct Part { const char* name; void (*run)(uint64_t); uint32_t times; };
const Part kParts[] = {
    {"bad-network", badNetwork, 400}, {"long-silence", longSilence, 300}, {"late-join", lateJoin, 400}, {"apart", apart, 300},
    {"failing-frame", failingFrame, 300}, {"delay", delayGoes, 40}, {"damaged", damaged, 5}, {"quiet", quiet, 60},
    {"last-words", lastWords, 200}, {"taps", taps, 60}, {"takes-over", takesOver, 200}, {"slow-state", slowState, 40}, {"slow-one-gone", slowOneGone, 10}, {"nonsense", nonsense, 400},
    {"settings", settings, 300}, {"numbers", numbers, 20}, {"slow-line", slowLine, 40}, {"forgotten", forgotten, 20}, {"forged", forged, 40},
};

}  // namespace

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    for (const Part& p : kParts) {
        if (!only.empty() && only != p.name) continue;
        const uint64_t first = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 1, last = argc > 2 ? first : p.times;
        for (uint64_t seed = first; seed <= last; ++seed) {
            gWhere = std::string(p.name) + " " + s(seed);
            p.run(seed);
        }
        std::printf("ok  %s: %llu runs\n", p.name, static_cast<unsigned long long>(last - first + 1));
        std::fflush(stdout);
    }
    if (only.empty() || only == "every-order") everyOrder(argc > 2 ? static_cast<uint32_t>(std::atoi(argv[2])) : 4);
    return 0;
}
