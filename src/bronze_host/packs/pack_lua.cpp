// Optional capability pack: lua (brasslua / Lua 5.4 script execution & bro.lua
// on the shared brass::gc::Heap in Bronze realms).

#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_extensions.h"
#include "bronze_host/host_values.h"
#include "engine/engine.h"

#include "brasslua/bronze_bridge.h"

#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

brasslua::ExecutionOptions parseLuaExecOpts(Value optsVal, const char* defaultSource) {
    brasslua::ExecutionOptions opts;
    opts.source_name = defaultSource;
    if (!ev::isObject(optsVal)) return opts;
    ev::Persistent o(optsVal);
    Value sn = ev::getProperty(o.get(), "sourceName");
    if (ev::isString(sn)) opts.source_name = ev::toUtf8(sn);
    Value tier = ev::getProperty(o.get(), "tier");
    if (ev::isString(tier)) {
        const std::string t = ev::toUtf8(tier);
        if (t == "interp" || t == "interpreter") opts.tier = brasslua::ExecutionTier::Interpreter;
        else if (t == "baseline") opts.tier = brasslua::ExecutionTier::Baseline;
        else if (t == "auto" || t == "jit") opts.tier = brasslua::ExecutionTier::Auto;
    }
    return opts;
}

Value convertLuaResult(brasslua::RuntimeState& rt, const brasslua::ExecutionResult& res, Value optsVal) {
    if (!res.success) {
        return ev::throwError(res.error_message.empty() ? "Lua execution error" : res.error_message.c_str());
    }
    bool multi = false;
    if (ev::isObject(optsVal)) {
        Value mv = ev::getProperty(optsVal, "multiReturn");
        if (ev::isBool(mv)) multi = ev::toBool(mv);
    }
    if (multi) {
        return hostArrayOf(res.return_values.size(), [&](size_t i) -> Value {
            return brasslua::bronze_bridge::luaToJs(rt, res.return_values[i]);
        });
    }
    return brasslua::bronze_bridge::luaToJs(rt, res.return_value);
}

Value js_lua_eval(Value, std::span<const Value> a) {
    if (a.empty() || !ev::isString(a[0])) {
        return ev::throwTypeError("bro.lua.eval(code, opts?): code string required");
    }
    const std::string code = ev::toUtf8(a[0]);
    const Value optsVal = a.size() >= 2 ? a[1] : ev::undefined();
    const auto opts = parseLuaExecOpts(optsVal, "=eval");

    auto& rt = brasslua::RuntimeState::current();
    brasslua::bronze_bridge::attachBronzeBridge(rt);
    auto res = brasslua::bronze_bridge::evalLuaInBronzeRealm(code, opts);
    return convertLuaResult(rt, res, optsVal);
}

Value js_lua_evalFile(Value, std::span<const Value> a) {
    if (a.empty() || !ev::isString(a[0])) {
        return ev::throwTypeError("bro.lua.evalFile(path, args?, opts?): path string required");
    }
    const std::string resolved = readableAssetPath(ev::toUtf8(a[0]));

    std::vector<std::string> scriptArgs;
    Value optsVal = ev::undefined();
    if (a.size() >= 2) {
        if (ev::isObject(a[1])) {
            ev::Persistent a1(a[1]);
            Value lenV = ev::getProperty(a1.get(), "length");
            if (ev::isNumber(lenV)) {
                const uint32_t n = static_cast<uint32_t>(ev::toDouble(lenV));
                scriptArgs.reserve(n);
                for (uint32_t i = 0; i < n; ++i) {
                    scriptArgs.push_back(ev::toUtf8(ev::getElement(a1.get(), i)));
                }
                if (a.size() >= 3) optsVal = a[2];
            } else {
                optsVal = a1.get();
            }
        }
    }

    auto opts = parseLuaExecOpts(optsVal, resolved.c_str());
    auto& rt = brasslua::RuntimeState::current();
    brasslua::bronze_bridge::attachBronzeBridge(rt);
    auto res = brasslua::bronze_bridge::evalLuaFileInBronzeRealm(resolved, scriptArgs, opts);
    return convertLuaResult(rt, res, optsVal);
}

Value js_lua_setGlobal(Value, std::span<const Value> a) {
    if (a.size() < 2 || !ev::isString(a[0])) {
        return ev::throwTypeError("bro.lua.setGlobal(name, value, opts?): name and value required");
    }
    const std::string name = ev::toUtf8(a[0]);
    bool convertTables = false;
    if (a.size() >= 3 && ev::isObject(a[2])) {
        Value ct = ev::getProperty(a[2], "convertTables");
        if (ev::isBool(ct)) convertTables = ev::toBool(ct);
    }
    auto& rt = brasslua::RuntimeState::current();
    brasslua::bronze_bridge::attachBronzeBridge(rt);
    brasslua::Value lv = brasslua::bronze_bridge::jsToLua(rt, a[1], convertTables);
    rt.setGlobal(name, lv);
    return ev::undefined();
}

Value js_lua_getGlobal(Value, std::span<const Value> a) {
    if (a.empty() || !ev::isString(a[0])) {
        return ev::throwTypeError("bro.lua.getGlobal(name): name string required");
    }
    const std::string name = ev::toUtf8(a[0]);
    auto& rt = brasslua::RuntimeState::current();
    brasslua::bronze_bridge::attachBronzeBridge(rt);
    return brasslua::bronze_bridge::luaToJs(rt, rt.getGlobal(name));
}

Value js_lua_memoryKb(Value, std::span<const Value>) {
    auto& rt = brasslua::RuntimeState::current();
    brasslua::bronze_bridge::attachBronzeBridge(rt);
    auto res = brasslua::bronze_bridge::evalLuaInBronzeRealm("return collectgarbage('count')");
    if (!res.success) return ev::fromDouble(0.0);
    return brasslua::bronze_bridge::luaToJs(rt, res.return_value);
}

void installBroLuaObject() {
    auto gt = ev::globalValue("globalThis");
    if (!gt.found || !ev::isObject(gt.value)) return;
    ev::Persistent globalObj(gt.value);
    Value broVal = ev::getProperty(globalObj.get(), "bro");
    if (!ev::isObject(broVal)) return;
    ev::Persistent broP(broVal);
    Value existing = ev::getProperty(broP.get(), "lua");
    ObjectBuilder luaObj(ev::isObject(existing) ? existing : ev::createObject());
    luaObj.set("available", ev::fromBool(true));
    luaObj.def("eval", 2, &js_lua_eval);
    luaObj.def("evalFile", 3, &js_lua_evalFile);
    luaObj.def("setGlobal", 3, &js_lua_setGlobal);
    luaObj.def("getGlobal", 1, &js_lua_getGlobal);
    luaObj.def("memoryKb", 0, &js_lua_memoryKb);
    ev::setProperty(broP.get(), "lua", luaObj.get());
}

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

void installLuaRealm(engine::Engine*) {
    installBroLuaObject();
}

void installLuaWorker() {
    installBroLuaObject();
}

const PackExtension* luaExtension() {
    static const PackExtension kExt{
        .name = "lua",
        .onEngineAttach = &attachLuaEngine,
        .installRealm = &installLuaRealm,
        .installSecondary = nullptr,
        .installWorker = &installLuaWorker,
        .tickWorker = nullptr,
        .shutdownWorker = nullptr,
        .shutdownForReload = nullptr,
    };
    return &kExt;
}

}  // namespace

}  // namespace bro::bronze_host

BRO_DEFINE_PACK_ENTRY(lua, bro::bronze_host::luaExtension)
