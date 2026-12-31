// native_scene_option_names.cpp — the options each SceneGraph create* takes.
//
// The factories read their options through helpers they share, so the names are
// here together. An option a node reads and this file leaves out throws the
// first time a caller gives it.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/scene_option_names.h"
#include "embed/embed_options.h"

#include <algorithm>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace bro::bronze_host {
namespace {

using Names = std::vector<std::string_view>;

Names join(std::initializer_list<Names> lists) {
    Names out;
    for (const Names& l : lists) out.insert(out.end(), l.begin(), l.end());
    return out;
}

// Every node: where it is, and whether it shows.
const Names kNode = {"name", "position", "x", "y", "z", "origin", "rotation", "rx", "ry", "rz",
                     "rotationX", "rotationY", "rotationZ", "scale", "visible", "worldAnchor"};

const Names kShader = {"module", "file", "modules", "knobs", "uniforms"};

// What a mesh and an instanced mesh draw with.
const Names kSurface = {
    "color", "fill", "metallic", "roughness", "emissive", "emissiveColor", "alphaCutoff", "alphaToCoverage",
    "unlit", "vertexColorTint", "doubleSided", "castsShadow", "receivesShadow", "shadowOnly", "shadowRange",
    "probed", "fleeting", "restless", "texture", "normalTexture", "metallicRoughnessTexture", "occlusionTexture",
    "emissiveTexture", "cullMargin", "nearClipDist", "fadeInDist", "fadeOutDist", "billboard"};

const Names kMeshSurface = {"material", "flesh", "brushed", "subsurface", "twoSided", "frontCull", "cullMode",
                            "drawMode", "lineWidth", "wind", "depthBias", "rays"};

// The mesh itself: a Mesh, raw streams, or a primitive and its measures.
const Names kMeshData = {
    "mesh", "data", "geometry", "positions", "indices", "normals", "colors", "uvs", "tangents", "vegetation",
    "radius", "segments", "rings", "width", "height", "depth", "halfHeight", "halfW", "halfH", "halfD", "subdivX", "subdivZ",
    "majorRadius", "minorRadius", "majorSegments", "minorSegments"};

const Names kSkinnedMesh =
    join({kMeshData, {"skin", "skeleton", "lods", "coat"}, kSurface, kMeshSurface, kShader, kNode});

// A creature's rig (native_creature_def.cpp) and where it is set down.
const Names kRig = {
    "bones", "root", "legs", "gaits", "poses", "look", "springs", "twitches", "ground", "at", "yaw", "step", "accel",
    "pitchFollow", "rollFollow", "bodyEase", "sink", "dip", "pitchGyration", "foreLoad", "headSteady", "headNod",
    "farDistance", "farEvery"};

const Names kProbeAndVolumeShape = {"size", "priority"};

struct Factory {
    std::string_view fn;
    Names names;
};

const std::vector<Factory>& factories() {
    static const std::vector<Factory> table = {
        {"createNode", kNode},
        {"createMesh", join({kMeshData, kSurface, kMeshSurface, kShader, {"volume"}, kNode})},
        {"createSkinnedMesh", kSkinnedMesh},
        {"createCreature", join({kSkinnedMesh, kRig})},
        {"createInstancedMesh",
         join({{"mesh", "capacity", "instances", "instancesFromTransforms", "vegetation", "scatter", "tube", "lods", "atlas",
                "atlasCols", "atlasRows", "staticBatch", "followInstances", "thinPixels", "subsurface", "twoSided"},
               kSurface, kShader, kNode})},
        {"createVolume", join({kShader, {"name"}})},
        {"createShape",
         join({{"shape", "width", "height", "radius", "cornerRadius", "radiusX", "radiusY", "points", "fill",
                "fillColor", "color", "stroke", "strokeColor", "strokeWidth", "anchorX", "anchorY", "billboard"},
               kNode})},
        {"createSprite",
         join({{"src", "sheet", "animations", "play", "frameIndex", "width", "height", "opacity", "anchorX",
                "anchorY", "billboard"},
               kNode})},
        {"createParticles",
         {"name", "position", "x", "y", "visible", "maxParticles", "texture", "blend", "rate", "burst", "lifetime",
          "velocity", "gravity", "size", "color", "rotation", "drag", "autoplay"}},
        {"createParticles3D",
         join({{"seed", "maxParticles", "rate", "burst", "lifetime", "duration", "loop", "size", "color", "texture",
                "blend", "space", "velocity", "gravity", "drag", "shape", "softness", "autoplay", "onFinished"},
               kNode})},
        {"createGaussianSplat", join({{"path", "cloud", "buffer", "count", "bounds", "opaque"}, kNode})},
        {"createHtmlNode",
         join({{"html", "width", "height", "screen", "anchorX", "anchorY", "offset", "opacity", "pxPerUnit",
                "billboard"},
               kNode})},
        {"createLight",
         join({{"type", "color", "fill", "intensity", "range", "radius", "innerAngle", "innerCone", "outerAngle",
                "outerCone", "direction", "castsShadow", "castShadow", "shadowBias", "shadowNormalBias",
                "shadowDistance"},
               kNode})},
        {"createDecal",
         join({{"texture", "emissionTexture", "emissionStrength", "modulate", "upperFade", "lowerFade",
                "normalFade", "renderPriority", "size"},
               kNode})},
        {"createReflectionProbe",
         join({{"resolution", "boxProjection", "updateMode", "intensity", "interior"}, kProbeAndVolumeShape, kNode})},
        {"createInteriorVolume",
         join({{"skyVisibility", "sunVisibility", "ambientColor", "ambientIntensity", "blendDistance", "windowDepth",
                "windowShare", "affectExposure", "shape", "localUp"},
               kProbeAndVolumeShape, kNode})},
        {"createCamera",
         join({{"fov", "near", "far", "aspect", "size", "orthoHeight", "mode", "projection", "eye", "quaternion",
                "target", "lookAt", "up", "active"},
               kNode})},
    };
    return table;
}

}  // namespace

bool isSurfaceOptionName(std::string_view name) {
    for (const Names* names : {&kSurface, &kMeshSurface})
        if (std::find(names->begin(), names->end(), name) != names->end()) return true;
    return false;
}

void requireSceneOptions(Value opts, std::string_view fn) {
    for (const Factory& f : factories()) {
        if (f.fn == fn) return ev::requireKnownKeys(opts, fn, f.names);
    }
    ev::throwError(std::string(fn) + ": its options are not listed in native_scene_option_names.cpp");
}

}  // namespace bro::bronze_host
