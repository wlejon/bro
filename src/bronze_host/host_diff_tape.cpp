// Unified zero-copy reverse-mode differentiable tape (`bro.tensor.createTape()`)
// bridging brotensor neural ops and brokernel `.bk` physical simulation VJPs.

#include "bronze_host/host_diff_tape.h"
#include "bronze_host/host_diff_tape_internal.h"
#include "bronze_host/host_shared_tensor.h"

#include "embed/embed_object_builder.h"

#include <cmath>
#include <utility>

namespace bro::bronze_host::diff_tape_detail {

ev::HostClass g_tapeClass;

brotensor::Tensor* requireTapeTensor(Value v, const char* fnName) {
    brotensor::Tensor* t = brotensor::api::getTensorFromHandle(v);
    if (!t) ev::throwTypeError(std::string(fnName) + ": expected a GpuTensor");
    return t;
}

bool readStringArray(Value v, std::vector<std::string>& out, const char* errPrefix) {
    if (ev::isString(v)) {
        out.push_back(ev::toUtf8(v));
        return true;
    }
    if (!ev::isObject(v)) {
        ev::throwTypeError(std::string(errPrefix) + ": expected a string or array of strings");
        return false;
    }
    ev::Persistent arr(v);
    const Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) {
        ev::throwTypeError(std::string(errPrefix) + ": expected an array of strings");
        return false;
    }
    const double rawLen = ev::toDouble(lenV);
    if (!std::isfinite(rawLen) || rawLen < 0.0 || rawLen > 65536.0) {
        ev::throwRangeError(std::string(errPrefix) + ": invalid array length");
        return false;
    }
    const uint32_t n = static_cast<uint32_t>(rawLen);
    out.reserve(out.size() + n);
    for (uint32_t i = 0; i < n; ++i) {
        const Value el = ev::getElement(arr.get(), i);
        if (!ev::isString(el)) {
            ev::throwTypeError(std::string(errPrefix) + ": array elements must be strings");
            return false;
        }
        out.push_back(ev::toUtf8(el));
    }
    return true;
}

DiffTapeState* tapeOf(Value self, const char* fnName) {
    auto* st = static_cast<DiffTapeState*>(g_tapeClass.unwrap(self));
    if (!st) ev::throwTypeError(std::string(fnName) + ": invalid DiffTape receiver");
    return st;
}

void DiffTapeState::resetForward() {
    ops.clear();
    slots.clear();
    slotByPtr.clear();
    pendingKnobGrads.clear();
    arenaCursor = 0;
}

void DiffTapeState::zeroGrads() {
    pendingKnobGrads.clear();
    for (auto& p : params) {
        if (p.grad) p.grad->zero();
    }
    for (auto& kg : knobGroups) {
        std::fill(kg.grads.begin(), kg.grads.end(), 0.0f);
    }
}

int DiffTapeState::ensureSlot(Value jsVal, brotensor::Tensor* ptr, bool forceRequiresGrad) {
    if (!ptr) return -1;
    lastDevice = ptr->device;
    if (auto it = slotByPtr.find(ptr); it != slotByPtr.end()) {
        if (forceRequiresGrad) slots[it->second].requiresGrad = true;
        return it->second;
    }
    const int id = static_cast<int>(slots.size());
    Slot s;
    s.valueJs.set(jsVal);
    s.value = ptr;
    s.requiresGrad = forceRequiresGrad || (paramIndexByPtr.find(ptr) != paramIndexByPtr.end());
    slots.push_back(std::move(s));
    slotByPtr.emplace(ptr, id);
    return id;
}

Value DiffTapeState::allocArenaOutput(brotensor::Device dev, int rows, int cols, brotensor::Dtype dt,
                                      brotensor::Tensor*& outPtr) {
    lastDevice = dev;
    if (arenaCursor < arena.size()) {
        Value existing = arena[arenaCursor].get();
        brotensor::Tensor* t = brotensor::api::getTensorFromHandle(existing);
        if (t && t->device == dev) {
            t->resize(rows, cols, dt);
            outPtr = t;
            ++arenaCursor;
            return existing;
        }
        Value fresh = brotensor::api::createGpuTensorValue(brotensor::Tensor::empty_on(dev, rows, cols, dt));
        arena[arenaCursor].set(fresh);
        outPtr = brotensor::api::getTensorFromHandle(fresh);
        ++arenaCursor;
        return fresh;
    }
    Value fresh = brotensor::api::createGpuTensorValue(brotensor::Tensor::empty_on(dev, rows, cols, dt));
    arena.emplace_back(fresh);
    outPtr = brotensor::api::getTensorFromHandle(fresh);
    ++arenaCursor;
    return fresh;
}

void DiffTapeState::accumulateGrad(int slotId, const brotensor::Tensor& contrib) {
    if (slotId < 0 || slotId >= static_cast<int>(slots.size())) return;
    Slot& s = slots[slotId];
    if (!s.requiresGrad) return;
    if (!s.hasGrad) {
        s.grad = contrib.clone();
        s.hasGrad = true;
    } else {
        brotensor::add_inplace(s.grad, contrib);
    }
}

void DiffTapeState::accumulateScaledGrad(int slotId, const brotensor::Tensor& contrib, float alpha) {
    if (slotId < 0 || slotId >= static_cast<int>(slots.size())) return;
    Slot& s = slots[slotId];
    if (!s.requiresGrad) return;
    if (!s.hasGrad) {
        s.grad = contrib.clone();
        brotensor::scale_inplace(s.grad, alpha);
        s.hasGrad = true;
    } else {
        brotensor::axpby_inplace(s.grad, contrib, 1.0f, alpha);
    }
}

int DiffTapeState::findKnobGroup(const brokernel::CompileResult* res) const {
    auto it = knobGroupByMod.find(res);
    return it != knobGroupByMod.end() ? it->second : -1;
}

bool DiffTapeState::runBackwardRange(int fromOpInclusive, int toOpInclusive, std::string* err) {
    for (int i = fromOpInclusive; i >= toOpInclusive; --i) {
        // Copy out op reference safely: customBackward (e.g. checkpoint/fixedPoint) may push & pop ops beyond i.
        const TapeOp op = ops[static_cast<size_t>(i)];
        switch (op.kind) {
            case OpKind::MseLoss: {
                if (op.in0 < 0 || !slots[op.in0].requiresGrad) break;
                const brotensor::Tensor& pred = *slots[op.in0].value;
                brotensor::Tensor dPred = brotensor::Tensor::empty_on(pred.device, pred.rows, pred.cols, pred.dtype);
                brotensor::mse_vec_backward(pred, *op.targetPtr, dPred);
                if (lossScale != 1.0f) brotensor::scale_inplace(dPred, lossScale);
                accumulateGrad(op.in0, dPred);
                break;
            }
            case OpKind::SoftmaxXentLoss: {
                if (op.in0 >= 0 && slots[op.in0].requiresGrad) accumulateScaledGrad(op.in0, op.cachedGrad, lossScale);
                break;
            }
            case OpKind::CharbonnierLoss:
            case OpKind::MaskedMseLoss:
            case OpKind::CachedGradLoss: {
                if (op.in0 >= 0 && slots[op.in0].requiresGrad) accumulateScaledGrad(op.in0, op.cachedGrad, lossScale);
                if (op.in1 >= 0 && slots[op.in1].requiresGrad) accumulateScaledGrad(op.in1, op.cachedGrad, -lossScale);
                break;
            }
            case OpKind::AsymmetricGradLoss: {
                if (op.in0 >= 0 && slots[op.in0].requiresGrad) accumulateScaledGrad(op.in0, op.cachedGrad, lossScale);
                if (op.in1 >= 0 && slots[op.in1].requiresGrad && op.hasCachedGrad1) {
                    accumulateScaledGrad(op.in1, op.cachedGrad1, lossScale);
                }
                break;
            }
            case OpKind::Linear: {
                if (op.outSlot < 0 || !slots[op.outSlot].hasGrad) break;
                const brotensor::Tensor& dY = slots[op.outSlot].grad;
                const brotensor::Tensor& W = *slots[op.in0].value;
                const brotensor::Tensor& X = *slots[op.in2].value;
                brotensor::Tensor dX = brotensor::Tensor::empty_on(X.device, X.rows, X.cols, X.dtype);
                brotensor::Tensor dW = brotensor::Tensor::zeros_on(W.device, W.rows, W.cols, W.dtype);
                brotensor::Tensor dB = brotensor::Tensor::zeros_on(W.device, W.rows, 1, X.dtype);
                if (op.linearBatched) brotensor::linear_backward_batched(W, X, dY, dX, dW, dB);
                else brotensor::linear_backward(W, X, dY, dX, dW, dB);
                accumulateGrad(op.in0, dW);
                if (op.hasBias && op.in1 >= 0) accumulateGrad(op.in1, dB);
                accumulateGrad(op.in2, dX);
                break;
            }
            case OpKind::Relu:
            case OpKind::Tanh:
            case OpKind::Sigmoid:
            case OpKind::Silu:
            case OpKind::Gelu: {
                if (op.outSlot < 0 || !slots[op.outSlot].hasGrad) break;
                const brotensor::Tensor& dY = slots[op.outSlot].grad;
                const brotensor::Tensor& X = *slots[op.in0].value;
                const brotensor::Tensor& Y = *slots[op.outSlot].value;
                brotensor::Tensor dX = brotensor::Tensor::empty_on(X.device, X.rows, X.cols, X.dtype);
                if (op.kind == OpKind::Relu) brotensor::relu_backward(X, dY, dX);
                else if (op.kind == OpKind::Tanh) brotensor::tanh_backward(Y, dY, dX);
                else if (op.kind == OpKind::Sigmoid) brotensor::sigmoid_backward(Y, dY, dX);
                else if (op.kind == OpKind::Silu) brotensor::silu_backward(X, dY, dX);
                else brotensor::gelu_backward(X, dY, dX);
                accumulateGrad(op.in0, dX);
                break;
            }
            case OpKind::Add: {
                if (op.outSlot < 0 || !slots[op.outSlot].hasGrad) break;
                const brotensor::Tensor& dY = slots[op.outSlot].grad;
                accumulateGrad(op.in0, dY);
                accumulateGrad(op.in1, dY);
                break;
            }
            case OpKind::Sub: {
                if (op.outSlot < 0 || !slots[op.outSlot].hasGrad) break;
                const brotensor::Tensor& dY = slots[op.outSlot].grad;
                accumulateGrad(op.in0, dY);
                accumulateScaledGrad(op.in1, dY, -1.0f);
                break;
            }
            case OpKind::Mul: {
                if (op.outSlot < 0 || !slots[op.outSlot].hasGrad) break;
                const brotensor::Tensor& dY = slots[op.outSlot].grad;
                if (slots[op.in0].requiresGrad) {
                    brotensor::Tensor dA = dY.clone();
                    brotensor::mul_inplace(dA, *slots[op.in1].value);
                    accumulateGrad(op.in0, dA);
                }
                if (slots[op.in1].requiresGrad) {
                    brotensor::Tensor dB = dY.clone();
                    brotensor::mul_inplace(dB, *slots[op.in0].value);
                    accumulateGrad(op.in1, dB);
                }
                break;
            }
            case OpKind::Scale: {
                if (op.outSlot < 0 || !slots[op.outSlot].hasGrad) break;
                accumulateScaledGrad(op.in0, slots[op.outSlot].grad, op.scalar);
                break;
            }
            case OpKind::KernelStep:
            case OpKind::KernelLoss: {
                if (!backwardKernelOp(*this, op, err)) return false;
                break;
            }
            case OpKind::SplatRender: {
                if (!backwardSplatRenderOp(*this, op, err)) return false;
                break;
            }
            case OpKind::ModalSynth: {
                if (!backwardModalSynthOp(*this, op, err)) return false;
                break;
            }
            case OpKind::RmsNorm:
            case OpKind::LayerNorm:
            case OpKind::LoraLinear:
            case OpKind::CustomBackward: {
                if (op.customBackward && !op.customBackward(*this, op, err)) return false;
                break;
            }
        }
    }
    return true;
}

void DiffTapeState::syncParamGradsFromSlots() {
    for (auto& p : params) {
        if (auto it = slotByPtr.find(p.tensor); it != slotByPtr.end()) {
            const Slot& s = slots[it->second];
            if (s.hasGrad && p.grad) *p.grad = s.grad.clone();
        }
    }
}

void DiffTapeState::flushKnobGrads() {
    brotensor::sync(lastDevice);
    for (const PendingKnobGrad& pkg : pendingKnobGrads) {
        if (pkg.knobGroupIndex < 0 || pkg.knobGroupIndex >= static_cast<int>(knobGroups.size())) {
            continue;
        }
        const std::vector<float> dk = pkg.buf.to_host_vector();
        KnobGroup& kg = knobGroups[pkg.knobGroupIndex];
        uint32_t cursor = 0;
        for (size_t ki = 0; ki < pkg.localIndices.size(); ++ki) {
            const uint32_t dim = (ki < pkg.dims.size() && pkg.dims[ki] >= 1u) ? pkg.dims[ki] : 1u;
            const int localIdx = pkg.localIndices[ki];
            if (localIdx >= 0 && localIdx < static_cast<int>(kg.offsets.size())) {
                const uint32_t off = kg.offsets[localIdx];
                for (uint32_t c = 0; c < dim && (cursor + c) < dk.size() && (off + c) < kg.grads.size(); ++c) {
                    kg.grads[off + c] += dk[cursor + c];
                }
            }
            cursor += dim;
        }
    }
    pendingKnobGrads.clear();
}

bool DiffTapeState::stepKnobsAdam(float lr, float beta1, float beta2, float eps, std::string* err) {
    const float bc1 = 1.0f - std::pow(beta1, static_cast<float>(adamStepCount));
    const float bc2 = 1.0f - std::pow(beta2, static_cast<float>(adamStepCount));
    for (auto& kg : knobGroups) {
        std::vector<brokernel::api::FloatKnobOverride> updates;
        updates.reserve(kg.names.size());
        for (size_t i = 0; i < kg.names.size(); ++i) {
            float cur[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            uint32_t dim = 0;
            if (!brokernel::api::getModuleKnobFloats(kg.modJs.get(), kg.names[i], cur, dim) || dim != kg.dims[i]) {
                continue;
            }
            const uint32_t off = kg.offsets[i];
            brokernel::api::FloatKnobOverride ov;
            ov.name = kg.names[i];
            ov.dim = dim;
            for (uint32_t c = 0; c < dim; ++c) {
                const float g = kg.grads[off + c];
                kg.m[off + c] = beta1 * kg.m[off + c] + (1.0f - beta1) * g;
                kg.v[off + c] = beta2 * kg.v[off + c] + (1.0f - beta2) * g * g;
                ov.vals[c] = cur[c] - lr * (kg.m[off + c] / bc1) / (std::sqrt(kg.v[off + c] / bc2) + eps);
            }
            updates.push_back(std::move(ov));
        }
        if (!updates.empty() && !brokernel::api::setModuleKnobFloats(kg.modJs.get(), updates, err)) {
            return false;
        }
    }
    return true;
}

bool DiffTapeState::stepKnobsSgd(float lr, float momentum, std::string* err) {
    for (auto& kg : knobGroups) {
        std::vector<brokernel::api::FloatKnobOverride> updates;
        updates.reserve(kg.names.size());
        for (size_t i = 0; i < kg.names.size(); ++i) {
            float cur[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            uint32_t dim = 0;
            if (!brokernel::api::getModuleKnobFloats(kg.modJs.get(), kg.names[i], cur, dim) || dim != kg.dims[i]) {
                continue;
            }
            const uint32_t off = kg.offsets[i];
            brokernel::api::FloatKnobOverride ov;
            ov.name = kg.names[i];
            ov.dim = dim;
            for (uint32_t c = 0; c < dim; ++c) {
                kg.velocity[off + c] = momentum * kg.velocity[off + c] + kg.grads[off + c];
                ov.vals[c] = cur[c] - lr * kg.velocity[off + c];
            }
            updates.push_back(std::move(ov));
        }
        if (!updates.empty() && !brokernel::api::setModuleKnobFloats(kg.modJs.get(), updates, err)) {
            return false;
        }
    }
    return true;
}

Value DiffTapeState::registerLiveParam(const std::string& label, brotensor::Tensor&& initVal,
                                       std::function<void()> pullFn, std::function<void()> pushFn,
                                       brotensor::Tensor*& outPtr) {
    Value pVal = brotensor::api::createGpuTensorValue(std::move(initVal));
    brotensor::Tensor* t = brotensor::api::getTensorFromHandle(pVal);
    outPtr = t;
    if (paramIndexByPtr.find(t) == paramIndexByPtr.end()) {
        ParamEntry entry;
        entry.tensorJs.set(pVal);
        entry.tensor = t;
        Value gVal = brotensor::api::createGpuTensorValue(
            brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype));
        entry.gradJs.set(gVal);
        entry.grad = brotensor::api::getTensorFromHandle(gVal);
        entry.m = brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype);
        entry.v = brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype);
        entry.velocity = brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype);
        const int idx = static_cast<int>(params.size());
        params.push_back(std::move(entry));
        paramIndexByPtr.emplace(t, idx);
        lastDevice = t->device;
    }
    LiveBinding lb;
    lb.label = label;
    lb.paramJs.set(pVal);
    lb.paramTensor = t;
    lb.pullFromLive = std::move(pullFn);
    lb.pushToLive = std::move(pushFn);
    liveBindings.push_back(std::move(lb));
    return pVal;
}

void DiffTapeState::pullLiveBindings() {
    for (auto& lb : liveBindings) {
        if (lb.pullFromLive) lb.pullFromLive();
    }
}

void DiffTapeState::pushLiveBindings() {
    for (auto& lb : liveBindings) {
        if (lb.pushToLive) lb.pushToLive();
    }
}

double readOptDouble(Value opts, const char* key, double fallback) {
    if (!ev::isObject(opts)) return fallback;
    const Value v = ev::getProperty(opts, key);
    return ev::isNumber(v) ? ev::toDouble(v) : fallback;
}

int readOptInt(Value opts, const char* key, int fallback) {
    if (!ev::isObject(opts)) return fallback;
    const Value v = ev::getProperty(opts, key);
    return ev::isNumber(v) ? static_cast<int>(ev::toDouble(v)) : fallback;
}

bool readOptBool(Value opts, const char* key, bool fallback) {
    if (!ev::isObject(opts)) return fallback;
    const Value v = ev::getProperty(opts, key);
    return ev::isBool(v) ? ev::toBool(v) : fallback;
}

namespace {

Value js_tapeParam(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.param");
    if (args.empty()) return ev::throwTypeError("DiffTape.param: expects (tensor)");
    brotensor::Tensor* t = requireTapeTensor(args[0], "DiffTape.param");
    if (st->paramIndexByPtr.find(t) != st->paramIndexByPtr.end()) return args[0];
    try {
        ParamEntry entry;
        entry.tensorJs.set(args[0]);
        entry.tensor = t;
        Value gVal = brotensor::api::createGpuTensorValue(
            brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype));
        entry.gradJs.set(gVal);
        entry.grad = brotensor::api::getTensorFromHandle(gVal);
        entry.m = brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype);
        entry.v = brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype);
        entry.velocity = brotensor::Tensor::zeros_on(t->device, t->rows, t->cols, t->dtype);
        const int idx = static_cast<int>(st->params.size());
        st->params.push_back(std::move(entry));
        st->paramIndexByPtr.emplace(t, idx);
        st->lastDevice = t->device;
        return args[0];
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.param: ") + ex.what());
    }
}

Value js_tapeKnobs(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.knobs");
    if (args.size() < 2) return ev::throwTypeError("DiffTape.knobs: expects (module, knobNames)");
    auto modRes = brokernel::api::moduleResultOf(args[0]);
    if (!modRes) return ev::throwTypeError("DiffTape.knobs: argument 0 must be a KernelModule");
    if (!modRes->options.runtime_knobs) {
        return ev::throwError("DiffTape.knobs: module must be compiled with { runtimeKnobs: true }");
    }
    std::vector<std::string> names;
    if (!readStringArray(args[1], names, "DiffTape.knobs")) return ev::undefined();
    if (names.empty()) return ev::throwRangeError("DiffTape.knobs: knobNames must not be empty");

    std::vector<uint32_t> dims;
    dims.reserve(names.size());
    for (const auto& kname : names) {
        float vals[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        uint32_t dim = 0;
        if (!brokernel::api::getModuleKnobFloats(args[0], kname, vals, dim) || dim < 1u || dim > 4u) {
            return ev::throwError("DiffTape.knobs: unknown f32/vec2..4<f32> @knob '" + kname + "'");
        }
        dims.push_back(dim);
    }

    int gi = st->findKnobGroup(modRes.get());
    if (gi < 0) {
        KnobGroup g;
        g.modJs.set(args[0]);
        g.modKey = modRes.get();
        gi = static_cast<int>(st->knobGroups.size());
        st->knobGroups.push_back(std::move(g));
        st->knobGroupByMod.emplace(modRes.get(), gi);
    }
    KnobGroup& group = st->knobGroups[gi];
    for (size_t i = 0; i < names.size(); ++i) {
        if (std::find(group.names.begin(), group.names.end(), names[i]) == group.names.end()) {
            const uint32_t off = static_cast<uint32_t>(group.grads.size());
            const uint32_t dim = dims[i];
            group.names.push_back(names[i]);
            group.dims.push_back(dim);
            group.offsets.push_back(off);
            for (uint32_t c = 0; c < dim; ++c) {
                group.grads.push_back(0.0f);
                group.m.push_back(0.0f);
                group.v.push_back(0.0f);
                group.velocity.push_back(0.0f);
            }
        }
    }
    return self;
}

// DiffTape.compile records stepFn's forward ops only; calls that reset the
// recording or consume it would run against the compile trace.
bool rejectWhileCompiling(const DiffTapeState* st, const char* fnName) {
    if (!st || !st->compiling) return false;
    ev::throwError(std::string(fnName) + ": cannot be called inside a DiffTape.compile stepFn "
                   "(stepFn records forward ops and losses only)");
    return true;
}

Value js_tapeBegin(Value self, std::span<const Value>) {
    DiffTapeState* st = tapeOf(self, "DiffTape.begin");
    if (rejectWhileCompiling(st, "DiffTape.begin")) return ev::undefined();
    st->resetForward();
    return self;
}

Value js_tapeZeroGrad(Value self, std::span<const Value>) {
    DiffTapeState* st = tapeOf(self, "DiffTape.zeroGrad");
    if (rejectWhileCompiling(st, "DiffTape.zeroGrad")) return ev::undefined();
    st->zeroGrads();
    return self;
}

Value js_tapeGradOf(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.gradOf");
    if (args.empty()) return ev::throwTypeError("DiffTape.gradOf: expects (tensor)");
    brotensor::Tensor* t = requireTapeTensor(args[0], "DiffTape.gradOf");
    if (auto pit = st->paramIndexByPtr.find(t); pit != st->paramIndexByPtr.end()) {
        return st->params[pit->second].gradJs.get();
    }
    if (auto sit = st->slotByPtr.find(t); sit != st->slotByPtr.end()) {
        const Slot& s = st->slots[sit->second];
        if (s.hasGrad) return brotensor::api::createGpuTensorValue(s.grad.clone());
    }
    return ev::null();
}

Value js_tapeKnobGrad(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.knobGrad");
    if (args.size() < 2 || !ev::isString(args[1])) {
        return ev::throwTypeError("DiffTape.knobGrad: expects (module, knobName)");
    }
    auto modRes = brokernel::api::moduleResultOf(args[0]);
    if (!modRes) return ev::throwTypeError("DiffTape.knobGrad: argument 0 must be a KernelModule");
    const int gi = st->findKnobGroup(modRes.get());
    if (gi < 0) return ev::fromDouble(0.0);
    const std::string name = ev::toUtf8(args[1]);
    const KnobGroup& g = st->knobGroups[gi];
    for (size_t i = 0; i < g.names.size(); ++i) {
        if (g.names[i] == name) {
            const uint32_t dim = g.dims[i];
            const uint32_t off = g.offsets[i];
            if (dim <= 1u) return ev::fromDouble(static_cast<double>(g.grads[off]));
            ev::Persistent arr(ev::makeArray(dim));
            for (uint32_t c = 0; c < dim; ++c) {
                arr.set(ev::setElement(arr.get(), c, ev::fromDouble(static_cast<double>(g.grads[off + c]))));
            }
            return arr.get();
        }
    }
    return ev::fromDouble(0.0);
}

Value js_tapeKnobValue(Value self, std::span<const Value> args) {
    tapeOf(self, "DiffTape.knobValue");
    if (args.size() < 2 || !ev::isString(args[1])) {
        return ev::throwTypeError("DiffTape.knobValue: expects (module, knobName)");
    }
    float vals[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    uint32_t dim = 0;
    if (!brokernel::api::getModuleKnobFloats(args[0], ev::toUtf8(args[1]), vals, dim) || dim < 1u) {
        return ev::undefined();
    }
    if (dim == 1u) return ev::fromDouble(static_cast<double>(vals[0]));
    ev::Persistent arr(ev::makeArray(dim));
    for (uint32_t c = 0; c < dim; ++c) {
        arr.set(ev::setElement(arr.get(), c, ev::fromDouble(static_cast<double>(vals[c]))));
    }
    return arr.get();
}

Value js_tapeLinear(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.linear");
    if (args.size() < 3) return ev::throwTypeError("DiffTape.linear: expects (W, bOrNull, X)");
    brotensor::Tensor* W = requireTapeTensor(args[0], "DiffTape.linear");
    brotensor::Tensor* X = requireTapeTensor(args[2], "DiffTape.linear");
    const bool hasBias = !ev::isNull(args[1]) && !ev::isUndefined(args[1]);
    brotensor::Tensor* b = hasBias ? requireTapeTensor(args[1], "DiffTape.linear") : nullptr;

    const bool isColVec = (X->cols == 1 && X->rows == W->cols);
    const bool isBatched = !isColVec && (X->cols == W->cols);
    if (!isColVec && !isBatched) {
        return ev::throwRangeError("DiffTape.linear: incompatible shapes W=(" + std::to_string(W->rows) + "," +
                                   std::to_string(W->cols) + ") and X=(" + std::to_string(X->rows) + "," +
                                   std::to_string(X->cols) + ")");
    }
    if (hasBias && (b->rows != W->rows || b->cols != 1)) {
        return ev::throwRangeError("DiffTape.linear: bias must have shape (" + std::to_string(W->rows) + ", 1)");
    }

    try {
        const int wSlot = st->ensureSlot(args[0], W);
        const int bSlot = hasBias ? st->ensureSlot(args[1], b) : -1;
        const int xSlot = st->ensureSlot(args[2], X);
        const bool reqGrad = st->slots[wSlot].requiresGrad || st->slots[xSlot].requiresGrad ||
                             (hasBias && st->slots[bSlot].requiresGrad);

        const int outRows = isBatched ? X->rows : W->rows;
        const int outCols = isBatched ? W->rows : 1;
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(W->device, outRows, outCols, X->dtype, outPtr);

        brotensor::Tensor zeroBias;
        const brotensor::Tensor* biasRef = b;
        if (!hasBias) {
            zeroBias = brotensor::Tensor::zeros_on(W->device, W->rows, 1, X->dtype);
            biasRef = &zeroBias;
        }
        if (isBatched) brotensor::linear_forward_batched(*W, *biasRef, *X, *outPtr);
        else brotensor::linear_forward(*W, *biasRef, *X, *outPtr);

        const int outSlot = st->ensureSlot(outVal, outPtr, reqGrad);
        if (st->recording) {
            TapeOp op;
            op.kind = OpKind::Linear;
            op.outSlot = outSlot;
            op.in0 = wSlot;
            op.in1 = bSlot;
            op.in2 = xSlot;
            op.linearBatched = isBatched;
            op.hasBias = hasBias;
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.linear: ") + ex.what());
    }
}

Value runUnaryAct(Value self, std::span<const Value> args, OpKind kind, const char* fnName) {
    DiffTapeState* st = tapeOf(self, fnName);
    if (args.empty()) return ev::throwTypeError(std::string(fnName) + ": expects (X)");
    brotensor::Tensor* X = requireTapeTensor(args[0], fnName);
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols, X->dtype, outPtr);
        switch (kind) {
            case OpKind::Relu: brotensor::relu_forward(*X, *outPtr); break;
            case OpKind::Tanh: brotensor::tanh_forward(*X, *outPtr); break;
            case OpKind::Sigmoid: brotensor::sigmoid_forward(*X, *outPtr); break;
            case OpKind::Silu: brotensor::silu_forward(*X, *outPtr); break;
            case OpKind::Gelu: brotensor::gelu_forward(*X, *outPtr); break;
            default: break;
        }
        const int outSlot = st->ensureSlot(outVal, outPtr, st->slots[xSlot].requiresGrad);
        if (st->recording) {
            TapeOp op;
            op.kind = kind;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string(fnName) + ": " + ex.what());
    }
}

Value js_tapeRelu(Value s, std::span<const Value> a) { return runUnaryAct(s, a, OpKind::Relu, "DiffTape.relu"); }
Value js_tapeTanh(Value s, std::span<const Value> a) { return runUnaryAct(s, a, OpKind::Tanh, "DiffTape.tanh"); }
Value js_tapeSigmoid(Value s, std::span<const Value> a) { return runUnaryAct(s, a, OpKind::Sigmoid, "DiffTape.sigmoid"); }
Value js_tapeSilu(Value s, std::span<const Value> a) { return runUnaryAct(s, a, OpKind::Silu, "DiffTape.silu"); }
Value js_tapeGelu(Value s, std::span<const Value> a) { return runUnaryAct(s, a, OpKind::Gelu, "DiffTape.gelu"); }

Value runBinaryOp(Value self, std::span<const Value> args, OpKind kind, const char* fnName) {
    DiffTapeState* st = tapeOf(self, fnName);
    if (args.size() < 2) return ev::throwTypeError(std::string(fnName) + ": expects (A, B)");
    brotensor::Tensor* A = requireTapeTensor(args[0], fnName);
    brotensor::Tensor* B = requireTapeTensor(args[1], fnName);
    if (A->rows != B->rows || A->cols != B->cols) {
        return ev::throwRangeError(std::string(fnName) + ": tensor shapes must match");
    }
    try {
        const int aSlot = st->ensureSlot(args[0], A);
        const int bSlot = st->ensureSlot(args[1], B);
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(A->device, A->rows, A->cols, A->dtype, outPtr);
        *outPtr = A->clone();
        if (kind == OpKind::Add) brotensor::add_inplace(*outPtr, *B);
        else if (kind == OpKind::Sub) brotensor::axpby_inplace(*outPtr, *B, 1.0f, -1.0f);
        else if (kind == OpKind::Mul) brotensor::mul_inplace(*outPtr, *B);
        const int outSlot = st->ensureSlot(outVal, outPtr, st->slots[aSlot].requiresGrad || st->slots[bSlot].requiresGrad);
        if (st->recording) {
            TapeOp op;
            op.kind = kind;
            op.outSlot = outSlot;
            op.in0 = aSlot;
            op.in1 = bSlot;
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string(fnName) + ": " + ex.what());
    }
}

Value js_tapeAdd(Value s, std::span<const Value> a) { return runBinaryOp(s, a, OpKind::Add, "DiffTape.add"); }
Value js_tapeSub(Value s, std::span<const Value> a) { return runBinaryOp(s, a, OpKind::Sub, "DiffTape.sub"); }
Value js_tapeMul(Value s, std::span<const Value> a) { return runBinaryOp(s, a, OpKind::Mul, "DiffTape.mul"); }

Value js_tapeScale(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.scale");
    if (args.size() < 2 || !ev::isNumber(args[1])) {
        return ev::throwTypeError("DiffTape.scale: expects (X, alpha)");
    }
    brotensor::Tensor* X = requireTapeTensor(args[0], "DiffTape.scale");
    const float alpha = static_cast<float>(ev::toDouble(args[1]));
    try {
        const int xSlot = st->ensureSlot(args[0], X);
        brotensor::Tensor* outPtr = nullptr;
        Value outVal = st->allocArenaOutput(X->device, X->rows, X->cols, X->dtype, outPtr);
        *outPtr = X->clone();
        brotensor::scale_inplace(*outPtr, alpha);
        const int outSlot = st->ensureSlot(outVal, outPtr, st->slots[xSlot].requiresGrad);
        if (st->recording) {
            TapeOp op;
            op.kind = OpKind::Scale;
            op.outSlot = outSlot;
            op.in0 = xSlot;
            op.scalar = alpha;
            st->ops.push_back(std::move(op));
        }
        return outVal;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.scale: ") + ex.what());
    }
}

Value js_tapeBackward(Value self, std::span<const Value>) {
    DiffTapeState* st = tapeOf(self, "DiffTape.backward");
    if (rejectWhileCompiling(st, "DiffTape.backward")) return ev::undefined();
    try {
        st->zeroGrads();
        for (auto& s : st->slots) s.hasGrad = false;
        std::string err;
        if (!st->ops.empty() && !st->runBackwardRange(static_cast<int>(st->ops.size()) - 1, 0, &err)) {
            return ev::throwError("DiffTape.backward: " + err);
        }
        st->syncParamGradsFromSlots();
        st->flushKnobGrads();
        return self;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.backward: ") + ex.what());
    }
}

Value js_tapeAdamStep(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.adamStep");
    if (rejectWhileCompiling(st, "DiffTape.adamStep")) return ev::undefined();
    const ev::Options opts(args.empty() ? ev::undefined() : args[0], "DiffTape.adamStep", {"lr", "beta1", "beta2", "eps"});
    const float lr = static_cast<float>(readOptDouble(opts, "lr", 1e-3));
    const float beta1 = static_cast<float>(readOptDouble(opts, "beta1", 0.9));
    const float beta2 = static_cast<float>(readOptDouble(opts, "beta2", 0.999));
    const float eps = static_cast<float>(readOptDouble(opts, "eps", 1e-8));
    ++st->adamStepCount;

    try {
        for (auto& p : st->params) {
            if (p.tensor && p.grad) {
                brotensor::adam_step(*p.tensor, *p.grad, p.m, p.v, lr, beta1, beta2, eps, st->adamStepCount);
            }
        }
        std::string err;
        if (!st->stepKnobsAdam(lr, beta1, beta2, eps, &err)) {
            return ev::throwError("DiffTape.adamStep: failed updating @knobs: " + err);
        }
        st->pushLiveBindings();
        return self;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.adamStep: ") + ex.what());
    }
}

Value js_tapeSgdStep(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.sgdStep");
    if (rejectWhileCompiling(st, "DiffTape.sgdStep")) return ev::undefined();
    const ev::Options opts(args.empty() ? ev::undefined() : args[0], "DiffTape.sgdStep", {"lr", "momentum"});
    const float lr = static_cast<float>(readOptDouble(opts, "lr", 1e-2));
    const float momentum = static_cast<float>(readOptDouble(opts, "momentum", 0.0));

    try {
        for (auto& p : st->params) {
            if (p.tensor && p.grad) brotensor::sgd_step(*p.tensor, *p.grad, p.velocity, lr, momentum);
        }
        std::string err;
        if (!st->stepKnobsSgd(lr, momentum, &err)) {
            return ev::throwError("DiffTape.sgdStep: failed updating @knobs: " + err);
        }
        st->pushLiveBindings();
        return self;
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("DiffTape.sgdStep: ") + ex.what());
    }
}

void decorateDiffTapeClass(ev::ObjectBuilder& b) {
    b.def("param", 1, js_tapeParam);
    b.def("knobs", 2, js_tapeKnobs);
    b.def("begin", 0, js_tapeBegin);
    b.def("reset", 0, js_tapeBegin);
    b.def("zeroGrad", 0, js_tapeZeroGrad);
    b.def("gradOf", 1, js_tapeGradOf);
    b.def("knobGrad", 2, js_tapeKnobGrad);
    b.def("knobValue", 2, js_tapeKnobValue);
    b.def("linear", 3, js_tapeLinear);
    b.def("relu", 1, js_tapeRelu);
    b.def("tanh", 1, js_tapeTanh);
    b.def("sigmoid", 1, js_tapeSigmoid);
    b.def("silu", 1, js_tapeSilu);
    b.def("gelu", 1, js_tapeGelu);
    b.def("add", 2, js_tapeAdd);
    b.def("sub", 2, js_tapeSub);
    b.def("mul", 2, js_tapeMul);
    b.def("scale", 2, js_tapeScale);
    b.def("kernel", 5, js_tapeKernel);
    b.def("kernelLoss", 4, js_tapeKernelLoss);
    b.def("splatRender", 4, js_tapeSplatRender);
    b.def("perceptualLoss", 3, js_tapePerceptualLoss);
    b.def("modalSynth", 3, js_tapeModalSynth);
    b.def("audioPerceptualLoss", 3, js_tapeAudioPerceptualLoss);
    b.def("mseLoss", 2, js_tapeMseLoss);
    b.def("maskedMseLoss", 4, js_tapeMaskedMseLoss);
    b.def("charbonnierLoss", 3, js_tapeCharbonnierLoss);
    b.def("softmaxXentLoss", 2, js_tapeSoftmaxXentLoss);
    b.def("backward", 0, js_tapeBackward);
    b.def("adamStep", 1, js_tapeAdamStep);
    b.def("sgdStep", 1, js_tapeSgdStep);
    b.def("syncLive", 0, [](Value self, std::span<const Value>) -> Value {
        if (auto* st = tapeOf(self, "DiffTape.syncLive")) st->pullLiveBindings();
        return self;
    });
    b.def("pushLive", 0, [](Value self, std::span<const Value>) -> Value {
        if (auto* st = tapeOf(self, "DiffTape.pushLive")) st->pushLiveBindings();
        return self;
    });
    registerDiffTapeNnMethods(b);
    registerDiffTapeOpsMethods(b);
    registerDiffTapeAdvancedMethods(b);
    registerDiffTapeRasterMethods(b);
    registerDiffTapePathTraceMethods(b);
    registerDiffTapePhysicsMethods(b);
    registerDiffTapeCriticMethods(b);
    registerDiffTapeVectorLayoutMethods(b);
    registerDiffTapeSceneMethods(b);
    registerDiffTapeDynamicsMethods(b);
    registerDiffTapeDomMethods(b);
    registerDiffTapeSynthMethods(b);
    registerDiffTapeSkinMethods(b);
    registerDiffTapeLoraMethods(b);
    registerDiffTapeCompileMethods(b);
}

Value js_createTape(Value, std::span<const Value>) {
    return g_tapeClass.createInstance(std::make_unique<DiffTapeState>());
}

} // namespace

} // namespace bro::bronze_host::diff_tape_detail

namespace bro::bronze_host {

void installDiffTape() {
    using namespace diff_tape_detail;
    g_tapeClass.install("DiffTape", 0, nullptr, decorateDiffTapeClass, /*global=*/false);
    const auto bro = ev::globalValue("bro");
    if (!bro.found || !ev::isObject(bro.value)) return;
    ev::Persistent tensorObj(ev::getProperty(bro.value, "tensor"));
    if (!ev::isObject(tensorObj.get())) return;
    ev::setProperty(tensorObj.get(), "createTape", ev::makeFunction(js_createTape, 0, "createTape"));
    ev::setProperty(tensorObj.get(), "DiffTape", g_tapeClass.constructor());
    installSharedTensorOnTensor();
}

} // namespace bro::bronze_host
