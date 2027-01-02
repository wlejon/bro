#pragma once

// What a pipeline must agree with about the attachments it draws into:
// formats, count and sample count. A pass that can draw into more than one
// target (the HDR scope at 1x or MSAA, its colour or the opaque surfaces'
// G-buffer; a probe face at 1x) keeps one pipeline per TargetFormat in a
// PipelineVariants map instead of rebuilding when the target changes.

#include "scene/vulkan/frame/scene_shader_sets.h"
#include "scene/vulkan/frame/scene_vk_device.h"

#include <vulkan/vulkan.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <unordered_map>
#include <vector>

namespace bro::scene::vk {

/// Graphics pipelines built off the frame thread. While a Capture is
/// current on a thread, the first SceneVkPipelineBuilder::build there hands
/// its create-info to a thread of its own and returns null; `future` is the
/// pipeline. (scene_vk_pipeline.cpp)
namespace pipeline_async {
/// Whether a frame skips what is not yet built (true) or waits for it
/// (false). The engine turns it on for a window (no frame waits, so the
/// window never stops answering) and for headless, which runs a window's
/// frames; what reads pixels back draws what its frame skipped (Hold).
/// perf.asyncShaders sets it from script (a test settling one scene each
/// way in one process).
void setAsync(bool on);
/// setAsync's policy, unless a Hold is open on this thread.
bool async();
/// The calling thread has a Hold: it waits for its pipelines.
bool held();
/// Nothing the scene draws is seen: the window is covered (the engine's
/// splash). Every pipeline a PipelineVariants builds is then built off the
/// frame thread, the ones a frame otherwise waits for (the deferred light's)
/// too, as long as async() holds: a frame under the cover that draws them
/// unlit is not seen, and the cover stays until they are in.
void setCovered(bool on);
bool covered();
/// A render whose pixels are read back (SceneGraph::renderForRead, a
/// script's captureFrame) or kept for good (a reflection probe's capture)
/// holds everything it draws, in a window as in headless: while one is open
/// on a thread, async() is false there, and a pipeline an earlier frame left
/// building is waited for, not skipped.
struct Hold {
    Hold();
    ~Hold();
    Hold(const Hold&) = delete;
    Hold& operator=(const Hold&) = delete;
};
struct Capture {
    std::shared_future<VkPipeline> future;
    bool used = false;
};
Capture*& current();
/// Pipelines being built off the frame thread now (pendingWork).
int inFlight();
/// Shader stages (a scene stage, a node's hook) compiling off the frame
/// thread now: queued for it with stageQueued, out of it with stageDone.
int stagesInFlight();
void stageQueued();
void stageDone();
/// Something was not drawn or baked this frame because its pipeline is not
/// in yet (PipelineVariants::get, AsyncComputePipeline::get say it): the
/// settle state counts the frame's
/// (SceneRenderer::pendingWork), and what cached such a frame's drawing
/// draws it again once nothing is skipped (the shadow pages it redrew).
void noteSkip();
/// The skips since the last call (the bridge: once a render, at its start
/// and its end).
int takeSkips();
/// The skips so far this render, not taken (a pass's own: the count after
/// it less the count before).
int skips();
/// First-use shader work of the process so far, on any thread: graphics and
/// compute pipelines created (and the ms vkCreate*Pipelines took), and
/// brokernel stages compiled for the scene's draws (mesh, shadow, volume;
/// the ms each compile took, on-disk cache hits included). perf.shaderWork.
struct Work {
    int pipelines = 0;
    double pipelineMs = 0.0;
    int stages = 0;
    double stageMs = 0.0;
};
Work work();
void notePipelineBuilt(double ms);
void noteStageCompiled(double ms);
}  // namespace pipeline_async

struct TargetFormat {
    static constexpr uint32_t kMaxColor = 7;

    VkFormat color[kMaxColor] = {};   // VK_FORMAT_UNDEFINED
    uint32_t colorCount = 0;
    VkFormat depth = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;

    static TargetFormat colorOnly(VkFormat c, VkSampleCountFlagBits s = VK_SAMPLE_COUNT_1_BIT) {
        TargetFormat t;
        t.color[0] = c;
        t.colorCount = 1;
        t.samples = s;
        return t;
    }

    /// A compact identity: core VkFormat values fit in 12 bits.
    uint64_t key() const {
        return (static_cast<uint64_t>(color[0]) & 0xFFF) |
               ((static_cast<uint64_t>(color[1]) & 0xFFF) << 12) |
               ((static_cast<uint64_t>(depth) & 0xFFF) << 24) |
               (static_cast<uint64_t>(samples) << 36) |
               (static_cast<uint64_t>(colorCount) << 44);
    }
    /// The third to seventh colour formats (key() holds the rest).
    uint64_t keyMore() const {
        return (static_cast<uint64_t>(color[2]) & 0xFFF) | ((static_cast<uint64_t>(color[3]) & 0xFFF) << 12) |
               ((static_cast<uint64_t>(color[4]) & 0xFFF) << 24) | ((static_cast<uint64_t>(color[5]) & 0xFFF) << 36) |
               ((static_cast<uint64_t>(color[6]) & 0xFFF) << 48);
    }
    bool operator==(const TargetFormat& o) const { return key() == o.key() && keyMore() == o.keyMore(); }
    bool operator!=(const TargetFormat& o) const { return !(*this == o); }
};

/// Pipelines of one pass keyed by (variant, TargetFormat), built on first use
/// and destroyed with the pass. `variant` is the pass's own small index
/// (blend mode, vertex layout, ...), below 2^16.
///
/// With `async`, a pipeline not yet built is built off the frame thread
/// (pipeline_async): null until it is in, so its draw is skipped, never
/// waited for.
class PipelineVariants {
public:
    ///
    /// `fallback` (a variant, or -1): while the pipeline builds, that
    /// variant's if it is in, a sibling drawing the same surface (no skip).
    VkPipeline get(uint32_t variant, const TargetFormat& target,
                   const std::function<VkPipeline()>& build, bool async = false, int64_t fallback = -1) {
        const Key key{target.key() | (static_cast<uint64_t>(variant) << 48), target.keyMore()};
        auto it = pipelines_.find(key);
        if (it != pipelines_.end()) return it->second;
        const auto building = [&]() -> VkPipeline {
            if (fallback >= 0)
                if (VkPipeline p = ready(static_cast<uint32_t>(fallback), target)) return p;
            pipeline_async::noteSkip();
            return VK_NULL_HANDLE;
        };
        if (auto pit = pending_.find(key); pit != pending_.end()) {
            if (pit->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                if (pipeline_async::async()) return building();
                pit->second.wait();  // a held render: it draws everything
            }
            VkPipeline p = pit->second.get();
            pending_.erase(pit);
            if (p != VK_NULL_HANDLE) pipelines_.emplace(key, p);
            return p;
        }
        pipeline_async::Capture capture;
        pipeline_async::Capture*& cur = pipeline_async::current();
        pipeline_async::Capture* prev = cur;
        if (async || pipeline_async::covered()) cur = &capture;
        VkPipeline p = build();
        cur = prev;
        if (capture.used) {
            pending_.emplace(key, capture.future);
            return building();
        }
        if (p != VK_NULL_HANDLE) pipelines_.emplace(key, p);
        return p;
    }

    /// The pipeline of (variant, target) if it is built (taken in if its
    /// build just finished), else null: never starts or waits for a build.
    /// A pass whose pipeline is not in yet draws with a sibling that is.
    VkPipeline ready(uint32_t variant, const TargetFormat& target) {
        const Key key{target.key() | (static_cast<uint64_t>(variant) << 48), target.keyMore()};
        if (auto it = pipelines_.find(key); it != pipelines_.end()) return it->second;
        auto pit = pending_.find(key);
        if (pit == pending_.end() || pit->second.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return VK_NULL_HANDLE;
        VkPipeline p = pit->second.get();
        pending_.erase(pit);
        if (p != VK_NULL_HANDLE) pipelines_.emplace(key, p);
        return p;
    }

    /// Destroy every pipeline once the GPU is done with frames using them
    /// (those still being built once they are).
    void destroy(SceneVkDevice& device) {
        for (auto& [k, f] : pending_)
            if (VkPipeline p = f.get()) pipelines_.emplace(k, p);
        pending_.clear();
        if (pipelines_.empty()) return;
        VkDevice dev = device.device();
        device.defer([dev, ps = std::move(pipelines_)] {
            for (auto& [k, p] : ps) destroyScenePipeline(dev, p, nullptr);
        });
        pipelines_.clear();
    }

private:
    struct Key {
        uint64_t lo;
        uint64_t more;
        bool operator==(const Key& o) const { return lo == o.lo && more == o.more; }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const {
            return std::hash<uint64_t>()(k.lo ^ (k.more * 0x9E3779B97F4A7C15ull));
        }
    };
    std::unordered_map<Key, VkPipeline, KeyHash> pipelines_;
    std::unordered_map<Key, std::shared_future<VkPipeline>, KeyHash> pending_;
};

}  // namespace bro::scene::vk
