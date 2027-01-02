#pragma once

// What the frame draws, gathered once before any pass runs: the nodes shown
// (visible with every ancestor, attached to the root, in tree order — what
// every node-gathering pass iterates), every shown mesh prepared as a MeshDraw (camera-culled ones included, flagged — the
// shadow and probe passes still draw them), split into the opaque and
// translucent lists (the translucent ones' layers are sorted per pixel,
// SceneLayers) and the unlit overlay (unlit meshes draw after tonemapping,
// so their authored colours come out exactly).

#include "scene/vulkan/draw/scene_mesh_drawer.h"

#include <vector>

namespace bro::scene {
class SceneNode;
}

namespace bro::scene::vk {

struct SceneFrame;
class SceneLanes;

struct SceneDrawLists {
    std::vector<SceneNode*> nodes;         // shown nodes, tree (pre)order
    std::vector<MeshDraw> meshes;          // every prepared mesh, in tree order
    std::vector<uint32_t> opaque;          // indices into meshes (not culled)
    std::vector<uint32_t> translucent;     // indices, tree order (not culled)
    std::vector<uint32_t> fleeting;        // the translucent ones kept out of the temporal gathering (MeshNode::fleeting)
    std::vector<uint32_t> overlay;       // unlit meshes, tree order (not culled)
    std::vector<MeshDraw> volumes;         // volumes (MeshNode::isVolume), tree order: the volume pass draws them
};

/// Fill frame.lists from the graph and count the forward-pass culling stats.
/// Many nodes are readied on `lanes` too, a block each in turn; the lists come
/// out the same, in tree order.
void buildDrawLists(SceneFrame& frame, SceneLanes& lanes);

}  // namespace bro::scene::vk
