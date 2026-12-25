// The transport half of WebRTC, two ends of it in one process, joined by a
// network made up here: datagrams wait in a queue and the clock jumps from one
// event to the next, so nothing waits in real time.
//
//   formats    the published examples of STUN and SRTP come out right
//   joins      two ends find each other, over a bad network too
//   reflexive  behind NATs, by what a server saw
//   relayed    through TURN alone, with its password and channels
//   named      by an mDNS name that the caller resolves
//   media      RTP arrives, what was lost is sent again, and plays in order
//   restarts   ICE starts over while the data goes on
//   moves      to another network, or away and back, without signalling
//   hands over ICE starts over for another peer, with another certificate
//   lets go    a peer that is gone is not sent to for long
//   trusts     only the certificate that was announced
//   no harm    damaged, repeated and foreign datagrams change nothing
//
//   bro_rtc_transport_test [part]    a part by its name, or all of them

#include "net/rtc/transport/peer_transport.h"
#include "net/rtc/transport/rtp_session.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace bro::net;
using namespace bro::net::rtc;

namespace {

std::string gWhere;

[[noreturn]] void broken(const std::string& promise, const std::string& how) {
    std::printf("BROKEN  %s: %s\n        in %s\n", promise.c_str(), how.c_str(), gWhere.c_str());
    std::fflush(stdout);
    std::_Exit(1);
}
#define PROMISE(name, cond, how) do { if (!(cond)) broken(name, how); } while (0)

constexpr Micros kMs = 1'000;
constexpr Micros kSec = 1'000'000;

NetAddress addr(const std::string& text) {
    const auto a = NetAddress::parse(text);
    PROMISE("formats", a.has_value(), "no address: " + text);
    return *a;
}
ByteBuffer bytesOf(const std::string& text) { return ByteBuffer(text.begin(), text.end()); }
std::string textOf(ByteView b) { return std::string(b.begin(), b.end()); }
ByteBuffer hex(const std::string& text) {
    ByteBuffer out;
    for (size_t i = 0; i + 1 < text.size(); i += 2)
        out.push_back(static_cast<uint8_t>(std::stoi(text.substr(i, 2), nullptr, 16)));
    return out;
}

// --- The network ---

struct Side;

struct World {
    using Handler = std::function<void(const NetAddress& from, ByteView)>;
    Micros now = kSec;
    double loss = 0;
    bool cut = false;
    std::mt19937 random{7};
    std::multimap<Micros, std::function<void()>> events;
    std::map<std::string, Handler> at;
    std::vector<Side*> sides;
    std::vector<std::pair<NetAddress, ByteBuffer>> seen;  // where to, and what

    void later(Micros after, std::function<void()> what) { events.emplace(now + after, std::move(what)); }
    void send(const NetAddress& from, const NetAddress& to, ByteView d) {
        // What went to a stranger is not passed on: one that carries a check over
        // and its answer back is a way to the peer, as a relay is.
        if (seen.size() < 4000 && at.contains(to.toString())) seen.emplace_back(to, ByteBuffer(d.begin(), d.end()));
        if (cut || std::uniform_real_distribution<double>(0, 1)(random) < loss) return;
        const Micros way = 10 * kMs + static_cast<Micros>(random() % 5000);
        later(way, [this, from, to, copy = ByteBuffer(d.begin(), d.end())] {
            if (const auto it = at.find(to.toString()); it != at.end()) it->second(from, copy);
        });
    }
    bool run(Micros most, const std::function<bool()>& until);
};

struct Side {
    World& w;
    NetAddress address;  // as the network sees it
    std::unique_ptr<PeerTransport> t;
    std::unique_ptr<RtpSession> rtp;
    std::vector<std::pair<int, Micros>> heard;  // what each RTP packet says, and when it came
    std::vector<Candidate> found;
    std::vector<std::string> data;
    std::set<TransportState> states;
    uint64_t packets = 0;

    Side(World& world, const std::string& where, IceConfig ice, const std::string& host = {}) : w(world), address(addr(where)) {
        if (ice.hosts.empty()) ice.hosts = {host.empty() ? address : addr(host)};
        TransportConfig config;
        config.ice = std::move(ice);
        PeerTransport::Callbacks c;
        c.send = [this](const NetAddress& to, ByteView d) { w.send(address, to, d); };
        c.state = [this](TransportState s) { states.insert(s); };
        c.data = [this](ByteView d) { data.push_back(textOf(d)); };
        c.rtp = [this](ByteView p) { rtp->receiveRtp(p, w.now); };
        c.rtcp = [this](ByteView p) { rtp->receiveRtcp(p, w.now); };
        c.candidate = [this](const Candidate& found_) { found.push_back(found_); };
        t = std::make_unique<PeerTransport>(std::move(config), std::move(c));
        RtpSession::Callbacks r;
        r.sendRtp = [this](ByteView p) { return t->sendRtp(p, w.now); };
        r.sendRtcp = [this](ByteView p) { return t->sendRtcp(p); };
        r.resend = [this](uint32_t ssrc, uint16_t sequence) { return t->resendRtp(ssrc, sequence, w.now); };
        r.packet = [this](const RtpPacket& p, Micros now) {
            ++packets;
            heard.emplace_back(std::stoi(textOf(p.payload)), now);
        };
        rtp = std::make_unique<RtpSession>(RtpSessionConfig{"side", 1'700'000'000 * kSec, kSec}, std::move(r));
        w.at[address.toString()] = [this](const NetAddress& from, ByteView d) { t->receive(from, d, w.now); };
        w.sides.push_back(this);
    }
    Side(const Side&) = delete;
};

bool World::run(Micros most, const std::function<bool()>& until) {
    const Micros end = now + most;
    int still = 0;
    while (!until()) {
        Micros next = events.empty() ? end : events.begin()->first;
        for (const Side* s : sides) next = std::min({next, s->t->wake(), s->rtp->wake()});
        if (next >= end) {
            now = end;
            return until();
        }
        still = next > now ? 0 : still + 1;
        PROMISE("joins", still < 20000, "the clock stands still");
        now = std::max(now, next);
        while (!events.empty() && events.begin()->first <= now) {
            const auto what = std::move(events.begin()->second);
            events.erase(events.begin());
            what();
        }
        for (Side* s : sides) {
            if (s->t->wake() <= now) s->t->tick(now);
            if (s->rtp->wake() <= now) s->rtp->tick(now);
        }
    }
    return true;
}

// Candidates go through their text, each a while after it is found.
void trickle(World& w, Side& from, Side& to) {
    for (const Candidate& c : std::exchange(from.found, {})) {
        const auto again = Candidate::parse("a=" + c.toString());
        PROMISE("formats", again && again->toString() == c.toString(), "a candidate changed: " + c.toString());
        w.later(20 * kMs, [&w, &to, c = *again] { to.t->ice().addRemote(c, w.now); });
    }
}

bool both(const Side& a, const Side& b, TransportState state) { return a.t->state() == state && b.t->state() == state; }

void introduce(World& w, Side& a, Side& b) {
    const auto fa = CertFingerprint::parse(a.t->fingerprint().toString()), fb = CertFingerprint::parse(b.t->fingerprint().toString());
    PROMISE("formats", fa && fb, "a fingerprint does not come back from its text");
    a.t->ice().gather(w.now);
    b.t->ice().gather(w.now);
    w.later(30 * kMs, [&w, &a, &b, fa] {
        PROMISE("joins", b.t->ice().setRemote(a.t->ice().local(), w.now) && b.t->setRemote(DtlsRole::Client, {*fa}, w.now),
                "the offer was refused");
    });
    w.later(90 * kMs, [&w, &a, &b, fb] {
        PROMISE("joins", a.t->ice().setRemote(b.t->ice().local(), w.now) && a.t->setRemote(DtlsRole::Server, {*fb}, w.now),
                "the answer was refused");
    });
}

void join(World& w, Side& a, Side& b, Micros most = 20 * kSec) {
    introduce(w, a, b);
    const bool joined = w.run(most, [&] {
        trickle(w, a, b);
        trickle(w, b, a);
        return both(a, b, TransportState::Connected);
    });
    PROMISE("joins", joined, "they did not: " + a.t->error() + " / " + b.t->error());
}

void talk(World& w, Side& a, Side& b, const std::string& text) {
    Micros next = w.now;
    const bool heard = w.run(10 * kSec, [&] {
        const auto has = [](const Side& s, const std::string& what) {
            return std::find(s.data.begin(), s.data.end(), what) != s.data.end();
        };
        if (has(a, text + " b") && has(b, text + " a")) return true;
        // DTLS does not send data again; that is SCTP's to do.
        if (w.now >= next) {
            a.t->sendData(bytesOf(text + " a"));
            b.t->sendData(bytesOf(text + " b"));
            next = w.now + 50 * kMs;
            w.later(50 * kMs, [] {});
        }
        return false;
    });
    PROMISE("joins", heard, "\"" + text + "\" did not arrive: " + std::to_string(int(a.t->state())) + " " + a.t->error() + " / " + std::to_string(int(b.t->state())) + " " + b.t->error() + ", to " +
                       (a.t->ice().selected() ? a.t->ice().selected()->remote.toString() : "-") + " and " + (b.t->ice().selected() ? b.t->ice().selected()->remote.toString() : "-"));
}

IceConfig offering(std::vector<IceServer> servers = {}) {
    IceConfig c;
    c.controlling = true;
    c.servers = std::move(servers);
    return c;
}
IceConfig answering(std::vector<IceServer> servers = {}) {
    IceConfig c;
    c.servers = std::move(servers);
    return c;
}

// --- A server for STUN and TURN ---

struct TurnServer {
    struct Client {
        NetAddress address, relay;
        std::set<std::string> allowed;  // hosts
        std::map<uint16_t, NetAddress> channels;
    };
    World& w;
    NetAddress at;
    std::map<std::string, Client> clients;
    uint64_t indications = 0, channelled = 0;

    TurnServer(World& world, const std::string& where) : w(world), at(addr(where)) {
        w.at[at.toString()] = [this](const NetAddress& from, ByteView d) { take(from, d); };
    }
    void take(const NetAddress& from, ByteView d) {
        const auto it = clients.find(from.toString());
        if (!d.empty() && (d[0] & 0xC0) == 0x40) {
            if (it == clients.end()) return;
            if (const auto c = it->second.channels.find(wire::get16(d.data())); c != it->second.channels.end()) {
                ++channelled;
                w.send(it->second.relay, c->second, d.subspan(4, wire::get16(d.data() + 2)));
            }
            return;
        }
        const auto m = StunMessage::parse(d);
        if (!m) return;
        if (m->kind() == StunClass::Indication) {
            const auto to = m->xorAddress(stun::kXorPeerAddress);
            const auto data = m->find(stun::kData);
            if (it == clients.end() || !to || !data || !it->second.allowed.contains(hostOf(*to))) return;
            ++indications;
            w.send(it->second.relay, *to, *data);
            return;
        }
        if (m->kind() != StunClass::Request) return;
        StunWriter yes(StunClass::Success, m->method(), m->id());
        if (m->method() == StunMethod::Binding) {
            w.send(at, from, yes.addXorAddress(stun::kXorMappedAddress, from).finish());
            return;
        }
        const auto key = longTermKey("user", "here", "secret");
        if (!m->verify(key)) {
            StunWriter no(StunClass::Error, m->method(), m->id());
            w.send(at, from, no.addError(401, "Unauthorized").add(stun::kRealm, "here").add(stun::kNonce, "n0nce").finish());
            return;
        }
        if (m->method() == StunMethod::Allocate) {
            Client& c = clients[from.toString()];
            c.address = from;
            if (c.relay.port == 0) {
                c.relay = at;
                c.relay.port = static_cast<uint16_t>(50000 + clients.size());
                w.at[c.relay.toString()] = [this, &c](const NetAddress& peer, ByteView data) { relay(c, peer, data); };
            }
            yes.addXorAddress(stun::kXorRelayedAddress, c.relay).addXorAddress(stun::kXorMappedAddress, from);
            yes.add32(stun::kLifetime, 600);
        } else if (it == clients.end()) {
            // From an address that has nothing here.
            w.send(at, from, StunWriter(StunClass::Error, m->method(), m->id()).addError(437, "Allocation Mismatch").finish());
            return;
        } else if (const auto peer = m->xorAddress(stun::kXorPeerAddress)) {
            it->second.allowed.insert(hostOf(*peer));
            if (const auto number = m->number32(stun::kChannelNumber))
                it->second.channels[static_cast<uint16_t>(*number >> 16)] = *peer;
        }
        w.send(at, from, yes.finish(key));
    }
    void relay(const Client& c, const NetAddress& peer, ByteView data) {
        if (!c.allowed.contains(hostOf(peer))) return;
        for (const auto& [number, bound] : c.channels) {
            if (bound != peer) continue;
            ByteBuffer d;
            wire::add16(d, number);
            wire::add16(d, static_cast<uint32_t>(data.size()));
            wire::addBytes(d, data);
            w.send(at, c.address, d);
            return;
        }
        StunWriter m(StunClass::Indication, StunMethod::Data, randomStunId());
        w.send(at, c.address, m.addXorAddress(stun::kXorPeerAddress, peer).add(stun::kData, data).finish({}, false));
    }
};

// --- The parts ---

void formats() {
    // RFC 5769, 2.1
    const ByteBuffer sample = hex(
        "000100582112a442b7e7a701bc34d686fa87dfae802200105354554e207465737420636c69656e74"
        "002400046e0001ff80290008932ff9b151263b36000600096576746a3a68367659202020"
        "000800149aeaa70cbfd8cb56781ef2b5b2d3f249c1b571a280280004e57a3bcf");
    const auto m = StunMessage::parse(sample);
    PROMISE("formats", m && m->hasFingerprint(), "the sample request is refused");
    PROMISE("formats", m->verify(wire::view("VOkJxbRl1RmTxUk/WvJxBt")), "its integrity does not hold");
    PROMISE("formats", !m->verify(wire::view("VOkJxbRl1RmTxUk/WvJxBu")), "another password does as well");
    PROMISE("formats", m->text(stun::kUsername) == "evtj:h6vY" && m->number32(stun::kPriority) == 0x6e0001ffu, "it reads wrong");
    const NetAddress six = addr("[2001:db8::7]:4567");
    const auto back = StunMessage::parse(StunWriter(StunClass::Success, StunMethod::Binding, randomStunId())
                                             .addXorAddress(stun::kXorMappedAddress, six).finish());
    PROMISE("formats", back && back->mapped() == six, "an IPv6 address changed");

    // RFC 3711, B.3
    const SrtpKey master{hex("E1F97A0D3E018BE0D64FA32C06DE4139"), hex("0EC675AD498AFEEBB6960B3AABE6")};
    const auto keys = bro::net::rtc::detail::makeSrtpCipher(SrtpProfile::Aes128CmSha1_80, master, false, true);
    PROMISE("formats", ByteBuffer(keys.salt.begin(), keys.salt.end()) == hex("30CBBC08863D8C85D49DB34A9AE1") &&
                           ByteBuffer(keys.authKey.begin(), keys.authKey.end()) == hex("CEBE321F6FF7716B6FD4AB49AF256A156D38BAA4"),
            "the SRTP keys are derived wrong");

    for (const SrtpProfile p : {SrtpProfile::Aes128CmSha1_80, SrtpProfile::Aes128CmSha1_32, SrtpProfile::AeadAes128Gcm,
                                SrtpProfile::AeadAes256Gcm}) {
        const SrtpKey key{ByteBuffer(srtpKeySize(p), 3), ByteBuffer(srtpSaltSize(p), 5)};
        SrtpSender out(p, key);
        SrtpReceiver in(p, key);
        const ByteBuffer body = bytesOf("some sound");
        const uint8_t level[] = {42};
        for (uint32_t i = 0; i < 70000; i += 7) {  // past the wrap of the sequence number
            RtpPacket r;
            r.sequence = static_cast<uint16_t>(i);
            r.ssrc = 9;
            r.extensions.push_back(RtpExtension{1, ByteView(level)});
            r.payload = body;
            const ByteBuffer plain = r.write();
            ByteBuffer d = plain;
            PROMISE("formats", out.protectRtp(d) && d != plain, "a packet is not encrypted");
            ByteBuffer twice = d, bad = d;
            bad[bad.size() / 2] ^= 1;
            PROMISE("formats", !in.unprotectRtp(bad), "a damaged packet is taken");
            PROMISE("formats", in.unprotectRtp(d) && d == plain, "a packet comes back changed, at " + std::to_string(i));
            PROMISE("formats", !in.unprotectRtp(twice), "a packet is taken twice");
        }
        const ByteBuffer report = writeRtcp({ReceiverReport{9, {}}, Nack{9, 10, {5, 6, 21, 22, 65535, 0}}});
        ByteBuffer d = report;
        PROMISE("formats", out.protectRtcp(d) && in.unprotectRtcp(d) && d == report, "RTCP comes back changed");
        const auto items = parseRtcp(d);
        PROMISE("formats", items && items->size() == 2 && std::get<Nack>((*items)[1]).sequences == std::vector<uint16_t>({5, 6, 21, 22, 65535, 0}),
                "a NACK reads otherwise than it was written");
    }
    const ByteBuffer times = writeRtcp({ReceiverTime{9, 0x1122334455667788}, ReceiverTimeAnswer{9, 10, 11, 12}});
    const auto read = parseRtcp(times);
    PROMISE("formats", read && read->size() == 2 && std::get<ReceiverTime>((*read)[0]).ntp == 0x1122334455667788, "a time reads otherwise");
    const auto& answer = std::get<ReceiverTimeAnswer>((*read)[1]);
    PROMISE("formats", answer.ssrc == 9 && answer.to == 10 && answer.last == 11 && answer.since == 12, "its answer reads otherwise");
}

void joins() {
    for (const double loss : {0.0, 0.1, 0.25}) {
        gWhere = "joins, with a loss of " + std::to_string(loss);
        World w;
        w.loss = loss;
        Side a(w, "192.168.1.10:5000", offering()), b(w, "192.168.1.11:5001", answering());
        join(w, a, b, 60 * kSec);
        PROMISE("joins", a.t->srtpProfile() && a.t->srtpProfile() == b.t->srtpProfile(), "no SRTP was agreed on");
        talk(w, a, b, "hello");
        if (loss > 0) continue;
        const Micros before = w.now;
        w.run(120 * kSec, [] { return false; });
        PROMISE("joins", both(a, b, TransportState::Connected) && a.states.count(TransportState::Disconnected) == 0,
                "it did not last from " + std::to_string(before));
        a.t->close(w.now);
        PROMISE("joins", w.run(5 * kSec, [&] { return b.t->state() == TransportState::Closed; }), "the end was not told");
    }
}

void bothOffer() {
    World w;
    Side a(w, "192.168.1.10:5000", offering()), b(w, "192.168.1.11:5001", offering());
    join(w, a, b);
    PROMISE("joins", a.t->ice().controlling() != b.t->ice().controlling(), "both are in control");
}

void reflexive() {
    World w;
    TurnServer server(w, "203.0.113.1:3478");
    const std::vector<IceServer> servers = {{server.at, false, "", ""}};
    Side a(w, "198.51.100.1:7000", offering(servers), "10.0.0.2:5000");
    Side b(w, "198.51.100.2:7000", answering(servers), "10.1.0.2:5000");
    join(w, a, b);
    PROMISE("reflexive", a.t->ice().selected()->remote == b.address, "it went another way");
    talk(w, a, b, "through");
}

void relayed() {
    World w;
    TurnServer server(w, "203.0.113.1:3478");
    const std::vector<IceServer> servers = {{server.at, true, "user", "secret"}};
    IceConfig ca = offering(servers), cb = answering(servers);
    ca.relayOnly = cb.relayOnly = true;
    Side a(w, "198.51.100.1:7000", ca), b(w, "198.51.100.2:7000", cb);
    join(w, a, b);
    talk(w, a, b, "around");
    PROMISE("relayed", a.t->ice().selected()->relayed && server.indications > 0 && server.channelled > 0, "the relay was not used");
    for (const Candidate& c : a.t->ice().localCandidates())
        PROMISE("relayed", c.type == Candidate::Type::Relayed && c.toString().find("198.51") == std::string::npos,
                "its address is given away: " + c.toString());
    for (const auto& [to, d] : w.seen)
        PROMISE("relayed", to != a.address || StunMessage::looksLike(d) || (d[0] & 0xC0) == 0x40, "something came straight");
    w.run(1200 * kSec, [] { return false; });
    PROMISE("relayed", both(a, b, TransportState::Connected), "the allocation was not kept");

    World wrong;
    TurnServer strict(wrong, "203.0.113.1:3478");
    Side c(wrong, "198.51.100.3:7000", offering({{strict.at, true, "user", "guess"}}));
    c.t->ice().gather(wrong.now);
    PROMISE("relayed", wrong.run(5 * kSec, [&] { return c.t->ice().gathering() == IceGathering::Complete; }) &&
                           c.found.size() == 1, "a wrong password gets an address, or holds things up");
}

void named() {
    World w;
    Side a(w, "192.168.1.10:5000", offering()), b(w, "192.168.1.11:5001", answering());
    introduce(w, a, b);
    // Neither is told an address; b learns that of a by asking for it.
    PROMISE("named", !a.found.empty(), "there is no candidate");
    Candidate c = a.found.front();
    c.host = "0b1f6c1e-5d7a-4f7e-9d43-2f1f3f0a9b11.local";
    const auto parsed = Candidate::parse(c.toString());
    PROMISE("named", parsed && parsed->isName(), "the name is refused");
    PROMISE("named", !Candidate::parse("candidate:1 1 udp 1 example.com 9 typ host"), "any name is taken");
    w.later(50 * kMs, [&] { b.t->ice().addRemote(*parsed, w.now); });
    w.later(300 * kMs, [&] { b.t->ice().resolved(c.host, {a.address}, w.now); });
    PROMISE("named", w.run(20 * kSec, [&] { return both(a, b, TransportState::Connected); }), "they did not join");
}

void media() {
    World w;
    Side a(w, "192.168.1.10:5000", offering()), b(w, "192.168.1.11:5001", answering());
    join(w, a, b);
    b.rtp->expect(111, 48000, true);
    const uint32_t ssrc = a.rtp->addStream(48000);
    w.loss = 0.1;
    constexpr uint32_t kCount = 300;
    for (uint32_t i = 0; i < kCount; ++i)
        w.later(i * 20 * kMs, [&, i] { a.rtp->send(ssrc, 111, 5000 + i * 960, i == 0, bytesOf(std::to_string(i)), w.now); });
    const Micros began = w.now;
    w.run(8 * kSec, [] { return false; });
    std::set<int> inTime;  // within the 300 ms a call can wait
    for (const auto& [n, at] : b.heard)
        if (at <= began + n * 20 * kMs + 300 * kMs) inTime.insert(n);
    PROMISE("media", inTime.size() >= kCount - 8, std::to_string(inTime.size()) + " of " + std::to_string(kCount) + " came in time");
    const auto sent = a.rtp->sendStats(ssrc);
    const auto got = b.rtp->receiveStats(ssrc);
    PROMISE("media", sent && got && sent->packets == kCount && sent->resent > 0 && got->nacked > 0, "nothing was sent again");
    PROMISE("media", sent->rtt > 15 * kMs && sent->rtt < 60 * kMs, "a round trip of " + std::to_string(sent->rtt));
    // b sends nothing, and knows it by the answers to the times it tells.
    PROMISE("media", got->rtts > 0 && got->rtt > 15 * kMs && got->rtt < 60 * kMs,
            std::to_string(got->rtts) + " answers, a round trip of " + std::to_string(got->rtt));
    PROMISE("media", got->rttInAll > static_cast<Micros>(got->rtts) * 15 * kMs, "the round trips do not add up");
    const auto when = b.rtp->capturedAt(ssrc, 5000);
    PROMISE("media", when && std::abs(*when - 1'700'000'000 * kSec) < 60 * kSec, "the peer's clock is read wrong");
}

void restarts() {
    World w;
    Side a(w, "192.168.1.10:5000", offering()), b(w, "192.168.1.11:5001", answering());
    join(w, a, b);
    const IceCredentials before = a.t->ice().local();
    a.t->ice().restart(w.now);
    b.t->ice().restart(w.now);
    PROMISE("restarts", !(a.t->ice().local() == before), "the credentials are the same");
    talk(w, a, b, "meanwhile");
    a.found.clear();
    b.found.clear();
    b.t->ice().setRemote(a.t->ice().local(), w.now);
    a.t->ice().setRemote(b.t->ice().local(), w.now);
    // b has moved, which a finds out by b's checks.
    w.at.erase(b.address.toString());
    b.address = addr("192.168.1.99:6000");
    w.at[b.address.toString()] = [&](const NetAddress& from, ByteView d) { b.t->receive(from, d, w.now); };
    for (const Candidate& c : a.t->ice().localCandidates()) b.t->ice().addRemote(c, w.now);
    PROMISE("restarts", w.run(20 * kSec, [&] {
        const auto way = a.t->ice().selected();
        return way && way->remote == b.address && both(a, b, TransportState::Connected);
    }), "the new way was not found");
    talk(w, a, b, "afterwards");
}

void goTo(World& w, Side& s, const std::string& where) {
    w.at.erase(s.address.toString());
    s.address = addr(where);
    w.at[s.address.toString()] = [&w, &s](const NetAddress& from, ByteView d) { s.t->receive(from, d, w.now); };
    s.t->ice().setHosts({s.address}, w.now);
}

// Nothing is told to the peer but by the checks themselves.
void moves() {
    for (const bool leads : {true, false}) {
        gWhere = leads ? "moves, the one in control" : "moves, the other one";
        World w;
        Side a(w, "192.168.1.10:5000", offering()), b(w, "192.168.1.11:5001", answering());
        join(w, a, b);
        talk(w, a, b, "here");
        Side& mover = leads ? a : b;
        Side& other = leads ? b : a;
        mover.found.clear();
        const auto followed = [&] {
            const auto way = other.t->ice().selected();
            return way && way->remote == mover.address && both(a, b, TransportState::Connected);
        };
        const Micros since = w.now;
        goTo(w, mover, "172.16.0.5:5000");
        // The other end doubts for 1.5 s and two round trips of up to 30 ms,
        // and has to ask and be answered before and after.
        const bool found = w.run(5 * kSec, followed);
        const Micros took = w.now - since;
        PROMISE("moves", found && took <= 2 * kSec, "it was followed after " + std::to_string(took / kMs) + " ms, if at all");
        PROMISE("moves", !a.states.contains(TransportState::Disconnected) && !b.states.contains(TransportState::Disconnected),
                "the way was given up in between");
        PROMISE("moves", mover.found.size() == 1 && mover.found.front().host == "172.16.0.5", "the new candidate was not told");
        std::printf("        followed after %lld ms\n", static_cast<long long>(took / kMs));
        talk(w, a, b, "there");

        // No network for longer than consent lasts, and then another.
        w.cut = true;
        mover.t->ice().setHosts({}, w.now);
        PROMISE("moves", mover.t->state() == TransportState::Disconnected, "it does not say that there is no network");
        PROMISE("moves", w.run(45 * kSec, [&] { return both(a, b, TransportState::Failed); }), "it goes on without a network");
        w.cut = false;
        goTo(w, mover, "10.9.8.7:5000");
        PROMISE("moves", w.run(10 * kSec, followed), "it does not come back");
        talk(w, a, b, "again");
    }

    gWhere = "moves, through a relay";
    World w;
    TurnServer server(w, "203.0.113.1:3478");
    IceConfig ca = offering({{server.at, true, "user", "secret"}}), cb = answering({{server.at, true, "user", "secret"}});
    ca.relayOnly = cb.relayOnly = true;
    Side a(w, "198.51.100.1:7000", ca), b(w, "198.51.100.2:7000", cb);
    join(w, a, b);
    const NetAddress before = b.t->ice().selected()->remote;
    goTo(w, a, "198.51.100.9:7000");
    PROMISE("moves", w.run(20 * kSec, [&] {
        const auto way = b.t->ice().selected();
        return way && way->remote != before && both(a, b, TransportState::Connected);
    }), "no new address on the relay is used");
    talk(w, a, b, "around");
}

void handsOver() {
    // To one with another certificate; what the first still says is nobody's any more.
    for (const bool honest : {true, false}) {
        World w;
        Side a(w, "192.168.1.10:5000", offering()), b(w, "192.168.1.11:5001", answering()), c(w, "192.168.1.12:5002", answering());
        join(w, a, b);
        talk(w, a, b, "first");
        a.found.clear();
        a.data.clear();
        a.t->ice().restart(w.now);
        c.t->ice().gather(w.now);
        c.t->ice().setRemote(a.t->ice().local(), w.now);
        c.t->setRemote(DtlsRole::Client, {a.t->fingerprint()}, w.now);
        const CertFingerprint print = honest ? c.t->fingerprint() : Certificate::make()->fingerprint();
        PROMISE("hands over", a.t->renew(DtlsRole::Server, {print}, w.now), "it was refused");
        PROMISE("hands over", !a.t->sendData(bytesOf("x")) && !a.t->srtpProfile(), "the first is still sent to");
        a.t->ice().setRemote(c.t->ice().local(), w.now);
        b.t->sendData(bytesOf("me again"));
        b.t->close(w.now);
        const TransportState end = honest ? TransportState::Connected : TransportState::Failed;
        PROMISE("hands over", w.run(20 * kSec, [&] {
            trickle(w, a, c);
            trickle(w, c, a);
            return a.t->state() == end && (!honest || c.t->state() == end);
        }), "it did not come to its end: " + a.t->error() + " / " + c.t->error());
        PROMISE("hands over", a.data.empty(), "the first was heard");
        if (honest) talk(w, a, c, "second");
        else PROMISE("hands over", !a.t->sendData(bytesOf("x")), "it sends to one it does not trust");
    }
}

void letsGo() {
    World w;
    Side a(w, "192.168.1.10:5000", offering()), b(w, "192.168.1.11:5001", answering());
    join(w, a, b);
    w.cut = true;
    const Micros since = w.now;
    PROMISE("lets go", w.run(60 * kSec, [&] { return both(a, b, TransportState::Failed); }), "it goes on");
    PROMISE("lets go", w.now - since <= 36 * kSec && a.states.count(TransportState::Disconnected) == 1, "it took too long, or came unannounced");
    PROMISE("lets go", !a.t->sendData(bytesOf("x")), "it still sends");
}

void trusts() {
    World w;
    Side a(w, "192.168.1.10:5000", offering()), b(w, "192.168.1.11:5001", answering());
    a.t->ice().gather(w.now);
    b.t->ice().gather(w.now);
    b.t->ice().setRemote(a.t->ice().local(), w.now);
    a.t->ice().setRemote(b.t->ice().local(), w.now);
    a.t->setRemote(DtlsRole::Server, {b.t->fingerprint()}, w.now);
    b.t->setRemote(DtlsRole::Client, {Certificate::make()->fingerprint()}, w.now);
    PROMISE("trusts", w.run(20 * kSec, [&] {
        trickle(w, a, b);
        trickle(w, b, a);
        return b.t->state() == TransportState::Failed;
    }), "another certificate does as well");
    PROMISE("trusts", a.states.count(TransportState::Connected) == 0 && b.states.count(TransportState::Connected) == 0,
            "they were joined for a while");
}

void noHarm() {
    World w;
    w.loss = 0.05;
    Side a(w, "192.168.1.10:5000", offering()), b(w, "192.168.1.11:5001", answering());
    std::function<void()> attack = [&] {
        for (int i = 0; i < 4 && !w.seen.empty(); ++i) {
            const auto& [to, original] = w.seen[w.random() % w.seen.size()];
            ByteBuffer d = original;
            const uint32_t how = w.random() % 4;
            if (how == 0) d.resize(w.random() % (d.size() + 1));
            else if (how == 1) d.insert(d.end(), w.random() % 40, uint8_t{0});
            else if (how == 2 && !d.empty())
                for (int k = 0; k < 3; ++k) d[w.random() % d.size()] ^= static_cast<uint8_t>(1 + w.random() % 255);
            Side& victim = to == a.address ? a : b;
            const NetAddress from = w.random() % 2 ? addr("203.0.113.66:666") : (&victim == &a ? b.address : a.address);
            // DTLS believes its first flights, as nothing is signed yet, so
            // those from the peer's own address wait until it is up.
            const bool dtls = !d.empty() && d[0] >= 20 && d[0] <= 63;
            if (dtls && from.port != 666 && !both(a, b, TransportState::Connected)) continue;
            victim.t->receive(from, d, w.now);
            (void)RtpPacket::parse(d);
            (void)parseRtcp(d);
        }
        w.later(5 * kMs, attack);
    };
    w.later(kMs, attack);
    join(w, a, b, 60 * kSec);
    talk(w, a, b, "all the same");
    w.run(40 * kSec, [] { return false; });
    talk(w, a, b, "still");
    PROMISE("no harm", both(a, b, TransportState::Connected), "it was brought down");
    for (const Side* s : {&a, &b})
        for (const std::string& text : s->data)
            PROMISE("no harm", text.starts_with("all the same") || text.starts_with("still"), "something was made up");
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::pair<std::string, void (*)()>> parts = {
        {"formats", formats},     {"joins", joins},       {"both offer", bothOffer}, {"reflexive", reflexive},
        {"relayed", relayed},     {"named", named},       {"media", media},          {"restarts", restarts},
        {"moves", moves},         {"hands over", handsOver}, {"lets go", letsGo},   {"trusts", trusts},
        {"no harm", noHarm},
    };
    bool any = false;
    for (const auto& [name, part] : parts) {
        if (argc > 1 && name != argv[1]) continue;
        any = true;
        gWhere = name;
        part();
        std::printf("holds   %s\n", name.c_str());
    }
    if (!any) std::printf("no such part\n");
    return any ? 0 : 2;
}
