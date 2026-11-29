// Worker-realm sibling JavaScript API installers and lifecycle hooks.
// See installSiblingApis (host_sibling_apis.cpp) for main-realm installers.

#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_natives.h"

#include <broaudio/api.h>
#include <brogameagent/api.h>
#include <bromesh/api.h>
#include <brotensor/api.h>
#include <brolm/api.h>
#include "api/api.h"  // brokit::api::resolveAssetPath

#include <brosoundml/api.h>
#include <brodiffusion/api.h>
#include <brovisionml/api.h>
#include "bronze_host/host_vision.h"
#include <broflora/api/api.h>
#include <brokernel/api.h>
#include "bronze_host/host_kernel_tensor.h"
#include <brothemes/api.h>
#include <brosearch/api.h>
#include <brotable/api.h>
#include "bronze_host/host_bro_namespaces.h"
#include <broimage/api.h>
#include "render/image_codecs.h"

namespace bro::bronze_host {

// The Worker realm's share of the same list (host_natives.h). Every
// installer below is one whose state is per thread: a sibling's HostClass
// keeps its constructor and prototype per thread (each sibling's
// host_class.h), its install guards are thread_local, and bronze's native
// registry is per thread, so each call here builds the calling worker's own
// classes over the calling worker's own `bro` root and hands out nothing
// the main realm made. What is NOT here is everything that reaches the
// engine: broaudio's AudioContext and bro.mic (bro.ear and SynthGraph, which
// are pure computation, are here; a worker renders a graph offline but cannot
// play one), the listen tenants of
// brosoundml (wake / kws / sense / gesture / listen, which tap the engine's
// audio and inference scheduler) and the nav-mesh hooks (set once by the
// main realm; the process-global hook slots are already filled when a
// worker's bakeNavMesh reads them).
void installWorkerSiblingApis() {
    broaudio::api::installEar();
    broaudio::api::installSynthGraph();
    brogameagent::api::installGameAi();
    bromesh::api::setPathResolver(&brokit::api::resolveAssetPath);
    bromesh::api::installMesh();
    bromesh::api::installRigging();
    brotensor::api::setPathResolver(&brokit::api::resolveAssetPath);
    brotensor::api::installTensor();
    adoptGlobalProperty("GpuTensor");
    brolm::api::setPathResolver(&brokit::api::resolveAssetPath);
    brolm::api::installLM();
    for (const char* name : {"AsyncHandle", "QwenTokenizer", "MistralTokenizer", "GemmaTokenizer",
                             "Llama3Tokenizer", "LMModel", "Qwen35Model", "Qwen3VLModel", "NllbModel",
                             "ClipModel", "T5Model", "LayaModel", "ModernBertModel", "Grammar"}) {
        adoptGlobalProperty(name);
    }
    // The path resolver and log hook are process-global and already set by
    // the main realm's install; the audio engine and scheduler are not
    // consulted by the compute classes.
    brosoundml::api::installSoundMLCompute();
    brodiffusion::api::setPathResolver(&brokit::api::resolveAssetPath);
    brodiffusion::api::installDiffusion();
    brovisionml::api::setPathResolver(&brokit::api::resolveAssetPath);
    brovisionml::api::installVision();
    // No engine in a worker realm: the jobs this realm launches are drained
    // by tickWorkerSiblingApis below, not by the frame pump.
    installVisionHostOps(nullptr);
    broflora::api::installFlora();
    adoptGlobalProperty("FloraWorld");
    brokernel::api::installKernel();
    installKernelTensorInterop();
    broimage::api::setPathResolver(&brokit::api::resolveAssetPath);
    render::registerImageCodecs();
    broimage::api::installImage();
    bro::themes::api::setPathResolver(&brokit::api::resolveAssetPath);
    bro::themes::api::installThemes();
    brosearch::api::installSearch();
    brotable::api::setPathResolver(&brokit::api::resolveAssetPath);
    addTableTensorExtension();
    brotable::api::installTable();
}

void tickWorkerSiblingApis() {
    // This thread's vision jobs only — the registry is per thread, because a
    // job's callbacks belong to the realm that launched it.
    tickVisionJobs();
    brolm::api::tickLMAsync();
    // This thread's async jobs only (a job's callbacks belong to the realm
    // that launched it).
    brosoundml::api::tickSoundMLAsync();
    brodiffusion::api::tickDiffusionAsync();
    brosearch::api::tickSearchAsync();
}

void shutdownWorkerSiblingApis() {
    shutdownVisionJobs();
    brolm::api::shutdownLMWorkerAsync();
    brosoundml::api::shutdownSoundMLAsync();
    // This thread's diffusion jobs: cancelled and joined while the worker's
    // realm (their callbacks' home) still exists.
    brodiffusion::api::shutdownDiffusionAsync();
    brosearch::api::shutdownSearchAsync();
}

}  // namespace bro::bronze_host
