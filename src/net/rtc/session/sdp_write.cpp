#include "net/rtc/session/sdp.h"

namespace bro::net::rtc {

namespace {

/// Builds the lines. Nothing put into a line can begin another one.
class Lines {
public:
    template <class... Parts>
    void add(const Parts&... parts) {
        (put(parts), ...);
        out_ += "\r\n";
    }
    std::string take() { return std::move(out_); }

private:
    void put(std::string_view s) {
        for (const char c : s) {
            if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7F) out_.push_back(c);
        }
    }
    void put(uint64_t n) { out_ += std::to_string(n); }

    std::string out_;
};

const char* setupName(DtlsSetup setup) {
    switch (setup) {
        case DtlsSetup::Active: return "active";
        case DtlsSetup::Passive: return "passive";
        default: return "actpass";
    }
}

std::string joined(const std::vector<std::string>& words, const char* between) {
    std::string out;
    for (const std::string& w : words) {
        if (!out.empty()) out += between;
        out += w;
    }
    return out;
}

std::string layers(const std::vector<std::vector<std::string>>& all) {
    std::string out;
    for (const std::vector<std::string>& choices : all) {
        if (!out.empty()) out += ';';
        out += joined(choices, ",");
    }
    return out;
}

std::string hexBytes(const std::vector<uint8_t>& bytes) {
    static constexpr char kDigits[] = "0123456789ABCDEF";
    std::string out;
    for (const uint8_t b : bytes) {
        if (!out.empty()) out += ':';
        out += kDigits[b >> 4];
        out += kDigits[b & 15];
    }
    return out;
}

void writeTransport(Lines& lines, const MediaSection& s) {
    for (const IceCandidate& c : s.candidates) lines.add("a=", writeCandidate(c));
    if (s.endOfCandidates) lines.add("a=end-of-candidates");
    if (!s.ice.ufrag.empty()) {
        lines.add("a=ice-ufrag:", s.ice.ufrag);
        lines.add("a=ice-pwd:", s.ice.pwd);
    }
    if (s.ice.trickle) lines.add("a=ice-options:trickle");
    for (const Fingerprint& f : s.fingerprints) lines.add("a=fingerprint:", f.algorithm, " ", hexBytes(f.digest));
    if (s.setup != DtlsSetup::None) lines.add("a=setup:", setupName(s.setup));
}

void writeMedia(Lines& lines, const MediaSection& s) {
    for (const HeaderExtension& e : s.extensions) {
        if (e.direction == Direction::SendRecv) lines.add("a=extmap:", uint64_t{e.id}, " ", e.uri);
        else lines.add("a=extmap:", uint64_t{e.id}, "/", directionName(e.direction), " ", e.uri);
    }
    lines.add("a=", directionName(s.direction));
    for (const MediaStreamId& id : s.msids) {
        if (id.track.empty()) lines.add("a=msid:", id.stream);
        else lines.add("a=msid:", id.stream, " ", id.track);
    }
    if (s.rtcpMux) lines.add("a=rtcp-mux");
    if (s.rtcpReducedSize) lines.add("a=rtcp-rsize");
    for (const RtpCodec& c : s.codecs) {
        const uint64_t type = c.payloadType;
        if (c.channels > 1) {
            lines.add("a=rtpmap:", type, " ", c.name, "/", uint64_t{c.clockRate}, "/", uint64_t{c.channels});
        } else {
            lines.add("a=rtpmap:", type, " ", c.name, "/", uint64_t{c.clockRate});
        }
        for (const std::string& f : c.feedback) lines.add("a=rtcp-fb:", type, " ", f);
        if (!c.fmtp.empty()) lines.add("a=fmtp:", type, " ", c.fmtp);
    }
    for (const RidInfo& rid : s.rids) {
        const char* way = rid.send ? " send" : " recv";
        if (rid.restrictions.empty()) lines.add("a=rid:", rid.id, way);
        else lines.add("a=rid:", rid.id, way, " ", rid.restrictions);
    }
    if (!s.simulcastSend.empty() || !s.simulcastReceive.empty()) {
        std::string value;
        if (!s.simulcastSend.empty()) value += "send " + layers(s.simulcastSend);
        if (!s.simulcastReceive.empty()) {
            if (!value.empty()) value += ' ';
            value += "recv " + layers(s.simulcastReceive);
        }
        lines.add("a=simulcast:", value);
    }
    for (const SsrcGroup& g : s.ssrcGroups) {
        std::string value = g.semantics;
        for (const uint32_t ssrc : g.ssrcs) value += " " + std::to_string(ssrc);
        lines.add("a=ssrc-group:", value);
    }
    for (const SsrcInfo& i : s.ssrcs) lines.add("a=ssrc:", uint64_t{i.ssrc}, " cname:", i.cname);
}

void writeSection(Lines& lines, const MediaSection& s) {
    const uint64_t port = s.bundleOnly ? 0 : s.port;
    if (!s.unknownMedia.empty()) {
        lines.add("m=", s.unknownMedia, " 0 ", s.protocol, " ", s.unknownFormats);
        lines.add("c=IN IP4 0.0.0.0");
        if (!s.mid.empty()) lines.add("a=mid:", s.mid);
        lines.add("a=inactive");
        return;
    }
    std::string formats;
    if (s.kind == MediaKind::Application) {
        formats = "webrtc-datachannel";
    } else {
        for (const RtpCodec& c : s.codecs) {
            if (!formats.empty()) formats += ' ';
            formats += std::to_string(c.payloadType);
        }
        if (formats.empty()) formats = "0";
    }
    lines.add("m=", mediaKindName(s.kind), " ", port, " ", s.protocol, " ", formats);
    lines.add("c=IN IP4 0.0.0.0");
    if (s.rejected()) {
        if (!s.mid.empty()) lines.add("a=mid:", s.mid);
        if (s.kind != MediaKind::Application) lines.add("a=inactive");
        return;
    }
    if (s.kind != MediaKind::Application) lines.add("a=rtcp:9 IN IP4 0.0.0.0");
    writeTransport(lines, s);
    if (!s.mid.empty()) lines.add("a=mid:", s.mid);
    if (s.bundleOnly) lines.add("a=bundle-only");
    if (s.kind == MediaKind::Application) {
        if (s.sctpPort) lines.add("a=sctp-port:", uint64_t{*s.sctpPort});
        if (s.maxMessageSize) lines.add("a=max-message-size:", *s.maxMessageSize);
    } else {
        writeMedia(lines, s);
    }
}

}  // namespace

std::string writeCandidate(const IceCandidate& c) {
    std::string out = "candidate:" + c.foundation + " " + std::to_string(c.component) + " " + c.protocol + " " +
                      std::to_string(c.priority) + " " + c.address + " " + std::to_string(c.port) + " typ " + c.type;
    if (!c.relatedAddress.empty()) {
        out += " raddr " + c.relatedAddress + " rport " + std::to_string(c.relatedPort);
    }
    if (!c.tcpType.empty()) out += " tcptype " + c.tcpType;
    if (!c.ufrag.empty()) out += " ufrag " + c.ufrag;
    return out;
}

std::string writeSdp(const SessionDescription& d) {
    Lines lines;
    lines.add("v=0");
    lines.add("o=- ", d.sessionId, " ", d.version, " IN IP4 127.0.0.1");
    lines.add("s=-");
    lines.add("t=0 0");
    for (const std::vector<std::string>& group : d.bundles) lines.add("a=group:BUNDLE ", joined(group, " "));
    if (d.extmapAllowMixed) lines.add("a=extmap-allow-mixed");
    lines.add("a=msid-semantic: WMS *");
    for (const MediaSection& s : d.media) writeSection(lines, s);
    return lines.take();
}

}  // namespace bro::net::rtc
