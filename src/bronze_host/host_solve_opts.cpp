#include "bronze_host/host_solve.h"
#include "bronze_host/host_builder.h"

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

Value makeJsBigInt(int64_t val, bool asUnsigned) {
    auto gv = ev::globalValue("BigInt");
    if (!gv.found || !ev::isFunction(gv.value)) {
        return ev::fromDouble(asUnsigned ? static_cast<double>(static_cast<uint64_t>(val))
                                         : static_cast<double>(val));
    }
    ev::Persistent fn(gv.value);
    std::string s = asUnsigned ? std::to_string(static_cast<uint64_t>(val)) : std::to_string(val);
    ev::Persistent sv(ev::fromUtf8(s));
    Value arg[1] = {sv.get()};
    auto cr = ev::call(fn.get(), ev::undefined(), std::span<const Value>(arg, 1));
    if (!cr.thrown && ev::isBigInt(cr.value)) return cr.value;
    return ev::fromDouble(asUnsigned ? static_cast<double>(static_cast<uint64_t>(val))
                                     : static_cast<double>(val));
}

bool readInt64Bound(Value v, bool isUnsigned, int64_t& out) {
    if (ev::isBigInt(v)) {
        out = isUnsigned ? static_cast<int64_t>(ev::toUint64(v)) : ev::toInt64(v);
        return true;
    }
    if (v.isNumber()) {
        double d = v.asNumber();
        if (!std::isfinite(d)) return false;
        if (isUnsigned && d >= 0.0) {
            out = static_cast<int64_t>(static_cast<uint64_t>(d));
        } else {
            out = static_cast<int64_t>(d);
        }
        return true;
    }
    return false;
}

Value makeStringArray(const std::vector<std::string>& items) {
    return hostArrayOf(items.size(), [&](size_t i) -> Value {
        return ev::fromUtf8(items[i]);
    });
}

}  // namespace

std::string methodSourceAsFunction(std::string src) {
    size_t i = src.find_first_not_of(" \t\r\n");
    if (i == std::string::npos) return src;
    auto isIdStart = [](char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '$'; };
    auto isId = [&](char c) { return isIdStart(c) || std::isdigit(static_cast<unsigned char>(c)); };
    auto word = [&](size_t at, size_t& end) {
        end = at;
        while (end < src.size() && isId(src[end])) ++end;
        return src.substr(at, end - at);
    };
    size_t end = i;
    std::string first = word(i, end);
    if (first.empty() || !isIdStart(src[i])) return src;
    if (first == "function" || first == "class") return src;
    std::string prefix;   // what stays before `function`: `async `
    const size_t j = src.find_first_not_of(" \t\r\n", end);
    const bool modifier = first == "async" || first == "get" || first == "set" || first == "static";
    // `get(x) { ... }` is a method named get; `async (x) => ...` an arrow.
    if (modifier && j != std::string::npos && src[j] != '(') {
        if (!isIdStart(src[j])) return src;
        size_t nameEnd = j;
        const std::string name = word(j, nameEnd);
        if (name == "function") return src;
        if (first == "async") prefix = "async ";
        i = j;
        end = nameEnd;
    }
    // `name(` with no `=>` before the body: a method.
    size_t paren = src.find_first_not_of(" \t\r\n", end);
    if (paren == std::string::npos || src[paren] != '(') return src;
    const size_t brace = src.find('{', paren);
    const size_t arrow = src.find("=>", paren);
    if (brace == std::string::npos || (arrow != std::string::npos && arrow < brace)) return src;
    return prefix + "function " + src.substr(i);
}

bool extractJsFunctionSource(Value fnOrStr, std::string& outSource, std::string& outErr) {
    if (fnOrStr.isString()) {
        outSource = ev::toUtf8(fnOrStr);
        return !outSource.empty();
    }
    if (ev::isFunction(fnOrStr) || ev::isObject(fnOrStr)) {
        ev::Persistent fnObj(fnOrStr);
        Value toStrFn = ev::getProperty(fnObj.get(), "toString");
        if (ev::isFunction(toStrFn)) {
            ev::CallResult res = ev::call(toStrFn, fnObj.get(), {});
            if (!res.thrown && res.value.isString()) {
                outSource = methodSourceAsFunction(ev::toUtf8(res.value));
                return !outSource.empty();
            }
        }
    }
    outErr = "expected a JavaScript function or source string";
    return false;
}

std::vector<std::string> getSolveObjectKeys(Value obj) {
    std::vector<std::string> out;
    if (!ev::isObject(obj)) return out;
    ev::Persistent objRoot(obj);
    auto gv = ev::globalValue("Object");
    if (!gv.found || !ev::isObject(gv.value)) return out;
    ev::Persistent ctorRoot(gv.value);
    Value keysFn = ev::getProperty(ctorRoot.get(), "keys");
    if (!ev::isFunction(keysFn)) return out;
    ev::Persistent keysFnRoot(keysFn);
    Value callArgs[1] = {objRoot.get()};
    auto res = ev::call(keysFnRoot.get(), ctorRoot.get(), callArgs);
    if (res.thrown || !ev::isObject(res.value)) return out;
    ev::Persistent arrRoot(res.value);
    Value lenV = ev::getProperty(arrRoot.get(), "length");
    uint32_t n = lenV.isNumber() ? satCast<uint32_t>(lenV.asNumber()) : 0;
    out.reserve(n);
    for (uint32_t i = 0; i < n && i < 128; ++i) {
        Value elem = ev::getElement(arrRoot.get(), i);
        if (elem.isString()) out.push_back(ev::toUtf8(elem));
    }
    return out;
}

bool parseSolveOptions(Value optsVal,
                       bronze::check::SolveOptions& opts,
                       SolveJsFormatOpts& fmtOpts,
                       std::string& errOut) {
    if (!ev::isObject(optsVal)) return true;
    ev::Persistent root(optsVal);

    Value floatsV = ev::getProperty(root.get(), "floats");
    if (floatsV.isBool() && floatsV.asBool()) {
        opts.floatParams = true;
    }

    Value unsignedV = ev::getProperty(root.get(), "unsigned");
    if (unsignedV.isBool()) {
        opts.isUnsigned = unsignedV.asBool();
        fmtOpts.isUnsigned = opts.isUnsigned;
    }

    Value bigintV = ev::getProperty(root.get(), "bigint");
    if (bigintV.isBool() && bigintV.asBool()) {
        fmtOpts.preferBigInt = true;
    }

    Value bwV = ev::getProperty(root.get(), "bitWidth");
    if (bwV.isNumber()) {
        int bw = jsToInt32(bwV.asNumber());
        if (bw >= 1 && bw <= 64) {
            opts.bitWidth = static_cast<uint32_t>(bw);
        }
    }

    Value targetV = ev::getProperty(root.get(), "target");
    if (!targetV.isUndefined() && !targetV.isNull()) {
        opts.matchReturnValue = true;
        if (targetV.isBool()) {
            opts.targetReturn = targetV.asBool() ? 1 : 0;
            opts.targetFloat = targetV.asBool() ? 1.0 : 0.0;
            opts.matchFloatReturn = opts.floatParams;
        } else if (opts.floatParams) {
            if (!targetV.isNumber() || !std::isfinite(targetV.asNumber())) {
                errOut = "float target must be a finite number";
                return false;
            }
            opts.matchFloatReturn = true;
            opts.targetFloat = targetV.asNumber();
        } else if (ev::isBigInt(targetV)) {
            opts.targetReturn = opts.isUnsigned
                ? static_cast<int64_t>(ev::toUint64(targetV))
                : ev::toInt64(targetV);
        } else {
            double t = ev::toDouble(targetV);
            constexpr double kMaxExact = 9007199254740992.0;  // 2^53
            if (!targetV.isNumber() || !std::isfinite(t) || std::trunc(t) != t || std::fabs(t) > kMaxExact) {
                errOut = "target must be a boolean or an integer of magnitude at most 2^53";
                return false;
            }
            opts.targetReturn = static_cast<int64_t>(t);
        }
    }

    bool hasExplicitMin = false;
    bool hasExplicitMax = false;
    Value minV = ev::getProperty(root.get(), "min");
    if (minV.isUndefined()) minV = ev::getProperty(root.get(), "domainMin");
    Value maxV = ev::getProperty(root.get(), "max");
    if (maxV.isUndefined()) maxV = ev::getProperty(root.get(), "domainMax");

    if (opts.floatParams) {
        if (minV.isNumber() && std::isfinite(minV.asNumber())) {
            opts.floatMin = minV.asNumber();
        }
        if (maxV.isNumber() && std::isfinite(maxV.asNumber())) {
            opts.floatMax = maxV.asNumber();
        }
    } else {
        if (ev::isBigInt(minV) || ((opts.bitWidth > 32 || opts.isUnsigned) && minV.isNumber())) {
            if (readInt64Bound(minV, opts.isUnsigned, opts.domainMin64)) {
                opts.hasDomainMin64 = true;
                hasExplicitMin = true;
            }
        } else if (minV.isNumber()) {
            opts.domainMin = jsToInt32(minV.asNumber());
            hasExplicitMin = true;
        }
        if (ev::isBigInt(maxV) || ((opts.bitWidth > 32 || opts.isUnsigned) && maxV.isNumber())) {
            if (readInt64Bound(maxV, opts.isUnsigned, opts.domainMax64)) {
                opts.hasDomainMax64 = true;
                hasExplicitMax = true;
            }
        } else if (maxV.isNumber()) {
            opts.domainMax = jsToInt32(maxV.asNumber());
            hasExplicitMax = true;
        }
    }

    if (!opts.floatParams && opts.bitWidth >= 1 && opts.bitWidth < 32) {
        int bw = static_cast<int>(opts.bitWidth);
        if (!hasExplicitMin) {
            opts.domainMin = opts.isUnsigned ? 0 : -(1 << (bw - 1));
        }
        if (!hasExplicitMax) {
            opts.domainMax = opts.isUnsigned ? ((1 << bw) - 1) : ((1 << (bw - 1)) - 1);
        }
    }

    Value minResV = ev::getProperty(root.get(), "minimize");
    if (minResV.isBool()) {
        opts.minimizeResult = minResV.asBool();
    } else if (!minResV.isUndefined() && !minResV.isNull()) {
        std::string objErr;
        if (!extractJsFunctionSource(minResV, opts.minimizeExprSource, objErr)) {
            errOut = "minimize must be a boolean, function, or source string";
            return false;
        }
    }

    Value maxResV = ev::getProperty(root.get(), "maximize");
    if (!maxResV.isUndefined() && !maxResV.isNull()) {
        std::string objErr;
        if (!extractJsFunctionSource(maxResV, opts.maximizeExprSource, objErr)) {
            errOut = "maximize must be a function or source string";
            return false;
        }
    }

    Value fnNameV = ev::getProperty(root.get(), "fnName");
    if (fnNameV.isString()) {
        opts.fnName = ev::toUtf8(fnNameV);
    }

    Value timeoutV = ev::getProperty(root.get(), "timeoutMs");
    if (!timeoutV.isUndefined() && !timeoutV.isNull()) {
        double tm = timeoutV.isNumber() ? timeoutV.asNumber() : -1.0;
        if (!std::isfinite(tm) || tm < 0.0) {
            errOut = "timeoutMs must be a non-negative number";
            return false;
        }
        opts.timeoutMs = static_cast<uint64_t>(tm);
    }

    Value conflictsV = ev::getProperty(root.get(), "maxConflicts");
    if (!conflictsV.isUndefined()) {
        double c = conflictsV.isNumber() ? conflictsV.asNumber() : -1.0;
        if (!(c >= 1.0 && c <= 4294967295.0) || c != static_cast<double>(static_cast<uint64_t>(c))) {
            errOut = "maxConflicts must be an integer from 1 to 2^32 - 1";
            return false;
        }
        opts.maxConflicts = static_cast<uint32_t>(c);
    }

    Value arraysV = ev::getProperty(root.get(), "arrays");
    if (ev::isObject(arraysV)) {
        ev::Persistent arrObj(arraysV);
        for (const auto& k : getSolveObjectKeys(arrObj.get())) {
            Value lv = ev::getProperty(arrObj.get(), k);
            if (lv.isNumber()) {
                int32_t len = jsToInt32(lv.asNumber());
                if (len > 0 && len <= 64) {
                    opts.arrayParamLengths[k] = static_cast<uint32_t>(len);
                }
            }
        }
    }

    Value stringsV = ev::getProperty(root.get(), "strings");
    if (ev::isObject(stringsV)) {
        ev::Persistent strObj(stringsV);
        for (const auto& k : getSolveObjectKeys(strObj.get())) {
            Value lv = ev::getProperty(strObj.get(), k);
            if (lv.isNumber()) {
                int32_t len = jsToInt32(lv.asNumber());
                if (len > 0 && len <= 16) {
                    opts.stringParamLengths[k] = static_cast<uint32_t>(len);
                }
            }
        }
    }

    Value objectsV = ev::getProperty(root.get(), "objects");
    if (ev::isObject(objectsV)) {
        ev::Persistent objMap(objectsV);
        for (const auto& k : getSolveObjectKeys(objMap.get())) {
            Value fieldsV = ev::getProperty(objMap.get(), k);
            if (!ev::isObject(fieldsV)) continue;
            ev::Persistent fArr(fieldsV);
            Value fLenV = ev::getProperty(fArr.get(), "length");
            uint32_t nf = fLenV.isNumber() ? satCast<uint32_t>(fLenV.asNumber()) : 0;
            std::vector<std::string> fields;
            for (uint32_t fi = 0; fi < nf && fi < 32; ++fi) {
                Value fnV = ev::getElement(fArr.get(), fi);
                if (fnV.isString()) fields.push_back(ev::toUtf8(fnV));
            }
            if (!fields.empty()) opts.objectParamFields[k] = std::move(fields);
        }
    }

    Value cbsV = ev::getProperty(root.get(), "callbacks");
    if (ev::isObject(cbsV)) {
        ev::Persistent cbArr(cbsV);
        Value cLenV = ev::getProperty(cbArr.get(), "length");
        uint32_t nc = cLenV.isNumber() ? satCast<uint32_t>(cLenV.asNumber()) : 0;
        for (uint32_t ci = 0; ci < nc && ci < 32; ++ci) {
            Value cbName = ev::getElement(cbArr.get(), ci);
            if (cbName.isString()) opts.callbackParams.insert(ev::toUtf8(cbName));
        }
    }

    Value selfhostV = ev::getProperty(root.get(), "selfhost");
    if (selfhostV.isBool() && selfhostV.asBool()) {
        opts.preambleSource +=
            "function $ToObject(v) { return v; }\n"
            "function $LengthOfArrayLike(o) { return o.length; }\n"
            "function $Call(fn, thisArg, a, b, c) { return fn(a, b, c); }\n"
            "function $ThrowNotCallable() { return false; }\n"
            "function $ThrowTypeError() { return false; }\n"
            "function $ArraySpeciesCreate(a, n) { return new Array(n); }\n"
            "function $CreateDataPropertyOrThrow(a, k, v) { a[k] = v; return true; }\n";
    }

    Value constsV = ev::getProperty(root.get(), "constants");
    if (ev::isObject(constsV)) {
        ev::Persistent cObj(constsV);
        for (const auto& k : getSolveObjectKeys(cObj.get())) {
            Value cv = ev::getProperty(cObj.get(), k);
            if (cv.isBool()) {
                opts.preambleSource += "const " + k + " = " + (cv.asBool() ? "true" : "false") + ";\n";
            } else if (cv.isNumber() && std::isfinite(cv.asNumber())) {
                double d = cv.asNumber();
                opts.preambleSource += "const " + k + " = " +
                    (std::trunc(d) == d && std::fabs(d) <= 9007199254740992.0
                         ? std::to_string(static_cast<int64_t>(d))
                         : std::to_string(d)) + ";\n";
            } else if (ev::isObject(cv)) {
                ev::Persistent cArr(cv);
                Value clV = ev::getProperty(cArr.get(), "length");
                if (clV.isNumber()) {
                    uint32_t n = std::min<uint32_t>(satCast<uint32_t>(clV.asNumber()), 256u);
                    opts.preambleSource += "const " + k + " = [";
                    for (uint32_t ci = 0; ci < n; ++ci) {
                        if (ci > 0) opts.preambleSource += ", ";
                        Value el = ev::getElement(cArr.get(), ci);
                        double dv = el.isNumber() && std::isfinite(el.asNumber()) ? el.asNumber() : 0.0;
                        opts.preambleSource += (std::trunc(dv) == dv && std::fabs(dv) <= 9007199254740992.0)
                                                   ? std::to_string(static_cast<int64_t>(dv))
                                                   : std::to_string(dv);
                    }
                    opts.preambleSource += "];\n";
                }
            }
        }
    }

    Value helpersV = ev::getProperty(root.get(), "helpers");
    if (ev::isObject(helpersV)) {
        ev::Persistent hArr(helpersV);
        Value hLenV = ev::getProperty(hArr.get(), "length");
        uint32_t nh = hLenV.isNumber() ? satCast<uint32_t>(hLenV.asNumber()) : 0;
        for (uint32_t hi = 0; hi < nh && hi < 32; ++hi) {
            Value hv = ev::getElement(hArr.get(), hi);
            std::string hSrc, hErr;
            if (extractJsFunctionSource(hv, hSrc, hErr)) {
                opts.preambleSource += hSrc + "\n";
            }
        }
    }

    Value boundsV = ev::getProperty(root.get(), "bounds");
    if (ev::isObject(boundsV)) {
        ev::Persistent boundsObj(boundsV);
        for (const auto& k : getSolveObjectKeys(boundsObj.get())) {
            Value entry = ev::getProperty(boundsObj.get(), k);
            if (!ev::isObject(entry)) continue;
            ev::Persistent entryObj(entry);
            Value lenV = ev::getProperty(entryObj.get(), "length");
            Value loV = (lenV.isNumber() && lenV.asNumber() >= 2.0)
                ? ev::getElement(entryObj.get(), 0)
                : ev::getProperty(entryObj.get(), "min");
            Value hiV = (lenV.isNumber() && lenV.asNumber() >= 2.0)
                ? ev::getElement(entryObj.get(), 1)
                : ev::getProperty(entryObj.get(), "max");

            if (opts.floatParams) {
                double lo = loV.isNumber() ? loV.asNumber() : opts.floatMin;
                double hi = hiV.isNumber() ? hiV.asNumber() : opts.floatMax;
                opts.floatVarBounds[k] = {lo, hi};
            } else if (opts.bitWidth > 32 || opts.isUnsigned || ev::isBigInt(loV) || ev::isBigInt(hiV)) {
                int64_t lo = opts.isUnsigned ? 0 : INT64_MIN;
                int64_t hi = opts.isUnsigned ? -1 : INT64_MAX;
                readInt64Bound(loV, opts.isUnsigned, lo);
                readInt64Bound(hiV, opts.isUnsigned, hi);
                opts.varBounds64[k] = {lo, hi};
            } else {
                int32_t lo = loV.isNumber() ? jsToInt32(loV.asNumber()) : INT32_MIN;
                int32_t hi = hiV.isNumber() ? jsToInt32(hiV.asNumber()) : INT32_MAX;
                opts.varBounds[k] = {lo, hi};
            }
        }
    }

    Value softV = ev::getProperty(root.get(), "soft");
    if (ev::isObject(softV)) {
        ev::Persistent softArr(softV);
        Value sLenV = ev::getProperty(softArr.get(), "length");
        uint32_t ns = sLenV.isNumber() ? satCast<uint32_t>(sLenV.asNumber()) : 0;
        for (uint32_t i = 0; i < ns && i < 128; ++i) {
            Value item = ev::getElement(softArr.get(), i);
            bronze::check::SoftConstraintSpec spec;
            if (ev::isFunction(item) || item.isString()) {
                std::string serr;
                if (extractJsFunctionSource(item, spec.fnSource, serr)) {
                    spec.label = "soft_" + std::to_string(i);
                    opts.softConstraints.push_back(std::move(spec));
                }
            } else if (ev::isObject(item)) {
                ev::Persistent itemObj(item);
                Value fnV = ev::getProperty(itemObj.get(), "fn");
                std::string serr;
                if (extractJsFunctionSource(fnV, spec.fnSource, serr)) {
                    Value wV = ev::getProperty(itemObj.get(), "weight");
                    if (wV.isNumber() && wV.asNumber() >= 1.0) {
                        spec.weight = static_cast<uint64_t>(wV.asNumber());
                    }
                    Value lV = ev::getProperty(itemObj.get(), "label");
                    spec.label = lV.isString() ? ev::toUtf8(lV) : ("soft_" + std::to_string(i));
                    opts.softConstraints.push_back(std::move(spec));
                }
            }
        }
    }

    Value cstrsV = ev::getProperty(root.get(), "constraints");
    if (ev::isObject(cstrsV)) {
        ev::Persistent cObj(cstrsV);
        Value cLenV = ev::getProperty(cObj.get(), "length");
        if (cLenV.isNumber()) {
            uint32_t nc = satCast<uint32_t>(cLenV.asNumber());
            for (uint32_t i = 0; i < nc && i < 128; ++i) {
                Value item = ev::getElement(cObj.get(), i);
                std::string src, serr;
                std::string lbl = "c_" + std::to_string(i);
                if (ev::isFunction(item) || item.isString()) {
                    if (extractJsFunctionSource(item, src, serr)) {
                        opts.namedConstraints.emplace_back(lbl, src);
                    }
                } else if (ev::isObject(item)) {
                    ev::Persistent iObj(item);
                    Value fnV = ev::getProperty(iObj.get(), "fn");
                    Value lV = ev::getProperty(iObj.get(), "label");
                    if (lV.isString()) lbl = ev::toUtf8(lV);
                    if (extractJsFunctionSource(fnV, src, serr)) {
                        opts.namedConstraints.emplace_back(lbl, src);
                    }
                }
            }
        } else {
            for (const auto& k : getSolveObjectKeys(cObj.get())) {
                Value fnV = ev::getProperty(cObj.get(), k);
                std::string src, serr;
                if (extractJsFunctionSource(fnV, src, serr)) {
                    opts.namedConstraints.emplace_back(k, src);
                }
            }
        }
    }

    fmtOpts.use64Bit = (opts.bitWidth > 32) || opts.isUnsigned || opts.hasDomainMin64 ||
                       opts.hasDomainMax64 || !opts.varBounds64.empty();
    return true;
}

Value makeInt64JsArray(const std::vector<int64_t>& vals) {
    return hostArrayOf(vals.size(), [&](size_t i) -> Value {
        return ev::fromDouble(static_cast<double>(vals[i]));
    });
}

Value makeSolveIntValue(int64_t val, const SolveJsFormatOpts& fmt) {
    constexpr int64_t kMaxSafe = 9007199254740992LL;
    if (fmt.preferBigInt) {
        return makeJsBigInt(val, fmt.isUnsigned);
    }
    if (fmt.use64Bit) {
        if (fmt.isUnsigned && static_cast<uint64_t>(val) > static_cast<uint64_t>(kMaxSafe)) {
            return makeJsBigInt(val, true);
        }
        if (!fmt.isUnsigned && (val > kMaxSafe || val < -kMaxSafe)) {
            return makeJsBigInt(val, false);
        }
    }
    return ev::fromDouble(fmt.isUnsigned && fmt.use64Bit
                              ? static_cast<double>(static_cast<uint64_t>(val))
                              : static_cast<double>(val));
}

namespace {

Value buildArgValue(const bronze::check::SolveResult& res,
                    size_t idx,
                    const SolveJsFormatOpts& fmt) {
    if (res.hasFloatArgs) {
        return ev::fromDouble(idx < res.floatArgs.size() ? res.floatArgs[idx] : 0.0);
    }
    if (idx < res.paramNames.size()) {
        const std::string& pname = res.paramNames[idx];
        auto ait = res.arrayModels.find(pname);
        if (ait != res.arrayModels.end()) {
            const auto& vec = ait->second;
            return hostArrayOf(vec.size(), [&](size_t j) -> Value {
                return makeSolveIntValue(vec[j], fmt);
            });
        }
        auto sit = res.stringModels.find(pname);
        if (sit != res.stringModels.end()) {
            return ev::fromUtf8(sit->second);
        }
        auto oit = res.objectModels.find(pname);
        if (oit != res.objectModels.end()) {
            ObjectBuilder ob;
            for (const auto& [fk, fv] : oit->second) {
                ev::Persistent valP(makeSolveIntValue(fv, fmt));
                ob.set(fk.c_str(), valP.get());
            }
            return ob.get();
        }
    }
    return makeSolveIntValue(idx < res.args.size() ? res.args[idx] : 0, fmt);
}

}  // namespace

Value buildSolveResultJs(const bronze::check::SolveResult& res, const SolveJsFormatOpts& fmt) {
    if (!res.sat()) return ev::null();

    const size_t nArgs = res.hasFloatArgs ? res.floatArgs.size() : res.args.size();
    ev::Persistent arr(hostArrayOf(nArgs, [&](size_t i) -> Value {
        return buildArgValue(res, i, fmt);
    }));

    ObjectBuilder modelBuilder;
    for (size_t i = 0; i < res.paramNames.size() && i < nArgs; ++i) {
        const std::string& pname = res.paramNames[i];
        ev::Persistent val(buildArgValue(res, i, fmt));
        modelBuilder.set(pname.c_str(), val.get());
        if (pname != "length") {
            arr.set(ev::setProperty(arr.get(), pname, val.get()));
        }
    }

    arr.set(ev::setProperty(arr.get(), "model", modelBuilder.get()));
    Value retV = res.hasFloatArgs
        ? ev::fromDouble(res.floatReturnValue)
        : makeSolveIntValue(res.returnValue, fmt);
    arr.set(ev::setProperty(arr.get(), "returnValue", retV));
    arr.set(ev::setProperty(arr.get(), "solveTimeMs", ev::fromDouble(res.solveTimeMs)));
    ev::Persistent statusStr(ev::fromUtf8("sat"));
    arr.set(ev::setProperty(arr.get(), "status", statusStr.get()));
    if (res.hasObjectiveValue) {
        arr.set(ev::setProperty(arr.get(), "objectiveValue", makeSolveIntValue(res.objectiveValue, fmt)));
    }
    if (!res.satisfiedSoft.empty() || !res.violatedSoft.empty()) {
        arr.set(ev::setProperty(arr.get(), "softCost", ev::fromDouble(static_cast<double>(res.softCost))));
        arr.set(ev::setProperty(arr.get(), "optimal", ev::fromBool(res.optimal)));
    }
    return arr.get();
}

Value buildSolveWithCertJs(const bronze::check::SolveResult& res, const SolveJsFormatOpts& fmt) {
    ObjectBuilder out;
    const char* statusStr = res.sat() ? "sat" : (res.unsat() ? "unsat" : "unknown");
    ev::Persistent stVal(ev::fromUtf8(statusStr));
    out.set("status", stVal.get());
    out.set("sat", ev::fromBool(res.sat()));
    out.set("unsat", ev::fromBool(res.unsat()));
    out.set("solveTimeMs", ev::fromDouble(res.solveTimeMs));

    if (res.sat()) {
        const size_t nArgs = res.hasFloatArgs ? res.floatArgs.size() : res.args.size();
        ev::Persistent argsArr(hostArrayOf(nArgs, [&](size_t i) -> Value {
            return buildArgValue(res, i, fmt);
        }));
        out.set("args", argsArr.get());
        ObjectBuilder modelBuilder;
        for (size_t i = 0; i < res.paramNames.size() && i < nArgs; ++i) {
            ev::Persistent v(buildArgValue(res, i, fmt));
            modelBuilder.set(res.paramNames[i].c_str(), v.get());
        }
        out.set("model", modelBuilder.get());
        Value retV = res.hasFloatArgs
            ? ev::fromDouble(res.floatReturnValue)
            : makeSolveIntValue(res.returnValue, fmt);
        out.set("returnValue", retV);
        if (res.hasObjectiveValue) {
            out.set("objectiveValue", makeSolveIntValue(res.objectiveValue, fmt));
            out.set("optimal", ev::fromBool(res.optimal));
        }
        if (!res.satisfiedSoft.empty() || !res.violatedSoft.empty()) {
            out.set("softCost", ev::fromDouble(static_cast<double>(res.softCost)));
            out.set("optimal", ev::fromBool(res.optimal));
            ev::Persistent satArr(makeStringArray(res.satisfiedSoft));
            out.set("satisfiedSoft", satArr.get());
            ev::Persistent vioArr(makeStringArray(res.violatedSoft));
            out.set("violatedSoft", vioArr.get());
        }
    } else {
        out.set("args", ev::null());
        out.set("model", ev::null());
        out.set("returnValue", ev::undefined());
        if (!res.error.empty()) {
            ev::Persistent errV(ev::fromUtf8(res.error));
            out.set("reason", errV.get());
        }
        if (!res.unsatCore.empty()) {
            ev::Persistent coreArr(makeStringArray(res.unsatCore));
            out.set("unsatCore", coreArr.get());
        }
    }
    return out.get();
}

Value buildSolveAllJs(const bronze::check::SolveAllResult& all, const SolveJsFormatOpts& fmt) {
    const auto& tuples = all.solutions;
    ev::Persistent out(hostArrayOf(tuples.size(), [&](size_t i) -> Value {
        ev::Persistent row(hostArrayOf(tuples[i].size(), [&](size_t j) -> Value {
            return makeSolveIntValue(tuples[i][j], fmt);
        }));
        for (size_t j = 0; j < all.paramNames.size() && j < tuples[i].size(); ++j) {
            const std::string& pname = all.paramNames[j];
            if (pname != "length") {
                row.set(ev::setProperty(row.get(), pname, makeSolveIntValue(tuples[i][j], fmt)));
            }
        }
        return row.get();
    }));
    const bool complete = all.stop == bronze::check::SolveStatus::Unsat;
    const char* stop = complete ? "complete"
                     : (all.stop == bronze::check::SolveStatus::Sat ? "limit" : "unknown");
    ev::Persistent stopStr(ev::fromUtf8(stop));
    out.set(ev::setProperty(out.get(), "status", stopStr.get()));
    out.set(ev::setProperty(out.get(), "complete", ev::fromBool(complete)));
    return out.get();
}

}  // namespace bro::bronze_host
