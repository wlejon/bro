#pragma once
// The dependency descriptor, a header extension that says of any codec's
// packet which frame it is of and which frames that needs (AV1's RTP payload
// format, appendix A). What repeats is said once, with a key frame, as
// templates the later packets name.

#include "net/rtc/transport/wire.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace bro::net::rtc {

/// One layer of one picture is a frame of its own here.
struct FrameDependency {
    bool start = false, end = false;   // the frame's first and last packet
    uint16_t number = 0;
    uint8_t temporal = 0, spatial = 0;
    bool structure = false;            // it brought the templates: of a key frame
    std::vector<uint16_t> back;        // the frames it needs, by how far back
};

class DependencyReader {
public:
    /// Nothing for one that is not well formed, or whose templates have not come.
    std::optional<FrameDependency> read(ByteView extension);

private:
    struct Template {
        uint8_t spatial = 0, temporal = 0;
        std::vector<uint16_t> back;
    };
    struct Structure {
        uint32_t offset = 0;    // the first template's number
        uint32_t targets = 0;
        std::vector<Template> templates;
    };
    std::optional<Structure> structure_;
};

}  // namespace bro::net::rtc
