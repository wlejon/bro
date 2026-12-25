#include "net/rtc/session/sdp.h"

#include <algorithm>
#include <charconv>
#include <limits>
#include <set>

namespace bro::net::rtc {

namespace {

constexpr size_t kMaxText = 2 * 1024 * 1024;
constexpr size_t kMaxSections = 512;
constexpr size_t kMaxList = 1024;  // of anything one section can have many of

/// Cuts the text up to `mark` off the front of `rest`; all of it when there is none.
std::string_view cut(std::string_view& rest, char mark) {
    const size_t at = rest.find(mark);
    const std::string_view got = rest.substr(0, at);
    rest = at == std::string_view::npos ? std::string_view{} : rest.substr(at + 1);
    return got;
}

/// The next word, whatever the number of spaces before it.
std::string_view word(std::string_view& rest) {
    while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
    return cut(rest, ' ');
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
    return s;
}

template <class T>
bool number(std::string_view s, T& out, uint64_t most = std::numeric_limits<T>::max()) {
    uint64_t value = 0;
    const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), value);
    if (s.empty() || error != std::errc{} || end != s.data() + s.size() || value > most) return false;
    out = static_cast<T>(value);
    return true;
}

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = lower(c);
    return out;
}

bool sameText(std::string_view a, std::string_view b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return lower(x) == lower(y); });
}

/// Letters, digits and the marks a token may have.
bool isToken(std::string_view s, size_t most = 256) {
    if (s.empty() || s.size() > most) return false;
    return std::all_of(s.begin(), s.end(), [](char c) {
        return c > 0x20 && c < 0x7F && std::string_view("\"(),/:;<=>?@[\\]").find(c) == std::string_view::npos;
    });
}

bool isPrintable(std::string_view s) {
    return std::all_of(s.begin(), s.end(), [](char c) { return c > 0x20 && c < 0x7F; });
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = lower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

bool parseFingerprint(std::string_view value, Fingerprint& out) {
    out.algorithm = lowered(word(value));
    out.digest.clear();
    value = trim(value);
    while (!value.empty()) {
        const std::string_view byte = cut(value, ':');
        if (byte.size() != 2 || hexDigit(byte[0]) < 0 || hexDigit(byte[1]) < 0) return false;
        out.digest.push_back(static_cast<uint8_t>(hexDigit(byte[0]) * 16 + hexDigit(byte[1])));
        if (out.digest.size() > 64) return false;
    }
    static constexpr std::pair<std::string_view, size_t> kSizes[] = {
        {"sha-1", 20}, {"sha-224", 28}, {"sha-256", 32}, {"sha-384", 48}, {"sha-512", 64}};
    for (const auto& [name, size] : kSizes) {
        if (out.algorithm == name) return out.digest.size() == size;
    }
    return isToken(out.algorithm) && !out.digest.empty();
}

bool parseSetup(std::string_view value, DtlsSetup& out) {
    if (value == "actpass") out = DtlsSetup::ActPass;
    else if (value == "active") out = DtlsSetup::Active;
    else if (value == "passive") out = DtlsSetup::Passive;
    else return false;
    return true;
}

bool parseDirection(std::string_view name, Direction& out) {
    if (name == "sendrecv") out = Direction::SendRecv;
    else if (name == "sendonly") out = Direction::SendOnly;
    else if (name == "recvonly") out = Direction::RecvOnly;
    else if (name == "inactive") out = Direction::Inactive;
    else return false;
    return true;
}

RtpCodec codecOf(uint8_t payloadType) {
    RtpCodec codec;
    codec.payloadType = payloadType;
    const auto fixed = [&](const char* name) {
        codec.name = name;
        codec.clockRate = 8000;
    };
    // The payload types that need no rtpmap line.
    if (payloadType == 0) fixed("PCMU");
    if (payloadType == 8) fixed("PCMA");
    if (payloadType == 9) fixed("G722");
    if (payloadType == 13) fixed("CN");
    return codec;
}

class Parser {
public:
    Parser(SessionDescription& out, SdpError& error) : out_(out), error_(error) {}

    bool run(std::string_view text) {
        if (text.size() > kMaxText) return fail("the description is too long");
        bool begun = false;
        while (!text.empty()) {
            ++line_;
            std::string_view line = cut(text, '\n');
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (line.empty()) continue;
            for (const char c : line) {
                if ((static_cast<unsigned char>(c) < 0x20 && c != '\t') || c == 0x7F) return fail("a control character");
            }
            if (line.size() < 2 || line[1] != '=') return fail("a line is a letter, = and a value");
            const std::string_view value = line.substr(2);
            if (!begun) {
                if (line != "v=0") return fail("a description begins with v=0");
                begun = true;
                continue;
            }
            bool ok = true;
            if (line[0] == 'o') ok = origin(value);
            else if (line[0] == 'm') ok = mediaLine(value);
            else if (line[0] == 'a') ok = attribute(value);
            if (!ok) return false;
        }
        if (!begun) return fail("the description is empty");
        return complete();
    }

private:
    bool fail(std::string message) {
        error_.line = line_;
        error_.message = std::move(message);
        return false;
    }

    bool origin(std::string_view value) {
        word(value);
        if (!number(word(value), out_.sessionId) || !number(word(value), out_.version)) {
            return fail("o= has a session id and a version");
        }
        return true;
    }

    bool mediaLine(std::string_view value) {
        if (out_.media.size() >= kMaxSections) return fail("too many media sections");
        MediaSection section;
        section.direction = direction_;
        const std::string_view media = word(value);
        const std::string_view port = word(value);
        if (!number(port.substr(0, port.find('/')), section.port)) return fail("m= has a port from 0 to 65535");
        section.protocol = std::string(word(value));
        if (section.protocol.empty()) return fail("m= has a protocol");
        const std::string_view formats = trim(value);
        if (formats.empty()) return fail("m= has a format");

        const bool rtp = section.protocol.find("RTP/") != std::string::npos;
        if ((media == "audio" || media == "video") && rtp) {
            section.kind = media == "audio" ? MediaKind::Audio : MediaKind::Video;
            std::string_view rest = formats;
            while (!rest.empty()) {
                const std::string_view format = word(rest);
                if (format.empty()) continue;
                uint8_t type = 0;
                if (!number(format, type, 127)) return fail("a payload type is a number up to 127");
                for (const RtpCodec& codec : section.codecs) {
                    if (codec.payloadType == type) return fail("a payload type is given twice");
                }
                section.codecs.push_back(codecOf(type));
            }
        } else if (media == "application" && section.protocol.find("DTLS/SCTP") != std::string::npos) {
            section.kind = MediaKind::Application;
        } else {
            if (!isToken(media)) return fail("m= names a kind of media");
            section.kind = MediaKind::Application;
            section.unknownMedia = std::string(media);
            section.unknownFormats = std::string(formats);
        }
        out_.media.push_back(std::move(section));
        return true;
    }

    /// Attributes that may be given for all sections at once.
    bool shared(std::string_view name, std::string_view value, bool& known) {
        known = true;
        MediaSection& s = out_.media.empty() ? session_ : out_.media.back();
        if (name == "ice-ufrag") {
            if (value.size() < 4 || value.size() > 256 || !isPrintable(value)) return fail("a=ice-ufrag has 4 to 256 characters");
            s.ice.ufrag = std::string(value);
        } else if (name == "ice-pwd") {
            if (value.size() < 22 || value.size() > 256 || !isPrintable(value)) return fail("a=ice-pwd has 22 to 256 characters");
            s.ice.pwd = std::string(value);
        } else if (name == "ice-options") {
            while (!value.empty()) {
                if (word(value) == "trickle") s.ice.trickle = true;
            }
        } else if (name == "fingerprint") {
            Fingerprint print;
            if (!parseFingerprint(value, print)) return fail("a=fingerprint is a hash and its bytes");
            if (s.fingerprints.size() >= 16) return fail("too many fingerprints");
            s.fingerprints.push_back(std::move(print));
        } else if (name == "setup") {
            // holdconn, which nobody sends, is not something we can do.
            if (!parseSetup(value, s.setup)) return fail("a=setup is actpass, active or passive");
        } else {
            known = false;
        }
        return true;
    }

    bool attribute(std::string_view value) {
        const std::string_view name = cut(value, ':');
        bool known = false;
        if (!shared(name, value, known)) return false;
        if (known) return true;
        if (out_.media.empty()) return sessionAttribute(name, value);
        MediaSection& s = out_.media.back();
        if (Direction d; parseDirection(name, d)) {
            s.direction = d;
        } else if (name == "mid") {
            if (!isToken(value)) return fail("a=mid is a name");
            s.mid = std::string(value);
        } else if (name == "bundle-only") {
            s.bundleOnly = true;
        } else if (name == "candidate") {
            const std::optional<IceCandidate> candidate = parseCandidate(value);
            if (!candidate) return fail("a=candidate is malformed");
            if (s.candidates.size() >= kMaxList) return fail("too many candidates");
            s.candidates.push_back(*candidate);
        } else if (name == "end-of-candidates") {
            s.endOfCandidates = true;
        } else if (name == "sctp-port") {
            uint16_t port = 0;
            if (!number(value, port) || port == 0) return fail("a=sctp-port is a port");
            s.sctpPort = port;
        } else if (name == "sctpmap") {
            uint16_t port = 0;  // how it was written before RFC 8841
            if (number(word(value), port) && port != 0) s.sctpPort = port;
        } else if (name == "max-message-size") {
            uint64_t size = 0;
            if (!number(value, size)) return fail("a=max-message-size is a number");
            s.maxMessageSize = size;
        } else if (s.kind != MediaKind::Application) {
            return mediaAttribute(s, name, value);
        }
        return true;
    }

    bool sessionAttribute(std::string_view name, std::string_view value) {
        if (name == "group") {
            if (word(value) != "BUNDLE") return true;
            std::vector<std::string> mids;
            while (!value.empty()) {
                const std::string_view mid = word(value);
                if (!mid.empty()) mids.emplace_back(mid);
            }
            if (out_.bundles.size() >= kMaxSections || mids.size() > kMaxSections) return fail("too many groups");
            if (!mids.empty()) out_.bundles.push_back(std::move(mids));
        } else if (name == "ice-lite") {
            session_.ice.lite = true;
        } else if (name == "extmap-allow-mixed") {
            out_.extmapAllowMixed = true;
        } else {
            parseDirection(name, direction_);
        }
        return true;
    }

    static RtpCodec* codec(MediaSection& s, std::string_view type) {
        uint8_t payloadType = 0;
        if (!number(type, payloadType, 127)) return nullptr;
        for (RtpCodec& c : s.codecs) {
            if (c.payloadType == payloadType) return &c;
        }
        return nullptr;
    }

    bool mediaAttribute(MediaSection& s, std::string_view name, std::string_view value) {
        if (name == "rtcp-mux") {
            s.rtcpMux = true;
        } else if (name == "rtcp-rsize") {
            s.rtcpReducedSize = true;
        } else if (name == "rtpmap") {
            RtpCodec* const c = codec(s, word(value));
            value = trim(value);
            const std::string_view encoding = cut(value, '/');
            uint32_t rate = 0;
            uint32_t channels = 1;
            if (!isToken(encoding) || !number(cut(value, '/'), rate) || rate == 0 ||
                (!value.empty() && (!number(value, channels, 255) || channels == 0))) {
                return fail("a=rtpmap is a payload type, a name and a clock rate");
            }
            if (c != nullptr) {
                c->name = std::string(encoding);
                c->clockRate = rate;
                c->channels = channels;
            }
        } else if (name == "fmtp") {
            RtpCodec* const c = codec(s, word(value));
            if (c != nullptr) c->fmtp = std::string(trim(value));
        } else if (name == "rtcp-fb") {
            const std::string_view type = word(value);
            const std::string kind(trim(value));
            if (kind.empty()) return fail("a=rtcp-fb names a kind of feedback");
            for (RtpCodec& c : s.codecs) {
                uint8_t only = 0;
                if (type != "*" && (!number(type, only) || only != c.payloadType)) continue;
                if (c.feedback.size() < 32) c.feedback.push_back(kind);
            }
        } else if (name == "extmap") {
            std::string_view id = word(value);
            HeaderExtension extension;
            if (!number(cut(id, '/'), extension.id, 14 + 4096 + 255)) return fail("a=extmap has a number");
            if (!id.empty() && !parseDirection(id, extension.direction)) return fail("a=extmap has an unknown direction");
            extension.uri = std::string(word(value));
            if (extension.uri.empty()) return fail("a=extmap has a name");
            if (s.extensions.size() >= 256) return fail("too many header extensions");
            // Numbers beyond a byte are for choosing among, which nobody does.
            if (extension.id >= 1 && extension.id <= 255) s.extensions.push_back(std::move(extension));
        } else if (name == "msid") {
            MediaStreamId id;
            id.stream = std::string(word(value));
            id.track = std::string(word(value));
            if (id.stream.empty()) return fail("a=msid has a stream");
            if (s.msids.size() >= kMaxList) return fail("too many streams");
            s.msids.push_back(std::move(id));
        } else if (name == "ssrc") {
            return ssrc(s, value);
        } else if (name == "ssrc-group") {
            SsrcGroup group;
            group.semantics = std::string(word(value));
            while (!value.empty()) {
                uint32_t id = 0;
                const std::string_view w = word(value);
                if (w.empty()) continue;
                if (!number(w, id)) return fail("a=ssrc-group has numbers");
                if (group.ssrcs.size() >= 64) return fail("a=ssrc-group is too long");
                group.ssrcs.push_back(id);
            }
            if (s.ssrcGroups.size() >= kMaxList) return fail("too many groups");
            if (!group.ssrcs.empty()) s.ssrcGroups.push_back(std::move(group));
        } else if (name == "rid") {
            RidInfo rid;
            rid.id = std::string(word(value));
            const std::string_view way = word(value);
            if (!isToken(rid.id) || (way != "send" && way != "recv")) return fail("a=rid is a name, then send or recv");
            rid.send = way == "send";
            rid.restrictions = std::string(trim(value));
            if (s.rids.size() >= 64) return fail("too many a=rid lines");
            s.rids.push_back(std::move(rid));
        } else if (name == "simulcast") {
            return simulcast(s, value);
        }
        return true;
    }

    bool ssrc(MediaSection& s, std::string_view value) {
        uint32_t id = 0;
        if (!number(word(value), id)) return fail("a=ssrc has a number");
        auto it = std::find_if(s.ssrcs.begin(), s.ssrcs.end(), [&](const SsrcInfo& i) { return i.ssrc == id; });
        if (it == s.ssrcs.end()) {
            if (s.ssrcs.size() >= kMaxList) return fail("too many sources");
            it = s.ssrcs.insert(s.ssrcs.end(), SsrcInfo{id, {}});
        }
        if (cut(value, ':') == "cname") it->cname = std::string(value);
        return true;
    }

    bool simulcast(MediaSection& s, std::string_view value) {
        while (!value.empty()) {
            const std::string_view way = word(value);
            if (way.empty()) continue;
            if (way != "send" && way != "recv") return fail("a=simulcast says send or recv");
            std::string_view list = word(value);
            auto& into = way == "send" ? s.simulcastSend : s.simulcastReceive;
            if (!into.empty() || list.empty()) return fail("a=simulcast lists layers once each way");
            size_t count = 0;
            while (!list.empty()) {
                std::string_view layer = cut(list, ';');
                std::vector<std::string> choices;
                while (!layer.empty()) {
                    std::string_view rid = cut(layer, ',');
                    if (!rid.empty() && rid.front() == '~') rid.remove_prefix(1);  // begins paused
                    if (!isToken(rid)) return fail("a=simulcast lists names");
                    if (++count > 64) return fail("a=simulcast is too long");
                    choices.emplace_back(rid);
                }
                if (!choices.empty()) into.push_back(std::move(choices));
            }
        }
        return true;
    }

    bool complete() {
        std::set<std::string_view> mids;
        for (MediaSection& s : out_.media) {
            if (s.ice.ufrag.empty() && s.ice.pwd.empty()) {
                s.ice.ufrag = session_.ice.ufrag;
                s.ice.pwd = session_.ice.pwd;
            }
            s.ice.trickle = s.ice.trickle || session_.ice.trickle;
            s.ice.lite = session_.ice.lite;
            if (s.fingerprints.empty()) s.fingerprints = session_.fingerprints;
            if (s.setup == DtlsSetup::None) s.setup = session_.setup;
            std::erase_if(s.codecs, [](const RtpCodec& c) { return c.name.empty(); });
            if (!s.mid.empty() && !mids.insert(s.mid).second) return fail("two sections have the same a=mid");
        }
        std::set<std::string_view> bundled;
        for (std::vector<std::string>& group : out_.bundles) {
            std::erase_if(group, [&](const std::string& mid) { return mids.count(mid) == 0; });
            for (const std::string& mid : group) {
                if (!bundled.insert(mid).second) return fail("a section is in two groups");
            }
        }
        std::erase_if(out_.bundles, [](const auto& group) { return group.empty(); });
        return true;
    }

    SessionDescription& out_;
    SdpError& error_;
    MediaSection session_;  // what was given for the whole session
    Direction direction_ = Direction::SendRecv;
    int line_ = 0;
};

}  // namespace

std::optional<IceCandidate> parseCandidate(std::string_view line) {
    if (line.size() > 2048) return std::nullopt;
    line = trim(line);
    if (line.substr(0, 2) == "a=") line.remove_prefix(2);
    if (line.substr(0, 10) == "candidate:") line.remove_prefix(10);
    for (const char c : line) {
        if (c < 0x20 || c >= 0x7F) return std::nullopt;
    }
    IceCandidate c;
    c.foundation = std::string(word(line));
    if (c.foundation.empty() || c.foundation.size() > 64) return std::nullopt;
    if (!number(word(line), c.component, 256) || c.component == 0) return std::nullopt;
    c.protocol = lowered(word(line));
    if (!isToken(c.protocol)) return std::nullopt;
    if (!number(word(line), c.priority)) return std::nullopt;
    c.address = std::string(word(line));
    if (c.address.empty() || c.address.size() > 255) return std::nullopt;
    if (!number(word(line), c.port)) return std::nullopt;
    if (word(line) != "typ") return std::nullopt;
    c.type = std::string(word(line));
    if (!isToken(c.type)) return std::nullopt;
    while (!line.empty()) {
        const std::string_view key = word(line);
        const std::string_view value = word(line);
        if (key == "raddr") c.relatedAddress = std::string(value.substr(0, 255));
        else if (key == "rport") { if (!number(value, c.relatedPort)) return std::nullopt; }
        else if (key == "tcptype") c.tcpType = std::string(value);
        else if (key == "ufrag") c.ufrag = std::string(value.substr(0, 256));
    }
    return c;
}

bool RtpCodec::isNamed(std::string_view other) const { return sameText(name, other); }

std::optional<std::string> RtpCodec::parameter(std::string_view key) const {
    std::string_view rest = fmtp;
    while (!rest.empty()) {
        std::string_view value = trim(cut(rest, ';'));
        const std::string_view name = trim(cut(value, '='));
        if (sameText(name, key)) return std::string(trim(value));
    }
    return std::nullopt;
}

std::optional<uint8_t> RtpCodec::repeats() const {
    const std::optional<std::string> apt = parameter("apt");
    uint8_t type = 0;
    if (!isNamed("rtx") || !apt || !number(*apt, type, 127)) return std::nullopt;
    return type;
}

bool sameCodec(const RtpCodec& a, const RtpCodec& b) {
    if (!a.isNamed(b.name) || a.clockRate != b.clockRate || a.channels != b.channels) return false;
    const auto same = [&](std::string_view key, std::string_view otherwise) {
        return sameText(a.parameter(key).value_or(std::string(otherwise)), b.parameter(key).value_or(std::string(otherwise)));
    };
    if (a.isNamed("H264")) {
        // The profile is the first two bytes of three; the constraint bits that
        // do not change it, and the level, may differ.
        const auto profile = [](const RtpCodec& c) {
            std::string id = lowered(c.parameter("profile-level-id").value_or("42000a"));
            if (id.size() != 6 || std::any_of(id.begin(), id.end(), [](char d) { return hexDigit(d) < 0; })) return -1;
            const int idc = hexDigit(id[0]) * 16 + hexDigit(id[1]);
            const int constraints = hexDigit(id[2]) * 16 + hexDigit(id[3]);
            if (idc == 0x42 || (idc == 0x4D && (constraints & 0x80) != 0) ||
                (idc == 0x58 && (constraints & 0xC0) == 0xC0)) {
                const bool constrained = idc != 0x42 || (constraints & 0x40) != 0;
                return constrained ? 1 : 2;
            }
            return 0x100 + idc * 256 + (constraints & 0x1C);
        };
        return profile(a) >= 0 && profile(a) == profile(b) && same("packetization-mode", "0");
    }
    if (a.isNamed("H265")) return same("profile-id", "1") && same("tier-flag", "0") && same("tx-mode", "SRST");
    if (a.isNamed("VP9")) return same("profile-id", "0");
    if (a.isNamed("AV1")) return same("profile", "0");
    return true;
}

std::vector<RtpCodec> sendableCodecs(std::vector<RtpCodec> codecs) {
    std::vector<uint8_t> received;
    for (const RtpCodec& c : codecs)
        if (c.receiveOnly) received.push_back(c.payloadType);
    std::erase_if(codecs, [&](const RtpCodec& c) {
        const std::optional<uint8_t> of = c.repeats();
        return c.receiveOnly || (of && std::find(received.begin(), received.end(), *of) != received.end());
    });
    return codecs;
}

const char* mediaKindName(MediaKind kind) {
    switch (kind) {
        case MediaKind::Audio: return "audio";
        case MediaKind::Video: return "video";
        default: return "application";
    }
}

const char* directionName(Direction direction) {
    switch (direction) {
        case Direction::SendRecv: return "sendrecv";
        case Direction::SendOnly: return "sendonly";
        case Direction::RecvOnly: return "recvonly";
        default: return "inactive";
    }
}

const MediaSection* SessionDescription::find(std::string_view mid) const {
    for (const MediaSection& s : media) {
        if (!mid.empty() && s.mid == mid) return &s;
    }
    return nullptr;
}

MediaSection* SessionDescription::find(std::string_view mid) {
    return const_cast<MediaSection*>(std::as_const(*this).find(mid));
}

const std::vector<std::string>* SessionDescription::bundleOf(std::string_view mid) const {
    for (const std::vector<std::string>& group : bundles) {
        if (std::find(group.begin(), group.end(), mid) != group.end()) return &group;
    }
    return nullptr;
}

bool parseSdp(std::string_view text, SessionDescription& out, SdpError& error) {
    SessionDescription read;
    error = {};
    if (!Parser(read, error).run(text)) return false;
    out = std::move(read);
    return true;
}

}  // namespace bro::net::rtc
