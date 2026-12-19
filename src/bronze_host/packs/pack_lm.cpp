// Optional capability pack: lm (brolm / bro.lm / tokenizers & LLM classes).

#include "bronze_host/host_extensions.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_solve.h"
#include "engine/engine.h"

#include <brolm/api.h>
#include <brolm/verified_validator.h>
#include <mutex>

namespace bro::bronze_host {

namespace {

constexpr const char* kLmGlobals[] = {
    "AsyncHandle", "QwenTokenizer", "MistralTokenizer", "GemmaTokenizer",
    "Llama3Tokenizer", "LMModel", "Qwen35Model", "Qwen3VLModel", "NllbModel",
    "ClipModel", "T5Model", "LayaModel", "ModernBertModel", "Grammar",
};

void installSymbolicJsLoweringOnce() {
    static std::once_flag once;
    std::call_once(once, [] {
        brolm::set_symbolic_js_lowering(
            [](std::string_view jsSource,
               brolm::VerifiedValidator& validator,
               bool* outPositional,
               std::string* outErr) -> bool {
                std::vector<std::string> fields;
                fields.reserve(validator.fields().size());
                for (const auto& fc : validator.fields()) fields.push_back(fc.name);
                bool positional = false;
                BvConstraintBuilderFn builder;
                std::string err;
                if (!lowerJsFunctionToBvCallback(jsSource, fields, positional, builder, err)) {
                    if (outErr) *outErr = err;
                    return false;
                }
                for (const auto& fn : fields) {
                    if (!validator.has_field(fn)) {
                        validator.add_field(brolm::FieldConstraint::unbounded_int(fn, 32));
                    }
                }
                validator.add_bv_constraint(std::move(builder), "js_symbolic");
                if (outPositional) *outPositional = positional;
                return true;
            });
    });
}

void attachLmEngine(engine::Engine& engine) {
    setPathResolverOnce<&brolm::api::setPathResolver, &resolveHostAssetPath>();
    installSymbolicJsLoweringOnce();
    brolm::api::setWake(threadLoopWake());
    engine.addFramePump([] {
        brolm::api::tickLMAsync();
        if (ev::microtasksPending()) ev::drainMicrotasks();
    });
    engine.addShutdownHook([] { brolm::api::shutdownLM(); });
}

void installLmRealm(engine::Engine*) {
    setPathResolverOnce<&brolm::api::setPathResolver, &resolveHostAssetPath>();
    installSymbolicJsLoweringOnce();
    ensureTensorApi();
    brolm::api::installLM();
    for (const char* name : kLmGlobals) adoptGlobalProperty(name);
}

void installLmWorker() {
    setPathResolverOnce<&brolm::api::setPathResolver, &resolveHostAssetPath>();
    installSymbolicJsLoweringOnce();
    brolm::api::setWake(threadLoopWake());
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
