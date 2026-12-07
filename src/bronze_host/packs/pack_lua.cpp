// Optional capability pack: lua (brasslua / Lua script execution in Bronze realms).

#include "bronze_host/host_extensions.h"
#include "engine/engine.h"

#include "brasslua/bronze_bridge.h"

#include <string>

namespace bro::bronze_host {

namespace {

bool evalLuaCodeImpl(const std::string& code, const std::string& sourceName, std::string& errOut) {
    brasslua::ExecutionOptions luaOpts;
    luaOpts.source_name = sourceName;
    auto luaRes = brasslua::bronze_bridge::evalLuaInBronzeRealm(code, luaOpts);
    if (!luaRes.success) {
        errOut = luaRes.error_message;
        return false;
    }
    return true;
}

bool evalLuaFileImpl(const std::string& absPath, std::string& errOut) {
    brasslua::ExecutionOptions luaOpts;
    luaOpts.source_name = absPath;
    auto luaRes = brasslua::bronze_bridge::evalLuaFileInBronzeRealm(absPath, {}, luaOpts);
    if (!luaRes.success) {
        errOut = luaRes.error_message;
        return false;
    }
    return true;
}

void attachLuaEngine(engine::Engine&) {
    setLuaEvaluator(LuaEvaluator{&evalLuaCodeImpl, &evalLuaFileImpl});
}

const PackExtension* luaExtension() {
    static const PackExtension kExt{
        .name = "lua",
        .onEngineAttach = &attachLuaEngine,
        .installRealm = nullptr,
        .installSecondary = nullptr,
        .installWorker = nullptr,
        .tickWorker = nullptr,
        .shutdownWorker = nullptr,
        .shutdownForReload = nullptr,
    };
    return &kExt;
}

}  // namespace

}  // namespace bro::bronze_host

BRO_DEFINE_PACK_ENTRY(lua, bro::bronze_host::luaExtension)
