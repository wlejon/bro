#include "scene/vulkan/frame/scene_lanes.h"

#include "util/log.h"

#include <system_error>

namespace bro::scene::vk {

SceneLanes::~SceneLanes() {
    for (auto& hand : hands_) {
        if (!hand) continue;
        {
            std::lock_guard<std::mutex> lock(hand->mutex);
            hand->quit = true;
        }
        hand->wake.notify_one();
        if (hand->thread.joinable()) hand->thread.join();
    }
}

bool SceneLanes::start(uint32_t lane, std::function<void()> work) {
    auto& hand = hands_[lane - 1];
    if (!hand) {
        auto made = std::make_unique<Hand>();
        Hand* h = made.get();
        try {
            h->thread = std::thread([h, lane] {
                render::VulkanFrames::setLane(lane);
                std::unique_lock<std::mutex> lock(h->mutex);
                for (;;) {
                    h->wake.wait(lock, [h] { return h->busy || h->quit; });
                    if (!h->busy) return;
                    auto todo = std::move(h->work);
                    h->work = nullptr;
                    lock.unlock();
                    todo();
                    todo = nullptr;
                    lock.lock();
                    h->busy = false;
                    h->done.notify_one();
                }
            });
        } catch (const std::system_error& e) {
            LOG_WARN("SceneLanes: no thread for lane %u (%s); the frame records it itself", lane, e.what());
            return false;
        }
        hand = std::move(made);
    }
    {
        std::lock_guard<std::mutex> lock(hand->mutex);
        hand->work = std::move(work);
        hand->busy = true;
    }
    hand->wake.notify_one();
    return true;
}

void SceneLanes::wait(uint32_t lane) {
    Hand* hand = hands_[lane - 1].get();
    if (!hand) return;
    std::unique_lock<std::mutex> lock(hand->mutex);
    hand->done.wait(lock, [hand] { return !hand->busy; });
}

}  // namespace bro::scene::vk
