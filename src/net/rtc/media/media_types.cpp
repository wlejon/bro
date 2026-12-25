#include "net/rtc/media/media_types.h"

#include <algorithm>

namespace bro::net::rtc {

ExtensionIds extensionIdsOf(const std::vector<HeaderExtension>& extensions) {
    ExtensionIds ids;
    for (const HeaderExtension& e : extensions) {
        if (e.id == 0 || e.id > 255) continue;
        const auto id = static_cast<uint8_t>(e.id);
        if (e.uri == kMidUri) ids.mid = id;
        else if (e.uri == kRidUri) ids.rid = id;
        else if (e.uri == kRepairedRidUri) ids.repairedRid = id;
        else if (e.uri == kTransportSequenceUri) ids.transportSequence = id;
        else if (e.uri == kDependencyUri) ids.dependency = id;
    }
    return ids;
}

bool isHelperCodec(const RtpCodec& c) {
    for (const char* name : {"rtx", "red", "ulpfec", "flexfec-03", "CN", "telephone-event"})
        if (c.isNamed(name)) return true;
    return false;
}

namespace {
template <typename Test>
const RtpCodec* firstWhere(const std::vector<RtpCodec>& codecs, Test test) {
    const auto it = std::find_if(codecs.begin(), codecs.end(), test);
    return it == codecs.end() ? nullptr : &*it;
}
}  // namespace

const RtpCodec* mainCodec(const std::vector<RtpCodec>& codecs) {
    return firstWhere(codecs, [](const RtpCodec& c) { return !isHelperCodec(c); });
}
const RtpCodec* repeatingCodec(const std::vector<RtpCodec>& codecs, uint8_t of) {
    return firstWhere(codecs, [of](const RtpCodec& c) { return c.repeats() == of; });
}
const RtpCodec* codecNamed(const std::vector<RtpCodec>& codecs, std::string_view name) {
    return firstWhere(codecs, [name](const RtpCodec& c) { return c.isNamed(name); });
}
const RtpCodec* codecOfType(const std::vector<RtpCodec>& codecs, uint8_t payloadType) {
    return firstWhere(codecs, [payloadType](const RtpCodec& c) { return c.payloadType == payloadType; });
}

}  // namespace bro::net::rtc
