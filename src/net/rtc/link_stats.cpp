// The rows of getStats() about a transport and its data channels, by the names
// of webrtc-stats. Those about sound and pictures are media/call_stats.cpp's.

#include "net/rtc/link.h"

#include "net/rtc/names.h"
#include "util/sha.h"
#include "util/string_utils.h"

#include <algorithm>

namespace bro::net::rtc {

namespace {

double number(uint64_t n) { return static_cast<double>(n); }

const char* srtpName(SrtpProfile p) {
    switch (p) {
        case SrtpProfile::Aes128CmSha1_80: return "AES_CM_128_HMAC_SHA1_80";
        case SrtpProfile::Aes128CmSha1_32: return "AES_CM_128_HMAC_SHA1_32";
        case SrtpProfile::AeadAes128Gcm: return "AEAD_AES_128_GCM";
        default: return "AEAD_AES_256_GCM";
    }
}

/// Adds a certificate's row, and says its id; none for no certificate.
std::string addCertificate(std::vector<StatRow>& rows, const ByteBuffer& der) {
    if (der.empty()) return {};
    util::Sha256 hash;
    hash.update(der.data(), der.size());
    const std::string digits = hash.hex();
    const std::string id = "K" + digits.substr(0, 16);
    if (std::any_of(rows.begin(), rows.end(), [&](const StatRow& r) { return r.id == id; })) return id;
    std::string print;  // AB:CD:...
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && i % 2 == 0) print.push_back(':');
        const char c = digits[i];
        print.push_back(c >= 'a' && c <= 'f' ? static_cast<char>(c - 32) : c);
    }
    StatRow row{"certificate", id, {}};
    row.addText("fingerprint", print);
    row.addText("fingerprintAlgorithm", "sha-256");
    row.addText("base64Certificate", util::base64Encode(der.data(), der.size()));
    rows.push_back(std::move(row));
    return id;
}

}  // namespace

// The row of each candidate of ours; the id of the one the route goes out by.
std::string Link::localStats(std::vector<StatRow>& rows, const std::string& name) const {
    const IceAgent& ice = transport_->ice();
    const auto way = ice.selected();
    std::string used;
    uint32_t best = 0;
    size_t count = 0;
    for (const Candidate& c : ice.localCandidates()) {
        StatRow row{"local-candidate", name + "L" + std::to_string(count++), {}};
        row.addText("transportId", name);
        row.addText("candidateType", iceTypeName(c.type));
        row.addText("protocol", "udp");
        row.add("port", c.port);
        row.add("priority", c.priority);
        row.addText("foundation", c.foundation);
        row.addText("usernameFragment", c.ufrag);
        const auto address = c.address();
        const bool hidden = hideHosts_ && c.type == Candidate::Type::Host && address;
        row.addText("address", hidden ? names_.nameOf(*address) : c.host);
        if (c.type != Candidate::Type::Host && !hideHosts_) {
            row.addText("relatedAddress", c.relatedHost);
            row.add("relatedPort", c.relatedPort);
        }
        if (way && (c.type == Candidate::Type::Relayed) == way->relayed && (used.empty() || c.priority > best)) {
            used = row.id;
            best = c.priority;
        }
        rows.push_back(std::move(row));
    }
    return used;
}

void Link::pairStats(std::vector<StatRow>& rows, const std::string& name, const std::string& local) const {
    const auto way = transport_->ice().selected();
    if (!way) return;
    const PeerTransport::Counts& all = transport_->counts();
    StatRow pair{"candidate-pair", name + "P", {}};
    pair.addText("transportId", name);
    if (!local.empty()) pair.addText("localCandidateId", local);
    pair.addText("remoteCandidateId", name + "R");
    pair.addText("state", "succeeded");
    pair.addFlag("nominated", true);
    pair.add("packetsSent", number(all.packetsSent - pairFrom_.packetsSent));
    pair.add("packetsReceived", number(all.packetsReceived - pairFrom_.packetsReceived));
    pair.add("bytesSent", number(all.bytesSent - pairFrom_.bytesSent));
    pair.add("bytesReceived", number(all.bytesReceived - pairFrom_.bytesReceived));
    pair.add("currentRoundTripTime", static_cast<double>(way->rtt) / 1e6);
    pair.add("totalRoundTripTime", static_cast<double>(way->rttInAll) / 1e6);
    pair.add("responsesReceived", number(way->answers));
    pair.add("requestsSent", number(way->questions));
    if (media_) pair.add("availableOutgoingBitrate", media_->bandwidth().kbps() * 1000);
    rows.push_back(std::move(pair));

    StatRow remote{"remote-candidate", name + "R", {}};
    remote.addText("transportId", name);
    remote.addText("candidateType", iceTypeName(way->type));
    remote.addText("protocol", "udp");
    remote.add("port", way->remote.port);
    remote.add("priority", way->priority);
    // The page is not told of an address that signalling did not bring it.
    if (way->type == Candidate::Type::PeerReflexive) remote.addNull("address");
    else if (!hideHosts_) remote.addText("address", hostOf(way->remote));
    if (!way->ufrag.empty()) remote.addText("usernameFragment", way->ufrag);
    rows.push_back(std::move(remote));
}

void Link::channelStats(std::vector<StatRow>& rows) const {
    static constexpr const char* kStates[] = {"connecting", "open", "closing", "closed"};
    for (const auto& [id, c] : channels_) {
        StatRow row{"data-channel", "D" + std::to_string(id), {}};
        row.addText("label", c.label);
        if (const ChannelInit* const init = data_->channelInit(c.handle)) {
            row.addText("protocol", init->protocol);
            if (init->id) row.add("dataChannelIdentifier", *init->id);
        }
        row.addText("state", kStates[static_cast<size_t>(data_->channelState(c.handle))]);
        row.add("messagesSent", number(c.sent));
        row.add("bytesSent", number(c.sentBytes));
        row.add("messagesReceived", number(c.received));
        row.add("bytesReceived", number(c.receivedBytes));
        rows.push_back(std::move(row));
    }
}

void Link::report(std::vector<StatRow>& rows) const {
    static constexpr const char* kDtls[] = {"new", "connecting", "connected", "connected", "failed", "closed"};
    static constexpr const char* kIce[] = {"new", "checking", "connected", "disconnected", "failed", "closed"};
    const std::string name = "T" + std::to_string(id_);
    const IceAgent& ice = transport_->ice();
    const PeerTransport::Counts& all = transport_->counts();
    StatRow row{"transport", name, {}};
    row.add("packetsSent", number(all.packetsSent));
    row.add("packetsReceived", number(all.packetsReceived));
    row.add("bytesSent", number(all.bytesSent));
    row.add("bytesReceived", number(all.bytesReceived));
    row.addText("iceRole", ice.controlling() ? "controlling" : "controlled");
    row.addText("iceLocalUsernameFragment", ice.local().ufrag);
    row.addText("iceState", kIce[static_cast<size_t>(ice.state())]);
    row.add("selectedCandidatePairChanges", pairChanges_);
    row.addText("dtlsState", kDtls[static_cast<size_t>(state_)]);
    const auto role = transport_->dtlsRole();
    row.addText("dtlsRole", !role ? "unknown" : *role == DtlsRole::Client ? "client" : "server");
    if (const std::string cipher = transport_->dtlsCipher(); !cipher.empty()) {
        row.addText("tlsVersion", "FEFD");  // DTLS 1.2, the only one there is
        row.addText("dtlsCipher", cipher);
    }
    if (const auto profile = transport_->srtpProfile()) row.addText("srtpCipher", srtpName(*profile));
    if (const std::string id = addCertificate(rows, transport_->certificate()); !id.empty())
        row.addText("localCertificateId", id);
    if (const std::string id = addCertificate(rows, transport_->peerCertificate()); !id.empty())
        row.addText("remoteCertificateId", id);
    if (ice.selected()) row.addText("selectedCandidatePairId", name + "P");
    rows.push_back(std::move(row));

    const std::string local = localStats(rows, name);
    pairStats(rows, name, local);
    if (media_) media_->stats(rows, name);
    channelStats(rows);
}

}  // namespace bro::net::rtc
