// Zero-copy `.bk` kernel forward, loss, and VJP backward ops for DiffTape.

#include "bronze_host/host_diff_tape_internal.h"

namespace bro::bronze_host::diff_tape_detail {

namespace {

std::string buildVjpCacheKey(const brokernel::CompileResult* res, const std::string& fnName, uint32_t gdim,
                             const std::vector<std::string>& stores, const std::vector<std::string>& knobs,
                             uint32_t maxLoopIters, bool subgroupReduceKnobs) {
    std::string k = std::to_string(reinterpret_cast<uintptr_t>(res)) + "|" + fnName + "|" + std::to_string(gdim) +
                    "|M:" + std::to_string(maxLoopIters) + "|SG:" + (subgroupReduceKnobs ? "1" : "0") + "|S:";
    for (const auto& s : stores) k += s + ",";
    k += "|K:";
    for (const auto& kn : knobs) k += kn + ",";
    return k;
}

/// Vulkan and Metal can add a knob's gradient up within a subgroup first; PTX has no such call.
bool reduces(bool wanted, const brotensor::Device& dev) { return wanted && dev.type != brotensor::DeviceType::CUDA; }

std::shared_ptr<const brokernel::CompileResult> getOrCompileVjp(
    DiffTapeState& st, Value modJs, const brokernel::CompileResult& modRes,
    const std::string& fnName, uint32_t gridDim,
    const std::vector<std::string>& diffStores, const std::vector<std::string>& diffKnobs,
    uint32_t maxLoopIters, bool subgroupReduceKnobs, std::string* err) {
    const std::string key = buildVjpCacheKey(&modRes, fnName, gridDim, diffStores, diffKnobs,
                                             maxLoopIters, subgroupReduceKnobs);
    if (auto it = st.vjpCache.find(key); it != st.vjpCache.end()) {
        return it->second;
    }
    brokernel::CompileResult::VjpOptions vopts;
    vopts.store_params = diffStores;
    vopts.knob_names = diffKnobs;
    vopts.grid_dim = gridDim;
    vopts.max_loop_iters = maxLoopIters;
    vopts.subgroup_reduce_knobs = subgroupReduceKnobs;
    auto compiled = std::make_shared<brokernel::CompileResult>(modRes.compile_vjp(fnName, vopts));
    if (!compiled->ok || compiled->kernels.empty()) {
        if (err) *err = compiled->error_message();
        return nullptr;
    }
    std::shared_ptr<const brokernel::CompileResult> res = compiled;
    brokernel::api::registerModuleDerivedResult(modJs, res);
    st.vjpCache.emplace(key, res);
    return res;
}

} // namespace

Value js_tapeKernel(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.kernel");
    if (args.size() < 4 || !ev::isString(args[1]) || !ev::isObject(args[3])) {
        return ev::throwTypeError("DiffTape.kernel: expects (module, fnName, gridShape, argsArray, opts?)");
    }
    auto modRes = brokernel::api::moduleResultOf(args[0]);
    if (!modRes) return ev::throwTypeError("DiffTape.kernel: argument 0 must be a KernelModule");
    const std::string fnName = ev::toUtf8(args[1]);
    const brokernel::CompiledKernel* fwdKernel = modRes->find_kernel(fnName);
    if (!fwdKernel || fwdKernel->stage != brokernel::Stage::Compute || fwdKernel->grid_dim == 0 ||
        !fwdKernel->return_type.is_void()) {
        return ev::throwError("DiffTape.kernel: '" + fnName + "' must be a void @kernel @grid(D) compute kernel");
    }

    brokernel::GridShape shape;
    if (!parseKernelTensorGridShape(args[2], fwdKernel->grid_dim, shape)) {
        return ev::throwRangeError("DiffTape.kernel: invalid gridShape");
    }

    std::vector<const brokernel::KernelParamInfo*> passed;
    std::vector<size_t> writeParamIndices;
    for (const auto& p : fwdKernel->params) {
        if (!brokernel::is_bound_param(p.role)) {
            if (p.role == brokernel::ParamRole::Store && p.access == brokernel::AccessMode::Write) {
                writeParamIndices.push_back(passed.size());
            }
            passed.push_back(&p);
        }
    }

    ev::Persistent jsArgsArr(args[3]);
    const Value lenV = ev::getProperty(jsArgsArr.get(), "length");
    if (!ev::isNumber(lenV)) return ev::throwTypeError("DiffTape.kernel: args must be an array");
    const size_t nGiven = static_cast<size_t>(ev::toDouble(lenV));

    const bool autoAllocOut = (nGiven + 1 == passed.size() && writeParamIndices.size() == 1 &&
                               writeParamIndices[0] == passed.size() - 1);
    if (!autoAllocOut && nGiven != passed.size()) {
        return ev::throwTypeError("DiffTape.kernel: '" + fnName + "' expects " + std::to_string(passed.size()) +
                                  " argument(s) (or omit the single trailing write_store output)");
    }

    std::vector<KernelArgSpec> specs(passed.size());
    std::vector<KernelDispatchItem> dispatchItems(passed.size());
    brotensor::Device activeDev = st->lastDevice;
    int refRows = static_cast<int>(shape.total_points());
    int refCols = 1;
    bool hasRefShape = false;

    for (size_t i = 0; i < nGiven; ++i) {
        const brokernel::KernelParamInfo& p = *passed[i];
        specs[i].paramName = p.name;
        const Value av = ev::getElement(jsArgsArr.get(), static_cast<uint32_t>(i));
        if (p.role == brokernel::ParamRole::Store || p.role == brokernel::ParamRole::Stencil) {
            brotensor::Tensor* t = requireTapeTensor(av, "DiffTape.kernel");
            const bool isWrite = (p.access == brokernel::AccessMode::Write);
            specs[i].isTensor = true;
            specs[i].isWriteStore = isWrite;
            specs[i].slot = st->ensureSlot(av, t);
            dispatchItems[i].tensor = t;
            activeDev = t->device;
            st->lastDevice = activeDev;
            if (!isWrite && !hasRefShape && t->size() == static_cast<int>(shape.total_points())) {
                refRows = t->rows;
                refCols = t->cols;
                hasRefShape = true;
            }
        } else {
            specs[i].scalarArg = makeKernelScalarOrVecArg(p, av, "DiffTape.kernel");
            dispatchItems[i].scalarArg = specs[i].scalarArg;
        }
    }

    bool hasOptOutShape = false;
    int optOutRows = 0;
    int optOutCols = 0;
    std::vector<std::string> diffStores;
    std::vector<std::string> diffKnobs;
    bool explicitStores = false;
    bool explicitKnobs = false;
    uint32_t maxLoopIters = 256;
    bool subgroupReduceKnobs = true;
    if (args.size() >= 5 && ev::isObject(args[4])) {
        const ev::Options opts(args[4], "DiffTape.kernel",
                               {"stores", "knobs", "outShape", "maxLoopIters", "subgroupReduceKnobs"});
        maxLoopIters = static_cast<uint32_t>(std::clamp(readOptInt(opts, "maxLoopIters", 256), 1, 65536));
        subgroupReduceKnobs = readOptBool(opts, "subgroupReduceKnobs", true);
        const Value sv = opts.get("stores");
        if (!ev::isUndefined(sv) && !ev::isNull(sv)) {
            explicitStores = true;
            if (!readStringArray(sv, diffStores, "DiffTape.kernel(opts.stores)")) return ev::undefined();
        }
        const Value kv = opts.get("knobs");
        if (!ev::isUndefined(kv) && !ev::isNull(kv)) {
            explicitKnobs = true;
            if (!readStringArray(kv, diffKnobs, "DiffTape.kernel(opts.knobs)")) return ev::undefined();
        }
        const Value osv = opts.get("outShape");
        if (!ev::isUndefined(osv) && !ev::isNull(osv)) {
            if (!ev::isObject(osv)) {
                return ev::throwTypeError("DiffTape.kernel: opts.outShape must be [rows, cols]");
            }
            ev::Persistent oarr(osv);
            const Value olen = ev::getProperty(oarr.get(), "length");
            if (!ev::isNumber(olen) || static_cast<uint32_t>(ev::toDouble(olen)) != 2u) {
                return ev::throwTypeError("DiffTape.kernel: opts.outShape must be [rows, cols]");
            }
            optOutRows = static_cast<int>(ev::toDouble(ev::getElement(oarr.get(), 0)));
            optOutCols = static_cast<int>(ev::toDouble(ev::getElement(oarr.get(), 1)));
            if (optOutRows <= 0 || optOutCols <= 0) {
                return ev::throwRangeError("DiffTape.kernel: opts.outShape dimensions must be > 0");
            }
            hasOptOutShape = true;
        }
    }

    Value returnOutVal = ev::undefined();
    if (autoAllocOut) {
        const size_t wi = writeParamIndices[0];
        const uint32_t elemLanes = std::max<uint32_t>(1u, passed[wi]->type.elem_lanes);
        int outRows = static_cast<int>(shape.total_points());
        int outCols = static_cast<int>(elemLanes);
        if (elemLanes == 1u && hasRefShape) {
            outRows = refRows;
            outCols = refCols;
        }
        if (hasOptOutShape) {
            outRows = optOutRows;
            outCols = optOutCols;
        }
        brotensor::Tensor* outPtr = nullptr;
        returnOutVal = st->allocArenaOutput(activeDev, outRows, outCols, brotensor::Dtype::FP32, outPtr);
        specs[wi].isTensor = true;
        specs[wi].isWriteStore = true;
        specs[wi].paramName = passed[wi]->name;
        specs[wi].slot = st->ensureSlot(returnOutVal, outPtr);
        dispatchItems[wi].tensor = outPtr;
    } else if (!writeParamIndices.empty()) {
        returnOutVal = st->slots[specs[writeParamIndices[0]].slot].valueJs.get();
    }

    std::string err;
    if (!dispatchCompiledKernelOnTensors(*fwdKernel, shape, dispatchItems, false, &err)) {
        return ev::throwError("DiffTape.kernel: forward dispatch failed: " + err);
    }

    std::vector<int> diffStoreSlots;
    if (!explicitStores) {
        for (const auto& sp : specs) {
            if (sp.isTensor && !sp.isWriteStore && sp.slot >= 0 && st->slots[sp.slot].requiresGrad) {
                diffStores.push_back(sp.paramName);
                diffStoreSlots.push_back(sp.slot);
            }
        }
    } else {
        for (const auto& sname : diffStores) {
            int foundSlot = -1;
            for (const auto& sp : specs) {
                if (sp.isTensor && !sp.isWriteStore && sp.paramName == sname) {
                    foundSlot = sp.slot;
                    break;
                }
            }
            if (foundSlot < 0) {
                return ev::throwError("DiffTape.kernel: opts.stores entry '" + sname + "' not found");
            }
            st->slots[foundSlot].requiresGrad = true;
            diffStoreSlots.push_back(foundSlot);
        }
    }

    const int knobGroupIdx = st->findKnobGroup(modRes.get());
    std::vector<int> knobLocalIndices;
    std::vector<uint32_t> knobDims;
    if (!explicitKnobs && knobGroupIdx >= 0) {
        const auto& kg = st->knobGroups[knobGroupIdx];
        for (size_t i = 0; i < kg.names.size(); ++i) {
            diffKnobs.push_back(kg.names[i]);
            knobLocalIndices.push_back(static_cast<int>(i));
            knobDims.push_back(kg.dims[i]);
        }
    } else if (explicitKnobs && knobGroupIdx >= 0) {
        const auto& kg = st->knobGroups[knobGroupIdx];
        for (const auto& kn : diffKnobs) {
            int idx = -1;
            uint32_t dim = 1u;
            for (size_t i = 0; i < kg.names.size(); ++i) {
                if (kg.names[i] == kn) { idx = static_cast<int>(i); dim = kg.dims[i]; break; }
            }
            if (idx < 0) {
                float tmp[4]{};
                uint32_t qd = 0;
                if (brokernel::api::getModuleKnobFloats(args[0], kn, tmp, qd) && qd >= 1u && qd <= 4u) dim = qd;
            }
            knobLocalIndices.push_back(idx);
            knobDims.push_back(dim);
        }
    } else if (explicitKnobs) {
        for (const auto& kn : diffKnobs) {
            float tmp[4]{};
            uint32_t qd = 1u;
            if (!brokernel::api::getModuleKnobFloats(args[0], kn, tmp, qd) || qd < 1u || qd > 4u) qd = 1u;
            knobLocalIndices.push_back(-1);
            knobDims.push_back(qd);
        }
    }

    const bool needsVjp = (!diffStores.empty() || !diffKnobs.empty());
    if (st->recording && (needsVjp || st->compiling)) {
        std::shared_ptr<const brokernel::CompileResult> vjpRes;
        if (needsVjp) {
            for (size_t wi : writeParamIndices) st->slots[specs[wi].slot].requiresGrad = true;
            vjpRes = getOrCompileVjp(*st, args[0], *modRes, fnName, fwdKernel->grid_dim, diffStores, diffKnobs,
                                     maxLoopIters, reduces(subgroupReduceKnobs, activeDev), &err);
            if (!vjpRes) {
                return ev::throwError("DiffTape.kernel: compile_vjp('" + fnName + "') failed: " + err);
            }
        }
        TapeOp op;
        op.kind = OpKind::KernelStep;
        op.outSlot = writeParamIndices.empty() ? -1 : specs[writeParamIndices[0]].slot;
        op.gridShape = shape;
        op.kernelArgs = std::move(specs);
        op.diffStoreSlots = std::move(diffStoreSlots);
        op.fwdRes = modRes;
        op.fwdKernel = fwdKernel;
        op.vjpRes = vjpRes;
        op.vjpKernel = vjpRes ? &vjpRes->kernels[0] : nullptr;
        op.knobGroupIndex = knobGroupIdx;
        op.knobLocalIndices = std::move(knobLocalIndices);
        op.knobDims = std::move(knobDims);
        st->ops.push_back(std::move(op));
    }
    return returnOutVal;
}

Value js_tapeKernelLoss(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.kernelLoss");
    if (args.size() < 4 || !ev::isString(args[1]) || !ev::isObject(args[3])) {
        return ev::throwTypeError("DiffTape.kernelLoss: expects (module, fnName, gridShape, argsArray, opts?)");
    }
    auto modRes = brokernel::api::moduleResultOf(args[0]);
    if (!modRes) return ev::throwTypeError("DiffTape.kernelLoss: argument 0 must be a KernelModule");
    const std::string fnName = ev::toUtf8(args[1]);

    uint32_t reqGdim = 1;
    if (ev::isObject(args[2])) {
        const Value gl = ev::getProperty(args[2], "length");
        if (ev::isNumber(gl)) {
            const uint32_t n = static_cast<uint32_t>(ev::toDouble(gl));
            if (n >= 1 && n <= 3) reqGdim = n;
        }
    }
    brokernel::GridShape shape;
    if (!parseKernelTensorGridShape(args[2], reqGdim, shape)) {
        return ev::throwRangeError("DiffTape.kernelLoss: invalid gridShape");
    }

    const std::string sumKey =
        std::to_string(reinterpret_cast<uintptr_t>(modRes.get())) + "|" + fnName + "|" + std::to_string(reqGdim);
    std::shared_ptr<const brokernel::CompileResult> sumRes;
    if (auto it = st->sumCache.find(sumKey); it != st->sumCache.end()) {
        sumRes = it->second;
    } else {
        auto compiled = std::make_shared<brokernel::CompileResult>(modRes->compile_grid_sum(fnName, reqGdim));
        if (!compiled->ok || compiled->kernels.empty()) {
            return ev::throwError("DiffTape.kernelLoss: compile_grid_sum('" + fnName + "') failed: " +
                                  compiled->error_message());
        }
        sumRes = compiled;
        brokernel::api::registerModuleDerivedResult(args[0], sumRes);
        st->sumCache.emplace(sumKey, sumRes);
    }
    const brokernel::CompiledKernel& sumKernel = sumRes->kernels[0];

    std::vector<const brokernel::KernelParamInfo*> passed;
    for (const auto& p : sumKernel.params) {
        if (!brokernel::is_bound_param(p.role)) passed.push_back(&p);
    }
    const size_t primalCount = passed.empty() ? 0 : passed.size() - 1;

    ev::Persistent jsArgsArr(args[3]);
    const Value lenV = ev::getProperty(jsArgsArr.get(), "length");
    if (!ev::isNumber(lenV) || static_cast<size_t>(ev::toDouble(lenV)) != primalCount) {
        return ev::throwTypeError("DiffTape.kernelLoss: '" + fnName + "' expects " + std::to_string(primalCount) +
                                  " argument(s)");
    }

    std::vector<KernelArgSpec> specs(primalCount);
    std::vector<KernelDispatchItem> dispatchItems(passed.size());
    brotensor::Device activeDev = st->lastDevice;
    for (size_t i = 0; i < primalCount; ++i) {
        const brokernel::KernelParamInfo& p = *passed[i];
        specs[i].paramName = p.name;
        const Value av = ev::getElement(jsArgsArr.get(), static_cast<uint32_t>(i));
        if (p.role == brokernel::ParamRole::Store || p.role == brokernel::ParamRole::Stencil) {
            brotensor::Tensor* t = requireTapeTensor(av, "DiffTape.kernelLoss");
            specs[i].isTensor = true;
            specs[i].slot = st->ensureSlot(av, t);
            dispatchItems[i].tensor = t;
            activeDev = t->device;
            st->lastDevice = activeDev;
        } else {
            specs[i].scalarArg = makeKernelScalarOrVecArg(p, av, "DiffTape.kernelLoss");
            dispatchItems[i].scalarArg = specs[i].scalarArg;
        }
    }

    brotensor::Tensor outSum = brotensor::Tensor::zeros_on(activeDev, 1, 1, brotensor::Dtype::FP32);
    dispatchItems[primalCount].tensor = &outSum;

    std::string err;
    if (!dispatchCompiledKernelOnTensors(sumKernel, shape, dispatchItems, false, &err)) {
        return ev::throwError("DiffTape.kernelLoss: forward reduction failed: " + err);
    }
    const float lossVal = outSum.to_host_vector()[0];

    std::vector<std::string> diffStores;
    std::vector<int> diffStoreSlots;
    for (const auto& sp : specs) {
        if (sp.isTensor && sp.slot >= 0 && st->slots[sp.slot].requiresGrad) {
            diffStores.push_back(sp.paramName);
            diffStoreSlots.push_back(sp.slot);
        }
    }
    const int knobGroupIdx = st->findKnobGroup(modRes.get());
    std::vector<std::string> diffKnobs;
    std::vector<int> knobLocalIndices;
    std::vector<uint32_t> knobDims;
    if (knobGroupIdx >= 0) {
        const auto& kg = st->knobGroups[knobGroupIdx];
        for (size_t i = 0; i < kg.names.size(); ++i) {
            diffKnobs.push_back(kg.names[i]);
            knobLocalIndices.push_back(static_cast<int>(i));
            knobDims.push_back(kg.dims[i]);
        }
    }

    uint32_t maxLoopIters = 256;
    bool subgroupReduceKnobs = true;
    if (args.size() >= 5 && ev::isObject(args[4])) {
        const ev::Options opts(args[4], "DiffTape.kernelLoss", {"maxLoopIters", "subgroupReduceKnobs"});
        maxLoopIters = static_cast<uint32_t>(std::clamp(readOptInt(opts, "maxLoopIters", 256), 1, 65536));
        subgroupReduceKnobs = readOptBool(opts, "subgroupReduceKnobs", true);
    }

    const bool needsVjp = (!diffStores.empty() || !diffKnobs.empty());
    if (st->recording && (needsVjp || st->compiling)) {
        std::shared_ptr<const brokernel::CompileResult> vjpRes;
        if (needsVjp) {
            vjpRes = getOrCompileVjp(*st, args[0], *modRes, fnName, sumKernel.grid_dim, diffStores, diffKnobs,
                                     maxLoopIters, reduces(subgroupReduceKnobs, activeDev), &err);
            if (!vjpRes) {
                return ev::throwError("DiffTape.kernelLoss: compile_vjp('" + fnName + "') failed: " + err);
            }
        }
        TapeOp op;
        op.kind = OpKind::KernelLoss;
        op.gridShape = shape;
        op.kernelArgs = std::move(specs);
        op.diffStoreSlots = std::move(diffStoreSlots);
        op.fwdRes = sumRes;
        op.fwdKernel = &sumRes->kernels[0];
        op.vjpRes = vjpRes;
        op.vjpKernel = vjpRes ? &vjpRes->kernels[0] : nullptr;
        op.knobGroupIndex = knobGroupIdx;
        op.knobLocalIndices = std::move(knobLocalIndices);
        op.knobDims = std::move(knobDims);
        st->ops.push_back(std::move(op));
    }
    return ev::fromDouble(static_cast<double>(lossVal));
}

bool backwardKernelOp(DiffTapeState& st, const TapeOp& op, std::string* err) {
    if (!op.vjpKernel) return true;
    if (op.kind == OpKind::KernelStep) {
        bool anyOutGrad = false;
        for (const auto& sp : op.kernelArgs) {
            if (sp.isWriteStore && sp.slot >= 0 && st.slots[sp.slot].hasGrad) {
                anyOutGrad = true;
                break;
            }
        }
        if (!anyOutGrad) return true;
    }

    brotensor::Device dev = st.lastDevice;
    std::vector<KernelDispatchItem> vjpItems;
    std::vector<brotensor::Tensor> zeroCotangents;
    zeroCotangents.reserve(op.kernelArgs.size());

    for (const auto& sp : op.kernelArgs) {
        KernelDispatchItem item;
        if (sp.isTensor) {
            const Slot& s = st.slots[sp.slot];
            dev = s.value->device;
            if (op.kind == OpKind::KernelStep && sp.isWriteStore) {
                if (s.hasGrad) {
                    item.tensor = &st.slots[sp.slot].grad;
                } else {
                    zeroCotangents.push_back(
                        brotensor::Tensor::zeros_on(s.value->device, s.value->rows, s.value->cols, s.value->dtype));
                    item.tensor = &zeroCotangents.back();
                }
            } else {
                item.tensor = s.value;
            }
        } else {
            item.scalarArg = sp.scalarArg;
        }
        vjpItems.push_back(item);
    }

    if (op.kind == OpKind::KernelLoss) {
        KernelDispatchItem seedItem;
        seedItem.scalarArg = brokernel::KernelArg(st.lossScale);
        vjpItems.push_back(seedItem);
    }

    std::vector<brotensor::Tensor> dStoreBufs;
    dStoreBufs.reserve(op.diffStoreSlots.size());
    for (int slotId : op.diffStoreSlots) {
        const brotensor::Tensor* val = st.slots[slotId].value;
        dev = val->device;
        dStoreBufs.push_back(brotensor::Tensor::zeros_on(val->device, val->rows, val->cols, val->dtype));
    }
    for (auto& db : dStoreBufs) {
        KernelDispatchItem item;
        item.tensor = &db;
        vjpItems.push_back(item);
    }

    brotensor::Tensor dKnobsBuf;
    const bool hasKnobs = !op.knobLocalIndices.empty();
    uint32_t totalKnobFloats = 0;
    if (hasKnobs) {
        for (size_t ki = 0; ki < op.knobLocalIndices.size(); ++ki) {
            totalKnobFloats += (ki < op.knobDims.size() && op.knobDims[ki] >= 1u) ? op.knobDims[ki] : 1u;
        }
        dKnobsBuf = brotensor::Tensor::zeros_on(
            dev, static_cast<int>(totalKnobFloats), 1, brotensor::Dtype::FP32);
        KernelDispatchItem item;
        item.tensor = &dKnobsBuf;
        vjpItems.push_back(item);
    }

    if (!dispatchCompiledKernelOnTensors(*op.vjpKernel, op.gridShape, vjpItems, false, err)) {
        return false;
    }

    for (size_t di = 0; di < op.diffStoreSlots.size(); ++di) {
        st.accumulateGrad(op.diffStoreSlots[di], dStoreBufs[di]);
    }
    if (hasKnobs && op.knobGroupIndex >= 0) {
        // Defer GPU -> CPU readback until the single sync at the end of DiffTape.backward().
        PendingKnobGrad pkg;
        pkg.knobGroupIndex = op.knobGroupIndex;
        pkg.localIndices = op.knobLocalIndices;
        pkg.dims = op.knobDims;
        pkg.buf = std::move(dKnobsBuf);
        st.pendingKnobGrads.push_back(std::move(pkg));
    }
    return true;
}

} // namespace bro::bronze_host::diff_tape_detail
