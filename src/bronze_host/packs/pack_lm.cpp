// Optional capability pack: lm (brolm / bro.lm / tokenizers & LLM classes).

#include "bronze_host/host_extensions.h"
#include "bronze_host/host_js_modules.h"
#include "engine/engine.h"

#include <brolm/api.h>

namespace bro::bronze_host {

namespace {

constexpr const char* kLmGlobals[] = {
    "AsyncHandle", "QwenTokenizer", "MistralTokenizer", "GemmaTokenizer",
    "Llama3Tokenizer", "LMModel", "Qwen35Model", "Qwen3VLModel", "NllbModel",
    "ClipModel", "T5Model", "LayaModel", "ModernBertModel", "Grammar",
};

void attachLmEngine(engine::Engine& engine) {
    setPathResolverOnce<&brolm::api::setPathResolver, &resolveHostAssetPath>();
    engine.addFramePump([] {
        brolm::api::tickLMAsync();
        if (ev::microtasksPending()) ev::drainMicrotasks();
    });
    engine.addShutdownHook([] { brolm::api::shutdownLM(); });
}

void installLmRealm(engine::Engine*) {
    setPathResolverOnce<&brolm::api::setPathResolver, &resolveHostAssetPath>();
    ensureTensorApi();
    brolm::api::installLM();
    for (const char* name : kLmGlobals) adoptGlobalProperty(name);
}

void installLmWorker() {
    setPathResolverOnce<&brolm::api::setPathResolver, &resolveHostAssetPath>();
    brolm::api::installLM();
    for (const char* name : kLmGlobals) adoptGlobalProperty(name);
}

void tickLmWorker() { brolm::api::tickLMAsync(); }
void shutdownLmWorker() { brolm::api::shutdownLMWorkerAsync(); }
void shutdownLmReload() { brolm::api::shutdownLM(); }

const PackExtension* lmExtension() {
    static const PackExtension kExt{
        .name = "lm",
        .onEngineAttach = &attachLmEngine,
        .installRealm = &installLmRealm,
        .installSecondary = nullptr,
        .installWorker = &installLmWorker,
        .tickWorker = &tickLmWorker,
        .shutdownWorker = &shutdownLmWorker,
        .shutdownForReload = &shutdownLmReload,
    };
    return &kExt;
}

}  // namespace

}  // namespace bro::bronze_host

BRO_DEFINE_PACK_ENTRY(lm, bro::bronze_host::lmExtension)
