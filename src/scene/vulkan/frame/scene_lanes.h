#pragma once

// The threads that record parts of a frame beside the frame's own (the frame
// graph's passes apart, ScenePass::apart). Lane 0 is the frame's thread; each
// other lane has one of these, started on first use, that runs what it is
// given and has arenas of its own in the frame ring (VulkanFrames' lanes).

#include "render/vulkan_frames.h"

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace bro::scene::vk {

class SceneLanes {
public:
    /// Lanes beside the frame's own.
    static constexpr uint32_t kHands = render::VulkanFrames::kLanes - 1;

    SceneLanes() = default;
    ~SceneLanes();
    SceneLanes(const SceneLanes&) = delete;
    SceneLanes& operator=(const SceneLanes&) = delete;

    /// Run `work` on lane `lane` (1 ... kHands), which is idle. False when its
    /// thread could not be started: nothing runs.
    bool start(uint32_t lane, std::function<void()> work);
    /// Until what `lane` was given last is done.
    void wait(uint32_t lane);

private:
    struct Hand {
        std::mutex mutex;
        std::condition_variable wake, done;
        std::function<void()> work;
        bool busy = false, quit = false;
        std::thread thread;
    };
    std::unique_ptr<Hand> hands_[kHands];
};

}  // namespace bro::scene::vk
