#include "net/rtc/media/dependency_descriptor.h"

#include "net/rtc/media/bits.h"

#include <utility>

namespace bro::net::rtc {

namespace {
constexpr size_t kMostTemplates = 64;
constexpr size_t kMostNeeds = 64;
}  // namespace

std::optional<FrameDependency> DependencyReader::read(ByteView extension) {
    if (extension.size() < 3) return std::nullopt;
    Bits b(extension);
    FrameDependency f;
    f.start = b.flag();
    f.end = b.flag();
    const uint32_t name = b.take(6);
    f.number = static_cast<uint16_t>(b.take(16));

    bool brings = false, active = false, ownTargets = false, ownNeeds = false, ownChains = false;
    if (extension.size() > 3) {
        brings = b.flag();
        active = b.flag();
        ownTargets = b.flag();
        ownNeeds = b.flag();
        ownChains = b.flag();
    }
    std::optional<Structure> brought;
    if (brings) {
        Structure s;
        s.offset = b.take(6);
        s.targets = b.take(5) + 1;
        Template t;
        for (uint32_t next = 0; next != 3;) {
            if (s.templates.size() >= kMostTemplates || b.past()) return std::nullopt;
            s.templates.push_back(t);
            next = b.take(2);
            if (next == 1) {
                ++t.temporal;
            } else if (next == 2) {
                t.temporal = 0;
                ++t.spatial;
            }
        }
        const uint32_t layers = uint32_t{t.spatial} + 1;
        // What each is to the targets of decoding is for who forwards it.
        for (size_t i = 0; i < s.templates.size(); ++i) b.take(static_cast<int>(s.targets * 2));
        for (Template& one : s.templates) {
            while (b.flag()) {
                if (one.back.size() >= kMostNeeds) return std::nullopt;
                one.back.push_back(static_cast<uint16_t>(b.take(4) + 1));
            }
        }
        if (const uint32_t chains = b.oneOf(s.targets + 1); chains != 0) {
            for (uint32_t i = 0; i < s.targets; ++i) b.oneOf(chains);
            for (size_t i = 0; i < s.templates.size(); ++i) b.take(static_cast<int>(chains * 4));
        }
        if (b.flag())
            for (uint32_t i = 0; i < layers; ++i) b.take(32);   // the sizes
        if (b.past()) return std::nullopt;
        brought = std::move(s);
    }
    const std::optional<Structure>& known = brought ? brought : structure_;
    if (!known) return std::nullopt;
    if (active) b.take(static_cast<int>(known->targets));

    const uint32_t index = (name + 64 - known->offset) % 64;
    if (index >= known->templates.size()) return std::nullopt;
    const Template& of = known->templates[index];
    f.temporal = of.temporal;
    f.spatial = of.spatial;
    f.back = of.back;
    if (ownTargets) b.take(static_cast<int>(known->targets * 2));
    if (ownNeeds) {
        f.back.clear();
        for (uint32_t size = b.take(2); size != 0; size = b.take(2)) {
            if (f.back.size() >= kMostNeeds || b.past()) return std::nullopt;
            f.back.push_back(static_cast<uint16_t>(b.take(static_cast<int>(size * 4)) + 1));
        }
    }
    (void)ownChains;   // they are the last there is, and not needed here
    if (b.past()) return std::nullopt;
    f.structure = brings;
    if (brought) structure_ = std::move(brought);
    return f;
}

}  // namespace bro::net::rtc
