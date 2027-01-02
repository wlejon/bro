#pragma once
// Look-only work beside the frame's thread. A node may be readied for drawing
// on a lane (buildDrawLists) because all it then does is read what the frame
// has already and write what is its own: whatever would make, upload, free or
// remember something shared asks refuse() first, and where it is refused the
// node is left for the frame's own thread, which does it all over.

namespace bro::scene::vk::aside {

struct State {
    bool on = false;       // this thread only looks
    bool refused = false;  // and something was not there to be looked at
};
inline State& state() {
    thread_local State s;
    return s;
}

/// True on a thread that only looks: the caller gives up (its answer is
/// thrown away), having changed nothing shared.
inline bool refuse() {
    State& s = state();
    if (s.on) s.refused = true;
    return s.on;
}

/// This thread only looks, until the scope ends.
class Looking {
public:
    Looking() { state() = {true, false}; }
    ~Looking() { state() = {}; }
    Looking(const Looking&) = delete;
    Looking& operator=(const Looking&) = delete;

    /// Whether anything was refused since this was last asked.
    static bool refused() {
        const bool was = state().refused;
        state().refused = false;
        return was;
    }
};

}  // namespace bro::scene::vk::aside
