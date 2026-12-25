// The media rows of getStats(), by the names of webrtc-stats.

#include "net/rtc/media/call_media.h"

#include <algorithm>

namespace bro::net::rtc {

namespace {

double seconds(Micros t) { return static_cast<double>(t) / 1e6; }
double number(uint64_t n) { return static_cast<double>(n); }

void addCodecs(std::vector<StatRow>& rows, const std::string& transport, const LinkMedia& m) {
    std::vector<RtpCodec> codecs = m.sendCodecs;
    codecs.insert(codecs.end(), m.receiveCodecs.begin(), m.receiveCodecs.end());
    for (const RtpCodec& c : codecs) {
        const std::string key = transport + "C" + std::to_string(c.payloadType);
        if (std::any_of(rows.begin(), rows.end(), [&](const StatRow& r) { return r.id == key; })) continue;
        StatRow row{"codec", key, {}};
        row.add("payloadType", c.payloadType);
        row.addText("transportId", transport);
        row.addText("mimeType", std::string(mediaKindName(m.kind)) + "/" + c.name);
        row.add("clockRate", c.clockRate);
        if (m.kind == MediaKind::Audio) row.add("channels", c.channels);
        if (!c.fmtp.empty()) row.addText("sdpFmtpLine", c.fmtp);
        rows.push_back(std::move(row));
    }
}

}  // namespace

void CallMedia::sentStats(std::vector<StatRow>& rows, const std::string& transport, const Stream& s) const {
    static constexpr const char* kLimits[] = {"none", "bandwidth", "cpu"};
    const char* const kind = mediaKindName(s.media.kind);
    const SendAdvice* const advice = s.media.advice.get();
    const std::vector<EncodingSettings> settings = advice ? advice->encodings() : std::vector<EncodingSettings>(1);
    for (size_t i = 0; i < s.out.encodings.size(); ++i) {
        const Encoding& e = s.out.encodings[i];
        const auto out = rtp_->sendStats(e.ssrc);
        if (!out) continue;
        const std::string key = "O" + std::to_string(e.ssrc), other = "Q" + std::to_string(e.ssrc);
        StatRow row{"outbound-rtp", key, {}};
        row.add("ssrc", e.ssrc);
        row.addText("kind", kind);
        row.addText("mid", s.media.mid);
        row.addText("transportId", transport);
        row.addText("remoteId", other);
        if (!e.rid.empty()) row.addText("rid", e.rid);
        row.add("encodingIndex", number(i));
        if (const RtpCodec* const codec = mainCodec(s.media.sendCodecs))
            row.addText("codecId", transport + "C" + std::to_string(codec->payloadType));
        const EncodingSettings& set = settings[std::min(i, settings.size() - 1)];
        row.addFlag("active", set.active && sends(s.media.direction));
        // With what was sent again, as the standard counts.
        row.add("packetsSent", number(out->packets + e.repeats));
        row.add("bytesSent", number(out->bytes + e.repeatBytes));
        row.add("retransmittedPacketsSent", number(e.repeats));
        row.add("retransmittedBytesSent", number(e.repeatBytes));
        row.add("nackCount", number(e.nacked));
        row.add("totalPacketSendDelay", pacer_.totalDelay());
        if (e.rtxSsrc) row.add("rtxSsrc", e.rtxSsrc);
        if (advice) row.add("targetBitrate", advice->kbps[i] * 1000.0);
        if (s.media.kind == MediaKind::Video) {
            row.add("framesSent", number(e.frames));
            row.add("framesEncoded", number(e.frames));
            row.add("keyFramesEncoded", number(e.keyFrames));
            row.add("pliCount", number(e.keyAsked));
            if (e.fecSsrc) row.add("fecPacketsSent", number(e.repairs));
            if (advice && advice->widths[i] > 0) {
                row.add("frameWidth", advice->widths[i]);
                row.add("frameHeight", advice->heights[i]);
            }
            if (advice) {
                row.add("totalEncodeTime", number(advice->encodeUs) / 1e6);
                row.addText("qualityLimitationReason", kLimits[std::clamp(advice->limitedBy.load(), 0, 2)]);
            }
            if (set.temporalLayers > 1 || set.spatialLayers > 1)
                row.addText("scalabilityMode", "L" + std::to_string(set.spatialLayers) + "T" + std::to_string(set.temporalLayers));
        }
        rows.push_back(std::move(row));

        StatRow there{"remote-inbound-rtp", other, {}};
        there.add("ssrc", e.ssrc);
        there.addText("kind", kind);
        there.addText("localId", key);
        there.addText("transportId", transport);
        if (const RtpCodec* const codec = mainCodec(s.media.sendCodecs))
            there.addText("codecId", transport + "C" + std::to_string(codec->payloadType));
        there.add("packetsLost", static_cast<double>(out->lost));
        there.add("fractionLost", out->fractionLost);
        there.add("jitter", seconds(out->jitter));
        if (out->rtt > 0) there.add("roundTripTime", seconds(out->rtt));
        rows.push_back(std::move(there));
    }
}

void CallMedia::receivedStats(std::vector<StatRow>& rows, const std::string& transport, const Stream& s) const {
    if (!s.in.from) return;
    const auto in = rtp_->receiveStats(*s.in.from);
    if (!in) return;
    const char* const kind = mediaKindName(s.media.kind);
    const std::string key = "I" + std::to_string(*s.in.from);
    StatRow row{"inbound-rtp", key, {}};
    row.add("ssrc", *s.in.from);
    row.addText("kind", kind);
    row.addText("mid", s.media.mid);
    row.addText("transportId", transport);
    row.add("packetsReceived", number(in->packets));
    row.add("bytesReceived", number(in->bytes));
    row.add("packetsLost", static_cast<double>(in->lost));
    row.add("jitter", seconds(in->jitter));
    row.add("nackCount", number(in->nacked));
    row.add("retransmittedPacketsReceived", number(s.in.repeated));
    row.add("retransmittedBytesReceived", number(s.in.repeatedBytes));
    if (s.in.repeats) row.add("rtxSsrc", *s.in.repeats);
    if (in->reports > 0) {
        const std::string other = "R" + std::to_string(*s.in.from);
        row.addText("remoteId", other);
        StatRow there{"remote-outbound-rtp", other, {}};
        there.add("ssrc", *s.in.from);
        there.addText("kind", kind);
        there.addText("localId", key);
        there.addText("transportId", transport);
        if (const RtpCodec* const codec = codecNamed(s.media.receiveCodecs, s.in.codec))
            there.addText("codecId", transport + "C" + std::to_string(codec->payloadType));
        there.add("packetsSent", in->sentPackets);
        there.add("bytesSent", in->sentBytes);
        there.add("reportsSent", number(in->reports));
        there.add("remoteTimestamp", static_cast<double>(in->reportedAt) / 1000.0);
        if (in->rtts > 0) there.add("roundTripTime", seconds(in->rtt));
        there.add("totalRoundTripTime", seconds(in->rttInAll));
        there.add("roundTripTimeMeasurements", number(in->rtts));
        rows.push_back(std::move(there));
    }
    if (s.in.fec) {
        row.add("fecPacketsReceived", number(s.in.fec->repairs()));
        row.add("fecPacketsDiscarded", number(s.in.fec->unused()));
    }
    if (s.media.kind == MediaKind::Video) row.add("pliCount", number(s.in.keyAsked));
    if (const RtpCodec* const codec = codecNamed(s.media.receiveCodecs, s.in.codec))
        row.addText("codecId", transport + "C" + std::to_string(codec->payloadType));
    if (s.media.sink) {
        s.media.sink->stats(row);
        if (auto playout = s.media.sink->playout()) {
            playout->id = "Y" + std::to_string(*s.in.from);
            row.addText("playoutId", playout->id);
            rows.push_back(std::move(*playout));
        }
        if (const auto timing = s.media.sink->timing())
            if (const auto captured = rtp_->capturedAt(*s.in.from, timing->timestamp))
                row.add("estimatedPlayoutTimestamp", static_cast<double>(*captured) / 1000.0);
    }
    rows.push_back(std::move(row));
}

void CallMedia::stats(std::vector<StatRow>& rows, const std::string& transport) const {
    for (const auto& [id, s] : streams_) {
        sentStats(rows, transport, s);
        receivedStats(rows, transport, s);
        addCodecs(rows, transport, s.media);
    }
}

}  // namespace bro::net::rtc
