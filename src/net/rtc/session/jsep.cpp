// What the application asks for, candidates, and what the state comes to.

#include "net/rtc/session/jsep.h"

#include "net/rtc/session/sctp_association.h"

#include <algorithm>
#include <utility>

namespace bro::net::rtc {

JsepSession::JsepSession(JsepConfig config) : config_(std::move(config)) {
    if (!config_.random) config_.random = systemRandom;
    // Some parsers read the id as a signed number.
    sessionId_ = ((static_cast<uint64_t>(random()) << 32) | random()) & 0x7FFFFFFFFFFFFFFFull;
    cname_ = randomText(16);
}

// ---- transceivers ---------------------------------------------------------

uint32_t JsepSession::addTransceiver(MediaKind kind, Direction direction, std::string track,
                                     std::vector<std::string> streams, std::vector<std::string> sendRids) {
    Transceiver t;
    t.id = nextTransceiver_++;
    t.kind = kind;
    t.direction = direction;
    t.senderId = track.empty() ? randomText(16) : track;
    t.senderTrack = std::move(track);
    t.senderStreams = std::move(streams);
    t.sendRids = std::move(sendRids);
    // As another one of its kind has them already, or all of them.
    const auto like = std::find_if(transceivers_.begin(), transceivers_.end(),
                                   [&](const Transceiver& o) { return o.kind == kind && !o.stopping && !o.stopped; });
    if (like != transceivers_.end()) {
        t.extensions = like->extensions;
    } else {
        for (const HeaderExtension& e : kind == MediaKind::Audio ? config_.audioExtensions : config_.videoExtensions)
            t.extensions.push_back({e.uri, e.direction});
    }
    while (t.ssrc == 0) t.ssrc = random();
    while (t.rtxSsrc == 0 || t.rtxSsrc == t.ssrc) t.rtxSsrc = random();
    while (t.fecSsrc == 0 || t.fecSsrc == t.ssrc || t.fecSsrc == t.rtxSsrc) t.fecSsrc = random();
    transceivers_.push_back(std::move(t));
    return transceivers_.back().id;
}

uint32_t JsepSession::addTrack(MediaKind kind, std::string track, std::vector<std::string> streams) {
    for (Transceiver& t : transceivers_) {
        if (t.kind != kind || !t.senderTrack.empty() || t.stopping || t.stopped || t.everSent) continue;
        t.senderTrack = std::move(track);
        t.senderId = t.senderTrack;
        t.senderStreams = std::move(streams);
        t.direction = makeDirection(true, receives(t.direction));
        t.byAddTrack = true;
        return t.id;
    }
    const uint32_t id = addTransceiver(kind, Direction::SendRecv, std::move(track), std::move(streams));
    transceivers_.back().byAddTrack = true;
    return id;
}

void JsepSession::removeTrack(uint32_t id) {
    Transceiver* const t = byId(id);
    if (t == nullptr || t->senderTrack.empty()) return;
    t->senderTrack.clear();
    t->direction = makeDirection(false, receives(t->direction));
}

void JsepSession::replaceTrack(uint32_t id, std::string track) {
    if (Transceiver* const t = byId(id)) t->senderTrack = std::move(track);
}

void JsepSession::setSenderStreams(uint32_t id, std::vector<std::string> streams) {
    if (Transceiver* const t = byId(id)) t->senderStreams = std::move(streams);
}

void JsepSession::setDirection(uint32_t id, Direction direction) {
    if (Transceiver* const t = byId(id)) t->direction = direction;
}

bool JsepSession::setCodecPreferences(uint32_t id, std::vector<RtpCodec> codecs) {
    Transceiver* const t = byId(id);
    if (t == nullptr) return false;
    const std::vector<RtpCodec>& all = t->kind == MediaKind::Audio ? config_.audioCodecs : config_.videoCodecs;
    for (const RtpCodec& liked : codecs) {
        if (std::none_of(all.begin(), all.end(), [&](const RtpCodec& c) { return sameCodec(c, liked); })) return false;
    }
    t->codecPreferences = std::move(codecs);
    return true;
}

void JsepSession::setExtensions(uint32_t id, const std::vector<std::optional<Direction>>& directions) {
    Transceiver* const t = byId(id);
    if (t == nullptr) return;
    for (size_t i = 0; i < std::min(t->extensions.size(), directions.size()); ++i) t->extensions[i].direction = directions[i];
}

void JsepSession::stop(uint32_t id) {
    Transceiver* const t = byId(id);
    if (t == nullptr) return;
    t->stopping = true;
    t->direction = Direction::Inactive;
}

void JsepSession::close() {
    state_ = SignalingState::Closed;
    for (Transceiver& t : transceivers_) {
        t.stopping = t.stopped = true;
        t.direction = Direction::Inactive;
        t.currentDirection.reset();
    }
    transports_.clear();
    transportOf_.clear();
    saved_.reset();
}

// ---- lookups --------------------------------------------------------------

Transceiver* JsepSession::byId(uint32_t id) {
    for (Transceiver& t : transceivers_) {
        if (t.id == id) return &t;
    }
    return nullptr;
}

const Transceiver* JsepSession::transceiver(uint32_t id) const { return const_cast<JsepSession*>(this)->byId(id); }

const Transceiver* JsepSession::byMid(std::string_view mid) const {
    for (const Transceiver& t : transceivers_) {
        if (!mid.empty() && t.mid == mid) return &t;
    }
    return nullptr;
}

Transceiver* JsepSession::byMid(std::string_view mid) {
    return const_cast<Transceiver*>(std::as_const(*this).byMid(mid));
}

const JsepSession::Transport* JsepSession::transport(uint32_t id) const {
    for (const Transport& t : transports_) {
        if (t.id == id) return &t;
    }
    return nullptr;
}

JsepSession::Transport* JsepSession::transport(uint32_t id) {
    return const_cast<Transport*>(std::as_const(*this).transport(id));
}

const JsepSession::Description& JsepSession::agreedLocal() const {
    const bool provisional =
        state_ == SignalingState::HaveLocalPrAnswer || state_ == SignalingState::HaveRemotePrAnswer;
    return provisional ? pendingLocal_ : currentLocal_;
}

const JsepSession::Description& JsepSession::agreedRemote() const {
    const bool provisional =
        state_ == SignalingState::HaveLocalPrAnswer || state_ == SignalingState::HaveRemotePrAnswer;
    return provisional ? pendingRemote_ : currentRemote_;
}

std::optional<uint32_t> JsepSession::agreedBundle() const {
    if (!currentLocal_ || !currentRemote_) return std::nullopt;
    const SessionDescription& answer =
        currentLocal_->type == SdpType::Answer ? currentLocal_->sdp : currentRemote_->sdp;
    if (answer.bundles.empty()) return std::nullopt;
    for (const std::string& mid : answer.bundles.front()) {
        const auto it = transportOf_.find(mid);
        if (it != transportOf_.end()) return it->second;
    }
    return std::nullopt;
}

int JsepSession::sectionIndex(std::string_view mid) const {
    for (const Description* d : {&pendingLocal_, &currentLocal_, &pendingRemote_, &currentRemote_}) {
        if (!*d) continue;
        const std::vector<MediaSection>& media = (*d)->sdp.media;
        for (size_t i = 0; i < media.size(); ++i) {
            if (media[i].mid == mid) return static_cast<int>(i);
        }
    }
    return -1;
}

std::optional<DescriptionText> JsepSession::textOf(const Description& d) const {
    if (!d) return std::nullopt;
    return DescriptionText{d->type, d->text.empty() ? writeSdp(d->sdp) : d->text};
}

std::vector<std::string> agreedRids(const std::vector<std::string>& ours, const MediaSection& theirs) {
    std::vector<bool> taken(ours.size(), false);
    for (const std::vector<std::string>& choices : theirs.simulcastReceive) {
        for (const std::string& rid : choices) {
            const auto at = std::find(ours.begin(), ours.end(), rid);
            if (at == ours.end()) continue;
            taken[static_cast<size_t>(at - ours.begin())] = true;
            break;
        }
    }
    std::vector<std::string> out;
    for (size_t i = 0; i < ours.size(); ++i) {
        if (taken[i]) out.push_back(ours[i]);
    }
    return out;
}

const MediaSection& transportSection(const SessionDescription& sdp, const MediaSection& section) {
    const std::vector<std::string>* const group = sdp.bundleOf(section.mid);
    if (group == nullptr) return section;
    for (const std::string& mid : *group) {
        const MediaSection* const s = sdp.find(mid);
        if (s != nullptr && !s->rejected() && !s->ice.ufrag.empty()) return *s;
    }
    return section;
}

// ---- candidates -----------------------------------------------------------

namespace {

/// Puts lines at the end of one media section of a text.
void addToSection(std::string& text, size_t section, const std::string& lines) {
    size_t at = text.rfind("m=", 0) == 0 ? 0 : text.find("\nm=");
    for (size_t i = 0; at != std::string::npos && i < section; ++i) at = text.find("\nm=", at + 1);
    if (at == std::string::npos) return;
    const size_t next = text.find("\nm=", at + 1);
    if (next != std::string::npos) {
        text.insert(next + 1, lines);
        return;
    }
    if (text.back() != '\n') text += "\r\n";
    text += lines;
}

}  // namespace

JsepError JsepSession::addRemoteCandidate(std::string_view text, std::optional<std::string_view> mid,
                                          std::optional<uint32_t> section, std::string_view ufrag,
                                          std::optional<uint32_t>& transport) {
    transport.reset();
    if (state_ == SignalingState::Closed || (!pendingRemote_ && !currentRemote_)) {
        return {JsepError::Kind::InvalidState, "there is no remote description yet"};
    }
    std::optional<IceCandidate> candidate;
    if (!text.empty()) {
        candidate = parseCandidate(text);
        if (!candidate) return {JsepError::Kind::Operation, "the candidate is malformed"};
        if (ufrag.empty()) ufrag = candidate->ufrag;
    }
    if (candidate && !mid && !section) return {JsepError::Kind::Operation, "the candidate names no section"};

    bool named = false;
    bool matched = false;
    for (Description* d : {&pendingRemote_, &currentRemote_}) {
        if (!*d || matched) continue;
        SessionDescription& sdp = (*d)->sdp;
        for (size_t i = 0; i < sdp.media.size(); ++i) {
            MediaSection& s = sdp.media[i];
            if (mid ? s.mid != *mid : (section && *section != i)) continue;
            named = true;
            if (!ufrag.empty() && s.ice.ufrag != ufrag && transportSection(sdp, s).ice.ufrag != ufrag) continue;
            matched = true;
            if (const auto known = transportOf_.find(s.mid); known != transportOf_.end()) transport = known->second;
            if (!candidate) {
                if (s.endOfCandidates) continue;
                s.endOfCandidates = true;
                addToSection((*d)->text, i, "a=end-of-candidates\r\n");
                continue;
            }
            const std::string line = writeCandidate(*candidate);
            const bool have = std::any_of(s.candidates.begin(), s.candidates.end(),
                                          [&](const IceCandidate& c) { return writeCandidate(c) == line; });
            if (have) break;
            if (s.candidates.size() >= 256) return {JsepError::Kind::Operation, "too many candidates"};
            s.candidates.push_back(*candidate);
            addToSection((*d)->text, i, "a=" + line + "\r\n");
            break;
        }
    }
    if (!named) return {JsepError::Kind::Operation, "the candidate is for a section there is not"};
    if (!matched) return {JsepError::Kind::Operation, "the candidate is for other ICE parameters"};
    return {};
}

void JsepSession::addLocalCandidate(uint32_t id, const IceCandidate& candidate) {
    const Transport* const t = transport(id);
    if (t == nullptr) return;
    for (Description* d : {&pendingLocal_, &currentLocal_}) {
        if (!*d) continue;
        for (MediaSection& s : (*d)->sdp.media) {
            const auto it = transportOf_.find(s.mid);
            if (s.rejected() || it == transportOf_.end() || it->second != id || !(s.ice == t->local)) continue;
            s.candidates.push_back(candidate);
            break;
        }
    }
}

void JsepSession::endLocalCandidates(uint32_t id) {
    const Transport* const t = transport(id);
    if (t == nullptr) return;
    for (Description* d : {&pendingLocal_, &currentLocal_}) {
        if (!*d) continue;
        for (MediaSection& s : (*d)->sdp.media) {
            const auto it = transportOf_.find(s.mid);
            if (!s.rejected() && it != transportOf_.end() && it->second == id && s.ice == t->local) {
                s.endOfCandidates = true;
            }
        }
    }
}

// ---- what it comes to -----------------------------------------------------

bool JsepSession::negotiationNeeded() const {
    if (state_ == SignalingState::Closed) return false;
    // Before anything was agreed there is nothing to restart.
    if (restartWanted_ && currentLocal_) return true;
    if (dataWanted_) {
        const auto has = [](const Description& d) {
            return d && std::any_of(d->sdp.media.begin(), d->sdp.media.end(), [](const MediaSection& s) {
                return s.kind == MediaKind::Application && s.unknownMedia.empty() && !s.rejected();
            });
        };
        if (!has(currentLocal_)) return true;
    }
    for (const Transceiver& t : transceivers_) {
        const MediaSection* const ours = currentLocal_ ? currentLocal_->sdp.find(t.mid) : nullptr;
        const MediaSection* const theirs = currentRemote_ ? currentRemote_->sdp.find(t.mid) : nullptr;
        if (t.stopped) continue;
        if (t.stopping) {
            if (ours != nullptr && theirs != nullptr && !ours->rejected() && !theirs->rejected()) return true;
            continue;
        }
        if (ours == nullptr || theirs == nullptr) return true;
        if (sends(t.direction)) {
            if (ours->msids.empty()) return true;
            std::vector<std::string> said;
            for (const MediaStreamId& id : ours->msids) {
                if (id.stream != "-") said.push_back(id.stream);
            }
            std::vector<std::string> wanted = t.senderStreams;
            std::sort(said.begin(), said.end());
            std::sort(wanted.begin(), wanted.end());
            if (said != wanted) return true;
        }
        if (currentLocal_->type == SdpType::Offer) {
            if (t.direction != ours->direction && t.direction != reversed(theirs->direction)) return true;
        } else if (ours->direction != intersect(t.direction, reversed(theirs->direction))) {
            return true;
        }
    }
    return false;
}

std::vector<TransportPlan> JsepSession::transports() const {
    std::vector<TransportPlan> out;
    const Description& remote = agreedRemote();
    const Description& local = pendingLocal_ ? pendingLocal_ : currentLocal_;
    for (const Transport& t : transports_) {
        TransportPlan plan;
        plan.id = t.id;
        plan.local = t.local;
        plan.controlling = t.controlling;
        plan.hasRemote = t.hasRemote;
        plan.remote = t.remote;
        plan.remoteFingerprints = t.fingerprints;
        plan.role = t.role;
        if (local) {
            for (const MediaSection& s : local->sdp.media) {
                const auto it = transportOf_.find(s.mid);
                if (!s.rejected() && it != transportOf_.end() && it->second == t.id) plan.mids.push_back(s.mid);
            }
        }
        if (remote && t.hasRemote) {
            for (const MediaSection& s : remote->sdp.media) {
                const auto it = transportOf_.find(s.mid);
                if (it == transportOf_.end() || it->second != t.id) continue;
                // One that is bundled now may have had candidates of its own.
                if (!s.ice.ufrag.empty() && !(s.ice == t.remote)) continue;
                plan.remoteCandidates.insert(plan.remoteCandidates.end(), s.candidates.begin(), s.candidates.end());
                plan.remoteEndOfCandidates = plan.remoteEndOfCandidates || s.endOfCandidates;
            }
        }
        out.push_back(std::move(plan));
    }
    return out;
}

std::vector<MediaPlan> JsepSession::media() const {
    std::vector<MediaPlan> out;
    const Description& local = agreedLocal();
    const Description& remote = agreedRemote();
    if (!local || !remote) return out;
    for (const MediaSection& ours : local->sdp.media) {
        const MediaSection* const theirs = remote->sdp.find(ours.mid);
        const Transceiver* const t = byMid(ours.mid);
        const auto id = transportOf_.find(ours.mid);
        if (theirs == nullptr || t == nullptr || id == transportOf_.end() || t->stopped) continue;
        if (ours.rejected() || theirs->rejected()) continue;
        MediaPlan plan;
        plan.transceiver = t->id;
        plan.transport = id->second;
        plan.mid = ours.mid;
        plan.kind = ours.kind;
        plan.direction = t->currentDirection.value_or(Direction::Inactive);
        plan.sendCodecs = sendableCodecs(commonCodecs(*t, theirs->codecs));
        plan.receiveCodecs = ours.codecs;
        for (const HeaderExtension& e : ours.extensions) {
            const bool both = std::any_of(theirs->extensions.begin(), theirs->extensions.end(),
                                          [&](const HeaderExtension& o) { return o.uri == e.uri && o.id == e.id; });
            if (both) plan.extensions.push_back(e);
        }
        plan.reducedRtcp = ours.rtcpReducedSize && theirs->rtcpReducedSize;
        plan.cname = cname_;
        plan.ssrc = t->ssrc;
        plan.rtxSsrc = t->rtxSsrc;
        plan.fecSsrc = t->fecSsrc;
        // Layers go out as far as both ends spoke of them.
        if (!ours.rids.empty()) plan.sendRids = agreedRids(t->sendRids, *theirs);
        plan.remoteSsrcs = theirs->ssrcs;
        plan.remoteSsrcGroups = theirs->ssrcGroups;
        out.push_back(std::move(plan));
    }
    return out;
}

std::optional<SctpPlan> JsepSession::sctp() const {
    const Description& local = agreedLocal();
    const Description& remote = agreedRemote();
    if (!local || !remote) return std::nullopt;
    for (const MediaSection& ours : local->sdp.media) {
        if (ours.kind != MediaKind::Application || !ours.unknownMedia.empty() || ours.rejected()) continue;
        const MediaSection* const theirs = remote->sdp.find(ours.mid);
        const auto id = transportOf_.find(ours.mid);
        if (theirs == nullptr || theirs->rejected() || id == transportOf_.end()) continue;
        SctpPlan plan;
        plan.transport = id->second;
        plan.mid = ours.mid;
        plan.remotePort = theirs->sctpPort.value_or(uint16_t{5000});
        plan.remoteMaxMessageSize = theirs->maxMessageSize.value_or(uint64_t{65536});
        return plan;
    }
    return std::nullopt;
}

std::optional<SctpPlan> JsepSession::dataSection() const {
    if (std::optional<SctpPlan> agreed = sctp()) return agreed;
    for (const Description* d : {&pendingLocal_, &currentLocal_}) {
        if (!*d) continue;
        for (const MediaSection& s : (*d)->sdp.media) {
            if (s.kind != MediaKind::Application || !s.unknownMedia.empty()) continue;
            if (s.rejected() && !s.bundleOnly) continue;
            const auto id = transportOf_.find(s.mid);
            if (id == transportOf_.end()) continue;
            SctpPlan plan;
            plan.transport = id->second;
            plan.mid = s.mid;
            return plan;
        }
    }
    return std::nullopt;
}

}  // namespace bro::net::rtc
