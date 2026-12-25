// What an offer and an answer say (RFC 9429, 5.2 and 5.3).

#include "net/rtc/session/jsep.h"

#include <algorithm>
#include <set>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr const char* kRtpProtocol = "UDP/TLS/RTP/SAVPF";
constexpr const char* kDataProtocol = "UDP/DTLS/SCTP";

/// Codecs that only accompany another one.
bool isHelper(const RtpCodec& c) {
    for (const char* name : {"rtx", "red", "ulpfec", "flexfec-03", "CN", "telephone-event"}) {
        if (c.isNamed(name)) return true;
    }
    return false;
}

RtpCodec retransmission(uint8_t payloadType, uint32_t clockRate, uint8_t of) {
    RtpCodec c;
    c.payloadType = payloadType;
    c.name = "rtx";
    c.clockRate = clockRate;
    c.fmtp = "apt=" + std::to_string(of);
    return c;
}

/// RED names the payload type of what it carries, which may not be the one the
/// configuration has.
void renumberRed(std::vector<RtpCodec>& codecs) {
    for (RtpCodec& red : codecs) {
        if (!red.isNamed("red")) continue;
        const auto of = std::find_if(codecs.begin(), codecs.end(), [&](const RtpCodec& c) {
            return !isHelper(c) && c.clockRate == red.clockRate;
        });
        if (of == codecs.end()) continue;
        const std::string type = std::to_string(of->payloadType);
        red.fmtp = type + "/" + type;
    }
}

/// Ours of an H.264 that both have. Unless both say that the two directions may
/// be of different levels (RFC 6184, 8.2.2), the lower one is for both.
void agreeLevel(RtpCodec& ours, const RtpCodec& theirs) {
    constexpr std::string_view kKey = "profile-level-id=";
    if (!ours.isNamed("H264")) return;
    if (ours.parameter("level-asymmetry-allowed") == "1" && theirs.parameter("level-asymmetry-allowed") == "1") return;
    const std::string id = theirs.parameter("profile-level-id").value_or("42000a");
    const size_t at = ours.fmtp.find(kKey);
    if (id.size() != 6 || at == std::string::npos || ours.fmtp.size() < at + kKey.size() + 6) return;
    const auto level = [](std::string_view digits) {
        int v = 0;
        for (const char d : digits) v = v * 16 + (d >= '0' && d <= '9' ? d - '0' : (d | 0x20) - 'a' + 10);
        return v;
    };
    const size_t digits = at + kKey.size() + 4;
    if (level(std::string_view(id).substr(4)) < level(std::string_view(ours.fmtp).substr(digits, 2)))
        ours.fmtp.replace(digits, 2, id.substr(4));
}

MediaSection refused(const MediaSection& of) {
    MediaSection s;
    s.kind = of.kind;
    s.port = 0;
    s.protocol = of.protocol;
    s.mid = of.mid;
    s.direction = Direction::Inactive;
    s.unknownMedia = of.unknownMedia;
    s.unknownFormats = of.unknownFormats;
    return s;
}

}  // namespace

/// The payload types and extension ids of one offer. What earlier descriptions
/// said stays as it was, because packets with it may still be on their way.
class JsepSession::Numbers {
public:
    void keep(const SessionDescription& sdp) {
        for (const MediaSection& s : sdp.media) {
            if (s.rejected()) continue;
            for (const RtpCodec& c : s.codecs) codecs_.emplace(c.payloadType, c);
            for (const HeaderExtension& e : s.extensions) extensions_.emplace(e.id, e.uri);
        }
    }

    std::optional<uint8_t> codec(const RtpCodec& wanted) {
        for (const auto& [type, c] : codecs_) {
            const std::optional<uint8_t> repeats = wanted.repeats();
            if (repeats ? (c.repeats() == repeats && c.clockRate == wanted.clockRate) : sameCodec(c, wanted)) return type;
        }
        if (const auto type = freeType(wanted.payloadType)) {
            codecs_.emplace(*type, wanted);
            return type;
        }
        return std::nullopt;
    }

    std::optional<uint16_t> extension(const std::string& uri) {
        for (const auto& [id, name] : extensions_) {
            if (name == uri) return id;
        }
        // 15 means something else in the one-byte form.
        for (uint16_t id = 1; id <= 255; ++id) {
            if (id != 15 && extensions_.emplace(id, uri).second) return id;
        }
        return std::nullopt;
    }

private:
    std::optional<uint8_t> freeType(uint8_t liked) const {
        if (codecs_.count(liked) == 0) return liked;
        for (int type = 127; type >= 96; --type) {
            if (codecs_.count(static_cast<uint8_t>(type)) == 0) return static_cast<uint8_t>(type);
        }
        for (int type = 63; type >= 35; --type) {
            if (codecs_.count(static_cast<uint8_t>(type)) == 0) return static_cast<uint8_t>(type);
        }
        return std::nullopt;
    }

    std::map<uint8_t, RtpCodec> codecs_;
    std::map<uint16_t, std::string> extensions_;
};

// ---- names ----------------------------------------------------------------

std::string JsepSession::randomText(size_t length) const {
    static constexpr char kLetters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < length; ++i) out.push_back(kLetters[random() & 63u]);
    return out;
}

IceParameters JsepSession::newIce() const {
    IceParameters ice;
    ice.ufrag = randomText(8);
    ice.pwd = randomText(24);
    ice.trickle = true;
    return ice;
}

bool JsepSession::midTaken(std::string_view mid) const {
    for (const Description* d : {&currentLocal_, &currentRemote_, &pendingLocal_, &pendingRemote_}) {
        if (*d && (*d)->sdp.find(mid) != nullptr) return true;
    }
    return byMid(mid) != nullptr;
}

std::string JsepSession::newMid() const {
    for (uint32_t n = 0;; ++n) {
        std::string mid = std::to_string(n);
        const bool proposed = std::any_of(transceivers_.begin(), transceivers_.end(),
                                          [&](const Transceiver& t) { return t.proposedMid == mid; });
        if (!proposed && !midTaken(mid)) return mid;
    }
}

std::string JsepSession::proposeMid(Transceiver& t) {
    if (!t.mid.empty()) return t.mid;
    if (t.proposedMid.empty() || midTaken(t.proposedMid)) {
        t.proposedMid.clear();
        t.proposedMid = newMid();
    }
    return t.proposedMid;
}

// ---- codecs ---------------------------------------------------------------

std::vector<RtpCodec> JsepSession::allowedCodecs(const Transceiver& t) const {
    const std::vector<RtpCodec>& all = t.kind == MediaKind::Audio ? config_.audioCodecs : config_.videoCodecs;
    if (t.codecPreferences.empty()) return all;
    std::vector<RtpCodec> out;
    bool repeats = false;
    for (const RtpCodec& liked : t.codecPreferences) {
        if (liked.isNamed("rtx")) {
            repeats = true;
            continue;
        }
        const auto it = std::find_if(all.begin(), all.end(), [&](const RtpCodec& c) { return sameCodec(c, liked); });
        if (it != all.end()) out.push_back(*it);
    }
    if (repeats) {
        for (const RtpCodec& c : all) {
            if (c.isNamed("rtx")) out.push_back(c);
        }
    }
    return out;
}

/// Those of their codecs that we have too, in their order and with their
/// payload types, configured as ours are.
std::vector<RtpCodec> JsepSession::commonCodecs(const Transceiver& t, const std::vector<RtpCodec>& theirs) const {
    const std::vector<RtpCodec> ours = allowedCodecs(t);
    std::vector<RtpCodec> out;
    for (const RtpCodec& their : theirs) {
        if (their.isNamed("rtx")) continue;
        const auto our = std::find_if(ours.begin(), ours.end(), [&](const RtpCodec& c) { return sameCodec(c, their); });
        if (our == ours.end()) continue;
        RtpCodec c = *our;
        c.payloadType = their.payloadType;
        agreeLevel(c, their);
        std::erase_if(c.feedback, [&](const std::string& f) {
            return std::find(their.feedback.begin(), their.feedback.end(), f) == their.feedback.end();
        });
        out.push_back(c);
        const bool weRepeat = std::any_of(ours.begin(), ours.end(),
                                          [&](const RtpCodec& r) { return r.repeats() == our->payloadType; });
        if (!weRepeat) continue;
        for (const RtpCodec& r : theirs) {
            if (r.repeats() != their.payloadType) continue;
            out.push_back(retransmission(r.payloadType, r.clockRate, their.payloadType));
            break;
        }
    }
    renumberRed(out);
    const bool any = std::any_of(out.begin(), out.end(), [](const RtpCodec& c) { return !isHelper(c); });
    return any ? out : std::vector<RtpCodec>{};
}

// ---- sections -------------------------------------------------------------

void JsepSession::addSender(const Transceiver& t, const std::vector<std::string>& rids, MediaSection& s) const {
    if (!sends(s.direction)) return;
    for (const std::string& stream : t.senderStreams) s.msids.push_back({stream, t.senderId});
    if (s.msids.empty()) s.msids.push_back({"-", t.senderId});
    if (!rids.empty()) {
        for (const std::string& rid : rids) {
            s.rids.push_back({rid, true, {}});
            s.simulcastSend.push_back({rid});
        }
        return;
    }
    s.ssrcs.push_back({t.ssrc, cname_});
    if (std::any_of(s.codecs.begin(), s.codecs.end(), [](const RtpCodec& c) { return c.isNamed("rtx"); })) {
        s.ssrcs.push_back({t.rtxSsrc, cname_});
        s.ssrcGroups.push_back({"FID", {t.ssrc, t.rtxSsrc}});
    }
    if (std::any_of(s.codecs.begin(), s.codecs.end(), [](const RtpCodec& c) { return c.isNamed("flexfec-03"); })) {
        s.ssrcs.push_back({t.fecSsrc, cname_});
        s.ssrcGroups.push_back({"FEC-FR", {t.ssrc, t.fecSsrc}});
    }
}

MediaSection JsepSession::offerMedia(const Transceiver& t, const std::string& mid, Numbers& numbers) {
    MediaSection s;
    s.kind = t.kind;
    s.protocol = kRtpProtocol;
    s.mid = mid;
    s.direction = t.direction;
    s.rtcpMux = true;
    s.rtcpReducedSize = true;
    const std::vector<RtpCodec> ours = allowedCodecs(t);
    for (const RtpCodec& c : ours) {
        if (c.isNamed("rtx") || (c.receiveOnly && s.direction == Direction::SendOnly)) continue;
        const std::optional<uint8_t> type = numbers.codec(c);
        if (!type) continue;
        s.codecs.push_back(c);
        s.codecs.back().payloadType = *type;
        for (const RtpCodec& r : ours) {
            if (r.repeats() != c.payloadType) continue;
            RtpCodec repeat = retransmission(r.payloadType, r.clockRate, *type);
            const std::optional<uint8_t> repeatType = numbers.codec(repeat);
            if (!repeatType) break;
            repeat.payloadType = *repeatType;
            s.codecs.push_back(std::move(repeat));
            break;
        }
    }
    renumberRed(s.codecs);
    for (const ExtensionUse& e : t.extensions) {
        if (!e.direction) continue;
        if (const std::optional<uint16_t> id = numbers.extension(e.uri)) s.extensions.push_back({*id, e.uri, *e.direction});
    }
    addSender(t, t.sendRids, s);
    return s;
}

MediaSection JsepSession::offerData(const std::string& mid) const {
    MediaSection s;
    s.kind = MediaKind::Application;
    s.protocol = kDataProtocol;
    s.mid = mid;
    s.sctpPort = config_.sctpPort;
    s.maxMessageSize = config_.maxMessageSize;
    return s;
}

void JsepSession::answerMedia(const Transceiver& t, const MediaSection& theirs, MediaSection& s) const {
    s.direction = intersect(t.direction, reversed(theirs.direction));
    s.rtcpMux = true;
    s.rtcpReducedSize = theirs.rtcpReducedSize;
    s.codecs = commonCodecs(t, theirs.codecs);
    if (s.direction == Direction::SendOnly) {
        s.codecs = sendableCodecs(std::move(s.codecs));
        if (std::all_of(s.codecs.begin(), s.codecs.end(), isHelper)) return s.codecs.clear();
    }
    std::set<uint16_t> used;
    for (const HeaderExtension& e : theirs.extensions) {
        const auto ours = std::find_if(t.extensions.begin(), t.extensions.end(),
                                       [&](const ExtensionUse& o) { return o.uri == e.uri && o.direction; });
        if (ours == t.extensions.end() || !used.insert(e.id).second) continue;
        s.extensions.push_back({e.id, e.uri, intersect(*ours->direction, reversed(e.direction))});
    }
    addSender(t, agreedRids(t.sendRids, theirs), s);
}

// ---- offers ---------------------------------------------------------------

void JsepSession::buildOffer(bool restart, SessionDescription& d) {
    const SessionDescription* const before = pendingLocal_ ? &pendingLocal_->sdp
                                             : currentLocal_ ? &currentLocal_->sdp
                                                             : nullptr;
    d.sessionId = sessionId_;
    d.version = version_++;
    d.extmapAllowMixed = true;

    Numbers numbers;
    for (const Description* earlier : {&currentLocal_, &pendingLocal_, &currentRemote_}) {
        if (*earlier) numbers.keep((*earlier)->sdp);
    }

    std::vector<Transceiver*> unplaced;
    for (Transceiver& t : transceivers_) {
        if (t.mid.empty() && !t.stopping && !t.stopped) unplaced.push_back(&t);
    }
    bool dataPlaced = !dataWanted_;
    size_t nextUnplaced = 0;
    // A section both ends know to be refused may be used for something else.
    const auto isFree = [&](size_t i) {
        if (!currentLocal_ || !currentRemote_) return false;
        if (i >= currentLocal_->sdp.media.size() || i >= currentRemote_->sdp.media.size()) return false;
        return currentLocal_->sdp.media[i].rejected() || currentRemote_->sdp.media[i].rejected();
    };
    if (before != nullptr) {
        for (size_t i = 0; i < before->media.size(); ++i) {
            const MediaSection& was = before->media[i];
            const bool free = isFree(i);
            if (was.kind == MediaKind::Application && was.unknownMedia.empty() && !was.rejected() &&
                (!free || state_ != SignalingState::Stable)) {
                d.media.push_back(offerData(was.mid));
                dataPlaced = true;
                continue;
            }
            const Transceiver* const t = was.mid.empty() ? nullptr : byMid(was.mid);
            if (t != nullptr) {
                const bool live = !t->stopping && !t->stopped;
                d.media.push_back(live ? offerMedia(*t, was.mid, numbers) : refused(was));
            } else if (free && nextUnplaced < unplaced.size()) {
                Transceiver& fresh = *unplaced[nextUnplaced++];
                d.media.push_back(offerMedia(fresh, proposeMid(fresh), numbers));
            } else {
                d.media.push_back(refused(was));
            }
        }
    }
    for (; nextUnplaced < unplaced.size(); ++nextUnplaced) {
        Transceiver& fresh = *unplaced[nextUnplaced];
        d.media.push_back(offerMedia(fresh, proposeMid(fresh), numbers));
    }
    if (!dataPlaced) d.media.push_back(offerData(newMid()));

    // Transports: what has one keeps it, what is new joins the bundle there is.
    // Without one, sections get their own as the policy says, and those that do
    // not only exist if they are bundled.
    std::map<uint32_t, IceParameters> restarted;
    const auto iceOf = [&](uint32_t id) {
        const Transport* const known = transport(id);
        if (known != nullptr && !restart) return known->local;
        const auto [it, fresh] = restarted.try_emplace(id);
        if (fresh) it->second = newIce();
        return it->second;
    };
    const std::optional<uint32_t> agreed = agreedBundle();
    std::set<MediaKind> kinds;
    std::vector<std::string> bundle;
    std::vector<std::string> joining;
    for (MediaSection& s : d.media) {
        if (s.rejected()) continue;
        const bool firstOfKind = kinds.insert(s.kind).second;
        const auto known = transportOf_.find(s.mid);
        const MediaSection* const pending = pendingLocal_ ? pendingLocal_->sdp.find(s.mid) : nullptr;
        if (pending != nullptr && pending->bundleOnly) {
            s.bundleOnly = true;
        } else if (known != transportOf_.end()) {
            s.ice = iceOf(known->second);
        } else if (agreed) {
            s.ice = iceOf(*agreed);
        } else if (config_.bundlePolicy == BundlePolicy::MaxCompat ||
                   (config_.bundlePolicy == BundlePolicy::Balanced ? firstOfKind : bundle.empty() && joining.empty())) {
            s.ice = newIce();
        } else {
            s.bundleOnly = true;
        }
        if (s.bundleOnly) {
            s.port = 0;
        } else {
            s.ice.trickle = true;
            s.fingerprints = config_.fingerprints;
            s.setup = DtlsSetup::ActPass;
        }
        (known != transportOf_.end() && !s.bundleOnly ? bundle : joining).push_back(s.mid);
    }
    bundle.insert(bundle.end(), joining.begin(), joining.end());
    if (!bundle.empty()) d.bundles.push_back(std::move(bundle));
}

JsepError JsepSession::createOffer(bool iceRestart, std::string& sdp) {
    if (state_ != SignalingState::Stable && state_ != SignalingState::HaveLocalOffer) {
        return {JsepError::Kind::InvalidState, "an offer can be made when stable or after another one of ours"};
    }
    SessionDescription offer;
    buildOffer(iceRestart || restartWanted_, offer);
    carryCandidates(offer);
    lastOfferText_ = writeSdp(offer);
    lastOffer_ = std::move(offer);
    sdp = lastOfferText_;
    return {};
}

// ---- answers --------------------------------------------------------------

void JsepSession::buildAnswer(SessionDescription& d) {
    const SessionDescription& theirs = pendingRemote_->sdp;
    d.sessionId = sessionId_;
    d.version = version_++;
    d.extmapAllowMixed = theirs.extmapAllowMixed;

    std::set<std::string_view> accepted;
    for (const MediaSection& their : theirs.media) {
        MediaSection s = refused(their);
        const MediaSection& way = remoteWay(theirs, their.mid);
        bool take = !their.rejected() && their.unknownMedia.empty() && !way.ice.ufrag.empty() &&
                    !way.fingerprints.empty() && (!their.bundleOnly || theirs.bundleOf(their.mid) != nullptr);
        if (take && their.kind == MediaKind::Application) {
            s.sctpPort = config_.sctpPort;
            s.maxMessageSize = config_.maxMessageSize;
            s.direction = Direction::SendRecv;
        } else if (take) {
            const Transceiver* const t = byMid(their.mid);
            take = t != nullptr && !t->stopping && !t->stopped && their.rtcpMux &&
                   their.protocol.find("RTP/SAVPF") != std::string::npos;
            if (take) answerMedia(*t, their, s);
            if (s.codecs.empty()) {
                s = refused(their);
                take = false;
            }
        }
        if (take) {
            s.port = 9;
            accepted.insert(their.mid);
        }
        d.media.push_back(std::move(s));
    }

    for (const std::vector<std::string>& group : theirs.bundles) {
        std::vector<std::string> ours;
        for (const std::string& mid : group) {
            if (accepted.count(mid) != 0) ours.push_back(mid);
        }
        if (!ours.empty()) d.bundles.push_back(std::move(ours));
    }

    // One set of parameters for each transport. New ones when the offer had new ones.
    std::map<std::string, std::pair<IceParameters, DtlsSetup>> made;
    for (MediaSection& s : d.media) {
        if (s.rejected()) continue;
        const std::vector<std::string>* const group = d.bundleOf(s.mid);
        const auto [it, fresh] = made.try_emplace(group != nullptr ? group->front() : s.mid);
        if (fresh) {
            const MediaSection& way = remoteWay(theirs, it->first);
            const Transport* old = nullptr;
            const std::vector<std::string> own{s.mid};
            for (const std::string& mid : group != nullptr ? *group : own) {
                const auto known = transportOf_.find(mid);
                if (old == nullptr && known != transportOf_.end()) old = std::as_const(*this).transport(known->second);
            }
            const bool same = old != nullptr && old->hasRemote && old->remote == way.ice;
            it->second.first = same ? old->local : newIce();
            if (way.setup == DtlsSetup::Active) it->second.second = DtlsSetup::Passive;
            else if (way.setup == DtlsSetup::Passive) it->second.second = DtlsSetup::Active;
            else if (old != nullptr && old->role != DtlsSetup::None) it->second.second = old->role;
            else it->second.second = DtlsSetup::Active;
        }
        s.ice = it->second.first;
        s.ice.trickle = true;
        s.setup = it->second.second;
        s.fingerprints = config_.fingerprints;
    }
}

JsepError JsepSession::createAnswer(std::string& sdp) {
    if (state_ != SignalingState::HaveRemoteOffer && state_ != SignalingState::HaveLocalPrAnswer) {
        return {JsepError::Kind::InvalidState, "there is no offer to answer"};
    }
    SessionDescription answer;
    buildAnswer(answer);
    carryCandidates(answer);
    lastAnswerText_ = writeSdp(answer);
    lastAnswer_ = std::move(answer);
    sdp = lastAnswerText_;
    return {};
}

}  // namespace bro::net::rtc
