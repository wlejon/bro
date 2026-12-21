#pragma once

// bro.creature (docs/creature-api.js): `scene.createCreature`, the Creature
// handle over a SkinnedMeshNode's CreatureRig, `Ground`, and `flesh()`.

#include "bronze_host/native_scene_internal.h"
#include "scene/creature/creature_def.h"
#include "scene/creature/creature_ground.h"

#include <memory>
#include <string>

namespace bro::bronze_host {

inline constexpr uint32_t kHostCreatureTag = 0x43524541u;  // 'CREA'
inline constexpr uint32_t kHostGroundTag = 0x47524e44u;    // 'GRND'

struct HostGroundCell {
    uint32_t tag = kHostGroundTag;
    std::shared_ptr<scene::creature::HeightPatches> patches = std::make_shared<scene::creature::HeightPatches>();
};

struct HostCreatureCell {
    uint32_t tag = kHostCreatureTag;
    std::weak_ptr<scene::SceneGraph::LivenessToken> token;
    uint32_t nodeId = 0;
    ev::Persistent groundValue;   // keeps the Ground it walks on alive

    scene::SceneGraph* graph() const {
        auto t = token.lock();
        return t ? t->graph : nullptr;
    }
    scene::SkinnedMeshNode* node() const;
    scene::creature::CreatureRig* rig() const;
};

inline ev::HostClass g_creatureClass;
inline ev::HostClass g_groundClass;

/// Read a CreatureDef from createCreature's options; false with *err.
bool readCreatureDef(Value opts, scene::creature::CreatureDef& def, std::string* err);

/// `scene.createCreature(opts)`.
Value createCreatureValue(Value self, std::span<const Value> args);

/// `creature.optimizeGait(opts?)` (native_creature_gait_opt.cpp).
Value creatureOptimizeGait(Value self, std::span<const Value> args);

/// Mount `bro.creature` (Creature, Ground, flesh) on the bro root.
void installCreatureApi(Value broRoot);

/// Mount `bro.creature.flesh` alone, which needs no scene: a Worker's.
void installCreatureFlesh(Value broRoot);

}  // namespace bro::bronze_host

BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::HostCreatureCell, bro::bronze_host::g_creatureClass, "Creature");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::HostGroundCell, bro::bronze_host::g_groundClass, "Ground");
