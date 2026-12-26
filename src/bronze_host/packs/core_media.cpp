// Core media/search/themes/a11y sibling API installers (always in bro_bronze_host).

#include "bronze_host/host_extensions.h"

#include "bronze_host/host_audio_worklet.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_element_video.h"
#include "bronze_host/host_image_encode.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_natives.h"
#include "engine/engine.h"
#include "render/image_codecs.h"

#include "api/api.h"  // brokit::api::resolveAssetPath
#include <broa11y/api.h>
#include <broaudio/api.h>
#include <broaudio/audio_worklet_host.h>
#include <broimage/api.h>
#include <brosearch/api.h>
#include <brothemes/api.h>

namespace bro::bronze_host {

void installAudioJsApi() {
    broaudio::api::installAudio();
    broaudio::api::installEar();
    installWorldAudioApi();
    deferEarLoadClapMember();
    extendMediaStream();
}

void installSearchJsApi() {
    brosearch::api::installSearch();
}

void installThemesJsApi() {
    bro::themes::api::installThemes();
}

void installA11yJsApi() {
    broa11y::api::installA11y();
}

void installCoreMediaApis(engine::Engine& engine, bool installHooks) {
    if (installHooks) {
        broaudio::api::setAudioEngineProvider([]() -> broaudio::Engine* {
            engine::Engine* eng = activeExtensionEngine();
            return eng ? eng->audioEngine() : nullptr;
        });
        setPathResolverOnce<&broaudio::api::setPathResolver, &brokit::api::resolveAssetPath>();
        broaudio::api::setMediaElementOutput(&mediaElementOutputOf);
        broaudio::api::setMediaStreamOutput(&mediaStreamOutputOf);
        installAudioWorkletHost();
    }
    broaudio::api::installMic();

    setPathResolverOnce<&broimage::api::setPathResolver, &brokit::api::resolveAssetPath>();
    render::registerImageCodecs();
    broimage::api::installImage();
    installImageEncode();

    setPathResolverOnce<&bro::themes::api::setPathResolver, &brokit::api::resolveAssetPath>();

    if (installHooks) {
        engine.addFramePump([] {
            brosearch::api::tickSearchAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] { brosearch::api::shutdownSearchAsync(); });

        engine.addFramePump([] {
            broa11y::api::tickA11yAsync();
            if (ev::microtasksPending()) ev::drainMicrotasks();
        });
        engine.addShutdownHook([] { broa11y::api::shutdownA11yAsync(); });
        engine.addShutdownHook([] { broaudio::api::shutdownAudio(); });
    }
}

void installWorkerCoreMediaApis() {
    broaudio::api::installEar();
    broaudio::api::installSynthGraph();
    setPathResolverOnce<&broimage::api::setPathResolver, &brokit::api::resolveAssetPath>();
    render::registerImageCodecs();
    broimage::api::installImage();
    installImageEncode();
    setPathResolverOnce<&bro::themes::api::setPathResolver, &brokit::api::resolveAssetPath>();
    bro::themes::api::installThemes();
    brosearch::api::installSearch();
}

void tickWorkerCoreMediaApis() {
    broaudio::api::tickWorkerAudio();
    brosearch::api::tickSearchAsync();
}

void shutdownWorkerCoreMediaApis() {
    broaudio::api::shutdownWorkerAudio();
    brosearch::api::shutdownSearchAsync();
}

void shutdownCoreMediaForReload() {
    broaudio::api::shutdownForReload();
    shutdownMediaHooks();
    brosearch::api::shutdownSearchAsync();
    broa11y::api::shutdownA11yAsync();
}

}  // namespace bro::bronze_host
