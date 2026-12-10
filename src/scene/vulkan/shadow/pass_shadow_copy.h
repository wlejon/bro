#pragma once

// The pages the shadow pass redrew, copied from the scratch target into the
// pool (SceneShadowPages; ShadowPlan::copyOut): each into its physical page,
// border and all, ahead of the passes that sample it. Each kind's pages
// are copied in a segment of its world service span: a page's copy is part
// of what it costs. And the other way before that pass: the still depth of
// the pages it draws only what moves into (ShadowPlan::copyIn).

#include "scene/vulkan/frame/scene_pass.h"

namespace bro::scene::vk {

class PassShadowCopyIn final : public ScenePass {
public:
    const char* name() const override { return "shadow:copyIn"; }
    bool setup(SceneGpu&) override { return true; }
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu&) override {}
};

class PassShadowCopy final : public ScenePass {
public:
    const char* name() const override { return "shadow:copy"; }
    bool setup(SceneGpu&) override { return true; }
    bool active(const SceneFrame& frame) const override;
    void declare(const SceneFrame& frame, PassIO& io) const override;
    void record(SceneFrame& frame) override;
    void cleanup(SceneGpu&) override {}
};

}  // namespace bro::scene::vk
