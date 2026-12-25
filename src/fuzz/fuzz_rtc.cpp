// Fuzz harness for what bro.net's calls read off the wire: RTP, RTCP, STUN,
// SCTP, the video payloads put together to frames, repairs, and SDP. The first
// byte says which.

#include "fuzz_driver.h"

#include "net/rtc/media/dependency_descriptor.h"
#include "net/rtc/media/fec.h"
#include "net/rtc/media/rtx.h"
#include "net/rtc/media/twcc.h"
#include "net/rtc/media/video_descriptor.h"
#include "net/rtc/media/video_units.h"
#include "net/rtc/session/reassembly.h"
#include "net/rtc/session/sctp_packet.h"
#include "net/rtc/session/sdp.h"
#include "net/rtc/transport/ice_candidate.h"
#include "net/rtc/transport/rtp.h"
#include "net/rtc/transport/stun.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

using namespace bro::net::rtc;

namespace {

// Pieces, each behind a byte with its length.
std::vector<ByteView> piecesOf(ByteView data) {
    std::vector<ByteView> out;
    while (!data.empty() && out.size() < 64) {
        const size_t n = std::min<size_t>(data[0], data.size() - 1);
        out.push_back(data.subspan(1, n));
        data = data.subspan(1 + n);
    }
    return out;
}

void video(ByteView data) {
    if (data.empty()) return;
    const auto kind = static_cast<VideoPayload>(data[0] % 4);
    const std::vector<ByteView> pieces = piecesOf(data.subspan(1));
    std::vector<ByteView> bodies;
    for (const ByteView piece : pieces) {
        const auto d = VideoDescriptor::read(kind, piece);
        if (d && d->size <= piece.size()) bodies.push_back(piece.subspan(d->size));
    }
    const ByteBuffer frame = joinFrame(kind, bodies);
    (void)h264Size(frame);
    (void)av1Size(frame);
    if (!frame.empty()) (void)packetizeFrame(kind, frame, true, {}, {}, 200);
}

void packet(ByteView data) {
    (void)rtpHeaderSize(data);
    (void)looksLikeRtcp(data);
    if (const auto rtp = RtpPacket::parse(data)) {
        (void)rtp->write();
        (void)unrepeat(*rtp, 7, 96, 1, 2);
        (void)readRed(rtp->payload);
        DependencyReader reader;
        for (const RtpExtension& e : rtp->extensions) (void)reader.read(e.data);
    }
    if (const auto rtcp = parseRtcp(data)) (void)writeRtcp(*rtcp);
    (void)TwccFeedback::parse(data);
}

void repairs(ByteView data) {
    FecUser user(7);
    uint16_t sequence = 0;
    for (const ByteView piece : piecesOf(data)) {
        if (!piece.empty() && piece[0] & 1) user.repair(piece.subspan(1));
        else user.packet(piece, sequence++);
        (void)user.recovered();
    }
}

void stunMessage(ByteView data) {
    if (!StunMessage::looksLike(data)) return;
    const auto m = StunMessage::parse(data);
    if (!m) return;
    (void)m->mapped();
    (void)m->errorCode();
    (void)m->text(0x0006);
    (void)m->verify(data);
    (void)m->unknownRequired();
}

void sctpPacket(ByteView data) {
    sctp::Header header;
    (void)sctp::readHeader(data, header);
    sctp::ChunkReader chunks(data.size() > 12 ? data.subspan(12) : data);
    sctp::Reassembly whole(data.size() % 2 != 0, 1 << 16);
    sctp::Chunk chunk;
    while (chunks.next(chunk)) {
        sctp::Init init;
        sctp::Sack sack;
        sctp::Forward forward;
        sctp::Data part;
        (void)sctp::parseInit(chunk.body, init);
        (void)sctp::parseSack(chunk.body, sack);
        (void)sctp::parseForward(chunk, forward);
        if (sctp::parseData(chunk, part)) {
            sctp::Fragment f;
            f.stream = part.stream;
            f.unordered = (part.flags & 4) != 0;
            f.first = (part.flags & 2) != 0;
            f.last = (part.flags & 1) != 0;
            f.mid = part.mid;
            f.index = part.tsn;
            f.ppid = part.ppid;
            f.payload = part.payload;
            (void)whole.add(f);
        }
        sctp::ParamReader params(chunk.body);
        for (sctp::Param p; params.next(p);) {}
    }
    (void)whole.take();
}

void sdp(std::string_view text) {
    SessionDescription description;
    SdpError error;
    if (parseSdp(text, description, error)) {
        const std::string written = writeSdp(description);
        SessionDescription again;
        (void)parseSdp(written, again, error);
    }
    (void)Candidate::parse(text);
    (void)parseCandidate(text);
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 2 || size > (1 << 16)) return 0;
    const ByteView rest(data + 1, size - 1);
    switch (data[0] % 6) {
        case 0: video(rest); break;
        case 1: packet(rest); break;
        case 2: repairs(rest); break;
        case 3: stunMessage(rest); break;
        case 4: sctpPacket(rest); break;
        default: sdp({reinterpret_cast<const char*>(data) + 1, size - 1}); break;
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    using bro::fuzz::lit;
    const std::vector<std::string> seeds = {
        lit("\x00\x02\x09\x67\x42\xc0\x1f\xda\x01\x40\x16\xe9\x04\x68\xce\x3c\x80\x06\x7c\x85\x88\x84\x00\x10\x04\x7c\x45\x11\x22"),
        lit("\x00\x02\x0c\x78\x00\x04\x67\x42\xc0\x1f\x00\x03\x68\xce\x3c"),
        lit("\x00\x03\x05\x10\x0a\x0b\x00\x00"),
        lit("\x01\x90\x60\x00\x01\x00\x00\x00\x02\x00\x00\x00\x03\xbe\xde\x00\x01\x10\x80\x00\x00\x41\x42\x43"),
        lit("\x01\x81\xc9\x00\x07\x00\x00\x00\x01\x00\x00\x00\x02\x00\x00\x00\x00\x00\x00\x00\x09\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"),
        lit("\x01\x8f\xcd\x00\x05\x00\x00\x00\x01\x00\x00\x00\x02\x00\x01\x00\x02\x00\x00\x01\x00\x20\x02\x04\x04"),
        lit("\x02\x04\x00\x80\x60\x00\x01\x05\x01\x90\x00\x00\x00"),
        lit("\x03\x01\x01\x00\x0c\x21\x12\xa4\x42" "abcdefghijkl" "\x00\x20\x00\x08\x00\x01\x11\x2b\x5e\x12\xa4\x43"),
        lit("\x04\x13\x88\x13\x88\x00\x00\x00\x01\x00\x00\x00\x00\x00\x03\x00\x14\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00\x00\x33" "abcd"),
        "\x05v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\na=group:BUNDLE 0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\n"
        "c=IN IP4 0.0.0.0\r\na=mid:0\r\na=sendrecv\r\na=ice-ufrag:abcd\r\na=ice-pwd:abcdefghijklmnopqrstuv\r\n"
        "a=rtpmap:96 H264/90000\r\na=fmtp:96 packetization-mode=1;profile-level-id=42e01f\r\na=ssrc:1 cname:x\r\n",
        "\x05" "candidate:1 1 udp 2130706431 192.168.0.2 5000 typ host",
    };
    return bro::fuzz::runStandalone("bro_fuzz_rtc", argc, argv, seeds, 6000, 2048);
}
#endif
