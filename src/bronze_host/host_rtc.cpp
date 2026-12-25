// `__bro_rtc`, what js/rtc_*.js are written over:
//   open({servers: [{url, user, password}], relayOnly, bundlePolicy, certificate}) -> a connection
//   server(url)        0 for no URL of RTCIceServer, 1 for STUN, 2 for TURN
//   certificate(bits)  one of RSA with so many bits, or of ECDSA with 0; print() is its fingerprint in SDP's form
//   codecs(kind, sending)      {mimeType, clockRate, channels, sdpFmtpLine}; `sending`: without what is only received
//   extensions(kind, sending)  the header extensions' URIs
//
// A connection's calls are below. Those that can fail return {error, message,
// line}, the DOMException's name first, and otherwise what they are for. What
// happens on the network waits in it until next() is called, which
// js/rtc_connection.js does once a frame.

#include "bronze_host/host_rtc.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_video_frame.h"
#include "bronze_host/host_extensions.h"
#include "engine/app_permissions.h"
#include "video/call_h264.h"
#include "video/media_support.h"

#include <algorithm>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

extern "C" void bro_rtc_objects_main();
extern "C" void bro_rtc_config_main();
extern "C" void bro_rtc_transports_main();
extern "C" void bro_rtc_channels_main();
extern "C" void bro_rtc_dtmf_main();
extern "C" void bro_rtc_media_main();
extern "C" void bro_rtc_stats_main();
extern "C" void bro_rtc_connection_main();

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

/// [{rid, active, maxBitrate, scaleResolutionDownBy, maxFramerate, weight, temporal, spatial}]
std::vector<EncodingSettings> encodingsOf(Value list) {
    std::vector<EncodingSettings> out;
    eachOf(list, [&](Value v) {
        const ev::Persistent from(v);
        const auto number = [&](const char* key, double otherwise) {
            const Value n = ev::getProperty(from.get(), key);
            return missing(n) ? otherwise : ev::toDouble(n);
        };
        EncodingSettings e;
        e.rid = textOf(from.get(), "rid");
        e.active = flagOf(from.get(), "active");
        const double bits = number("maxBitrate", 0);
        if (bits > 0) e.mostKbps = std::max(satCast<int>(bits / 1000), 1);
        e.scaleDown = std::max(number("scaleResolutionDownBy", 1), 1.0);
        e.mostFps = number("maxFramerate", 0);
        e.priority = number("weight", 1);
        e.temporalLayers = std::clamp(satCast<int>(number("temporal", 1)), 1, 3);
        e.spatialLayers = std::clamp(satCast<int>(number("spatial", 1)), 1, 3);
        out.push_back(std::move(e));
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
    o.set("rids", textsValue(t.sendRids));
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
        case RtcEvent::Kind::Association:
            // streams: those of the channels that were there before it was up
            o.set("kind", "association");
            o.set("client", ev::fromBool(e.flag));
            o.set("most", ev::fromDouble(e.state));
            o.set("streams", hostArrayOf(e.streams.size(), [&](size_t i) {
                ObjectBuilder b;
                b.set("id", ev::fromDouble(e.streams[i].first));
                b.set("stream", ev::fromDouble(e.streams[i].second));
                return b.get();
            }));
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
                    else if (const auto* text = std::get_if<std::string>(&value)) b.set(name, *text);
                    else b.set(name, ev::null());
                }
                return b.get();
            }));
            break;
        default:   // of a transport: states() says what it comes to
            o.set("kind", "state");
            o.set("message", e.text);
            if (e.kind != RtcEvent::Kind::Gathering || e.mid.empty()) break;
            // With the last candidate of a section it says which one.
            o.set("ended", ev::fromBool(static_cast<IceGathering>(e.state) == IceGathering::Complete));
            o.set("mid", e.mid);
            o.set("section", ev::fromDouble(e.section));
            o.set("ufrag", e.candidate.ufrag);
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
    // addTransceiver(kind, direction, track or "", streams, rids of simulcast) -> its id
    b.def("addTransceiver", 5, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return closedValue();
        const std::string kind = textAt(a, 0), direction = textAt(a, 1), track = textAt(a, 2);
        const std::vector<std::string> streams = textsOf(argAt(a, 3)), rids = textsOf(argAt(a, 4));
        const uint32_t id = h->connection->jsep().addTransceiver(kindNamed(kind), directionNamed(direction), track, streams, rids);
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
            const std::string fmtp = textOf(v, "sdpFmtpLine");
            const auto it = std::find_if(known.begin(), known.end(), [&](const RtpCodec& c) {
                return c.isNamed(name) && (c.isNamed("rtx") || c.fmtp == fmtp);
            });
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
    // extensionsOf(id) -> [{uri, direction}], as it offers them, or null; setExtensions(id, a direction for
    // each). One that is not offered is "stopped".
    b.def("extensionsOf", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        const Transceiver* of = h ? h->connection->jsep().transceiver(u32At(a, 0)) : nullptr;
        if (!of) return ev::null();
        const std::vector<ExtensionUse> all = of->extensions;
        return hostArrayOf(all.size(), [&](size_t i) {
            ObjectBuilder e;
            e.set("uri", all[i].uri);
            e.set("direction", all[i].direction ? directionName(*all[i].direction) : "stopped");
            return e.get();
        });
    });
    b.def("setExtensions", 2, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return ev::undefined();
        const uint32_t id = u32At(a, 0);
        std::vector<std::optional<Direction>> directions;
        for (const std::string& name : textsOf(argAt(a, 1)))
            directions.push_back(name == "stopped" ? std::optional<Direction>() : directionNamed(name));
        h->connection->jsep().setExtensions(id, directions);
        return ev::undefined();
    });
    // tone(id, key, ms): 0 to 9, 10 for *, 11 for #, 12 to 15 for A to D
    b.def("tone", 3, [](Value t, std::span<const Value> a) {
        const uint32_t key = u32At(a, 1);
        if (Held* h = heldOf(t); h && key < 16)
            h->connection->playTone(u32At(a, 0), static_cast<uint8_t>(key), satCast<int64_t>(numAt(a, 2) * 1000));
        return ev::undefined();
    });
    b.def("cname", 0, [](Value t, std::span<const Value>) {
        Held* h = heldOf(t);
        return ev::fromUtf8(h ? h->connection->jsep().cname() : std::string());
    });
    // plan(id): what was agreed for it last, or null:
    // {direction, transport, cname, reducedSize, send: codecs, receive: codecs, extensions, rids}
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
        o.set("rids", textsValue(p.sendRids));   // of the encodings the other end takes
        o.set("extensions", hostArrayOf(p.extensions.size(), [&](size_t i) {
            ObjectBuilder e;
            e.set("uri", p.extensions[i].uri);
            e.set("id", ev::fromDouble(p.extensions[i].id));
            e.set("direction", directionName(p.extensions[i].direction));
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
    // sending(id, codec, encodings): what encodes for it
    b.def("sending", 3, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        if (!h) return ev::null();
        auto sending = std::make_shared<std::unique_ptr<RtcSending>>(std::make_unique<RtcSending>(
            h->connection->sender(u32At(a, 0)), textAt(a, 1), encodingsOf(argAt(a, 2))));
        std::erase_if(h->sendings, [](const auto& w) { return w.expired(); });
        h->sendings.push_back(sending);
        return g_sendingClass.createInstance(std::make_unique<SendingRef>(std::move(sending)));
    });
}

void decorateTaps(ObjectBuilder& b) {
    // tapSender(id, tap), tapReceiver(id, tap): what its frames go through, of
    // `__bro_rtc_transform`, or null
    b.def("tapSender", 2, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        const Transceiver* of = h ? h->connection->jsep().transceiver(u32At(a, 0)) : nullptr;
        if (of) h->connection->sender(of->id)->setTap(rtcFrameTapOf(argAt(a, 1)), of->kind == MediaKind::Video);
        return ev::undefined();
    });
    b.def("tapReceiver", 2, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        const auto it = h ? h->receivers.find(u32At(a, 0)) : std::map<uint32_t, std::shared_ptr<RtcReceiver>>::iterator{};
        if (!h || it == h->receivers.end()) return ev::undefined();
        const bool video = dynamic_cast<RtcPictureReceiver*>(it->second.get()) != nullptr;
        it->second->setTap(rtcFrameTapOf(argAt(a, 1)), video, h->connection->networkWake());
        return ev::undefined();
    });
}

/// As RTCIceCandidateInit.
Value candidateValue(const IceCandidate& c, const Connection::IceView& of) {
    ObjectBuilder o;
    o.set("candidate", writeCandidate(c));
    o.set("sdpMid", of.mid);
    o.set("sdpMLineIndex", of.section < 0 ? ev::null() : ev::fromDouble(of.section));
    o.set("usernameFragment", c.ufrag.empty() ? ev::null() : ev::fromUtf8(c.ufrag));
    return o.get();
}

Value candidatesValue(const std::vector<IceCandidate>& all, const Connection::IceView& of) {
    return hostArrayOf(all.size(), [&](size_t i) { return candidateValue(all[i], of); });
}

Value parametersValue(const IceParameters& p) {
    ObjectBuilder o;
    o.set("usernameFragment", p.ufrag);
    o.set("password", p.pwd);
    return o.get();
}

void decorateTransports(ObjectBuilder& b) {
    // transportId(mid) -> 0 for none; transportMid(id) -> a section it has, "" once it is gone
    b.def("transportId", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        return ev::fromDouble(h ? h->connection->transportId(textAt(a, 0)) : 0);
    });
    b.def("transportMid", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        return ev::fromUtf8(h ? h->connection->transportMid(u32At(a, 0)) : std::string());
    });
    b.def("transportState", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        const std::string state = h ? h->connection->transportState(textAt(a, 0)) : "closed";
        return ev::fromUtf8(state.empty() ? "new" : state);
    });
    // iceTransport(mid), of the one a section runs over, or null: {role, state, gathering, local, remote or
    // null: {usernameFragment, password}, localCandidates, remoteCandidates, selected: {local, remote} or null}
    b.def("iceTransport", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        const auto found = h ? h->connection->iceView(textAt(a, 0)) : std::nullopt;
        if (!found) return ev::null();
        const Connection::IceView& v = *found;
        ObjectBuilder o;
        o.set("role", v.role);
        o.set("state", v.state);
        o.set("gathering", v.gathering);
        o.set("local", parametersValue(v.local));
        o.set("remote", v.hasRemote ? parametersValue(v.remote) : ev::null());
        o.set("localCandidates", candidatesValue(v.localCandidates, v));
        o.set("remoteCandidates", candidatesValue(v.remoteCandidates, v));
        if (v.selected) {
            ObjectBuilder pair;
            pair.set("local", candidateValue(v.selected->first, v));
            pair.set("remote", candidateValue(v.selected->second, v));
            o.set("selected", pair.get());
        } else {
            o.set("selected", ev::null());
        }
        return o.get();
    });
    // remoteCertificates(mid): DER, none before DTLS is done
    b.def("remoteCertificates", 1, [](Value t, std::span<const Value> a) {
        Held* h = heldOf(t);
        const Buffer der = h ? h->connection->remoteCertificate(textAt(a, 0)) : Buffer{};
        return hostArrayOf(der.empty() ? 0 : 1, [&](size_t) { return makeUint8Array(der); });
    });
    // dataTransport(): {transport, mid, maxMessageSize}, or null before a description of ours has data
    b.def("dataTransport", 0, [](Value t, std::span<const Value>) {
        Held* h = heldOf(t);
        const auto s = h ? h->connection->jsep().dataSection() : std::nullopt;
        if (!s) return ev::null();
        ObjectBuilder o;
        o.set("transport", ev::fromDouble(s->transport));
        o.set("mid", s->mid);
        o.set("maxMessageSize", ev::fromDouble(static_cast<double>(s->remoteMaxMessageSize)));
        return o.get();
    });
}

void decorateConnection(ObjectBuilder& b) {
    decorateDescriptions(b);
    decorateTransceivers(b);
    decorateTaps(b);
    decorateTransports(b);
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
        init.id = smallOf(from.get(), "id");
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
        if (s && f && f->picture) s->picture(f->upright(), satCast<int64_t>(numAt(a, 1)));
        return ev::undefined();
    });
    b.def("sound", 4, [](Value t, std::span<const Value> a) {
        std::vector<float> samples;
        RtcSending* s = sendingOf(t);
        if (s && readFloatVector(argAt(a, 0), samples))
            s->sound(std::move(samples), satCast<int64_t>(numAt(a, 1)), u32At(a, 2), u32At(a, 3));
        return ev::undefined();
    });
    // change(encodings): as many of them, while it goes on
    b.def("change", 1, [](Value t, std::span<const Value> a) {
        std::vector<EncodingSettings> encodings = encodingsOf(argAt(a, 0));
        if (RtcSending* s = sendingOf(t)) s->change(std::move(encodings));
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
    // sources(contributing): [{source, rtpTimestamp, age, audioLevel}] of the last ten seconds, age in ms
    b.def("sources", 1, [](Value t, std::span<const Value> a) {
        const auto* r = receiverOf<RtcReceiver>(t);
        const std::vector<RtcReceiver::From> all = r ? r->sources(boolAt(a, 0)) : std::vector<RtcReceiver::From>{};
        const double level = r ? r->level() : 0;
        const net::Micros now = TransportHost::now();
        return hostArrayOf(all.size(), [&](size_t i) {
            ObjectBuilder o;
            o.set("source", ev::fromDouble(all[i].source));
            o.set("rtpTimestamp", ev::fromDouble(all[i].timestamp));
            o.set("age", ev::fromDouble(static_cast<double>(now - all[i].at) / 1000));
            o.set("audioLevel", ev::fromDouble(level));
            return o.get();
        });
    });
    // setTarget(ms): at least so long everything waits
    b.def("setTarget", 1, [](Value t, std::span<const Value> a) {
        if (auto* r = receiverOf<RtcReceiver>(t)) r->setTarget(satCast<int64_t>(numAt(a, 0) * 1000));
        return ev::undefined();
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

// Whether the system encodes H.264 is found out by trying, which takes a while:
// begun with the module, and waited for where it has to be known.
std::shared_future<bool>& h264Sends() {
    static auto* known = new std::shared_future<bool>();   // waited for by closeRtcConnections
    return *known;
}

void learnWhatIsSent() {
    if (!h264Sends().valid()) h264Sends() = std::async(std::launch::async, [] { return video::callSendsH264(); }).share();
}

void knowVideoAbilities() {
    static bool told = false;
    if (std::exchange(told, true)) return;
    learnWhatIsSent();
    VideoAbilities can;
    can.h264 = video::decodesVideo(video::Codec::H264);
    can.h264Sends = can.h264 && h264Sends().get();
    can.av1 = video::decodesVideo(video::Codec::AV1);
    setVideoAbilities(can);
}

Value openConnection(Value, std::span<const Value> a) {
    const ev::Persistent from(argAt(a, 0));
    if (!ev::isObject(from.get())) return ev::throwTypeError("needs a configuration");
    knowVideoAbilities();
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

    learnWhatIsSent();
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
    b.def("certificate", 1, [](Value, std::span<const Value> a) {
        std::shared_ptr<const Certificate> made = Certificate::make(satCast<int>(numAt(a, 0)));
        if (!made) return ev::throwValue(hostMakeDomError("OperationError", "the certificate could not be made"));
        return g_certificateClass.createInstance(std::make_unique<CertificateRef>(std::move(made)));
    });
    b.def("codecs", 2, [](Value, std::span<const Value> a) {
        const MediaKind kind = kindNamed(textAt(a, 0));
        knowVideoAbilities();
        std::vector<RtpCodec> all = kind == MediaKind::Video ? rtcVideoCodecs() : rtcAudioCodecs();
        if (boolAt(a, 1)) all = sendableCodecs(std::move(all));
        // RTX once, as browsers have it, whatever it repeats.
        std::vector<RtpCodec> codecs;
        bool repeats = false;
        for (RtpCodec c : all) {
            if (c.isNamed("rtx")) {
                if (std::exchange(repeats, true)) continue;
                c.fmtp.clear();
            }
            codecs.push_back(std::move(c));
        }
        return codecsValue(codecs, kind, false);
    });
    // checkpoint(): the microtasks an event led to, before the next one
    b.def("checkpoint", 0, [](Value, std::span<const Value>) {
        if (ev::microtasksPending()) ev::drainMicrotasks();
        return ev::undefined();
    });
    b.def("extensions", 2, [](Value, std::span<const Value> a) {
        const auto& all = kindNamed(textAt(a, 0)) == MediaKind::Video && !boolAt(a, 1) ? rtcVideoExtensions() : rtcHeaderExtensions();
        return hostArrayOf(all.size(), [&](size_t i) { return ev::fromUtf8(all[i].uri); });
    });
    ev::registerGlobal("__bro_rtc", b.get());
    ev::runEntry(bro_rtc_objects_main);
    ev::runEntry(bro_rtc_config_main);
    ev::runEntry(bro_rtc_transports_main);
    ev::runEntry(bro_rtc_channels_main);
    ev::runEntry(bro_rtc_dtmf_main);
    installRtcTransforms(/*worker=*/false);
    ev::runEntry(bro_rtc_media_main);
    ev::runEntry(bro_rtc_stats_main);
    ev::runEntry(bro_rtc_connection_main);
    for (const char* name : kRtcGlobals) adoptGlobalProperty(name);
}

void closeRtcConnections() {
    if (h264Sends().valid()) h264Sends().wait();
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
