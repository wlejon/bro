#pragma once

#include <cstdint>
#include <memory>

#include "scene/scene_graph.h"

namespace broaudio { class Engine; }

namespace bro::engine {

class WorldAudio;

class SceneAudioSync {
public:
    static void install(broaudio::Engine* engine);
    static void setWorldAudio(WorldAudio* worldAudio);
    static void shutdown();
    static void sync(float dtSec);

    static void attachAudioEmitter(std::weak_ptr<bro::scene::SceneGraph::LivenessToken> token,
                                   bro::scene::SceneNode* node, int handle, bool isVoice);
    static void detachAudioEmitter(uint32_t nodeId);
    static void bindAudioListenerToCamera(std::weak_ptr<bro::scene::SceneGraph::LivenessToken> token,
                                         bro::scene::SceneGraph* graph, bool enable);
    static void setAcousticsScene(std::weak_ptr<bro::scene::SceneGraph::LivenessToken> token);
    static void clearAcousticsScene();
    static bro::scene::SceneGraph* activeSceneGraph();
    static bool isPlaybackAttached(int handle);
};

} // namespace bro::engine
