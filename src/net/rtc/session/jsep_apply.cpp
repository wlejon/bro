// What applying a description changes, and what a rollback undoes
// (RFC 9429, 5.5 to 5.11).

#include "net/rtc/session/jsep.h"

#include <algorithm>
#include <set>
#include <utility>

namespace bro::net::rtc {

namespace {

/// What the other end left out is not offered to it again.
void dropExtensions(Transceiver& t, const MediaSection& theirs) {
    for (ExtensionUse& e : t.extensions) {
        const bool has = std::any_of(theirs.extensions.begin(), theirs.extensions.end(),
                                     [&](const HeaderExtension& o) { return o.uri == e.uri; });
        if (!has) e.direction.reset();
    }
}

JsepError invalid(std::string message) { return {JsepError::Kind::InvalidAccess, std::move(message)}; }

bool isKnownMedia(const MediaSection& s) { return s.kind != MediaKind::Application; }

/// The encodings an offer asks for; none when it does not want several.
std::vector<std::string> askedRids(const MediaSection& theirs) {
    constexpr size_t kMost = 4;
    std::vector<std::string> out;
    if (theirs.kind != MediaKind::Video) return out;
    for (const std::vector<std::string>& choices : theirs.simulcastReceive) {
        if (choices.empty() || out.size() == kMost) continue;
        if (std::find(out.begin(), out.end(), choices.front()) == out.end()) out.push_back(choices.front());
    }
    if (out.size() < 2) out.clear();
    return out;
}

bool sameUse(const MediaSection& a, const MediaSection& b) {
    return a.kind == b.kind && a.unknownMedia == b.unknownMedia;
}

}  // namespace

bool sameCertificate(const std::vector<Fingerprint>& a, const std::vector<Fingerprint>& b) {
    return std::any_of(a.begin(), a.end(), [&](const Fingerprint& f) { return std::find(b.begin(), b.end(), f) != b.end(); });
}

const MediaSection& remoteWay(const SessionDescription& sdp, std::string_view mid) {
    static const MediaSection kNone{};
    const MediaSection* const s = sdp.find(mid);
    if (s == nullptr) return kNone;
    return s->ice.ufrag.empty() ? transportSection(sdp, *s) : *s;
}

// ---- rolling back ---------------------------------------------------------

void JsepSession::save() { saved_ = Saved{transceivers_, transports_, transportOf_}; }

void JsepSession::rollback(JsepResult& result) {
    lastOffer_.reset();
    lastAnswer_.reset();
    pendingLocal_.reset();
    pendingRemote_.reset();
    state_ = SignalingState::Stable;
    if (!saved_) return;
    const Saved saved = std::move(*saved_);
    saved_.reset();
    transports_ = saved.transports;
    transportOf_ = saved.transportOf;

    // What the application changed since then stays changed.
    std::vector<Transceiver> kept;
    for (Transceiver& t : transceivers_) {
        t.proposedMid.clear();
        const auto before = std::find_if(saved.transceivers.begin(), saved.transceivers.end(),
                                         [&](const Transceiver& s) { return s.id == t.id; });
        const bool isNew = before == saved.transceivers.end();
        const bool received = !isNew && before->receiving;
        if (t.receiving && !received) result.tracks.push_back({t.id, false, t.receiverTrack, t.receiverStreams});
        if (isNew) {
            if (t.byRemote && t.senderTrack.empty()) {
                result.removedTransceivers.push_back(t.id);
                continue;
            }
            t.mid.clear();
            if (t.byRemote) t.sendRids.clear();
            t.currentDirection.reset();
            t.receiving = false;
            t.receiverTrack.clear();
            t.receiverStreams.clear();
            t.everSent = false;
        } else {
            if (!t.receiving && received) {
                result.tracks.push_back({t.id, true, before->receiverTrack, before->receiverStreams});
            }
            t.mid = before->mid;
            t.sendRids = before->sendRids;
            t.currentDirection = before->currentDirection;
            t.receiving = before->receiving;
            t.receiverTrack = before->receiverTrack;
            t.receiverStreams = before->receiverStreams;
            t.everSent = before->everSent;
            if (t.stopped && !before->stopped) t.stopped = false;  // it is ours to end now
        }
        kept.push_back(std::move(t));
    }
    transceivers_ = std::move(kept);
}

// ---- transports -----------------------------------------------------------

uint32_t JsepSession::newTransport(const IceParameters& local, bool controlling) {
    Transport t;
    t.id = nextTransport_++;
    t.local = local;
    t.controlling = controlling;
    transports_.push_back(std::move(t));
    return transports_.back().id;
}

/// A section with ICE parameters that were used before has their candidates.
void JsepSession::carryCandidates(SessionDescription& fresh) const {
    std::set<std::string> done;
    for (MediaSection& s : fresh.media) {
        if (s.rejected() || s.ice.ufrag.empty()) continue;
        const bool first = done.insert(s.ice.ufrag).second;
        s.candidates.clear();
        s.endOfCandidates = false;
        for (const Description* d : {&pendingLocal_, &currentLocal_}) {
            if (!*d) continue;
            for (const MediaSection& old : (*d)->sdp.media) {
                if (!(old.ice == s.ice)) continue;
                if (first && s.candidates.empty()) s.candidates = old.candidates;
                s.endOfCandidates = s.endOfCandidates || old.endOfCandidates;
            }
        }
    }
}

void JsepSession::settleTransports(const SessionDescription& answer, const SessionDescription& remote,
                                   bool answerIsOurs) {
    std::set<std::string> done;
    for (const MediaSection& section : answer.media) {
        if (section.rejected()) continue;
        const std::vector<std::string> own{section.mid};
        const std::vector<std::string>* const group = answer.bundleOf(section.mid);
        const std::vector<std::string>& mids = group != nullptr ? *group : own;
        if (!done.insert(mids.front()).second) continue;

        // The first of a bundle says which transport the others move to.
        std::optional<uint32_t> id;
        for (const std::string& mid : mids) {
            const auto known = transportOf_.find(mid);
            if (!id && known != transportOf_.end()) id = known->second;
        }
        const MediaSection* const tagged = answer.find(mids.front());
        if (tagged == nullptr) continue;
        if (!id) id = newTransport(tagged->ice, false);
        for (const std::string& mid : mids) transportOf_[mid] = *id;

        Transport* const t = transport(*id);
        if (t == nullptr) continue;
        const MediaSection& way = remoteWay(remote, mids.front());
        if (answerIsOurs) {
            t->local = tagged->ice;
            t->role = tagged->setup;
        } else {
            t->role = way.setup == DtlsSetup::Active ? DtlsSetup::Passive : DtlsSetup::Active;
        }
        t->remote = way.ice;
        t->fingerprints = way.fingerprints;
        t->hasRemote = true;
        if (way.ice.lite) t->controlling = true;  // it only answers
    }
}

// ---- transceivers ---------------------------------------------------------

void JsepSession::setReceiving(Transceiver& t, const MediaSection* theirs, JsepResult& result) {
    const bool now = theirs != nullptr && sends(theirs->direction);
    if (!now) {
        if (t.receiving) result.tracks.push_back({t.id, false, t.receiverTrack, t.receiverStreams});
        t.receiving = false;
        t.receiverStreams.clear();
        return;
    }
    const std::vector<std::string> before = std::exchange(t.receiverStreams, {});
    for (const MediaStreamId& id : theirs->msids) {
        const bool have = std::find(t.receiverStreams.begin(), t.receiverStreams.end(), id.stream) != t.receiverStreams.end();
        if (id.stream != "-" && !have) t.receiverStreams.push_back(id.stream);
    }
    if (t.receiverTrack.empty()) {
        if (!theirs->msids.empty()) t.receiverTrack = theirs->msids.front().track;
        if (t.receiverTrack.empty()) t.receiverTrack = randomText(16);
    }
    // Said again when the track moves to other streams.
    if (!t.receiving || before != t.receiverStreams) {
        result.tracks.push_back({t.id, true, t.receiverTrack, t.receiverStreams});
    }
    t.receiving = true;
}

void JsepSession::settleTransceivers(const SessionDescription& offer, const SessionDescription& answer,
                                     bool answerIsOurs, JsepResult& result) {
    for (size_t i = 0; i < std::min(offer.media.size(), answer.media.size()); ++i) {
        const MediaSection& said = answer.media[i];
        Transceiver* const t = isKnownMedia(said) ? byMid(said.mid) : nullptr;
        if (t == nullptr || said.rejected() || offer.media[i].rejected()) continue;
        const Direction direction = answerIsOurs ? said.direction : reversed(said.direction);
        t->currentDirection = direction;
        t->everSent = t->everSent || sends(direction);
        if (!answerIsOurs) dropExtensions(*t, said);
        if (!answerIsOurs) setReceiving(*t, &said, result);
        else if (!receives(direction)) setReceiving(*t, nullptr, result);
    }
}

void JsepSession::becomeStable(JsepResult& result) {
    pendingLocal_.reset();
    pendingRemote_.reset();
    lastOffer_.reset();
    lastAnswer_.reset();
    state_ = SignalingState::Stable;

    // Refused sections end their transceivers and leave their transports.
    std::set<std::string> live;
    for (const MediaSection& ours : currentLocal_->sdp.media) {
        const MediaSection* const theirs = currentRemote_->sdp.find(ours.mid);
        if (!ours.rejected() && theirs != nullptr && !theirs->rejected()) live.insert(ours.mid);
    }
    std::vector<Transceiver> kept;
    for (Transceiver& t : transceivers_) {
        const bool refused = !t.mid.empty() && live.count(t.mid) == 0;
        const bool neverUsed = t.mid.empty() && t.stopping;
        if (!refused && !neverUsed) {
            // What the other end does not take is not offered to it again.
            const MediaSection* const ours = t.mid.empty() ? nullptr : currentLocal_->sdp.find(t.mid);
            if (ours != nullptr && t.currentDirection && sends(*t.currentDirection)) {
                t.sendRids = ours->rids.empty() ? std::vector<std::string>{}
                                                : agreedRids(t.sendRids, *currentRemote_->sdp.find(t.mid));
            }
            kept.push_back(std::move(t));
            continue;
        }
        if (t.receiving) result.tracks.push_back({t.id, false, t.receiverTrack, t.receiverStreams});
        result.removedTransceivers.push_back(t.id);
    }
    transceivers_ = std::move(kept);

    std::set<uint32_t> used;
    for (auto it = transportOf_.begin(); it != transportOf_.end();) {
        if (live.count(it->first) == 0) {
            it = transportOf_.erase(it);
        } else {
            used.insert(it->second);
            ++it;
        }
    }
    std::erase_if(transports_, [&](const Transport& t) { return used.count(t.id) == 0; });

    if (restartWanted_ && saved_) {
        restartWanted_ = std::any_of(transports_.begin(), transports_.end(), [&](const Transport& t) {
            return std::any_of(saved_->transports.begin(), saved_->transports.end(),
                               [&](const Transport& old) { return old.id == t.id && old.local == t.local; });
        });
    }
    saved_.reset();
}

// ---- our descriptions -----------------------------------------------------

void JsepSession::applyLocalOffer(SessionDescription sdp) {
    if (state_ == SignalingState::Stable) save();
    carryCandidates(sdp);
    for (const MediaSection& s : sdp.media) {
        if (!isKnownMedia(s) || s.rejected()) continue;
        for (Transceiver& t : transceivers_) {
            if (t.mid.empty() && t.proposedMid == s.mid) {
                t.mid = std::exchange(t.proposedMid, {});
                break;
            }
        }
    }

    const std::optional<uint32_t> agreed = agreedBundle();
    for (const MediaSection& s : sdp.media) {
        if (s.rejected() || s.bundleOnly) continue;
        const auto known = transportOf_.find(s.mid);
        Transport* const t = known != transportOf_.end() ? transport(known->second)
                             : agreed                    ? transport(*agreed)
                                                         : nullptr;
        if (t != nullptr) {
            t->local = s.ice;
            transportOf_[s.mid] = t->id;
        } else {
            transportOf_[s.mid] = newTransport(s.ice, true);
        }
    }
    for (const MediaSection& s : sdp.media) {
        if (!s.bundleOnly) continue;
        const std::vector<std::string>* const group = sdp.bundleOf(s.mid);
        if (group == nullptr) continue;
        for (const std::string& mid : *group) {
            const MediaSection* const other = sdp.find(mid);
            const auto known = transportOf_.find(mid);
            if (other == nullptr || other->bundleOnly || known == transportOf_.end()) continue;
            transportOf_[s.mid] = known->second;
            break;
        }
    }
    pendingLocal_ = Applied{SdpType::Offer, std::move(sdp), {}};
    state_ = SignalingState::HaveLocalOffer;
}

void JsepSession::applyLocalAnswer(SdpType type, SessionDescription sdp, JsepResult& result) {
    carryCandidates(sdp);
    settleTransports(sdp, pendingRemote_->sdp, true);
    settleTransceivers(pendingRemote_->sdp, sdp, true, result);
    if (type == SdpType::PrAnswer) {
        pendingLocal_ = Applied{type, std::move(sdp), {}};
        state_ = SignalingState::HaveLocalPrAnswer;
        return;
    }
    currentLocal_ = Applied{type, std::move(sdp), {}};
    currentRemote_ = std::move(pendingRemote_);
    becomeStable(result);
}

JsepResult JsepSession::setLocal(std::optional<SdpType> type, std::string_view sdp) {
    JsepResult result;
    if (state_ == SignalingState::Closed) {
        result.error = {JsepError::Kind::InvalidState, "the connection is closed"};
        return result;
    }
    if (!type) {
        const bool offers = state_ == SignalingState::Stable || state_ == SignalingState::HaveLocalOffer ||
                            state_ == SignalingState::HaveRemotePrAnswer;
        type = offers ? SdpType::Offer : SdpType::Answer;
    }
    if (*type == SdpType::Rollback) {
        if (state_ == SignalingState::Stable) {
            result.error = {JsepError::Kind::InvalidState, "there is nothing to roll back"};
        } else {
            rollback(result);
        }
        return result;
    }

    const bool offer = *type == SdpType::Offer;
    if (offer ? (state_ != SignalingState::Stable && state_ != SignalingState::HaveLocalOffer)
              : (state_ != SignalingState::HaveRemoteOffer && state_ != SignalingState::HaveLocalPrAnswer)) {
        result.error = {JsepError::Kind::InvalidState, offer ? "an offer cannot be set now" : "an answer cannot be set now"};
        return result;
    }
    const std::optional<SessionDescription>& last = offer ? lastOffer_ : lastAnswer_;
    if (sdp.empty()) {
        std::string made;
        result.error = offer ? createOffer(false, made) : createAnswer(made);
        if (result.error) return result;
    } else if (!last || sdp != (offer ? lastOfferText_ : lastAnswerText_)) {
        result.error = {JsepError::Kind::InvalidModification, "the description is not the last one that was created"};
        return result;
    }
    SessionDescription ours = *last;
    if (offer) applyLocalOffer(std::move(ours));
    else applyLocalAnswer(*type, std::move(ours), result);
    return result;
}

// ---- their descriptions ---------------------------------------------------

JsepError JsepSession::checkRemote(SdpType type, SessionDescription& sdp) const {
    const bool offer = type == SdpType::Offer;
    const std::vector<MediaSection> none;
    const std::vector<MediaSection>& ours = offer ? (currentLocal_ ? currentLocal_->sdp.media : none)
                                                  : pendingLocal_->sdp.media;
    if (offer ? sdp.media.size() < ours.size() : sdp.media.size() != ours.size()) {
        return invalid("the number of media sections does not fit what was agreed before");
    }

    uint32_t next = 0;
    const auto unusedMid = [&] {
        for (;; ++next) {
            std::string mid = std::to_string(next);
            if (sdp.find(mid) == nullptr && !midTaken(mid)) return mid;
        }
    };
    for (size_t i = 0; i < sdp.media.size(); ++i) {
        MediaSection& s = sdp.media[i];
        if (i < ours.size()) {
            const MediaSection& our = ours[i];
            const bool free = offer && (our.rejected() || !currentRemote_ || i >= currentRemote_->sdp.media.size() ||
                                        currentRemote_->sdp.media[i].rejected());
            if (s.mid.empty() && sameUse(s, our)) s.mid = our.mid;
            if (!free && (!sameUse(s, our) || s.mid != our.mid)) return invalid("a media section is not the one it was");
        }
        if (s.mid.empty()) s.mid = unusedMid();
        if (!offer) {
            s.bundleOnly = false;
            if (!s.rejected() && ours[i].rejected()) return invalid("the answer takes a section that was not offered");
            s.direction = intersect(s.direction, reversed(ours[i].direction));
        }
    }
    // A name given by us may be one that came later in the text.
    std::set<std::string_view> mids;
    for (const MediaSection& s : sdp.media) {
        if (!mids.insert(s.mid).second) return invalid("two media sections have the same name");
    }

    if (!offer) {
        for (const std::vector<std::string>& group : sdp.bundles) {
            const std::vector<std::string>* const offered = pendingLocal_->sdp.bundleOf(group.front());
            for (const std::string& mid : group) {
                const MediaSection* const s = sdp.find(mid);
                const bool in = offered != nullptr && std::find(offered->begin(), offered->end(), mid) != offered->end();
                if (!in || s == nullptr || s->rejected()) return invalid("the answer bundles what was not offered so");
            }
        }
    }
    for (size_t i = 0; i < sdp.media.size(); ++i) {
        const MediaSection& s = sdp.media[i];
        if (s.rejected() || !s.unknownMedia.empty()) continue;
        if (!offer && ours[i].bundleOnly && sdp.bundleOf(s.mid) == nullptr) {
            return invalid("a section that needs a bundle is not in one");
        }
        const std::vector<std::string>* const group = sdp.bundleOf(s.mid);
        const MediaSection& way = remoteWay(sdp, !offer && group != nullptr ? std::string_view(group->front()) : std::string_view(s.mid));
        if (way.ice.ufrag.empty() || way.ice.pwd.empty()) return invalid("a media section has no ICE parameters");
        if (way.fingerprints.empty()) return invalid("a media section has no fingerprint");
        const auto known = transportOf_.find(s.mid);
        const Transport* const t = known != transportOf_.end() ? transport(known->second) : nullptr;
        if (t != nullptr && t->hasRemote && t->remote == way.ice && !sameCertificate(t->fingerprints, way.fingerprints)) {
            return invalid("another fingerprint needs an ICE restart");
        }
        if (!offer && way.setup != DtlsSetup::Active && way.setup != DtlsSetup::Passive) {
            return invalid("an answer says active or passive in a=setup");
        }
        if (!offer && isKnownMedia(s) && !s.rtcpMux) return invalid("RTCP has to share the port of RTP");
    }
    return {};
}

void JsepSession::applyRemoteOffer(SessionDescription sdp, std::string text, JsepResult& result) {
    save();
    lastOffer_.reset();
    lastAnswer_.reset();
    for (const MediaSection& s : sdp.media) {
        if (!isKnownMedia(s)) continue;
        Transceiver* t = byMid(s.mid);
        if (s.rejected()) {
            // They end it; its section goes with our answer.
            if (t == nullptr) continue;
            setReceiving(*t, nullptr, result);
            t->stopping = t->stopped = true;
            t->direction = Direction::Inactive;
            continue;
        }
        if (t == nullptr && receives(s.direction)) {
            // One that waits to send a track of ours takes the place.
            for (Transceiver& waiting : transceivers_) {
                if (waiting.kind != s.kind || !waiting.mid.empty() || !waiting.byAddTrack || waiting.stopping) continue;
                t = &waiting;
                break;
            }
        }
        if (t == nullptr) {
            const uint32_t id = addTransceiver(s.kind, Direction::RecvOnly, {}, {});
            t = byId(id);
            t->byRemote = true;
        }
        if (t->mid.empty() && t->sendRids.empty()) t->sendRids = askedRids(s);
        t->mid = s.mid;
        t->proposedMid.clear();
        dropExtensions(*t, s);
        setReceiving(*t, &s, result);
    }
    pendingRemote_ = Applied{SdpType::Offer, std::move(sdp), std::move(text)};
    state_ = SignalingState::HaveRemoteOffer;
}

void JsepSession::applyRemoteAnswer(SdpType type, SessionDescription sdp, std::string text, JsepResult& result) {
    settleTransports(sdp, sdp, false);
    settleTransceivers(pendingLocal_->sdp, sdp, false, result);
    if (type == SdpType::PrAnswer) {
        pendingRemote_ = Applied{type, std::move(sdp), std::move(text)};
        state_ = SignalingState::HaveRemotePrAnswer;
        return;
    }
    currentRemote_ = Applied{type, std::move(sdp), std::move(text)};
    currentLocal_ = std::move(pendingLocal_);
    becomeStable(result);
}

JsepResult JsepSession::setRemote(SdpType type, std::string_view text) {
    JsepResult result;
    if (state_ == SignalingState::Closed) {
        result.error = {JsepError::Kind::InvalidState, "the connection is closed"};
        return result;
    }
    if (type == SdpType::Rollback) {
        if (state_ == SignalingState::Stable) {
            result.error = {JsepError::Kind::InvalidState, "there is nothing to roll back"};
        } else {
            rollback(result);
        }
        return result;
    }
    const bool offer = type == SdpType::Offer;
    if (offer ? (state_ != SignalingState::Stable && state_ != SignalingState::HaveRemoteOffer &&
                 state_ != SignalingState::HaveLocalOffer)
              : (state_ != SignalingState::HaveLocalOffer && state_ != SignalingState::HaveRemotePrAnswer)) {
        result.error = {JsepError::Kind::InvalidState, offer ? "an offer cannot be set now" : "there is no offer of ours to answer"};
        return result;
    }

    SessionDescription sdp;
    SdpError error;
    if (!parseSdp(text, sdp, error)) {
        result.error = {JsepError::Kind::SdpSyntax, error.message, error.line};
        return result;
    }
    result.error = checkRemote(type, sdp);
    if (result.error) return result;

    if (offer) {
        // Their offer goes before ours; an earlier one of theirs is replaced.
        result.rolledBack = state_ == SignalingState::HaveLocalOffer;
        if (state_ != SignalingState::Stable) rollback(result);
        applyRemoteOffer(std::move(sdp), std::string(text), result);
    } else {
        applyRemoteAnswer(type, std::move(sdp), std::string(text), result);
    }
    return result;
}

}  // namespace bro::net::rtc
