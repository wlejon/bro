// Binary `BTR1` wire framing, sliding-window chunked `BTSJ` snapshots,
// BLAKE3 integrity verification, and packet processing for
// `TimelineNetRollbackSession`.

#include "bronze_host/native_timeline_net_internal.h"

#include <algorithm>
#include <cstring>

namespace bro::bronze_host::timeline_detail {

namespace {

void sendPacket(NetRollbackState& st, uint32_t peerId, const std::vector<uint8_t>& bytes,
                bool reliable, uint32_t channel, bool nodelay) {
    Value target = !ev::isUndefined(st.transportObj.get()) ? st.transportObj.get() : st.netObj.get();
    if (!ev::isObject(target)) return;
    ev::Persistent tP(target);
    ev::Persistent sendFn(ev::getProperty(tP.get(), "send"));
    if (!ev::isFunction(sendFn.get())) return;
    ev::Persistent arr(makeUint8Array(bytes));
    ObjectBuilder opts;
    opts.set("reliable", ev::fromBool(reliable));
    opts.set("channel", ev::fromDouble(static_cast<double>(channel)));
    opts.set("nodelay", ev::fromBool(nodelay));
    ev::Persistent optsP(opts.get());
    Value argv[3] = {ev::fromDouble(static_cast<double>(peerId)), arr.get(), optsP.get()};
    ev::call(sendFn.get(), tP.get(), std::span<const Value>(argv, 3));
    st.packetsSent += 1;
}

void updateRtt(NetRollbackState& st, PeerLink& peer, double sampleMs) {
    if (!(sampleMs >= 0.0) || sampleMs > 10000.0) return;
    peer.rttMs = peer.hasRtt ? (0.8 * peer.rttMs + 0.2 * sampleMs) : sampleMs;
    peer.hasRtt = true;
    st.smoothedRttMs = st.hasSmoothedRtt ? (0.8 * st.smoothedRttMs + 0.2 * sampleMs) : sampleMs;
    st.hasSmoothedRtt = true;
}

void pollTransportStats(NetRollbackState& st) {
    Value target = !ev::isUndefined(st.transportObj.get()) ? st.transportObj.get() : st.netObj.get();
    if (!ev::isObject(target)) return;
    ev::Persistent tP(target);
    ev::Persistent statsFn(ev::getProperty(tP.get(), "stats"));
    if (!ev::isFunction(statsFn.get())) statsFn.set(ev::getProperty(tP.get(), "getPeerStats"));
    if (!ev::isFunction(statsFn.get())) return;
    for (auto& [pid, peer] : st.peers) {
        Value arg = ev::fromDouble(static_cast<double>(pid));
        auto r = ev::call(statsFn.get(), tP.get(), std::span<const Value>(&arg, 1));
        if (!r.thrown && ev::isObject(r.value)) {
            Value pingV = ev::getProperty(r.value, "ping");
            if (ev::isNumber(pingV) && ev::toDouble(pingV) > 0.0) updateRtt(st, peer, ev::toDouble(pingV));
        }
    }
}

void getRollbackStats(NetRollbackState& st, uint32_t& curFrame, uint32_t& confirmedThrough,
                      bool& desyncDetected) {
    curFrame = 0;
    confirmedThrough = 0;
    desyncDetected = false;
    ev::Persistent fn(ev::getProperty(st.rollbackJs.get(), "stats"));
    auto r = ev::call(fn.get(), st.rollbackJs.get(), {});
    if (r.thrown || !ev::isObject(r.value)) return;
    ev::Persistent obj(r.value);
    Value cf = ev::getProperty(obj.get(), "currentFrame");
    Value ct = ev::getProperty(obj.get(), "confirmedThrough");
    Value dd = ev::getProperty(obj.get(), "desyncDetected");
    if (ev::isNumber(cf)) curFrame = static_cast<uint32_t>(std::max(0.0, ev::toDouble(cf)));
    if (ev::isNumber(ct)) confirmedThrough = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ct)));
    if (ev::isBool(dd)) desyncDetected = ev::toBool(dd);
}

std::string getFrameHashStr(NetRollbackState& st, uint32_t frame) {
    ev::Persistent fn(ev::getProperty(st.rollbackJs.get(), "frameHash"));
    Value arg = ev::fromDouble(static_cast<double>(frame));
    auto r = ev::call(fn.get(), st.rollbackJs.get(), std::span<const Value>(&arg, 1));
    return (!r.thrown && ev::isString(r.value)) ? ev::toUtf8(r.value) : "";
}

void sendDesyncNotice(NetRollbackState& st, uint32_t peerId, uint32_t frame, const std::string& localHash) {
    BinWriter w;
    w.bytes(kWireMagic, 4);
    w.u8(kPktDesyncNotice);
    w.u8(static_cast<uint8_t>(st.localPlayerId));
    w.u32(frame);
    w.str32(localHash);
    sendPacket(st, peerId, w.buf, true, st.controlChannel, false);
}

void sendInputs(NetRollbackState& st, uint32_t baseFrame, uint32_t topFrame, bool reliable);

bool buildJoinSnapshotPayload(NetRollbackState& st, const std::vector<std::string>& knownHashes,
                              std::vector<uint8_t>& outPayload) {
    ev::Persistent expFn(ev::getProperty(st.rollbackJs.get(), "exportJoinDelta"));
    ev::Persistent khArr(ev::makeArray(static_cast<uint32_t>(knownHashes.size())));
    for (size_t i = 0; i < knownHashes.size(); ++i) {
        khArr.set(ev::setElement(khArr.get(), static_cast<uint32_t>(i), ev::fromUtf8(knownHashes[i])));
    }
    Value arg = khArr.get();
    auto r = ev::call(expFn.get(), st.rollbackJs.get(), std::span<const Value>(&arg, 1));
    if (r.thrown || !ev::isObject(r.value)) return false;
    ev::Persistent pkt(r.value);

    const uint32_t curFrame = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(pkt.get(), "currentFrame"))));
    const uint16_t pc = static_cast<uint16_t>(std::max(1.0, ev::toDouble(ev::getProperty(pkt.get(), "playerCount"))));
    const std::string initHash = ev::toUtf8(ev::getProperty(pkt.get(), "initialHash"));

    std::vector<uint8_t> deltaBytes;
    if (!extractPacketBytes(ev::getProperty(pkt.get(), "delta"), deltaBytes)) return false;

    BinWriter w;
    w.bytes(kSnapMagic, 4);
    w.u32(curFrame);
    w.u16(pc);
    w.str32(initHash);

    ev::Persistent framesArr(ev::getProperty(pkt.get(), "frames"));
    const uint32_t nFrames = ev::isArray(framesArr.get()) ? jsArrayLen(framesArr.get()) : 0u;
    w.u32(nFrames);
    for (uint32_t i = 0; i < nFrames; ++i) {
        ev::Persistent fo(ev::getElement(framesArr.get(), i));
        w.u32(static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(fo.get(), "frame")))));
        w.str32(ev::toUtf8(ev::getProperty(fo.get(), "hash")));
        ev::Persistent inArr(ev::getProperty(fo.get(), "inputs"));
        for (uint16_t p = 0; p < pc; ++p) {
            int32_t iv = 0;
            if (ev::isArray(inArr.get()) && p < jsArrayLen(inArr.get())) {
                iv = static_cast<int32_t>(ev::toDouble(ev::getElement(inArr.get(), p)));
            }
            w.u32(static_cast<uint32_t>(iv));
        }
        ev::Persistent confArr(ev::getProperty(fo.get(), "confirmed"));
        for (uint16_t p = 0; p < pc; ++p) {
            uint8_t cv = 1;
            if (ev::isArray(confArr.get()) && p < jsArrayLen(confArr.get())) {
                cv = ev::toBool(ev::getElement(confArr.get(), p)) ? 1 : 0;
            }
            w.u8(cv);
        }
    }
    w.u32(static_cast<uint32_t>(deltaBytes.size()));
    w.bytes(deltaBytes.data(), deltaBytes.size());
    outPayload = std::move(w.buf);
    return true;
}

void transmitChunk(NetRollbackState& st, OutboundTransfer& tr, uint16_t idx, uint64_t now, bool isRetransmit) {
    if (idx >= tr.chunks.size()) return;
    BinWriter w;
    w.bytes(kWireMagic, 4);
    w.u8(kPktSnapChunk);
    w.u32(tr.transferId);
    w.u16(idx);
    w.u16(static_cast<uint16_t>(tr.chunks.size()));
    w.u32(tr.totalBytes);
    w.str32(tr.blake3Hex);
    w.u16(static_cast<uint16_t>(tr.chunks[idx].size()));
    w.bytes(tr.chunks[idx].data(), tr.chunks[idx].size());
    const uint32_t ch = st.reliableChunks ? st.controlChannel : st.inputChannel;
    sendPacket(st, tr.peerId, w.buf, st.reliableChunks, ch, !st.reliableChunks);
    tr.lastSentMs[idx] = now;
    st.chunksSent += 1;
    if (isRetransmit) st.chunksRetransmitted += 1;
}

uint32_t pumpOutboundTransfer(NetRollbackState& st, OutboundTransfer& tr, uint64_t now, bool allowRetransmit) {
    const uint32_t win = std::max<uint32_t>(1u, st.windowSize);
    uint32_t inFlight = 0;
    uint32_t resent = 0;
    for (size_t i = 0; i < tr.nextToSend; ++i) {
        if (!tr.acked[i]) ++inFlight;
    }
    if (allowRetransmit && !st.reliableChunks) {
        uint32_t budget = win;
        for (size_t i = 0; i < tr.nextToSend && budget > 0; ++i) {
            if (!tr.acked[i] && now - tr.lastSentMs[i] >= st.retransmitMs) {
                transmitChunk(st, tr, static_cast<uint16_t>(i), now, true);
                ++resent;
                --budget;
            }
        }
    }
    while (tr.nextToSend < tr.chunks.size() && inFlight < win) {
        transmitChunk(st, tr, static_cast<uint16_t>(tr.nextToSend++), now, false);
        ++inFlight;
    }
    return resent;
}

// This player's own inputs, after the host's snapshot. What was entered here stands, also for the
// frames that are now to come again: the host may have it already. Where the host predicted and
// nothing was entered (before a late joiner came), its prediction becomes the input. The host is
// told of every one it was missing, which the usual few frames of redundancy might not reach.
void keepLocalInputs(NetRollbackState& st, Value snapshotFrames, uint32_t snapshotFrame) {
    ev::Persistent framesArr(snapshotFrames);
    ev::Persistent recvFn(ev::getProperty(st.rollbackJs.get(), "receiveRemoteInput"));
    const uint32_t me = st.localPlayerId;
    uint32_t firstMissing = 0;
    const uint32_t n = jsArrayLen(framesArr.get());
    for (uint32_t i = 0; i < n; ++i) {
        ev::Persistent fo(ev::getElement(framesArr.get(), i));
        const uint32_t f = static_cast<uint32_t>(ev::toDouble(ev::getProperty(fo.get(), "frame")));
        if (f == 0 || f > snapshotFrame) continue;
        const bool confirmed = ev::toBool(ev::getElement(ev::getProperty(fo.get(), "confirmed"), me));
        const int32_t theirs = static_cast<int32_t>(ev::toDouble(ev::getElement(ev::getProperty(fo.get(), "inputs"), me)));
        const auto own = confirmed ? st.localInputs.insert_or_assign(f, theirs).first : st.localInputs.emplace(f, theirs).first;
        if (confirmed) continue;
        if (firstMissing == 0) firstMissing = f;
        const Value argv[3] = {ev::fromDouble(static_cast<double>(f)), ev::fromDouble(static_cast<double>(me)),
                               ev::fromDouble(static_cast<double>(own->second))};
        ev::call(recvFn.get(), st.rollbackJs.get(), std::span<const Value>(argv, 3));
    }
    st.highestScheduledFrame = std::max(st.highestScheduledFrame, snapshotFrame);
    if (firstMissing) sendInputs(st, firstMissing, snapshotFrame, true);
}

bool applyReassembledSnapshot(NetRollbackState& st, const std::vector<uint8_t>& payload,
                              uint32_t& outFrame, std::string& outHeadHash) {
    BinReader r{payload.data(), payload.size(), 0};
    uint8_t magic[4]{};
    if (!r.fixed(magic, 4) || std::memcmp(magic, kSnapMagic, 4) != 0) return false;
    uint32_t curFrame = 0;
    uint16_t pc = 0;
    std::string initHash;
    uint32_t nFrames = 0;
    if (!r.u32(curFrame) || !r.u16(pc) || !r.str32(initHash) || !r.u32(nFrames)) return false;
    if (pc == 0 || pc > 16 || nFrames > 4096) return false;
    const uint64_t minFrameBytes = 8ULL + 5ULL * static_cast<uint64_t>(pc);
    const uint64_t needed = static_cast<uint64_t>(nFrames) * minFrameBytes;
    if (needed > payload.size() || !r.avail(static_cast<size_t>(needed))) return false;

    ev::Persistent framesArr(ev::makeArray(nFrames));
    for (uint32_t i = 0; i < nFrames; ++i) {
        uint32_t f = 0;
        std::string fh;
        if (!r.u32(f) || !r.str32(fh)) return false;
        ev::Persistent inArr(ev::makeArray(pc));
        for (uint16_t p = 0; p < pc; ++p) {
            uint32_t u = 0;
            if (!r.u32(u)) return false;
            inArr.set(ev::setElement(inArr.get(), p, ev::fromDouble(static_cast<double>(static_cast<int32_t>(u)))));
        }
        ev::Persistent confArr(ev::makeArray(pc));
        for (uint16_t p = 0; p < pc; ++p) {
            uint8_t c = 0;
            if (!r.u8(c)) return false;
            confArr.set(ev::setElement(confArr.get(), p, ev::fromBool(c != 0)));
        }
        ObjectBuilder fo;
        fo.set("frame", ev::fromDouble(static_cast<double>(f)));
        fo.set("hash", ev::fromUtf8(fh));
        fo.set("inputs", inArr.get());
        fo.set("confirmed", confArr.get());
        framesArr.set(ev::setElement(framesArr.get(), i, fo.get()));
    }
    uint32_t deltaLen = 0;
    if (!r.u32(deltaLen) || !r.avail(deltaLen)) return false;
    std::vector<uint8_t> deltaBytes(deltaLen);
    if (deltaLen > 0 && !r.fixed(deltaBytes.data(), deltaLen)) return false;

    ev::Persistent deltaArr(makeUint8Array(deltaBytes));
    ObjectBuilder pkt;
    pkt.set("currentFrame", ev::fromDouble(static_cast<double>(curFrame)));
    pkt.set("playerCount", ev::fromDouble(static_cast<double>(pc)));
    pkt.set("initialHash", ev::fromUtf8(initHash));
    pkt.set("frames", framesArr.get());
    pkt.set("delta", deltaArr.get());
    ev::Persistent pktP(pkt.get());

    ev::Persistent applyFn(ev::getProperty(st.rollbackJs.get(), "applyJoinDelta"));
    Value arg = pktP.get();
    auto res = ev::call(applyFn.get(), st.rollbackJs.get(), std::span<const Value>(&arg, 1));
    if (res.thrown || !ev::isObject(res.value)) return false;

    ev::Persistent resObj(res.value);
    outFrame = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(resObj.get(), "currentFrame"))));
    outHeadHash = ev::toUtf8(ev::getProperty(resObj.get(), "headHash"));
    keepLocalInputs(st, framesArr.get(), outFrame);
    for (auto& s : st.appliedRemoteFrames) s.clear();
    st.checkedPeerHashFrame.assign(st.playerCount, outFrame);
    st.lastSentHashFrame = outFrame;
    return true;
}

void handleDesyncEvent(NetRollbackState& st, uint32_t peerId, uint32_t frame,
                       const std::string& localHash, const std::string& peerHash) {
    st.desyncCount += 1;
    if (ev::isFunction(st.onDesyncCb.get())) {
        ObjectBuilder info;
        info.set("peerId", ev::fromDouble(static_cast<double>(peerId)));
        info.set("frame", ev::fromDouble(static_cast<double>(frame)));
        info.set("localHash", ev::fromUtf8(localHash));
        info.set("peerHash", ev::fromUtf8(peerHash));
        ev::Persistent infoP(info.get());
        Value arg = infoP.get();
        ev::call(st.onDesyncCb.get(), ev::undefined(), std::span<const Value>(&arg, 1));
    }
    if (st.autoResync) {
        const uint64_t now = nowMs();
        if (st.isHost) {
            startSnapshotTransfer(st, peerId, {});
        } else if (!st.resyncPending || now - st.lastResyncReqMs > 1500) {
            const uint32_t authPeer = st.hasAuthorityPeer ? st.authorityPeerId : peerId;
            st.resyncPending = true;
            st.lastResyncReqMs = now;
            sendDesyncNotice(st, authPeer, frame, localHash);
            sendJoinRequest(st, authPeer);
        }
    }
}

}  // namespace

bool extractPacketBytes(Value v, std::vector<uint8_t>& out) {
    out.clear();
    if (ev::isTypedArray(v)) {
        auto info = ev::typedArrayInfo(v);
        if (!info.data || info.byteLength == 0) return false;
        out.assign(info.data, info.data + info.byteLength);
        return true;
    }
    if (ev::isArrayBuffer(v)) {
        auto info = ev::arrayBufferInfo(v);
        if (!info.data || info.byteLength == 0) return false;
        out.assign(info.data, info.data + info.byteLength);
        return true;
    }
    return false;
}

uint32_t getRollbackCurrentFrame(NetRollbackState& st) {
    ev::Persistent fn(ev::getProperty(st.rollbackJs.get(), "stats"));
    auto r = ev::call(fn.get(), st.rollbackJs.get(), {});
    if (r.thrown || !ev::isObject(r.value)) return 0;
    Value cf = ev::getProperty(r.value, "currentFrame");
    return ev::isNumber(cf) ? static_cast<uint32_t>(std::max(0.0, ev::toDouble(cf))) : 0u;
}

void sendHello(NetRollbackState& st, uint32_t peerId) {
    BinWriter w;
    w.bytes(kWireMagic, 4);
    w.u8(kPktHello);
    w.u8(static_cast<uint8_t>(st.localPlayerId));
    w.u8(st.isHost ? 1 : 0);
    w.u32(getRollbackCurrentFrame(st));
    sendPacket(st, peerId, w.buf, true, st.controlChannel, false);
}

void sendJoinRequest(NetRollbackState& st, uint32_t peerId) {
    ev::Persistent khFn(ev::getProperty(st.timelineJs.get(), "knownHashes"));
    std::vector<std::string> known;
    if (ev::isFunction(khFn.get())) {
        auto r = ev::call(khFn.get(), st.timelineJs.get(), {});
        if (!r.thrown && ev::isArray(r.value)) {
            ev::Persistent arr(r.value);
            const uint32_t n = std::min<uint32_t>(jsArrayLen(arr.get()), 2048u);
            known.reserve(n);
            for (uint32_t i = 0; i < n; ++i) {
                Value el = ev::getElement(arr.get(), i);
                if (ev::isString(el)) known.push_back(ev::toUtf8(el));
            }
        }
    }
    BinWriter w;
    w.bytes(kWireMagic, 4);
    w.u8(kPktJoinReq);
    w.u8(static_cast<uint8_t>(st.localPlayerId));
    w.u32(st.nextReqId++);
    w.u16(static_cast<uint16_t>(known.size()));
    for (const auto& h : known) w.str32(h);
    sendPacket(st, peerId, w.buf, true, st.controlChannel, false);
}

uint32_t startSnapshotTransfer(NetRollbackState& st, uint32_t peerId,
                               const std::vector<std::string>& knownHashes) {
    const uint64_t now = nowMs();
    for (const auto& [tid, existing] : st.outboundTransfers) {
        if (existing.peerId == peerId && now - existing.createdMs < 5000) return tid;
    }

    std::vector<uint8_t> payload;
    if (!buildJoinSnapshotPayload(st, knownHashes, payload)) return 0;

    OutboundTransfer tr;
    tr.transferId = st.nextTransferId++;
    tr.peerId = peerId;
    tr.totalBytes = static_cast<uint32_t>(payload.size());
    tr.blake3Hex = blake3Hex(payload.data(), payload.size());
    tr.createdMs = now;

    const size_t csz = std::max<size_t>(256, st.chunkSize);
    const size_t nChunks = std::max<size_t>(1, (payload.size() + csz - 1) / csz);
    if (nChunks > 65535u) return 0;
    tr.chunks.resize(nChunks);
    tr.acked.assign(nChunks, 0);
    tr.lastSentMs.assign(nChunks, 0);
    for (size_t i = 0; i < nChunks; ++i) {
        const size_t off = i * csz;
        const size_t len = std::min(csz, payload.size() - off);
        tr.chunks[i].assign(payload.begin() + off, payload.begin() + off + len);
    }

    const uint32_t tid = tr.transferId;
    auto& stored = st.outboundTransfers[tid];
    stored = std::move(tr);
    pumpOutboundTransfer(st, stored, now, false);
    return tid;
}

void dropPeerTransfers(NetRollbackState& st, uint32_t peerId) {
    for (auto it = st.outboundTransfers.begin(); it != st.outboundTransfers.end(); ) {
        if (it->second.peerId == peerId) it = st.outboundTransfers.erase(it);
        else ++it;
    }
    for (auto it = st.inboundTransfers.begin(); it != st.inboundTransfers.end(); ) {
        if (it->second.peerId == peerId) it = st.inboundTransfers.erase(it);
        else ++it;
    }
}

uint32_t pollRetransmits(NetRollbackState& st) {
    pollTransportStats(st);
    const uint64_t now = nowMs();
    if (st.lastBundleTop && st.bundleRepeats < 10 && now - st.lastBundleMs >= st.retransmitMs) {
        const uint32_t repeats = st.bundleRepeats + 1;
        broadcastInputBundle(st, st.lastBundleTop);
        st.bundleRepeats = repeats;
    }
    uint32_t resent = 0;
    std::vector<uint32_t> doneIds;
    for (auto& [tid, tr] : st.outboundTransfers) {
        bool allAcked = std::all_of(tr.acked.begin(), tr.acked.end(), [](uint8_t a) { return a != 0; });
        if (allAcked || now - tr.createdMs > 30000 ||
            (st.reliableChunks && tr.nextToSend >= tr.chunks.size() && now - tr.createdMs > 10000)) {
            doneIds.push_back(tid);
            continue;
        }
        resent += pumpOutboundTransfer(st, tr, now, true);
    }
    for (uint32_t id : doneIds) st.outboundTransfers.erase(id);
    for (auto it = st.inboundTransfers.begin(); it != st.inboundTransfers.end(); ) {
        if (now - it->second.createdMs > 15000) it = st.inboundTransfers.erase(it);
        else ++it;
    }
    return resent;
}

void broadcastInputBundle(NetRollbackState& st, uint32_t topFrame) {
    if (topFrame == 0) return;
    st.lastBundleTop = topFrame;
    st.lastBundleMs = nowMs();
    st.bundleRepeats = 0;
    sendInputs(st, (topFrame >= st.redundancy) ? (topFrame - st.redundancy + 1) : 1u, topFrame, false);
}

namespace {

void sendInputs(NetRollbackState& st, uint32_t baseFrame, uint32_t topFrame, bool reliable) {
    if (st.peers.empty()) return;
    std::vector<int32_t> vals;
    vals.reserve(topFrame - baseFrame + 1);
    for (uint32_t f = baseFrame; f <= topFrame; ++f) {
        auto it = st.localInputs.find(f);
        vals.push_back(it != st.localInputs.end() ? it->second : 0);
    }

    uint32_t curF = 0, confF = 0;
    bool desync = false;
    getRollbackStats(st, curF, confF, desync);
    uint32_t hashFrame = 0;
    std::string hashStr;
    if (confF >= st.hashInterval) {
        const uint32_t aligned = (confF / st.hashInterval) * st.hashInterval;
        hashStr = getFrameHashStr(st, aligned);
        if (!hashStr.empty()) {
            hashFrame = aligned;
            st.lastSentHashFrame = aligned;
        }
    }

    const uint32_t now32 = static_cast<uint32_t>(nowMs() & 0xFFFFFFFFu);
    const uint32_t pseq = ++st.pingSeq;
    for (auto& [pid, peer] : st.peers) {
        peer.lastPingSeqSent = pseq;
        BinWriter w;
        w.bytes(kWireMagic, 4);
        w.u8(kPktInputBundle);
        w.u8(static_cast<uint8_t>(st.localPlayerId));
        w.u8(static_cast<uint8_t>(st.inputDelay));
        w.u16(static_cast<uint16_t>(vals.size()));
        w.u32(baseFrame);
        w.u32(pseq);
        w.u32(now32);
        w.u32(peer.lastRecvPingSeq);
        w.u32(peer.lastRecvPingSentMs);
        w.u32(hashFrame);
        const uint8_t hlen = static_cast<uint8_t>(std::min<size_t>(hashStr.size(), 255));
        w.u8(hlen);
        if (hlen > 0) w.bytes(hashStr.data(), hlen);
        for (int32_t iv : vals) w.u32(static_cast<uint32_t>(iv));
        sendPacket(st, pid, w.buf, reliable, reliable ? st.controlChannel : st.inputChannel, !reliable);
        st.inputBundlesSent += 1;
    }
}

}  // namespace

bool processIncomingPacket(NetRollbackState& st, uint32_t peerId, const std::vector<uint8_t>& bytes) {
    if (bytes.size() < 5 || std::memcmp(bytes.data(), kWireMagic, 4) != 0) return false;
    BinReader r{bytes.data(), bytes.size(), 4};
    uint8_t pktType = 0;
    if (!r.u8(pktType)) return false;
    st.packetsRecv += 1;

    auto& peer = st.peers[peerId];
    peer.peerId = peerId;

    if (pktType == kPktHello) {
        uint8_t pid = 0, hostFlag = 0;
        uint32_t peerFrame = 0;
        if (!r.u8(pid) || !r.u8(hostFlag) || !r.u32(peerFrame)) return true;
        peer.playerId = static_cast<int32_t>(pid);
        peer.isHost = (hostFlag != 0);
        if (peer.isHost && !st.isHost) {
            st.hasAuthorityPeer = true;
            st.authorityPeerId = peerId;
        }
        return true;
    }

    if (pktType == kPktInputBundle) {
        uint8_t player = 0, remoteDelay = 0, hlen = 0;
        uint16_t count = 0;
        uint32_t baseFrame = 0, pingSeq = 0, pingSentMs = 0, echoSeq = 0, echoSentMs = 0, hashFrame = 0;
        if (!r.u8(player) || !r.u8(remoteDelay) || !r.u16(count) || !r.u32(baseFrame) ||
            !r.u32(pingSeq) || !r.u32(pingSentMs) || !r.u32(echoSeq) || !r.u32(echoSentMs) ||
            !r.u32(hashFrame) || !r.u8(hlen)) {
            return true;
        }
        std::string peerHash;
        if (hlen > 0) {
            if (!r.avail(hlen)) return true;
            peerHash.resize(hlen);
            r.fixed(peerHash.data(), hlen);
        }
        if (!r.avail(static_cast<size_t>(count) * 4)) return true;

        peer.playerId = static_cast<int32_t>(player);
        peer.lastRecvPingSeq = pingSeq;
        peer.lastRecvPingSentMs = pingSentMs;
        if (echoSeq != 0 && echoSentMs != 0) {
            const uint32_t now32 = static_cast<uint32_t>(nowMs() & 0xFFFFFFFFu);
            const uint32_t delta = now32 - echoSentMs;
            if (delta < 10000u) updateRtt(st, peer, static_cast<double>(delta));
        }

        st.inputBundlesRecv += 1;
        if (player >= st.playerCount || player == st.localPlayerId) return true;

        uint32_t curF = 0, confF = 0;
        bool wasDesync = false;
        getRollbackStats(st, curF, confF, wasDesync);
        const uint32_t minWindow = (curF > st.maxRollbackFrames) ? (curF - st.maxRollbackFrames) : 1u;

        ev::Persistent recvFn(ev::getProperty(st.rollbackJs.get(), "receiveRemoteInput"));
        auto& applied = st.appliedRemoteFrames[player];
        for (uint16_t i = 0; i < count; ++i) {
            uint32_t rawIn = 0;
            r.u32(rawIn);
            const uint64_t f64 = static_cast<uint64_t>(baseFrame) + static_cast<uint64_t>(i);
            if (f64 == 0 || f64 > 0xFFFFFFFFULL) continue;
            const uint32_t f = static_cast<uint32_t>(f64);
            if (f < minWindow) continue;
            const bool attachHash = (!peerHash.empty() && f == hashFrame);
            if (applied.count(f) && !attachHash) continue;
            applied.insert(f);
            Value argv[4] = {
                ev::fromDouble(static_cast<double>(f)),
                ev::fromDouble(static_cast<double>(player)),
                ev::fromDouble(static_cast<double>(static_cast<int32_t>(rawIn))),
                attachHash ? ev::fromUtf8(peerHash) : ev::undefined(),
            };
            ev::call(recvFn.get(), st.rollbackJs.get(), std::span<const Value>(argv, attachHash ? 4 : 3));
        }
        while (applied.size() > static_cast<size_t>(st.maxRollbackFrames) + 64) applied.erase(applied.begin());

        uint32_t curF2 = 0, confF2 = 0;
        bool nowDesync = false;
        getRollbackStats(st, curF2, confF2, nowDesync);
        if (!peerHash.empty() && hashFrame > 0 && hashFrame > st.checkedPeerHashFrame[player] && hashFrame <= confF2) {
            const std::string localH = getFrameHashStr(st, hashFrame);
            if (!localH.empty()) {
                st.checkedPeerHashFrame[player] = hashFrame;
                if (localH != peerHash) handleDesyncEvent(st, peerId, hashFrame, localH, peerHash);
            }
        } else if (!wasDesync && nowDesync) {
            handleDesyncEvent(st, peerId, hashFrame > 0 ? hashFrame : confF2,
                              getFrameHashStr(st, hashFrame > 0 ? hashFrame : confF2), peerHash);
        }
        return true;
    }

    if (pktType == kPktJoinReq) {
        uint8_t player = 0;
        uint32_t reqId = 0;
        uint16_t knownCount = 0;
        if (!r.u8(player) || !r.u32(reqId) || !r.u16(knownCount)) return true;
        std::vector<std::string> known;
        known.reserve(knownCount);
        for (uint16_t i = 0; i < knownCount; ++i) {
            std::string h;
            if (!r.str32(h)) return true;
            known.push_back(std::move(h));
        }
        peer.playerId = static_cast<int32_t>(player);
        startSnapshotTransfer(st, peerId, known);
        return true;
    }

    if (pktType == kPktSnapChunk) {
        uint32_t tid = 0, totalBytes = 0;
        uint16_t cIdx = 0, cCnt = 0, cLen = 0;
        std::string expectedHash;
        if (!r.u32(tid) || !r.u16(cIdx) || !r.u16(cCnt) || !r.u32(totalBytes) ||
            !r.str32(expectedHash) || !r.u16(cLen) || !r.avail(cLen)) {
            return true;
        }
        if (cCnt == 0 || cIdx >= cCnt || cCnt > 16384u || totalBytes > 64u * 1024u * 1024u) {
            st.snapshotsRejected += 1;
            return true;
        }
        st.chunksRecv += 1;

        {
            BinWriter ack;
            ack.bytes(kWireMagic, 4);
            ack.u8(kPktSnapAck);
            ack.u32(tid);
            ack.u16(cIdx);
            sendPacket(st, peerId, ack.buf, false, st.inputChannel, true);
        }

        const uint64_t tKey = makeTransferKey(peerId, tid);
        if (st.completedInboundTransfers.count(tKey)) {
            // Duplicate / late UDP retransmission of an already-applied snapshot:
            // ACKed above so the sender stops retrying, but never re-apply or leak.
            return true;
        }

        const uint64_t now = nowMs();
        auto itIn = st.inboundTransfers.find(tKey);
        if (itIn == st.inboundTransfers.end()) {
            for (auto ei = st.inboundTransfers.begin(); ei != st.inboundTransfers.end(); ) {
                if (now - ei->second.createdMs > 15000) ei = st.inboundTransfers.erase(ei);
                else ++ei;
            }
            if (st.inboundTransfers.size() >= 16) {
                st.snapshotsRejected += 1;
                return true;
            }
            auto& created = st.inboundTransfers[tKey];
            created.transferId = tid;
            created.peerId = peerId;
            created.totalBytes = totalBytes;
            created.chunkCount = cCnt;
            created.createdMs = now;
            created.expectedBlake3 = expectedHash;
            created.chunks.resize(cCnt);
            created.present.assign(cCnt, 0);
            itIn = st.inboundTransfers.find(tKey);
        }
        auto& in = itIn->second;
        if (in.chunkCount != cCnt || in.totalBytes != totalBytes || in.expectedBlake3 != expectedHash) {
            st.snapshotsRejected += 1;
            st.inboundTransfers.erase(itIn);
            return true;
        }
        if (!in.present[cIdx]) {
            in.chunks[cIdx].resize(cLen);
            if (cLen > 0) r.fixed(in.chunks[cIdx].data(), cLen);
            in.present[cIdx] = 1;
            in.receivedCount += 1;
        }

        if (in.receivedCount == in.chunkCount) {
            std::vector<uint8_t> full;
            full.reserve(in.totalBytes);
            for (const auto& ch : in.chunks) full.insert(full.end(), ch.begin(), ch.end());
            const bool hashOk = (full.size() == in.totalBytes &&
                                 blake3Hex(full.data(), full.size()) == in.expectedBlake3);
            st.inboundTransfers.erase(itIn);
            uint32_t joinedFrame = 0;
            std::string joinedHead;
            if (!hashOk || !applyReassembledSnapshot(st, full, joinedFrame, joinedHead)) {
                st.snapshotsRejected += 1;
                return true;
            }
            st.completedInboundTransfers.insert(tKey);
            st.completedInboundOrder.push_back(tKey);
            while (st.completedInboundOrder.size() > 256) {
                st.completedInboundTransfers.erase(st.completedInboundOrder.front());
                st.completedInboundOrder.erase(st.completedInboundOrder.begin());
            }
            st.snapshotsCompleted += 1;
            const bool wasResync = st.resyncPending;
            st.resyncPending = false;
            if (wasResync) st.resyncCount += 1;

            ObjectBuilder info;
            info.set("transferId", ev::fromDouble(static_cast<double>(tid)));
            info.set("peerId", ev::fromDouble(static_cast<double>(peerId)));
            info.set("currentFrame", ev::fromDouble(static_cast<double>(joinedFrame)));
            info.set("headHash", ev::fromUtf8(joinedHead));
            info.set("bytes", ev::fromDouble(static_cast<double>(full.size())));
            info.set("resync", ev::fromBool(wasResync));
            ev::Persistent infoP(info.get());
            Value arg = infoP.get();
            if (wasResync && ev::isFunction(st.onResyncCb.get())) {
                ev::call(st.onResyncCb.get(), ev::undefined(), std::span<const Value>(&arg, 1));
            }
            if (ev::isFunction(st.onJoinCompleteCb.get())) {
                ev::call(st.onJoinCompleteCb.get(), ev::undefined(), std::span<const Value>(&arg, 1));
            }
        }
        return true;
    }

    if (pktType == kPktSnapAck) {
        uint32_t tid = 0;
        uint16_t cIdx = 0;
        if (!r.u32(tid) || !r.u16(cIdx)) return true;
        auto it = st.outboundTransfers.find(tid);
        if (it != st.outboundTransfers.end() && cIdx < it->second.acked.size()) {
            it->second.acked[cIdx] = 1;
            const bool allAcked = std::all_of(it->second.acked.begin(), it->second.acked.end(),
                                              [](uint8_t a) { return a != 0; });
            if (allAcked) {
                st.outboundTransfers.erase(it);
            } else {
                pumpOutboundTransfer(st, it->second, nowMs(), false);
            }
        }
        return true;
    }

    if (pktType == kPktDesyncNotice) {
        uint8_t player = 0;
        uint32_t frame = 0;
        std::string remoteHash;
        if (!r.u8(player) || !r.u32(frame) || !r.str32(remoteHash)) return true;
        st.desyncCount += 1;
        if (ev::isFunction(st.onDesyncCb.get())) {
            ObjectBuilder info;
            info.set("peerId", ev::fromDouble(static_cast<double>(peerId)));
            info.set("frame", ev::fromDouble(static_cast<double>(frame)));
            info.set("localHash", ev::fromUtf8(getFrameHashStr(st, frame)));
            info.set("peerHash", ev::fromUtf8(remoteHash));
            ev::Persistent infoP(info.get());
            Value arg = infoP.get();
            ev::call(st.onDesyncCb.get(), ev::undefined(), std::span<const Value>(&arg, 1));
        }
        return true;
    }

    return false;
}

}  // namespace bro::bronze_host::timeline_detail
