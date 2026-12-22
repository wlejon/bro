#include "scene/vulkan/frame/scene_frame_graph_verify.h"

#include <unordered_map>

namespace bro::scene::vk {

namespace {

VkImageLayout layoutForAccess(ImageAccess access) noexcept {
    switch (access) {
    case ImageAccess::Sampled: return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    case ImageAccess::ColorTarget: return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    case ImageAccess::DepthTarget: return VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    case ImageAccess::TransferSrc: return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    case ImageAccess::TransferDst: return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    case ImageAccess::Storage: return VK_IMAGE_LAYOUT_GENERAL;
    }
    return VK_IMAGE_LAYOUT_GENERAL;
}

bool isWriteAccess(ImageAccess access) noexcept {
    switch (access) {
    case ImageAccess::ColorTarget:
    case ImageAccess::DepthTarget:
    case ImageAccess::TransferDst:
    case ImageAccess::Storage:
        return true;
    case ImageAccess::Sampled:
    case ImageAccess::TransferSrc:
        return false;
    }
    return false;
}

bool isReadOnlyAccess(ImageAccess access) noexcept {
    return access == ImageAccess::Sampled || access == ImageAccess::TransferSrc;
}

struct TrackedImage {
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    bool initialized = false;
    bool hasPendingWrite = false;
    ImageAccess lastWrite = ImageAccess::Sampled;
    std::string lastWriterPass;
};

}  // namespace

FrameGraphVerifyResult verifySceneFrameGraphPlan(
    const std::vector<FrameGraphPassPlan>& passes,
    const FrameGraphVerifyConfig& cfg) {

    FrameGraphVerifyResult res;
    std::unordered_map<const SceneVkImage*, TrackedImage> state;

    auto ensureImage = [&](const SceneVkImage* img) -> TrackedImage& {
        auto [it, inserted] = state.emplace(img, TrackedImage{});
        if (inserted && img) {
            it->second.layout = img->currentLayout;
            it->second.initialized = (img->currentLayout != VK_IMAGE_LAYOUT_UNDEFINED) ||
                                     (cfg.externallyInitialized.count(img) > 0);
        }
        return it->second;
    };

    auto recordHazard = [&](FrameGraphHazardKind kind, size_t passIdx, const std::string& passName,
                            const SceneVkImage* img, std::string detail) {
        res.ok = false;
        res.hazards.push_back({kind, passIdx, passName, img, std::move(detail)});
    };

    bool scopeOpen = false;
    HdrScope openHdrScope{};
    bool computeJoined = false;
    std::unordered_set<const SceneVkImage*> scopeWritableAttachments;
    std::unordered_map<const SceneVkImage*, VkImageLayout> scopeAttachedLayouts;

    auto hdrDrawn = [&]() -> const SceneVkImage* { return cfg.msaa && cfg.hdrMsaa ? cfg.hdrMsaa : cfg.hdr; };
    auto depthDrawn = [&]() -> const SceneVkImage* { return cfg.msaa && cfg.depthMsaa ? cfg.depthMsaa : cfg.depth; };
    auto gbufferDrawn = [&](size_t i) -> const SceneVkImage* {
        if (cfg.msaa && i < cfg.gbufferMsaa.size() && cfg.gbufferMsaa[i]) return cfg.gbufferMsaa[i];
        return i < cfg.gbuffer.size() ? cfg.gbuffer[i] : nullptr;
    };

    auto prepareImage = [&](size_t passIdx, const std::string& passName,
                            const SceneVkImage* img, VkImageLayout target) {
        if (!img) return;
        TrackedImage& st = ensureImage(img);
        if (st.layout != target) {
            if (scopeOpen) {
                recordHazard(FrameGraphHazardKind::BarrierInsideRenderPass, passIdx, passName, img,
                             "layout transition barrier emitted while HdrScope dynamic rendering is open");
            }
            st.layout = target;
            st.hasPendingWrite = false;
            ++res.layoutTransitions;
        } else if (st.hasPendingWrite) {
            if (scopeOpen) {
                recordHazard(FrameGraphHazardKind::BarrierInsideRenderPass, passIdx, passName, img,
                             "same-layout write barrier emitted while HdrScope dynamic rendering is open");
            }
            if (cfg.emitSameLayoutBarriers) {
                st.hasPendingWrite = false;
                ++res.sameLayoutBarriers;
            } else {
                recordHazard(FrameGraphHazardKind::MissingSameLayoutBarrier, passIdx, passName, img,
                             "missing pipeline barrier on same-layout reuse after write by pass '" +
                                 st.lastWriterPass + "'");
            }
        }
    };

    auto closeScope = [&]() {
        if (!scopeOpen) return;
        for (auto& [img, st] : state) {
            if (st.hasPendingWrite &&
                (st.lastWrite == ImageAccess::ColorTarget || st.lastWrite == ImageAccess::DepthTarget)) {
                st.hasPendingWrite = false;
            }
        }
        scopeWritableAttachments.clear();
        scopeAttachedLayouts.clear();
        scopeOpen = false;
        ++res.scopeCloses;
    };

    auto openScope = [&](size_t passIdx, const HdrScope& scope, const std::string& passName) {
        constexpr VkImageLayout kColor = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        constexpr VkImageLayout kDepth = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        const VkImageLayout depthLayout = scope.readOnlyDepth ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL : kDepth;

        scopeWritableAttachments.clear();
        scopeAttachedLayouts.clear();
        if (const SceneVkImage* dd = depthDrawn()) {
            prepareImage(passIdx, passName, dd, depthLayout);
            scopeAttachedLayouts[dd] = depthLayout;
            TrackedImage& st = ensureImage(dd);
            if (!scope.readOnlyDepth) {
                st.initialized = true;
                st.hasPendingWrite = true;
                st.lastWrite = ImageAccess::DepthTarget;
                st.lastWriterPass = passName;
                scopeWritableAttachments.insert(dd);
            }
        }
        if (cfg.msaa && !scope.readOnlyDepth && cfg.depth) {
            prepareImage(passIdx, passName, cfg.depth, kDepth);
            scopeAttachedLayouts[cfg.depth] = kDepth;
            TrackedImage& st = ensureImage(cfg.depth);
            st.initialized = true;
            st.hasPendingWrite = true;
            st.lastWrite = ImageAccess::DepthTarget;
            st.lastWriterPass = passName;
            scopeWritableAttachments.insert(cfg.depth);
        }
        if (scope.gbuffer) {
            for (size_t i = 0; i < cfg.gbuffer.size(); ++i) {
                if (const SceneVkImage* gd = gbufferDrawn(i)) {
                    prepareImage(passIdx, passName, gd, kColor);
                    scopeAttachedLayouts[gd] = kColor;
                    TrackedImage& st = ensureImage(gd);
                    st.initialized = true;
                    st.hasPendingWrite = true;
                    st.lastWrite = ImageAccess::ColorTarget;
                    st.lastWriterPass = passName;
                    scopeWritableAttachments.insert(gd);
                }
                if (cfg.msaa && cfg.gbuffer[i]) {
                    prepareImage(passIdx, passName, cfg.gbuffer[i], kColor);
                    scopeAttachedLayouts[cfg.gbuffer[i]] = kColor;
                    TrackedImage& st = ensureImage(cfg.gbuffer[i]);
                    st.initialized = true;
                    st.hasPendingWrite = true;
                    st.lastWrite = ImageAccess::ColorTarget;
                    st.lastWriterPass = passName;
                    scopeWritableAttachments.insert(cfg.gbuffer[i]);
                }
            }
        } else {
            if (const SceneVkImage* hd = hdrDrawn()) {
                prepareImage(passIdx, passName, hd, kColor);
                scopeAttachedLayouts[hd] = kColor;
                TrackedImage& st = ensureImage(hd);
                st.initialized = true;
                st.hasPendingWrite = true;
                st.lastWrite = ImageAccess::ColorTarget;
                st.lastWriterPass = passName;
                scopeWritableAttachments.insert(hd);
            }
            if (cfg.msaa && cfg.hdr) {
                prepareImage(passIdx, passName, cfg.hdr, kColor);
                scopeAttachedLayouts[cfg.hdr] = kColor;
                TrackedImage& st = ensureImage(cfg.hdr);
                st.initialized = true;
                st.hasPendingWrite = true;
                st.lastWrite = ImageAccess::ColorTarget;
                st.lastWriterPass = passName;
                scopeWritableAttachments.insert(cfg.hdr);
            }
        }
        scopeOpen = true;
        openHdrScope = scope;
        ++res.scopeOpens;
    };

    for (size_t pi = 0; pi < passes.size(); ++pi) {
        const FrameGraphPassPlan& pass = passes[pi];
        const PassIO& io = pass.io;

        // 1. Check intra-pass conflicting declarations on the same image.
        std::unordered_map<const SceneVkImage*, ImageAccess> seenInPass;
        for (const auto& use : io.uses()) {
            auto [it, inserted] = seenInPass.emplace(use.image, use.access);
            if (!inserted && it->second != use.access) {
                recordHazard(FrameGraphHazardKind::IntraPassConflict, pi, pass.name, use.image,
                             "image declared twice in the same pass with conflicting accesses");
            }
        }

        // 2. Check async-compute join requirement.
        const bool join = io.readsComputeResults() && cfg.asyncComputeActive && !computeJoined;
        if (pass.consumesComputeOutput && cfg.asyncComputeActive && !computeJoined && !io.readsComputeResults()) {
            recordHazard(FrameGraphHazardKind::AsyncComputeHazard, pi, pass.name, nullptr,
                         "pass consumes async-compute output without declaring io.readsCompute() or prior join");
        }

        // 3. Mirror SceneFrameGraph::run() scope close condition (closes on layout moves
        //    OR same-layout pending-write barriers so barriers never occur inside rendering).
        bool needsScopeClose = false;
        for (const auto& use : io.uses()) {
            const TrackedImage& st = ensureImage(use.image);
            if (st.layout != layoutForAccess(use.access) || st.hasPendingWrite) {
                needsScopeClose = true;
                break;
            }
        }
        if (scopeOpen && (join || needsScopeClose || !io.drawsHdr() || !(io.scope() == openHdrScope))) {
            closeScope();
        }
        if (join) computeJoined = true;

        // 4. Process each PassIO::Use: check uninitialized reads, layout transitions,
        //    and same-layout RAW/WAW barriers.
        for (const auto& use : io.uses()) {
            const TrackedImage& st = ensureImage(use.image);
            if (isReadOnlyAccess(use.access) && !st.initialized) {
                recordHazard(FrameGraphHazardKind::UninitializedRead, pi, pass.name, use.image,
                             "read-only image access while image is still UNDEFINED / uninitialized");
            }
            prepareImage(pi, pass.name, use.image, layoutForAccess(use.access));
        }

        // 5. Open or continue HdrScope and verify no feedback loop or layout conflict
        //    between PassIO uses and any HdrScope attachment (including read-only depth).
        if (io.drawsHdr()) {
            if (!scopeOpen) openScope(pi, io.scope(), pass.name);
            for (const auto& use : io.uses()) {
                if (scopeWritableAttachments.count(use.image) > 0) {
                    recordHazard(FrameGraphHazardKind::HdrScopeFeedback, pi, pass.name, use.image,
                                 "pass accesses an image via PassIO while it is attached as a writable HdrScope target");
                } else if (auto it = scopeAttachedLayouts.find(use.image);
                           it != scopeAttachedLayouts.end() && it->second != layoutForAccess(use.access)) {
                    recordHazard(FrameGraphHazardKind::LayoutMismatch, pi, pass.name, use.image,
                                 "PassIO requests a layout that conflicts with the active HdrScope attachment layout");
                }
            }
            if (io.scope().readOnlyDepth) {
                if (const SceneVkImage* dd = depthDrawn()) {
                    const TrackedImage& st = ensureImage(dd);
                    if (!st.initialized) {
                        recordHazard(FrameGraphHazardKind::UninitializedRead, pi, pass.name, dd,
                                     "read-only depth scope reads uninitialized depth attachment");
                    }
                }
            }
        }

        // 6. Record post-pass write state for each declared PassIO use.
        for (const auto& use : io.uses()) {
            TrackedImage& st = ensureImage(use.image);
            if (isWriteAccess(use.access)) {
                st.initialized = true;
                st.hasPendingWrite = true;
                st.lastWrite = use.access;
                st.lastWriterPass = pass.name;
            }
        }
        ++res.passesVerified;
    }

    if (scopeOpen) closeScope();
    return res;
}

}  // namespace bro::scene::vk
