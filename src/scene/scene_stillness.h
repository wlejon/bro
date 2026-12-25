#pragma once

// Whether a scene's picture is still changing. A scene is drawn every frame,
// but one nobody touches draws the same picture once its gathered light has
// settled, and a window showing only that need not present it again (the
// engine's holdUnchangedFrame).
//
// A render is taken to show something new when what it was drawn from differs
// from the last one's (the script reached the scene, a node moved, the view,
// the size, the viewer's quality), when something in it moves by itself (a
// playing clip, a particle, wind), or when it holds something whose changes
// cannot be seen from here (a custom shader, a buffer kernels write, another
// scene's picture). After the last such render the picture is still settling
// for kSettleRenders more: the temporal gather, the bounce light and the ray
// traced light all gather over renders.

#include <cstdint>

namespace bro::scene {

class SceneStillness {
public:
    static constexpr int kSettleRenders = 256;

    /// A render was drawn from inputs hashed to `inputs`; `moves`: it may
    /// differ from the last whatever they hash to.
    void note(uint64_t inputs, bool moves) {
        if (moves || inputs != inputs_) still_ = 0;
        else if (still_ < kSettleRenders) ++still_;
        inputs_ = inputs;
        if (still_ < kSettleRenders) ++generation_;
    }

    /// Stays the same from one render to the next only while the picture does.
    uint64_t generation() const { return generation_; }

private:
    uint64_t inputs_ = 0;
    uint64_t generation_ = 0;
    int still_ = 0;
};

}  // namespace bro::scene
