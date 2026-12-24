// World::takeWorldSnapshot / restoreWorldSnapshot: a snapshot restores the world it was taken
// of, and one whose body and joint tables are malformed (as a peer could send) is refused
// whole: restore returns false, the world is left as it was, and nothing is sized by a count
// the bytes claim.

#include "dynamics/world.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using bro::dynamics::BodyDesc;
using bro::dynamics::JointDesc;
using bro::dynamics::JointKind;
using bro::dynamics::World;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

std::uint32_t readU32(const std::vector<std::uint8_t>& b, std::size_t at) {
    return std::uint32_t(b[at]) | std::uint32_t(b[at + 1]) << 8 | std::uint32_t(b[at + 2]) << 16 |
           std::uint32_t(b[at + 3]) << 24;
}

void writeU32(std::vector<std::uint8_t>& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b[at + i] = std::uint8_t(v >> (8 * i));
}

// Where the fields this test tampers with sit in a BWR1 envelope.
struct Layout {
    std::size_t bodyCount = 0;      // u32
    std::size_t firstBodyJoint = 0; // u32: the first joint listed on a body, 0 if none is
    std::size_t freeBodyCount = 0;  // u32
    std::size_t firstJoint = 0;     // the first joint record
};

Layout locate(const std::vector<std::uint8_t>& s) {
    Layout l;
    std::size_t at = 12 + readU32(s, 8);
    l.bodyCount = at;
    const std::uint32_t bodies = readU32(s, at);
    at += 4;
    for (std::uint32_t i = 0; i < bodies; ++i) {
        at += 4 + 2 + 1 + 1 + 4 + 4 + 1 + 4 + 12 + 4 + 4;
        at += 4 + readU32(s, at);  // material
        const std::uint32_t joints = readU32(s, at);
        if (joints > 0 && l.firstBodyJoint == 0) l.firstBodyJoint = at + 4;
        at += 4 + 4 * joints;
    }
    l.freeBodyCount = at;
    at += 4 + 4 * readU32(s, at) + 4;  // free bodies, bodyCount
    l.firstJoint = at + 4;             // past the joint count
    return l;
}

}  // namespace

int main() {
    World w;
    w.setGravity(0, -9.81f, 0);
    BodyDesc ground;
    ground.mass = 0;
    ground.pose.p[1] = -0.5f;
    const float groundHalf[3] = {10, 0.5f, 10};
    w.addBox(ground, groundHalf);

    const float half[3] = {0.4f, 0.4f, 0.4f};
    BodyDesc d;
    d.pose.p[1] = 0.4f;
    const std::uint32_t a = w.addBox(d, half);
    d.pose.p[0] = 0.8f;
    const std::uint32_t b = w.addBox(d, half);
    d.pose.p[0] = -2;
    const std::uint32_t gone = w.addBox(d, half);
    JointDesc j;
    j.kind = JointKind::Hinge;
    j.a = a;
    j.b = b;
    j.anchor[0] = 0.4f;
    j.anchor[1] = 0.4f;
    j.axis[0] = 0;
    j.axis[1] = 0;
    j.axis[2] = 1;
    check(w.addJoint(j) != bro::dynamics::kWorld, "the hinge is made");
    w.removeBody(gone);  // so the free list has an entry
    for (int i = 0; i < 20; ++i) w.step(1.0f / 60, 4);

    std::vector<std::uint8_t> snap;
    check(w.takeWorldSnapshot(snap), "takeWorldSnapshot");
    check(snap.size() > 16 && std::memcmp(snap.data(), "BWR1", 4) == 0, "the snapshot is a BWR1 envelope");
    const float yAtSnap = w.pose(a).p[1];

    for (int i = 0; i < 30; ++i) w.step(1.0f / 60, 4);
    check(w.restoreWorldSnapshot(snap.data(), snap.size()), "the snapshot restores");
    check(w.pose(a).p[1] == yAtSnap, "the restored pose is the snapshot's");

    const Layout l = locate(snap);
    check(l.firstBodyJoint != 0, "a body lists the hinge");
    struct Tamper {
        const char* what;
        std::size_t at;
        std::uint32_t value;
    };
    const Tamper tampers[] = {
        {"a body count far past the bytes", l.bodyCount, 0xffffffffu},
        {"a free-list count far past the bytes", l.freeBodyCount, 0x40000000u},
        {"a free-list entry past the bodies", l.freeBodyCount + 4, 1000},
        {"a free-list entry naming a live body", l.freeBodyCount + 4, a},
        {"a body listing a joint that is not there", l.firstBodyJoint, 77},
        {"a joint whose end is past the bodies", l.firstJoint + 8, 999},
        {"a joint whose end does not list it", l.firstJoint + 8, 0},
        {"a joint kind the engine does not have", l.firstJoint + 4, 0x00c80000u | (readU32(snap, l.firstJoint + 4) & 0xff00ffffu)},
    };
    for (int i = 0; i < 10; ++i) w.step(1.0f / 60, 4);
    const float yBefore = w.pose(a).p[1];
    for (const Tamper& t : tampers) {
        std::vector<std::uint8_t> bad = snap;
        writeU32(bad, t.at, t.value);
        const bool restored = w.restoreWorldSnapshot(bad.data(), bad.size());
        check(!restored, t.what);
        check(w.pose(a).p[1] == yBefore, "a refused snapshot leaves the world as it was");
    }
    check(w.hasBody(a) && w.hasBody(b) && !w.hasBody(gone), "the bodies are still the world's");
    check(w.restoreWorldSnapshot(snap.data(), snap.size()) && w.pose(a).p[1] == yAtSnap,
          "the good snapshot still restores after the refused ones");
    w.step(1.0f / 60, 4);

    // The water in an open hull is of the world's state too.
    {
        World sea;
        World::Water water;
        water.density = 1000;
        sea.setWater(water);
        BodyDesc tub;
        const float in[3] = {0.9f, 0.05f, 0.45f};
        const std::uint32_t t = sea.addBox(tub, in);
        const float p[] = {-1, -0.3f, -0.5f, 1, -0.3f, -0.5f, 1, -0.3f, 0.5f, -1, -0.3f, 0.5f, -1, 0.3f, -0.5f, 1, 0.3f, -0.5f, 1, 0.3f, 0.5f, -1, 0.3f, 0.5f};
        const std::int32_t f[] = {0, 1, 2, 0, 2, 3, 0, 4, 5, 0, 5, 1, 1, 5, 6, 1, 6, 2, 2, 6, 7, 2, 7, 3, 3, 7, 4, 3, 4, 0};
        check(sea.setSkin(t, p, 8, f, 30) && sea.setWaterIn(t, 0.1), "an open skin holds water");
        for (int i = 0; i < 5; ++i) sea.step(1.0f / 60, 4);
        std::vector<std::uint8_t> with, then, again;
        check(sea.takeWorldSnapshot(with), "taken with water in a hull");
        const double held = sea.waterIn(t);
        for (int i = 0; i < 20; ++i) sea.step(1.0f / 60, 4);
        check(sea.takeWorldSnapshot(then), "and 20 steps on");
        sea.setWaterIn(t, 0.7);
        check(sea.restoreWorldSnapshot(with.data(), with.size()) && sea.waterIn(t) == held, "it holds what it held");
        for (int i = 0; i < 20; ++i) sea.step(1.0f / 60, 4);
        check(sea.takeWorldSnapshot(again) && again == then, "and goes on as it did");
    }

    if (failures == 0) std::printf("PASS bro_world_snapshot_test: round trip and %zu malformed tables refused\n",
                                   sizeof(tampers) / sizeof(tampers[0]));
    return failures == 0 ? 0 : 1;
}
