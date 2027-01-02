// AudioWorklet's half in bro (host_audio_worklet.h). The audio thread, the
// graph and the processors are broaudio's.

#include "bronze_host/host_audio_worklet.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/eval_jit.h"
#include "bronze_host/host_access.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_confine.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_script_log.h"
#include "bronze_host/host_worker_internal.h"
#include "bronze_host/host_worker_msg.h"
#include "embed/embed_access.h"
#include "engine/app_permissions.h"
#include "engine/engine.h"
#include "eval/eval.h"
#include "util/asset_mounts.h"
#include "util/log.h"
#include "util/main_loop_wake.h"
#include "util/object_url.h"

#include <api/api.h>
#include <broaudio/audio_worklet_host.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

namespace ba = broaudio::api;

struct CloneMessage final : ba::WorkletMessage {
    Message message;
};

// What the worklet's thread takes from the page that made it.
struct WorkletPage {
    std::string basePath;
    std::string appDir;
    util::AssetMounts mounts;
    std::shared_ptr<engine::AppPermissions> grants;
    bool confined = false;  // an <appview>'s (or a frame inside one): confined to its own app
};

const Compartment* owningAppView(const Compartment* comp) {
    while (comp && comp->kind != CompartmentKind::AppView) comp = comp->parent;
    return comp;
}

util::AssetMounts filterHostPrivateMounts(const util::AssetMounts& src, const std::string& hostAppDir) {
    util::AssetMounts filtered;
    const std::string hostCanon = hostAppDir.empty() ? std::string() : engine::canonicalPath(hostAppDir);
    for (const auto& [prefix, target] : src.mounts()) {
        const std::string targetCanon = engine::canonicalPath(target);
        const bool inHost = !hostCanon.empty() && engine::pathWithin(targetCanon, hostCanon);
        if (!inHost) filtered.addMount(prefix, target);
    }
    return filtered;
}

// The calling worklet thread's page.
thread_local std::shared_ptr<WorkletPage> t_page;

std::filesystem::path pathOf(const std::string& utf8) {
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string utf8Of(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

std::string pageBase() {
    const Compartment* comp = currentCompartment();
    if (comp && !comp->basePath.empty()) return comp->basePath;
    const engine::Engine* engine = hostEngine();
    return engine && !engine->appFolder().empty() ? engine->appFolder() : std::string(".");
}

bronze::embed::CallResult evalInWorklet(const std::string& code, const std::string& file, bool inlineSource) {
    bronze::eval::EvalOptions o;
    o.filename = file;
    o.entryResolvesAs = pathOf(file);
    o.hostGlobals = registeredHostGlobals();
    o.moduleAccessCheck = moduleReadCheck();
    if (t_page) {
        for (const auto& [prefix, target] : t_page->mounts.mounts()) o.moduleRoots.push_back({prefix, pathOf(target)});
    }
    o.retainSource = true;
    o.shareAcrossThreads = true;
    o.freedWithThreads = inlineSource;
    o.moduleRegistry = true;
    applyCodeCacheOptions(o);
    return bronze::eval::evalScript(code, o);
}

class BroWorkletHost final : public ba::AudioWorkletHost {
public:
    bool load(const std::string& url, ba::WorkletModule& out, std::string& error) override {
        const std::string base = pageBase();
        if (util::isObjectURL(url) || url.rfind("data:", 0) == 0) {
            std::vector<uint8_t> bytes;
            if (!util::inlineURLBytes(url, bytes)) {
                error = "no such object URL (revoked?)";
                return false;
            }
            out.code.assign(bytes.begin(), bytes.end());
            // Named as a file of the page's folder, where its imports resolve.
            out.path = utf8Of(pathOf(base) / "audio-worklet-module.js");
            out.inlineSource = true;
            return true;
        }
        std::string script;
        if (!workerScriptPath(url, script, error)) return false;
        std::filesystem::path full;
        const engine::Engine* engine = hostEngine();
        const Compartment* ownerView = owningAppView(currentCompartment());
        const bool confined = ownerView != nullptr;
        if (engine && !confined && engine->assetMounts().isMountedPath(script)) {
            full = pathOf(engine->assetMounts().resolve(script));
        } else if (engine && confined) {
            const util::AssetMounts filtered = filterHostPrivateMounts(engine->assetMounts(), engine->appDir());
            if (filtered.isMountedPath(script)) full = pathOf(filtered.resolve(script));
            else full = pathOf(script).is_absolute() ? pathOf(script) : pathOf(base) / pathOf(script);
        } else {
            full = pathOf(script).is_absolute() ? pathOf(script) : pathOf(base) / pathOf(script);
        }
        const ev::ResolvedAccessPath resolved = ev::resolveAccessPath(utf8Of(full));
        if (resolved.loop) {
            error = "too many levels of symbolic links";
            return false;
        }
        requirePathAccess(resolved.path, false);
        std::ifstream file(pathOf(resolved.path), std::ios::binary);
        if (!file.is_open()) {
            error = "no such file";
            return false;
        }
        out.code.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        out.path = resolved.path;
        return true;
    }

    std::shared_ptr<void> page() override {
        auto page = std::make_shared<WorkletPage>();
        page->basePath = pageBase();
        page->grants = currentOwnGrants();
        const engine::Engine* engine = hostEngine();
        const std::string hostAppDir = engine ? engine->appDir() : std::string();
        if (engine) {
            page->appDir = hostAppDir;
            page->mounts = engine->assetMounts();
        }
        if (const Compartment* ownerView = owningAppView(currentCompartment())) {
            page->appDir = ownerView->appDir;
            page->confined = true;
            if (engine) page->mounts = filterHostPrivateMounts(engine->assetMounts(), hostAppDir);
        }
        return page;
    }

    void enterRealm(const std::shared_ptr<void>& page) override {
        t_page = std::static_pointer_cast<WorkletPage>(page);
        setThreadGrants(&t_page->grants);
        namespace bk = brokit::api;
        bk::installModuleRegistry();
        bk::installConsole();
        installScriptLogSink();
        bk::installURL();
        bk::installEncoding();
        bk::installStructuredClone();
        bk::installEventTarget();
        bk::installMessageChannel();
        installGlobalPrototype("AudioWorkletGlobalScope");
        if (t_page->confined) {
            std::vector<std::string> roots{t_page->appDir.empty() ? t_page->basePath : t_page->appDir};
            for (const auto& [prefix, target] : t_page->mounts.mounts()) roots.push_back(target);
            confineThread(roots);
        }
        ev::setDynamicImportHook([](Value specifier, const std::string& referrer, const std::string& type) {
            return answerDynamicImport(specifier, referrer, type, t_page ? &t_page->mounts : nullptr,
                                       [](const std::string& code, const std::string& standIn) {
                                           return evalInWorklet(code, standIn, false);
                                       });
        });
    }

    bronze::embed::CallResult run(const ba::WorkletModule& module) override {
        return evalInWorklet(module.code, module.path, module.inlineSource);
    }

    void leaveRealm() override {
        ev::setDynamicImportHook(nullptr);
        setThreadGrants(nullptr);
        t_page = nullptr;
        bronze::eval::endThreadPrograms();
    }

    std::shared_ptr<ba::WorkletMessage> serialize(Value value, std::span<const Value> transfers) override {
        auto out = std::make_shared<CloneMessage>();
        if (!serializeMessage(value, transfers, out->message)) return nullptr;
        return out;
    }

    Value deserialize(const ba::WorkletMessage& message) override {
        return deserializeMessage(static_cast<const CloneMessage&>(message).message);
    }

    void report(Value thrown, const char* where) override {
        ev::Persistent error(thrown);
        if (hostDispatchUncaughtError(error.get())) return;  // a listener took it
        LOG_ERROR("[%s] uncaught %s", where, thrownValueText(error.get()).c_str());
    }

    void wake() override { util::wakeMainLoop(); }
};

}  // namespace

void installAudioWorkletHost() {
    if (!ba::audioWorkletHost()) ba::setAudioWorkletHost(std::make_shared<BroWorkletHost>());
}

}  // namespace bro::bronze_host
