// Optional capability pack: soundml (brosoundml / bro.{stt,tts,diar,rave,music,wake,kws,sense,gesture,listen}).

#include "bronze_host/host_extensions.h"
#include "bronze_host/host_js_modules.h"
#include "audio_inference/audio_inference.h"
#include "engine/engine.h"
#include "util/log.h"

#include <brosoundml/api.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace bro::bronze_host {

namespace {

// What every thread's install shares, once per process (as setPathResolverOnce).
void configureSoundMlLibrary() {
    setPathResolverOnce<&brosoundml::api::setPathResolver, &resolveHostAssetPath>();
    static std::once_flag once;
    std::call_once(once, [] {
        brosoundml::api::setLogHook([](const std::string& line) { LOG_INFO("%s", line.c_str()); });
    });
}

void configureSoundMlHost() {
    configureSoundMlLibrary();
    static std::once_flag hostOnce;
    std::call_once(hostOnce, [] {
        brosoundml::api::setAudioEngineProvider([]() -> broaudio::Engine* {
            engine::Engine* eng = activeExtensionEngine();
            return eng ? eng->audioEngine() : nullptr;
        });
        brosoundml::api::InferenceScheduler sched;
        sched.addPump = [](std::function<void()> pump) -> std::uint32_t {
            engine::Engine* eng = activeExtensionEngine();
            engine::AudioInference* inference = eng ? eng->audioInference() : nullptr;
            return inference ? inference->addPump(std::move(pump)) : 0;
        };
        sched.removePump = [](std::uint32_t id) {
            engine::Engine* eng = activeExtensionEngine();
            if (auto* inference = eng ? eng->existingAudioInference() : nullptr) {
                inference->removeTask(id);
            }
        };
        sched.threaded = [] {
            engine::Engine* eng = activeExtensionEngine();
            engine::AudioInference* inference = eng ? eng->audioInference() : nullptr;
            return inference && inference->threaded();
        };
        brosoundml::api::setInferenceScheduler(std::move(sched));
    });
}

void attachSoundMlEngine(engine::Engine& engine) {
    configureSoundMlHost();
    engine.addFramePump([] { brosoundml::api::tickSoundML(); });
    engine.addShutdownHook([] { brosoundml::api::shutdownSoundML(); });
}

void installSoundMlRealm(engine::Engine*) {
    configureSoundMlHost();
    ensureAudioApi();
    ensureTensorApi();
    brosoundml::api::installSoundML();
}

void installSoundMlWorker() {
    configureSoundMlLibrary();
    brosoundml::api::installSoundMLCompute();
}

void tickSoundMlWorker() { brosoundml::api::tickSoundMLAsync(); }
void shutdownSoundMlWorker() { brosoundml::api::shutdownSoundMLAsync(); }
void shutdownSoundMlReload() { brosoundml::api::shutdownSoundML(); }

const PackExtension* soundMlExtension() {
    static const PackExtension kExt{
        .name = "soundml",
        .onEngineAttach = &attachSoundMlEngine,
        .installRealm = &installSoundMlRealm,
        .installSecondary = nullptr,
        .installWorker = &installSoundMlWorker,
        .tickWorker = &tickSoundMlWorker,
        .shutdownWorker = &shutdownSoundMlWorker,
        .shutdownForReload = &shutdownSoundMlReload,
    };
    return &kExt;
}

}  // namespace

}  // namespace bro::bronze_host

BRO_DEFINE_PACK_ENTRY(soundml, bro::bronze_host::soundMlExtension)
