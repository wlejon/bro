// `__bro_rtc`, what js/rtc.js is written over:
//   open({servers: [{url, user, password}], relayOnly, bundlePolicy, certificate}) -> a connection
//   server(url)        0 for no URL of RTCIceServer, 1 for STUN, 2 for TURN
//   certificate()      a certificate; print() is its fingerprint in SDP's form
//   codecs(kind)       what is sent and received: {mimeType, clockRate, channels, sdpFmtpLine}
//   extensions()       the header extensions' URIs
//
// A connection's calls are below. Those that can fail return {error, message,
// line}, the DOMException's name first, and otherwise what they are for. What
// happens on the network waits in it until next() is called, which js/rtc.js
// does once a frame.

#include "bronze_host/host_rtc.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_video_frame.h"
#include "bronze_host/host_extensions.h"
#include "engine/app_permissions.h"

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

extern "C" void bro_rtc_objects_main();
extern "C" void bro_rtc_main();

namespace bro::bronze_host {

using namespace net::rtc;

namespace {

struct Held {
    std::unique_ptr<Connection> connection;
    std::map<uint32_t, std::shared_ptr<ChannelCount>> channels;
    std::map<uint32_t, std::shared_ptr<RtcReceiver>> receivers;   // by transceiver
    std::vector<std::weak_ptr<std::unique_ptr<RtcSending>>> sendings;

    void close() {
        for (const auto& weak : sendings)
            if (const auto s = weak.lock()) s->reset();
        sendings.clear();
        receivers.clear();
        connection.reset();
    }
};
using HeldRef = std::shared_ptr<Held>;
using SendingRef = std::shared_ptr<std::unique_ptr<RtcSending>>;
using ReceiverRef = std::shared_ptr<RtcReceiver>;
using CertificateRef = std::shared_ptr<const Certificate>;

HostClass g_connectionClass, g_sendingClass, g_receiverClass, g_certificateClass;

std::vector<std::weak_ptr<Held>>& connections() {
    static auto* all = new std::vector<std::weak_ptr<Held>>();   // closed by closeRtcConnections
    return *all;
}

/// Null once closed.
Held* heldOf(Value v) {
    auto* ref = static_cast<HeldRef*>(g_connectionClass.unwrap(v));
    return ref && (*ref)->connection ? ref->get() : nullptr;
}

// --- Values in and out ---

std::string textAt(std::span<const Value> a, size_t i) {
    const Value v = argAt(a, i);
    return ev::isUndefined(v) || ev::isNull(v) ? std::string() : ev::toUtf8(v);
}
bool missing(Value v) { return ev::isUndefined(v) || ev::isNull(v); }

std::string textOf(Value from, const char* key) {
    const Value v = ev::getProperty(from, key);
    return missing(v) ? std::string() : ev::toUtf8(v);
}
bool flagOf(Value from, const char* key) { return ev::toBool(ev::getProperty(from, key)); }

template <typename Fn>
void eachOf(Value list, Fn&& fn) {
    if (!ev::isObject(list)) return;
    const ev::Persistent root(list);
    const auto n = satCast<uint32_t>(ev::toDouble(ev::getProperty(root.get(), "length")));
    for (uint32_t i = 0; i < std::min(n, 4096u); ++i) fn(ev::getElement(root.get(), i));
}

std::vector<std::string> textsOf(Value list) {
    std::vector<std::string> out;
    eachOf(list, [&](Value v) { out.push_back(ev::toUtf8(v)); });
    return out;
}

Value textsValue(const std::vector<std::string>& all) {
    return hostArrayOf(all.size(), [&](size_t i) { return ev::fromUtf8(all[i]); });
}

const char* errorName(JsepError::Kind kind) {
    switch (kind) {
        case JsepError::Kind::InvalidState: return "InvalidStateError";
        case JsepError::Kind::InvalidModification: return "InvalidModificationError";
        case JsepError::Kind::InvalidAccess: return "InvalidAccessError";
        case JsepError::Kind::SdpSyntax: return "sdp-syntax-error";
        default: return "OperationError";
    }
}

Value errorValue(const JsepError& e) {
    ObjectBuilder o;
    o.set("error", errorName(e.kind));
    o.set("message", e.message);
    o.set("line", ev::fromDouble(e.line));
    return o.get();
}

Value closedValue() { return errorValue({JsepError::Kind::InvalidState, "the connection is closed", 0}); }

const char* typeName(SdpType t) {
    switch (t) {
        case SdpType::Offer: return "offer";
        case SdpType::PrAnswer: return "pranswer";
        case SdpType::Answer: return "answer";
        default: return "rollback";
    }
}
std::optional<SdpType> typeNamed(const std::string& name) {
    for (const SdpType t : {SdpType::Offer, SdpType::PrAnswer, SdpType::Answer, SdpType::Rollback})
        if (name == typeName(t)) return t;
    return std::nullopt;
}

const char* signalingName(SignalingState s) {
    static constexpr const char* kNames[] = {"stable", "have-local-offer", "have-remote-offer",
                                             "have-local-pranswer", "have-remote-pranswer", "closed"};
    return kNames[static_cast<size_t>(s)];
}

Direction directionNamed(const std::string& name) {
    for (const Direction d : {Direction::Inactive, Direction::SendOnly, Direction::RecvOnly})
        if (name == directionName(d)) return d;
    return Direction::SendRecv;
}

MediaKind kindNamed(const std::string& name) { return name == "video" ? MediaKind::Video : MediaKind::Audio; }

Value codecValue(const RtpCodec& c, MediaKind kind, bool withType) {
    ObjectBuilder o;
    if (withType) o.set("payloadType", ev::fromDouble(c.payloadType));
    o.set("mimeType", std::string(mediaKindName(kind)) + "/" + c.name);
    o.set("clockRate", ev::fromDouble(c.clockRate));
    if (kind == MediaKind::Audio) o.set("channels", ev::fromDouble(c.channels));
    if (!c.fmtp.empty()) o.set("sdpFmtpLine", c.fmtp);
    return o.get();
}

Value codecsValue(const std::vector<RtpCodec>& codecs, MediaKind kind, bool withType) {
    return hostArrayOf(codecs.size(), [&](size_t i) { return codecValue(codecs[i], kind, withType); });
}

std::vector<ServerUrl> serversOf(Value list) {
    std::vector<ServerUrl> out;
    eachOf(list, [&](Value v) {
        const ev::Persistent server(v);
        auto url = ServerUrl::parse(textOf(server.get(), "url"));
        if (!url) return;
        url->user = textOf(server.get(), "user");
        url->password = textOf(server.get(), "password");
        out.push_back(std::move(*url));
    });
    return out;
}

// --- Descriptions ---

/// Each transceiver has what it receives with before it is to receive.
void giveReceivers(Held& h) {
    for (const Transceiver& t : h.connection->jsep().transceivers()) {
        auto& r = h.receivers[t.id];
        if (r) continue;
        if (t.kind == MediaKind::Video) r = std::make_shared<RtcPictureReceiver>(threadLoopWake());
        else r = std::make_shared<RtcSoundReceiver>();
        h.connection->setSink(t.id, r);
    }
}

Value changesValue(const JsepResult& r) {
    if (r.error) return errorValue(r.error);
    ObjectBuilder o;
    o.set("tracks", hostArrayOf(r.tracks.size(), [&](size_t i) {
        const TrackChange& t = r.tracks[i];
        ObjectBuilder b;
        b.set("transceiver", ev::fromDouble(t.transceiver));
        b.set("added", ev::fromBool(t.added));
        b.set("track", t.track);
        b.set("streams", textsValue(t.streams));
        return b.get();
    }));
    o.set("removed", hostArrayOf(r.removedTransceivers.size(),
                                 [&](size_t i) { return ev::fromDouble(r.removedTransceivers[i]); }));
    o.set("rolledBack", ev::fromBool(r.rolledBack));
    return o.get();
}

Value describe(Value self, std::span<const Value> a, bool local) {
    Held* h = heldOf(self);
    if (!h) return closedValue();
    const std::string name = textAt(a, 0), sdp = textAt(a, 1);
    const std::optional<SdpType> type = typeNamed(name);
    giveReceivers(*h);
    const JsepResult r = local ? h->connection->setLocal(type, sdp) : h->connection->setRemote(type.value_or(SdpType::Offer), sdp);
    for (const uint32_t gone : r.removedTransceivers) h->receivers.erase(gone);
    if (!r.error) giveReceivers(*h);
    return changesValue(r);
}

Value transceiverValue(const Transceiver& t) {
    ObjectBuilder o;
    o.set("id", ev::fromDouble(t.id));
    o.set("kind", mediaKindName(t.kind));
    o.set("direction", directionName(t.direction));
    o.set("currentDirection", t.currentDirection ? ev::fromUtf8(directionName(*t.currentDirection)) : ev::null());
    o.set("mid", t.mid.empty() ? ev::null() : ev::fromUtf8(t.mid));
    o.set("stopping", ev::fromBool(t.stopping));
    o.set("stopped", ev::fromBool(t.stopped));
    return o.get();
}

Value descriptionValue(const std::optional<DescriptionText>& d) {
    if (!d) return ev::null();
    ObjectBuilder o;
    o.set("type", typeName(d->type));
    o.set("sdp", d->sdp);
    return o.get();
}

// --- What happened ---

Value eventValue(Held& h, RtcEvent& e) {
    ObjectBuilder o;
    o.set("id", ev::fromDouble(e.id));
    switch (e.kind) {
        case RtcEvent::Kind::Candidate:
            o.set("kind", "candidate");
            o.set("candidate", e.text);
            o.set("mid", e.mid);
            o.set("section", ev::fromDouble(e.section));
            o.set("ufrag", e.candidate.ufrag);
            break;
        case RtcEvent::Kind::Channel: {
            o.set("kind", "channel");
            h.channels[e.id] = e.count;
            o.set("label", e.init.label);
            o.set("stream", e.init.id ? ev::fromDouble(*e.init.id) : ev::null());
            o.set("protocol", e.init.protocol);
            o.set("ordered", ev::fromBool(e.init.ordered));
            o.set("maxRetransmits", e.init.maxRetransmits ? ev::fromDouble(*e.init.maxRetransmits) : ev::null());
            o.set("maxPacketLifeTime", e.init.maxPacketLifeTime ? ev::fromDouble(*e.init.maxPacketLifeTime) : ev::null());
            break;
        }
        case RtcEvent::Kind::Open:
            o.set("kind", "open");
            o.set("stream", ev::fromDouble(e.state));
            break;
        case RtcEvent::Kind::Message:
            o.set("kind", "message");
            if (e.flag) o.set("text", ev::fromUtf8(std::string(e.data.begin(), e.data.end())));
            else o.set("bytes", makeUint8Array(e.data));
            break;
        case RtcEvent::Kind::Low: o.set("kind", "low"); break;
        case RtcEvent::Kind::Closing: o.set("kind", "closing"); break;
        case RtcEvent::Kind::Closed:
            o.set("kind", "closed");
            o.set("message", e.text);
            h.channels.erase(e.id);
            break;
        case RtcEvent::Kind::Stats:
            o.set("kind", "stats");
            o.set("rows", hostArrayOf(e.rows.size(), [&](size_t i) {
                const StatRow& row = e.rows[i];
                ObjectBuilder b;
                b.set("type", row.type);
                b.set("id", row.id);
                for (const auto& [name, value] : row.values) {
                    if (const auto* number = std::get_if<double>(&value)) b.set(name, ev::fromDouble(*number));
                    else if (const auto* flag = std::get_if<bool>(&value)) b.set(name, ev::fromBool(*flag));
                    else b.set(name, std::get<std::string>(value));
                }
                return b.get();
            }));
            break;
        default:   // of a transport: states() says what it comes to
            o.set("kind", "state");
            o.set("message", e.text);
            break;
    }
    return o.get();
}

// --- The classes ---

std::optional<uint16_t> smallOf(Value from, const char* key) {
    const Value v = ev::getProperty(from, key);
    if (missing(v)) return std::nullopt;
    return satCast<uint16_t>(ev::toDouble(v));
}

void decorateDescriptions(ObjectBuilder& b) {
    b.def("createOffer", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return closedValue();
        std::string sdp;
        const JsepError e = h->connection->jsep().createOffer(boolAt(a, 0), sdp);
        return e ? errorValue(e) : ev::fromUtf8(sdp);
    });
    b.def("createAnswer", 0, [](Value t, std::span<const Value>) {
        Held* h = heldOf(t);
        if (!h) return closedValue();
        std::string sdp;
        const JsepError e = h->connection->jsep().createAnswer(sdp);
        return e ? errorValue(e) : ev::fromUtf8(sdp);
    });
    b.def("setLocal", 2, [](Value t, std::span<const Value> a) { return describe(t, a, true); });
    b.def("setRemote", 2, [](Value t, std::span<const Value> a) { return describe(t, a, false); });
    // addCandidate(candidate, mid or null, section or null, ufrag)
    b.def("addCandidate", 4, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return closedValue();
        const std::string candidate = textAt(a, 0), mid = textAt(a, 1), ufrag = textAt(a, 3);
        std::optional<std::string_view> of;
        std::optional<uint32_t> section;
        if (!missing(argAt(a, 1))) of = mid;
        if (!missing(argAt(a, 2))) section = u32At(a, 2);
        const JsepError e = h->connection->addCandidate(candidate, of, section, ufrag);
        return e ? errorValue(e) : ev::undefined();
    });
    // description("currentLocal" | "currentRemote" | "pendingLocal" | "pendingRemote")
    b.def("description", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return ev::null();
        const std::string which = textAt(a, 0);
        const JsepSession& s = h->connection->jsep();
        return descriptionValue(which == "currentLocal"    ? s.currentLocal()
                                : which == "currentRemote" ? s.currentRemote()
                                : which == "pendingLocal"  ? s.pendingLocal()
                                                           : s.pendingRemote());
    });
    b.def("signaling", 0, [](Value t, std::span<const Value>) {
        Held* h = heldOf(t);
        return ev::fromUtf8(h ? signalingName(h->connection->jsep().state()) : "closed");
    });
    b.def("negotiationNeeded", 0, [](Value t, std::span<const Value>) {
        Held* h = heldOf(t);
        return ev::fromBool(h && h->connection->jsep().negotiationNeeded());
    });
    b.def("restartIce", 0, [](Value t, std::span<const Value>) {
        if (Held* h = heldOf(t)) h->connection->jsep().restartIce();
        return ev::undefined();
    });
}

void decorateTransceivers(ObjectBuilder& b) {
    // addTransceiver(kind, direction, track or "", streams) -> its id
    b.def("addTransceiver", 4, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return closedValue();
        const std::string kind = textAt(a, 0), direction = textAt(a, 1), track = textAt(a, 2);
        const std::vector<std::string> streams = textsOf(argAt(a, 3));
        const uint32_t id = h->connection->jsep().addTransceiver(kindNamed(kind), directionNamed(direction), track, streams);
        giveReceivers(*h);
        return ev::fromDouble(id);
    });
    // addTrack(kind, track, streams) -> the transceiver's id
    b.def("addTrack", 3, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return closedValue();
        const std::string kind = textAt(a, 0), track = textAt(a, 1);
        const uint32_t id = h->connection->jsep().addTrack(kindNamed(kind), track, textsOf(argAt(a, 2)));
        giveReceivers(*h);
        return ev::fromDouble(id);
    });
    b.def("removeTrack", 1, [](Value t, std::span<const Value> a) {
        if (Held* h = heldOf(t)) h->connection->jsep().removeTrack(u32At(a, 0));
        return ev::undefined();
    });
    b.def("replaceTrack", 2, [](Value t, std::span<const Value> a) {
        if (Held* h = heldOf(t)) h->connection->jsep().replaceTrack(u32At(a, 0), textAt(a, 1));
        return ev::undefined();
    });
    b.def("setStreams", 2, [](Value t, std::span<const Value> a) {
        if (Held* h = heldOf(t)) h->connection->jsep().setSenderStreams(u32At(a, 0), textsOf(argAt(a, 1)));
        return ev::undefined();
    });
    b.def("setDirection", 2, [](Value t, std::span<const Value> a) {
        if (Held* h = heldOf(t)) h->connection->jsep().setDirection(u32At(a, 0), directionNamed(textAt(a, 1)));
        return ev::undefined();
    });
    b.def("stop", 1, [](Value t, std::span<const Value> a) {
        if (Held* h = heldOf(t)) h->connection->jsep().stop(u32At(a, 0));
        return ev::undefined();
    });
    // setCodecs(id, codecs) -> false when one of them is none of ours
    b.def("setCodecs", 2, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return ev::fromBool(true);
        const uint32_t id = u32At(a, 0);
        const Transceiver* of = h->connection->jsep().transceiver(id);
        if (!of) return ev::fromBool(true);
        const std::vector<RtpCodec>& known = of->kind == MediaKind::Video ? rtcVideoCodecs() : rtcAudioCodecs();
        std::vector<RtpCodec> wanted;
        bool all = true;
        eachOf(argAt(a, 1), [&](Value v) {
            const std::string mime = textOf(v, "mimeType");
            const size_t slash = mime.find('/');
            const std::string name = slash == std::string::npos ? mime : mime.substr(slash + 1);
            const auto it = std::find_if(known.begin(), known.end(), [&](const RtpCodec& c) { return c.isNamed(name); });
            if (it == known.end()) all = false;
            else wanted.push_back(*it);
        });
        return ev::fromBool(all && h->connection->jsep().setCodecPreferences(id, std::move(wanted)));
    });
    b.def("transceivers", 0, [](Value t, std::span<const Value>) {
        Held* h = heldOf(t);
        if (!h) return hostArrayOf(0, [](size_t) { return ev::undefined(); });
        const std::vector<Transceiver> all = h->connection->jsep().transceivers();
        return hostArrayOf(all.size(), [&](size_t i) { return transceiverValue(all[i]); });
    });
    b.def("transceiver", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        const Transceiver* of = h ? h->connection->jsep().transceiver(u32At(a, 0)) : nullptr;
        return of ? transceiverValue(*of) : ev::null();
    });
    // plan(id): what was agreed for it last, or null:
    // {direction, transport, cname, reducedSize, send: codecs, receive: codecs, extensions}
    b.def("plan", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        const MediaPlan* found = h ? h->connection->plan(u32At(a, 0)) : nullptr;
        if (!found) return ev::null();
        const MediaPlan p = *found;
        ObjectBuilder o;
        o.set("direction", directionName(p.direction));
        o.set("transport", ev::fromDouble(p.transport));
        o.set("cname", p.cname);
        o.set("reducedSize", ev::fromBool(p.reducedRtcp));
        o.set("send", codecsValue(p.sendCodecs, p.kind, true));
        o.set("receive", codecsValue(p.receiveCodecs, p.kind, true));
        o.set("extensions", hostArrayOf(p.extensions.size(), [&](size_t i) {
            ObjectBuilder e;
            e.set("uri", p.extensions[i].uri);
            e.set("id", ev::fromDouble(p.extensions[i].id));
            e.set("encrypted", ev::fromBool(false));
            return e.get();
        }));
        return o.get();
    });
    b.def("receiver", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return ev::null();
        const auto it = h->receivers.find(u32At(a, 0));
        if (it == h->receivers.end()) return ev::null();
        return g_receiverClass.createInstance(std::make_unique<ReceiverRef>(it->second));
    });
    // sending(id, codec, bitrate, scaleDown): what encodes for it
    b.def("sending", 4, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return ev::null();
        auto sending = std::make_shared<std::unique_ptr<RtcSending>>(std::make_unique<RtcSending>(
            h->connection->sender(u32At(a, 0)), textAt(a, 1), satCast<int>(numAt(a, 2)), numAt(a, 3)));
        std::erase_if(h->sendings, [](const auto& w) { return w.expired(); });
        h->sendings.push_back(sending);
        return g_sendingClass.createInstance(std::make_unique<SendingRef>(std::move(sending)));
    });
}

void decorateConnection(ObjectBuilder& b) {
    decorateDescriptions(b);
    decorateTransceivers(b);
    b.def("setServers", 2, [](Value t, std::span<const Value> a) {
        if (Held* h = heldOf(t)) h->connection->setServers(serversOf(argAt(a, 0)), boolAt(a, 1));
        return ev::undefined();
    });
    b.def("createChannel", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return closedValue();
        const ev::Persistent from(argAt(a, 0));
        ChannelInit init;
        init.label = textOf(from.get(), "label");
        init.protocol = textOf(from.get(), "protocol");
        init.ordered = flagOf(from.get(), "ordered");
        init.maxRetransmits = smallOf(from.get(), "maxRetransmits");
        init.maxPacketLifeTime = smallOf(from.get(), "maxPacketLifeTime");
        init.negotiated = flagOf(from.get(), "negotiated");
        if (init.negotiated) init.id = smallOf(from.get(), "id");
        const std::string priority = textOf(from.get(), "priority");
        init.priority = priority == "very-low" ? 128 : priority == "medium" ? 512 : priority == "high" ? 1024 : 256;
        auto count = std::make_shared<ChannelCount>();
        const uint32_t id = h->connection->createChannel(std::move(init), count);
        h->channels[id] = std::move(count);
        return ev::fromDouble(id);
    });
    // send(channel, a string or bytes): 0, 1 when it is too large for the other end, 2 when too much is waiting
    b.def("send", 2, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        const uint32_t id = u32At(a, 0);
        const auto it = h ? h->channels.find(id) : std::map<uint32_t, std::shared_ptr<ChannelCount>>::iterator{};
        if (!h || it == h->channels.end()) return ev::fromDouble(0);
        const Value what = argAt(a, 1);
        const bool text = ev::isString(what);
        Buffer data;
        if (text) {
            const std::string s = ev::toUtf8(what);
            data.assign(s.begin(), s.end());
        } else {
            const uint8_t* bytes = nullptr;
            size_t size = 0, element = 0;
            if (!bufferBytes(what, &bytes, &size, &element)) return ev::throwTypeError("send: needs a string or bytes");
            data.assign(bytes, bytes + size);
        }
        const auto sctp = h->connection->jsep().sctp();
        const uint64_t most = sctp && sctp->remoteMaxMessageSize ? sctp->remoteMaxMessageSize : UINT64_MAX;
        if (data.size() > most) return ev::fromDouble(1);
        const auto size = static_cast<int64_t>(data.size());
        if (it->second->amount.load() + size > Connection::kMostBuffered) return ev::fromDouble(2);
        it->second->amount += size;
        h->connection->send(id, text, std::move(data));
        return ev::fromDouble(0);
    });
    b.def("buffered", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return ev::fromDouble(0);
        const auto it = h->channels.find(u32At(a, 0));
        return ev::fromDouble(it == h->channels.end() ? 0.0 : static_cast<double>(it->second->amount.load()));
    });
    b.def("setThreshold", 2, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return ev::undefined();
        const auto it = h->channels.find(u32At(a, 0));
        if (it != h->channels.end()) it->second->threshold = satCast<int64_t>(numAt(a, 1));
        return ev::undefined();
    });
    b.def("closeChannel", 1, [](Value t, std::span<const Value> a) {
        if (Held* h = heldOf(t)) h->connection->closeChannel(u32At(a, 0));
        return ev::undefined();
    });
    // sctp(): {transport, mid, maxMessageSize}, or null
    b.def("sctp", 0, [](Value t, std::span<const Value>) {
        Held* h = heldOf(t);
        const auto s = h ? h->connection->jsep().sctp() : std::nullopt;
        if (!s) return ev::null();
        ObjectBuilder o;
        o.set("transport", ev::fromDouble(s->transport));
        o.set("mid", s->mid);
        o.set("maxMessageSize", ev::fromDouble(static_cast<double>(s->remoteMaxMessageSize)));
        return o.get();
    });
    b.def("transportState", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        const std::string state = h ? h->connection->transportState(textAt(a, 0)) : "closed";
        return ev::fromUtf8(state.empty() ? "new" : state);
    });
    // next(): what happened, with the states as of then, or null
    b.def("next", 0, [](Value t, std::span<const Value>) {
        Held* h = heldOf(t);
        if (!h) return ev::null();
        std::optional<RtcEvent> e = h->connection->next();
        return e ? eventValue(*h, *e) : ev::null();
    });
    b.def("states", 0, [](Value t, std::span<const Value>) {
        Held* h = heldOf(t);
        const Connection::States s = h ? h->connection->states() : Connection::States{"complete", "closed", "closed"};
        ObjectBuilder o;
        o.set("gathering", s.gathering);
        o.set("ice", s.ice);
        o.set("connection", s.connection);
        return o.get();
    });
    b.def("requestStats", 1, [](Value t, std::span<const Value> a) {
        if (Held* h = heldOf(t)) h->connection->requestStats(u32At(a, 0));
        return ev::undefined();
    });
    b.def("close", 0, [](Value t, std::span<const Value>) {
        if (Held* h = heldOf(t)) h->close();
        return ev::undefined();
    });
}

RtcSending* sendingOf(Value v) {
    auto* ref = static_cast<SendingRef*>(g_sendingClass.unwrap(v));
    return ref ? (*ref)->get() : nullptr;
}

void decorateSending(ObjectBuilder& b) {
    b.def("picture", 2, [](Value t, std::span<const Value> a) {
        const HostVideoFrame* f = hostVideoFrameOf(argAt(a, 0));
        RtcSending* s = sendingOf(t);
        if (s && f && f->picture) s->picture(f->visible(), satCast<int64_t>(numAt(a, 1)));
        return ev::undefined();
    });
    b.def("sound", 4, [](Value t, std::span<const Value> a) {
        std::vector<float> samples;
        RtcSending* s = sendingOf(t);
        if (s && readFloatVector(argAt(a, 0), samples))
            s->sound(std::move(samples), satCast<int64_t>(numAt(a, 1)), u32At(a, 2), u32At(a, 3));
        return ev::undefined();
    });
    b.def("tick", 1, [](Value t, std::span<const Value> a) {
        if (RtcSending* s = sendingOf(t)) s->tick(satCast<int64_t>(numAt(a, 0)));
        return ev::undefined();
    });
    b.def("close", 0, [](Value t, std::span<const Value>) {
        if (auto* ref = static_cast<SendingRef*>(g_sendingClass.unwrap(t))) (*ref)->reset();
        return ev::undefined();
    });
}

template <typename T>
T* receiverOf(Value v) {
    auto* ref = static_cast<ReceiverRef*>(g_receiverClass.unwrap(v));
    return ref ? dynamic_cast<T*>(ref->get()) : nullptr;
}

void decorateReceiver(ObjectBuilder& b) {
    b.def("heard", 0, [](Value t, std::span<const Value>) {
        const auto* r = receiverOf<RtcReceiver>(t);
        return ev::fromDouble(r ? static_cast<double>(r->heard()) : 0.0);
    });
    // attach(sound), detach(sound): a playSound of `__bro_media`, which it feeds itself
    b.def("attach", 1, [](Value t, std::span<const Value> a) {
        const auto sound = liveSoundOf(argAt(a, 0));
        if (auto* r = receiverOf<RtcSoundReceiver>(t); r && sound) r->attach(sound);
        return ev::undefined();
    });
    b.def("detach", 1, [](Value t, std::span<const Value> a) {
        const auto sound = liveSoundOf(argAt(a, 0));
        if (auto* r = receiverOf<RtcSoundReceiver>(t); r && sound) r->detach(sound.get());
        return ev::undefined();
    });
    // collect(on), and samples() since the last time: stereo at 48 kHz, interleaved
    b.def("collect", 1, [](Value t, std::span<const Value> a) {
        if (auto* r = receiverOf<RtcSoundReceiver>(t)) r->collect(boolAt(a, 0));
        return ev::undefined();
    });
    b.def("samples", 0, [](Value t, std::span<const Value>) {
        auto* r = receiverOf<RtcSoundReceiver>(t);
        return makeFloat32Array(r ? r->collected() : std::vector<float>());
    });
    // picture(timestamp, again): the last one as a VideoFrame, null when the page has had it, unless `again`
    b.def("picture", 2, [](Value t, std::span<const Value> a) {
        auto* r = receiverOf<RtcPictureReceiver>(t);
        video::PictureRef p = r ? r->picture(boolAt(a, 1)) : nullptr;
        return p ? makeVideoFrame(std::move(p), satCast<int64_t>(numAt(a, 0)), std::nullopt) : ev::null();
    });
}

Value openConnection(Value, std::span<const Value> a) {
    const ev::Persistent from(argAt(a, 0));
    if (!ev::isObject(from.get())) return ev::throwTypeError("needs a configuration");
    requireNetAccess("webrtc://peer");
    ConnectionConfig c;
    c.servers = serversOf(ev::getProperty(from.get(), "servers"));
    c.relayOnly = flagOf(from.get(), "relayOnly");
    const std::string bundle = textOf(from.get(), "bundlePolicy");
    c.bundlePolicy = bundle == "max-bundle"   ? BundlePolicy::MaxBundle
                     : bundle == "max-compat" ? BundlePolicy::MaxCompat
                                              : BundlePolicy::Balanced;
    if (const auto* cert = static_cast<CertificateRef*>(
            g_certificateClass.unwrap(ev::getProperty(from.get(), "certificate"))))
        c.certificate = *cert;
    // As browsers do: who may hear or see the user may know where the machine is.
    const engine::AppPermissions& granted = engine::appPermissions();
    c.hideHosts = !granted.granted("mic") && !granted.granted("camera");
    c.wake = threadLoopWake();

    auto held = std::make_shared<Held>();
    held->connection = std::make_unique<Connection>(std::move(c));
    auto& all = connections();
    std::erase_if(all, [](const std::weak_ptr<Held>& w) { return w.expired(); });
    all.push_back(held);
    return g_connectionClass.createInstance(std::make_unique<HeldRef>(std::move(held)));
}

}  // namespace

void installRtcModule() {
    // It is written over the tracks of js/media_capture.js.
    const ev::Persistent media(ev::globalValue("__bro_media").value);
    if (!ev::isObject(media.get()) || !ev::isObject(ev::getProperty(media.get(), "capture"))) return;

    g_connectionClass.install("RtcConnection", 0, nullptr, decorateConnection, /*global=*/false);
    g_sendingClass.install("RtcSending", 0, nullptr, decorateSending, /*global=*/false);
    g_receiverClass.install("RtcReceiver", 0, nullptr, decorateReceiver, /*global=*/false);
    g_certificateClass.install("RtcCertificate", 0, nullptr, [](ObjectBuilder& b) {
        b.def("print", 0, [](Value t, std::span<const Value>) {
            const auto* cert = static_cast<CertificateRef*>(g_certificateClass.unwrap(t));
            return ev::fromUtf8(cert ? (*cert)->fingerprint().toString() : std::string());
        });
    }, /*global=*/false);

    ObjectBuilder b;
    b.def("open", 1, openConnection);
    b.def("server", 1, [](Value, std::span<const Value> a) {
        const auto url = ServerUrl::parse(textAt(a, 0));
        return ev::fromDouble(!url ? 0 : url->turn ? 2 : 1);
    });
    b.def("certificate", 0, [](Value, std::span<const Value>) {
        std::shared_ptr<const Certificate> made = Certificate::make();
        if (!made) return ev::throwValue(hostMakeDomError("OperationError", "the certificate could not be made"));
        return g_certificateClass.createInstance(std::make_unique<CertificateRef>(std::move(made)));
    });
    b.def("codecs", 1, [](Value, std::span<const Value> a) {
        const MediaKind kind = kindNamed(textAt(a, 0));
        return codecsValue(kind == MediaKind::Video ? rtcVideoCodecs() : rtcAudioCodecs(), kind, false);
    });
    b.def("extensions", 0, [](Value, std::span<const Value>) {
        const auto& all = rtcHeaderExtensions();
        return hostArrayOf(all.size(), [&](size_t i) { return ev::fromUtf8(all[i].uri); });
    });
    ev::registerGlobal("__bro_rtc", b.get());
    ev::runEntry(bro_rtc_objects_main);
    ev::runEntry(bro_rtc_main);
    for (const char* name : kRtcGlobals) adoptGlobalProperty(name);
}

void closeRtcConnections() {
    for (const auto& weak : std::exchange(connections(), {}))
        if (const HeldRef held = weak.lock()) held->close();
}

void resetRtcModule() {
    const ev::Persistent module(ev::globalValue("__bro_rtc").value);
    if (ev::isObject(module.get())) {
        const Value reset = ev::getProperty(module.get(), "reset");
        if (ev::isFunction(reset))
            if (const ev::CallResult r = ev::call(reset, module.get(), {}); r.thrown) reportBronzeError("__bro_rtc", r.value);
    }
    closeRtcConnections();
}

}  // namespace bro::bronze_host
