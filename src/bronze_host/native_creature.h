#pragma once

// bro.creature (docs/creature-api.js): `scene.createCreature`, the Creature
// handle over a SkinnedMeshNode's CreatureRig, `Ground`, and `flesh()`.

#include "bronze_host/native_scene_internal.h"
#include "scene/creature/creature_body.h"
#include "scene/creature/creature_def.h"
#include "scene/creature/creature_ground.h"
#include "scene/creature/flesh.h"

#include <vector>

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
    // Its body with weight, when it has one (makeBody), and the bro.dynamics world it is in (looked up each use).
    std::unique_ptr<scene::creature::CreatureBody> body;
    int32_t bodyWorld = -1;

    HostCreatureCell() = default;
    ~HostCreatureCell();   // takes its body out of its world, if both are still there
    HostCreatureCell(const HostCreatureCell&) = delete;
    HostCreatureCell& operator=(const HostCreatureCell&) = delete;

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

/// Read `bro.creature.flesh`'s parts (an array of FleshPart objects); false with *err.
bool readFleshParts(Value arr, std::vector<scene::creature::FleshPart>& parts, std::string* err);

/// `creature.makeBody(world, opts)`, `move(dt)`, `follow()`, `body` (native_creature_body.cpp).
Value creatureMakeBody(Value self, std::span<const Value> args);
Value creatureMove(Value self, std::span<const Value> args);
Value creatureFollow(Value self, std::span<const Value> args);
Value creatureBodyInfo(Value self, std::span<const Value> args);

/// `creature.optimizeGait(opts?)` (native_creature_gait_opt.cpp).
Value creatureOptimizeGait(Value self, std::span<const Value> args);

/// Mount `bro.creature` (Creature, Ground, flesh) on the bro root.
void installCreatureApi(Value broRoot);

/// Mount `bro.creature.flesh` alone, which needs no scene: a Worker's.
void installCreatureFlesh(Value broRoot);

}  // namespace bro::bronze_host

BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::HostCreatureCell, bro::bronze_host::g_creatureClass, "Creature");
BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::HostGroundCell, bro::bronze_host::g_groundClass, "Ground");
