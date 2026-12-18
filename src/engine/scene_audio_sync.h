#pragma once

#include <bromath/vec.h>
#include <cstdint>
#include <memory>
#include <vector>

#include "scene/scene_graph.h"

namespace broaudio { class Engine; }

namespace bro::engine {

class WorldAudio;

class SceneAudioSync {
public:
    void install(broaudio::Engine* engine);
    void setWorldAudio(WorldAudio* worldAudio);
    void shutdown();
    void sync(float dtSec);

    void attachAudioEmitter(std::weak_ptr<bro::scene::SceneGraph::LivenessToken> token,
                            bro::scene::SceneNode* node, int handle, bool isVoice);
    void detachAudioEmitter(uint32_t nodeId);
    void bindAudioListenerToCamera(std::weak_ptr<bro::scene::SceneGraph::LivenessToken> token,
                                   bro::scene::SceneGraph* graph, bool enable);
    void setAcousticsScene(std::weak_ptr<bro::scene::SceneGraph::LivenessToken> token);
    void clearAcousticsScene();
    bro::scene::SceneGraph* activeSceneGraph() const;
    bool isPlaybackAttached(int handle) const;

private:
    struct EmitterEntry {
        std::weak_ptr<scene::SceneGraph::LivenessToken> token;
        uint32_t nodeId = 0;
        int handle = -1;       // broaudio playback instance id or voice id
        bool isVoice = false;
        bool hasPrev = false;  // prevPos valid (velocity needs two samples)
        bromath::Vec3 prevPos{};
        float currentOcclusion = 0.0f;
    };

    struct ListenerEntry {
        std::weak_ptr<scene::SceneGraph::LivenessToken> token;
        bool hasPrev = false;
        bromath::Vec3 prevEye{};
    };

    void pushPosition(const EmitterEntry& e, const bromath::Vec3& p);
    void pushVelocity(const EmitterEntry& e, const bromath::Vec3& v);
    void pushOcclusion(const EmitterEntry& e, float occ);
    void removeEmitterForNode(uint32_t nodeId);

    broaudio::Engine* engine_ = nullptr;
    WorldAudio* worldAudio_ = nullptr;
    std::vector<EmitterEntry> emitters_;
    std::vector<ListenerEntry> listeners_;
    std::weak_ptr<scene::SceneGraph::LivenessToken> acousticsScene_;
};

} // namespace bro::engine
