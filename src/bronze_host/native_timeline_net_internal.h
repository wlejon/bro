#pragma once

// Internal shared state & wire helpers for `TimelineNetRollbackSession`.

#include "bronze_host/native_timeline_internal.h"

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace bro::bronze_host::timeline_detail {

inline constexpr uint32_t kNetRollbackTag = 0x544C4E52u; // 'TLNR'
inline constexpr uint8_t kWireMagic[4] = {'B', 'T', 'R', '1'};
inline constexpr uint8_t kSnapMagic[4] = {'B', 'T', 'S', 'J'};

enum NetPacketType : uint8_t {
    kPktHello = 1,
    kPktInputBundle = 2,
    kPktJoinReq = 3,
    kPktSnapChunk = 4,
    kPktSnapAck = 5,
    kPktDesyncNotice = 6,
};

struct PeerLink {
    uint32_t peerId = 0;
    int32_t playerId = -1;
    bool isHost = false;
    uint32_t lastPingSeqSent = 0;
    uint32_t lastRecvPingSeq = 0;
    uint32_t lastRecvPingSentMs = 0;
    double rttMs = 0.0;
    bool hasRtt = false;
};

struct OutboundTransfer {
    uint32_t transferId = 0;
    uint32_t peerId = 0;
    uint32_t totalBytes = 0;
    std::string blake3Hex;
    std::vector<std::vector<uint8_t>> chunks;
    std::vector<uint8_t> acked;
    std::vector<uint64_t> lastSentMs;
    size_t nextToSend = 0;
    uint64_t createdMs = 0;
};

struct InboundTransfer {
    uint32_t transferId = 0;
    uint32_t peerId = 0;
    uint32_t totalBytes = 0;
    uint16_t chunkCount = 0;
    uint16_t receivedCount = 0;
    uint64_t createdMs = 0;
    std::string expectedBlake3;
    std::vector<std::vector<uint8_t>> chunks;
    std::vector<uint8_t> present;
};

inline uint64_t makeTransferKey(uint32_t peerId, uint32_t transferId) {
    return (static_cast<uint64_t>(peerId) << 32) | static_cast<uint64_t>(transferId);
}

struct NetRollbackState {
    uint32_t tag = kNetRollbackTag;
    ev::Persistent timelineJs;
    ev::Persistent rollbackJs;
    ev::Persistent netObj;
    ev::Persistent transportObj;
    ev::Persistent onDesyncCb;
    ev::Persistent onJoinCompleteCb;
    ev::Persistent onResyncCb;
    ev::Persistent msgListener;
    ev::Persistent connListener;
    ev::Persistent discListener;
    bool attachedToNet = false;
    bool closed = false;

    uint32_t playerCount = 2;
    uint32_t localPlayerId = 0;
    uint32_t maxRollbackFrames = 128;
    bool isHost = true;
    bool hasAuthorityPeer = false;
    uint32_t authorityPeerId = 0;

    uint32_t redundancy = 8;
    uint32_t inputDelay = 0;
    uint32_t inputDelayMin = 0;
    uint32_t inputDelayMax = 6;
    bool adaptiveDelay = true;
    uint32_t delayAdaptInterval = 30;
    uint32_t lastDelayAdaptFrame = 0;
    double tickHz = 60.0;
    uint32_t hashInterval = 15;
    uint32_t chunkSize = 1024;
    uint32_t windowSize = 24;
    bool reliableChunks = false;
    uint32_t retransmitMs = 40;
    bool autoResync = true;
    uint32_t inputChannel = 1;
    uint32_t controlChannel = 0;

    uint32_t lastSentHashFrame = 0;
    uint32_t nextTransferId = 1;
    uint32_t nextReqId = 1;
    uint32_t pingSeq = 0;
    double smoothedRttMs = 0.0;
    bool hasSmoothedRtt = false;
    bool resyncPending = false;
    uint64_t lastResyncReqMs = 0;

    std::map<uint32_t, int32_t> localInputs;
    uint32_t highestScheduledFrame = 0;
    // The latest bundle is repeated a few times while no newer one follows, or its loss would
    // leave the peers waiting for as long as this side does not step.
    uint32_t lastBundleTop = 0;
    uint64_t lastBundleMs = 0;
    uint32_t bundleRepeats = 0;
    std::vector<std::set<uint32_t>> appliedRemoteFrames;
    std::vector<uint32_t> checkedPeerHashFrame;

    std::map<uint32_t, PeerLink> peers;
    std::map<uint32_t, OutboundTransfer> outboundTransfers;
    std::map<uint64_t, InboundTransfer> inboundTransfers;
    std::set<uint64_t> completedInboundTransfers;
    std::vector<uint64_t> completedInboundOrder;

    uint64_t packetsSent = 0;
    uint64_t packetsRecv = 0;
    uint64_t inputBundlesSent = 0;
    uint64_t inputBundlesRecv = 0;
    uint64_t chunksSent = 0;
    uint64_t chunksRecv = 0;
    uint64_t chunksRetransmitted = 0;
    uint64_t snapshotsCompleted = 0;
    uint64_t snapshotsRejected = 0;
    uint64_t desyncCount = 0;
    uint64_t resyncCount = 0;
};

// Wire & snapshot helpers (native_timeline_net_wire.cpp)
bool extractPacketBytes(Value v, std::vector<uint8_t>& out);
uint32_t getRollbackCurrentFrame(NetRollbackState& st);
void sendHello(NetRollbackState& st, uint32_t peerId);
void sendJoinRequest(NetRollbackState& st, uint32_t peerId);
void broadcastInputBundle(NetRollbackState& st, uint32_t topFrame);
uint32_t startSnapshotTransfer(NetRollbackState& st, uint32_t peerId,
                               const std::vector<std::string>& knownHashes);
void dropPeerTransfers(NetRollbackState& st, uint32_t peerId);
uint32_t pollRetransmits(NetRollbackState& st);
bool processIncomingPacket(NetRollbackState& st, uint32_t peerId,
                           const std::vector<uint8_t>& bytes);

}  // namespace bro::bronze_host::timeline_detail
