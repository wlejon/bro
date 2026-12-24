// Networked Content-Addressed Rollback Netcode over `bro.net` + `bro.timeline`:
//   `timeline.createNetRollbackSession(tickFn, opts?)`

#include "bronze_host/native_timeline_net_internal.h"

#include <algorithm>
#include <cmath>

namespace bro::bronze_host::timeline_detail {

namespace {

struct NetRollbackHolder {
    std::shared_ptr<NetRollbackState> st;
};

ev::HostClass g_tlNetRollbackClass;

std::shared_ptr<NetRollbackState> unwrapNetRb(Value self, const char* fn) {
    auto* h = static_cast<NetRollbackHolder*>(g_tlNetRollbackClass.unwrap(self));
    if (!h || !h->st || h->st->tag != kNetRollbackTag) {
        ev::throwTypeError(std::string(fn) + ": invalid TimelineNetRollbackSession");
        return nullptr;
    }
    return h->st;
}

void detachFromNet(NetRollbackState& st) {
    if (!st.attachedToNet || !ev::isObject(st.netObj.get())) return;
    ev::Persistent remFn(ev::getProperty(st.netObj.get(), "removeEventListener"));
    if (ev::isFunction(remFn.get())) {
        auto rem = [&](const char* evName, ev::Persistent& fn) {
            if (!ev::isFunction(fn.get())) return;
            Value argv[2] = {ev::fromUtf8(evName), fn.get()};
            ev::call(remFn.get(), st.netObj.get(), std::span<const Value>(argv, 2));
            fn.set(ev::undefined());
        };
        rem("message", st.msgListener);
        rem("connect", st.connListener);
        rem("disconnect", st.discListener);
    }
    st.attachedToNet = false;
}

void attachToNet(const std::shared_ptr<NetRollbackState>& st) {
    if (st->attachedToNet || !ev::isObject(st->netObj.get())) return;
    ev::Persistent addFn(ev::getProperty(st->netObj.get(), "addEventListener"));
    if (!ev::isFunction(addFn.get())) return;

    std::weak_ptr<NetRollbackState> weakSt = st;
    st->msgListener.set(ev::makeFunction([weakSt](Value, std::span<const Value> a) -> Value {
        auto s = weakSt.lock();
        if (!s || s->closed || a.size() < 2 || !ev::isNumber(a[0])) return ev::undefined();
        const uint32_t pid = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[0])));
        std::vector<uint8_t> bytes;
        if (extractPacketBytes(a[1], bytes)) processIncomingPacket(*s, pid, bytes);
        return ev::undefined();
    }, 3));
    st->connListener.set(ev::makeFunction([weakSt](Value, std::span<const Value> a) -> Value {
        auto s = weakSt.lock();
        if (!s || s->closed || a.empty() || !ev::isNumber(a[0])) return ev::undefined();
        const uint32_t pid = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[0])));
        s->peers[pid].peerId = pid;
        sendHello(*s, pid);
        return ev::undefined();
    }, 1));
    st->discListener.set(ev::makeFunction([weakSt](Value, std::span<const Value> a) -> Value {
        auto s = weakSt.lock();
        if (!s || s->closed || a.empty() || !ev::isNumber(a[0])) return ev::undefined();
        const uint32_t pid = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[0])));
        s->peers.erase(pid);
        dropPeerTransfers(*s, pid);
        return ev::undefined();
    }, 2));

    auto add = [&](const char* evName, ev::Persistent& fn) {
        Value argv[2] = {ev::fromUtf8(evName), fn.get()};
        ev::call(addFn.get(), st->netObj.get(), std::span<const Value>(argv, 2));
    };
    add("message", st->msgListener);
    add("connect", st->connListener);
    add("disconnect", st->discListener);
    st->attachedToNet = true;

    ev::Persistent peersFn(ev::getProperty(st->netObj.get(), "peers"));
    if (ev::isFunction(peersFn.get())) {
        auto r = ev::call(peersFn.get(), st->netObj.get(), {});
        if (!r.thrown && ev::isArray(r.value)) {
            ev::Persistent arr(r.value);
            const uint32_t n = jsArrayLen(arr.get());
            for (uint32_t i = 0; i < n; ++i) {
                Value el = ev::getElement(arr.get(), i);
                if (ev::isNumber(el)) {
                    const uint32_t pid = static_cast<uint32_t>(std::max(0.0, ev::toDouble(el)));
                    st->peers[pid].peerId = pid;
                    sendHello(*st, pid);
                }
            }
        }
    }
}

Value js_netRbStep(Value self, std::span<const Value> a) {
    auto st = unwrapNetRb(self, "TimelineNetRollbackSession.step");
    if (!st) return ev::undefined();
    if (st->closed) return ev::throwError("TimelineNetRollbackSession.step: session is closed");
    const int32_t localIn = (!a.empty() && ev::isNumber(a[0])) ? static_cast<int32_t>(ev::toDouble(a[0])) : 0;

    pollRetransmits(*st);

    const uint32_t curFrame = getRollbackCurrentFrame(*st);
    const uint32_t nextFrame = curFrame + 1;

    if (st->adaptiveDelay && st->hasSmoothedRtt &&
        nextFrame >= st->lastDelayAdaptFrame + st->delayAdaptInterval) {
        const double frameMs = 1000.0 / std::max(1.0, st->tickHz);
        const uint32_t targetDelay = std::clamp<uint32_t>(
            static_cast<uint32_t>(std::lround(st->smoothedRttMs / (2.0 * frameMs))),
            st->inputDelayMin, st->inputDelayMax);
        if (targetDelay > st->inputDelay) {
            st->inputDelay += 1;
            st->lastDelayAdaptFrame = nextFrame;
        } else if (targetDelay < st->inputDelay) {
            st->inputDelay -= 1;
            st->lastDelayAdaptFrame = nextFrame;
        }
    }

    // While more is scheduled already than the delay asks for (it shrank, or a resync went back),
    // nothing is added, so the delay comes down to it.
    const uint32_t scheduledFrame = std::max(nextFrame + st->inputDelay, st->highestScheduledFrame);
    for (uint32_t f = st->highestScheduledFrame + 1; f <= scheduledFrame; ++f) {
        st->localInputs[f] = localIn;
    }
    st->highestScheduledFrame = scheduledFrame;

    int32_t inputForNext = 0;
    if (auto it = st->localInputs.find(nextFrame); it != st->localInputs.end()) {
        inputForNext = it->second;
    } else {
        st->localInputs[nextFrame] = 0;
    }

    ev::Persistent advFn(ev::getProperty(st->rollbackJs.get(), "advanceFrame"));
    Value arg = ev::fromDouble(static_cast<double>(inputForNext));
    auto res = ev::call(advFn.get(), st->rollbackJs.get(), std::span<const Value>(&arg, 1));
    if (res.thrown) return ev::throwValue(res.value);
    ev::Persistent advObj(res.value);

    broadcastInputBundle(*st, st->highestScheduledFrame);
    while (st->localInputs.size() > static_cast<size_t>(st->maxRollbackFrames) + 64) {
        st->localInputs.erase(st->localInputs.begin());
    }

    ObjectBuilder out;
    out.set("frame", ev::getProperty(advObj.get(), "frame"));
    out.set("scheduledFrame", ev::fromDouble(static_cast<double>(scheduledFrame)));
    out.set("inputDelay", ev::fromDouble(static_cast<double>(st->inputDelay)));
    out.set("hash", ev::getProperty(advObj.get(), "hash"));
    out.set("inputs", ev::getProperty(advObj.get(), "inputs"));
    return out.get();
}

Value js_netRbHandlePacket(Value self, std::span<const Value> a) {
    auto st = unwrapNetRb(self, "TimelineNetRollbackSession.handlePacket");
    if (!st) return ev::undefined();
    if (st->closed) return ev::fromBool(false);
    if (a.size() < 2 || !ev::isNumber(a[0])) {
        return ev::throwTypeError("handlePacket(peerId, data): peerId and ArrayBuffer/TypedArray required");
    }
    const uint32_t peerId = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[0])));
    std::vector<uint8_t> bytes;
    if (!extractPacketBytes(a[1], bytes)) return ev::fromBool(false);
    return ev::fromBool(processIncomingPacket(*st, peerId, bytes));
}

Value js_netRbPoll(Value self, std::span<const Value>) {
    auto st = unwrapNetRb(self, "TimelineNetRollbackSession.poll");
    if (!st) return ev::undefined();
    const uint32_t resent = st->closed ? 0u : pollRetransmits(*st);
    ObjectBuilder out;
    out.set("retransmittedChunks", ev::fromDouble(static_cast<double>(resent)));
    out.set("activeOutboundTransfers", ev::fromDouble(static_cast<double>(st->outboundTransfers.size())));
    out.set("activeInboundTransfers", ev::fromDouble(static_cast<double>(st->inboundTransfers.size())));
    return out.get();
}

Value js_netRbAddPeer(Value self, std::span<const Value> a) {
    auto st = unwrapNetRb(self, "TimelineNetRollbackSession.addPeer");
    if (!st) return ev::undefined();
    if (st->closed) return ev::throwError("TimelineNetRollbackSession.addPeer: session is closed");
    if (a.empty() || !ev::isNumber(a[0])) return ev::throwTypeError("addPeer(peerId, playerId?)");
    const uint32_t pid = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[0])));
    auto& p = st->peers[pid];
    p.peerId = pid;
    if (a.size() >= 2 && ev::isNumber(a[1])) p.playerId = static_cast<int32_t>(ev::toDouble(a[1]));
    sendHello(*st, pid);
    return ev::undefined();
}

Value js_netRbRemovePeer(Value self, std::span<const Value> a) {
    auto st = unwrapNetRb(self, "TimelineNetRollbackSession.removePeer");
    if (!st) return ev::undefined();
    if (a.empty() || !ev::isNumber(a[0])) return ev::throwTypeError("removePeer(peerId)");
    const uint32_t pid = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[0])));
    st->peers.erase(pid);
    dropPeerTransfers(*st, pid);
    return ev::undefined();
}

Value js_netRbRequestJoin(Value self, std::span<const Value> a) {
    auto st = unwrapNetRb(self, "TimelineNetRollbackSession.requestJoin");
    if (!st) return ev::undefined();
    if (st->closed) return ev::throwError("TimelineNetRollbackSession.requestJoin: session is closed");
    uint32_t peerId = 0;
    if (!a.empty() && ev::isNumber(a[0])) {
        peerId = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[0])));
    } else if (st->hasAuthorityPeer) {
        peerId = st->authorityPeerId;
    } else if (!st->peers.empty()) {
        peerId = st->peers.begin()->first;
    } else {
        return ev::throwError("requestJoin: no peer connected");
    }
    sendJoinRequest(*st, peerId);
    return ev::fromBool(true);
}

Value js_netRbRequestResync(Value self, std::span<const Value> a) {
    auto st = unwrapNetRb(self, "TimelineNetRollbackSession.requestResync");
    if (!st) return ev::undefined();
    if (st->closed) return ev::throwError("TimelineNetRollbackSession.requestResync: session is closed");
    st->resyncPending = true;
    st->lastResyncReqMs = nowMs();
    return js_netRbRequestJoin(self, a);
}

Value js_netRbSendSnapshot(Value self, std::span<const Value> a) {
    auto st = unwrapNetRb(self, "TimelineNetRollbackSession.sendSnapshot");
    if (!st) return ev::undefined();
    if (st->closed) return ev::throwError("TimelineNetRollbackSession.sendSnapshot: session is closed");
    if (a.empty() || !ev::isNumber(a[0])) return ev::throwTypeError("sendSnapshot(peerId, knownHashes?)");
    const uint32_t pid = static_cast<uint32_t>(std::max(0.0, ev::toDouble(a[0])));
    std::vector<std::string> known;
    if (a.size() >= 2) {
        Value khVal = ev::undefined();
        if (ev::isArray(a[1])) khVal = a[1];
        else if (ev::isObject(a[1])) khVal = ev::getProperty(a[1], "knownHashes");
        if (ev::isArray(khVal)) {
            ev::Persistent arr(khVal);
            const uint32_t n = jsArrayLen(arr.get());
            for (uint32_t i = 0; i < n; ++i) {
                Value el = ev::getElement(arr.get(), i);
                if (ev::isString(el)) known.push_back(ev::toUtf8(el));
            }
        }
    }
    return ev::fromDouble(static_cast<double>(startSnapshotTransfer(*st, pid, known)));
}

Value js_netRbClose(Value self, std::span<const Value>) {
    auto st = unwrapNetRb(self, "TimelineNetRollbackSession.close");
    if (!st) return ev::undefined();
    st->closed = true;
    detachFromNet(*st);
    st->outboundTransfers.clear();
    st->inboundTransfers.clear();
    return ev::undefined();
}

Value js_netRbStats(Value self, std::span<const Value>) {
    auto st = unwrapNetRb(self, "TimelineNetRollbackSession.stats");
    if (!st) return ev::undefined();
    ev::Persistent rbStatsFn(ev::getProperty(st->rollbackJs.get(), "stats"));
    auto r = ev::call(rbStatsFn.get(), st->rollbackJs.get(), {});
    ev::Persistent rbS(r.thrown ? ev::undefined() : r.value);

    ObjectBuilder out;
    if (ev::isObject(rbS.get())) {
        out.set("currentFrame", ev::getProperty(rbS.get(), "currentFrame"));
        out.set("confirmedThrough", ev::getProperty(rbS.get(), "confirmedThrough"));
        out.set("rollbackCount", ev::getProperty(rbS.get(), "rollbackCount"));
        out.set("totalFramesResimulated", ev::getProperty(rbS.get(), "totalFramesResimulated"));
        out.set("desyncDetected", ev::getProperty(rbS.get(), "desyncDetected"));
        out.set("bufferedFrames", ev::getProperty(rbS.get(), "bufferedFrames"));
        out.set("dedupHits", ev::getProperty(rbS.get(), "dedupHits"));
        out.set("uniqueBlobs", ev::getProperty(rbS.get(), "uniqueBlobs"));
    }
    out.set("inputDelay", ev::fromDouble(static_cast<double>(st->inputDelay)));
    out.set("smoothedRttMs", ev::fromDouble(st->smoothedRttMs));
    out.set("packetsSent", ev::fromDouble(static_cast<double>(st->packetsSent)));
    out.set("packetsRecv", ev::fromDouble(static_cast<double>(st->packetsRecv)));
    out.set("inputBundlesSent", ev::fromDouble(static_cast<double>(st->inputBundlesSent)));
    out.set("inputBundlesRecv", ev::fromDouble(static_cast<double>(st->inputBundlesRecv)));
    out.set("chunksSent", ev::fromDouble(static_cast<double>(st->chunksSent)));
    out.set("chunksRecv", ev::fromDouble(static_cast<double>(st->chunksRecv)));
    out.set("chunksRetransmitted", ev::fromDouble(static_cast<double>(st->chunksRetransmitted)));
    out.set("snapshotsCompleted", ev::fromDouble(static_cast<double>(st->snapshotsCompleted)));
    out.set("snapshotsRejected", ev::fromDouble(static_cast<double>(st->snapshotsRejected)));
    out.set("desyncCount", ev::fromDouble(static_cast<double>(st->desyncCount)));
    out.set("resyncCount", ev::fromDouble(static_cast<double>(st->resyncCount)));
    out.set("peerCount", ev::fromDouble(static_cast<double>(st->peers.size())));
    return out.get();
}

Value js_tlCreateNetRollbackSession(Value self, std::span<const Value> a) {
    HostTimeline* tl = unwrapTimeline(self, "Timeline.createNetRollbackSession");
    if (!tl) return ev::undefined();
    if (a.empty() || !ev::isFunction(a[0])) {
        return ev::throwTypeError("Timeline.createNetRollbackSession(tickFn, opts?): tickFn required");
    }
    ev::Persistent tickP(a[0]);
    ev::Persistent optsP(a.size() >= 2 ? a[1] : ev::undefined());

    ev::Persistent rbVal(createTimelineRollbackSessionImpl(self, tickP.get(), optsP.get()));
    if (ev::isUndefined(rbVal.get())) return ev::undefined();

    auto st = std::make_shared<NetRollbackState>();
    st->timelineJs.set(self);
    st->rollbackJs.set(rbVal.get());

    bool wantAttachNet = false;
    bool sawExplicitHost = false;
    if (ev::isObject(optsP.get())) {
        auto getN = [&](const char* k, double& out) -> bool {
            Value v = ev::getProperty(optsP.get(), k);
            if (ev::isNumber(v)) { out = ev::toDouble(v); return true; }
            return false;
        };
        auto getB = [&](const char* k, bool& out) -> bool {
            Value v = ev::getProperty(optsP.get(), k);
            if (ev::isBool(v)) { out = ev::toBool(v); return true; }
            return false;
        };
        double d = 0.0;
        if (getN("playerCount", d)) st->playerCount = std::clamp<uint32_t>(static_cast<uint32_t>(d), 1u, 16u);
        if (getN("localPlayerId", d)) st->localPlayerId = std::min<uint32_t>(static_cast<uint32_t>(d), st->playerCount - 1);
        if (getN("maxRollbackFrames", d)) st->maxRollbackFrames = std::clamp<uint32_t>(static_cast<uint32_t>(d), 4u, 2048u);
        if (getB("isHost", st->isHost)) sawExplicitHost = true;
        if (!sawExplicitHost && getB("authority", st->isHost)) sawExplicitHost = true;
        if (getN("authorityPeerId", d)) {
            st->hasAuthorityPeer = true;
            st->authorityPeerId = static_cast<uint32_t>(std::max(0.0, d));
        }
        if (getN("redundancy", d)) st->redundancy = std::clamp<uint32_t>(static_cast<uint32_t>(d), 1u, 32u);
        if (getN("inputDelayMin", d)) st->inputDelayMin = std::clamp<uint32_t>(static_cast<uint32_t>(d), 0u, 16u);
        if (getN("inputDelayMax", d)) st->inputDelayMax = std::clamp<uint32_t>(static_cast<uint32_t>(d), st->inputDelayMin, 16u);
        st->inputDelay = getN("inputDelay", d)
            ? std::clamp<uint32_t>(static_cast<uint32_t>(d), st->inputDelayMin, st->inputDelayMax)
            : st->inputDelayMin;
        getB("adaptiveDelay", st->adaptiveDelay);
        if (getN("delayAdaptInterval", d)) st->delayAdaptInterval = std::max<uint32_t>(1u, static_cast<uint32_t>(d));
        if (getN("tickHz", d)) st->tickHz = std::clamp(d, 10.0, 240.0);
        if (getN("hashInterval", d)) st->hashInterval = std::max<uint32_t>(1u, static_cast<uint32_t>(d));
        if (getN("chunkSize", d)) st->chunkSize = std::clamp<uint32_t>(static_cast<uint32_t>(d), 256u, 16384u);
        if (getN("windowSize", d)) st->windowSize = std::clamp<uint32_t>(static_cast<uint32_t>(d), 1u, 128u);
        getB("reliableChunks", st->reliableChunks);
        if (getN("retransmitMs", d)) st->retransmitMs = std::clamp<uint32_t>(static_cast<uint32_t>(d), 5u, 5000u);
        getB("autoResync", st->autoResync);
        if (getN("inputChannel", d)) st->inputChannel = static_cast<uint32_t>(std::clamp(d, 0.0, 15.0));
        if (getN("controlChannel", d)) st->controlChannel = static_cast<uint32_t>(std::clamp(d, 0.0, 15.0));

        Value tr = ev::getProperty(optsP.get(), "transport");
        if (ev::isObject(tr)) st->transportObj.set(tr);
        Value netV = ev::getProperty(optsP.get(), "net");
        if (ev::isObject(netV)) { st->netObj.set(netV); wantAttachNet = true; }
        bool explicitAttach = wantAttachNet;
        if (getB("attachNet", explicitAttach)) wantAttachNet = explicitAttach;

        Value od = ev::getProperty(optsP.get(), "onDesync");
        if (ev::isFunction(od)) st->onDesyncCb.set(od);
        Value oj = ev::getProperty(optsP.get(), "onJoinComplete");
        if (ev::isFunction(oj)) st->onJoinCompleteCb.set(oj);
        Value ors = ev::getProperty(optsP.get(), "onResync");
        if (ev::isFunction(ors)) st->onResyncCb.set(ors);
    }
    if (!sawExplicitHost) st->isHost = (st->localPlayerId == 0);
    st->appliedRemoteFrames.resize(st->playerCount);
    st->checkedPeerHashFrame.assign(st->playerCount, 0);

    if (ev::isUndefined(st->transportObj.get()) && ev::isUndefined(st->netObj.get())) {
        ev::GlobalValue broG = ev::globalValue("bro");
        if (broG.found && ev::isObject(broG.value)) {
            Value bn = ev::getProperty(broG.value, "net");
            if (ev::isObject(bn)) {
                st->netObj.set(bn);
                if (!ev::isObject(optsP.get()) || !ev::isBool(ev::getProperty(optsP.get(), "attachNet"))) {
                    wantAttachNet = true;
                }
            }
        }
    }
    if (wantAttachNet && ev::isUndefined(st->transportObj.get())) attachToNet(st);

    auto holder = std::make_unique<NetRollbackHolder>();
    holder->st = st;
    ev::Persistent inst(g_tlNetRollbackClass.createInstance(std::move(holder)));
    ev::setProperty(inst.get(), "timeline", self);
    ev::setProperty(inst.get(), "rollback", rbVal.get());
    return inst.get();
}

}  // namespace

void decorateTimelineNetRollbackMethods(ObjectBuilder& proto) {
    g_tlNetRollbackClass.install("TimelineNetRollbackSession", 0, nullptr, [](ev::ObjectBuilder& b) {
        b.def("step", 1, &js_netRbStep);
        b.def("handlePacket", 2, &js_netRbHandlePacket);
        b.def("poll", 0, &js_netRbPoll);
        b.def("addPeer", 2, &js_netRbAddPeer);
        b.def("removePeer", 1, &js_netRbRemovePeer);
        b.def("requestJoin", 1, &js_netRbRequestJoin);
        b.def("requestResync", 1, &js_netRbRequestResync);
        b.def("sendSnapshot", 2, &js_netRbSendSnapshot);
        b.def("close", 0, &js_netRbClose);
        b.def("stats", 0, &js_netRbStats);
    }, /*global=*/false);
    proto.def("createNetRollbackSession", 2, &js_tlCreateNetRollbackSession);
}

}  // namespace bro::bronze_host::timeline_detail
