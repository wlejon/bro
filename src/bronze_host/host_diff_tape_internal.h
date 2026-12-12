#pragma once
// Internal state shared between host_diff_tape.cpp (neural ops, backward, optimizers)
// and host_diff_tape_kernel.cpp (zero-copy `.bk` kernel forward/loss/VJP steps).

#include "bronze_host/host_kernel_tensor.h"

#include "embed/embed.h"
#include "embed/embed_host_class.h"

#include <brokernel/api.h>
#include <brokernel/brokernel.h>
#include <brotensor/api.h>
#include <brotensor/ops.h>
#include <brotensor/runtime.h>

#include <algorithm>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace ev = bronze::embed;
using Value = bronze::Value;

extern ev::HostClass g_tapeClass;

struct ParamEntry {
    ev::Persistent tensorJs;
    brotensor::Tensor* tensor = nullptr;
    ev::Persistent gradJs;
    brotensor::Tensor* grad = nullptr;
    brotensor::Tensor m;
    brotensor::Tensor v;
    brotensor::Tensor velocity;
};

struct KnobGroup {
    ev::Persistent modJs;
    const brokernel::CompileResult* modKey = nullptr;
    std::vector<std::string> names;
    std::vector<uint32_t> dims;
    std::vector<uint32_t> offsets;
    std::vector<float> grads;
    std::vector<float> m;
    std::vector<float> v;
    std::vector<float> velocity;
};

struct Slot {
    ev::Persistent valueJs;
    brotensor::Tensor* value = nullptr;
    brotensor::Tensor grad;
    bool hasGrad = false;
    bool requiresGrad = false;
};

enum class OpKind : uint8_t {
    Linear,
    Relu,
    Tanh,
    Sigmoid,
    Silu,
    Gelu,
    Add,
    Sub,
    Mul,
    Scale,
    KernelStep,
    KernelLoss,
    MseLoss,
    SoftmaxXentLoss,
    CachedGradLoss,
    SplatRender,
};

struct SplatRenderOpData {
    int width = 0;
    int height = 0;
    int splatCount = 0;
    brotensor::Tensor camParams;
    brotensor::Tensor projBuf;
    brotensor::Tensor sortKeys;
    brotensor::Tensor sortIdx;
    brotensor::Tensor outT;
};

struct KernelArgSpec {
    bool isTensor = false;
    bool isWriteStore = false;
    int slot = -1;
    std::string paramName;
    brokernel::KernelArg scalarArg{0};
};

struct TapeOp {
    OpKind kind = OpKind::Add;
    int outSlot = -1;
    int in0 = -1;
    int in1 = -1;
    int in2 = -1;
    bool linearBatched = false;
    bool hasBias = false;
    float scalar = 1.0f;

    // For MseLoss / SoftmaxXentLoss
    ev::Persistent targetJs;
    brotensor::Tensor* targetPtr = nullptr;
    brotensor::Tensor cachedGrad;

    // For KernelStep / KernelLoss
    brokernel::GridShape gridShape{1, 1, 1};
    std::vector<KernelArgSpec> kernelArgs;
    std::vector<int> diffStoreSlots;
    std::shared_ptr<const brokernel::CompileResult> vjpRes;
    const brokernel::CompiledKernel* vjpKernel = nullptr;
    int knobGroupIndex = -1;
    std::vector<int> knobLocalIndices;
    std::vector<uint32_t> knobDims;

    // For SplatRender
    std::shared_ptr<SplatRenderOpData> splatData;
};

struct PendingKnobGrad {
    int knobGroupIndex = -1;
    std::vector<int> localIndices;
    std::vector<uint32_t> dims;
    brotensor::Tensor buf;
};

struct DiffTapeState {
    std::vector<ParamEntry> params;
    std::unordered_map<const brotensor::Tensor*, int> paramIndexByPtr;

    std::vector<KnobGroup> knobGroups;
    std::unordered_map<const brokernel::CompileResult*, int> knobGroupByMod;

    std::vector<Slot> slots;
    std::unordered_map<const brotensor::Tensor*, int> slotByPtr;
    std::vector<TapeOp> ops;
    std::vector<PendingKnobGrad> pendingKnobGrads;

    std::vector<ev::Persistent> arena;
    size_t arenaCursor = 0;

    std::unordered_map<std::string, std::shared_ptr<const brokernel::CompileResult>> vjpCache;
    std::unordered_map<std::string, std::shared_ptr<const brokernel::CompileResult>> sumCache;

    int adamStepCount = 0;
    brotensor::Device lastDevice = brotensor::Device::CPU;

    void resetForward();
    void zeroGrads();
    int ensureSlot(Value jsVal, brotensor::Tensor* ptr, bool forceRequiresGrad = false);
    Value allocArenaOutput(brotensor::Device dev, int rows, int cols, brotensor::Dtype dt,
                           brotensor::Tensor*& outPtr);
    void accumulateGrad(int slotId, const brotensor::Tensor& contrib);
    void accumulateScaledGrad(int slotId, const brotensor::Tensor& contrib, float alpha);
    int findKnobGroup(const brokernel::CompileResult* res) const;
};

brotensor::Tensor* requireTapeTensor(Value v, const char* fnName);
bool readStringArray(Value v, std::vector<std::string>& out, const char* errPrefix);
double readOptDouble(Value opts, const char* key, double fallback);
DiffTapeState* tapeOf(Value self, const char* fnName);

// `.bk` kernel forward, loss, and VJP backward (host_diff_tape_kernel.cpp).
Value js_tapeKernel(Value self, std::span<const Value> args);
Value js_tapeKernelLoss(Value self, std::span<const Value> args);
bool backwardKernelOp(DiffTapeState& st, const TapeOp& op, std::string* err);

// GPU-resident loss functions (host_diff_tape_losses.cpp).
Value js_tapeMseLoss(Value self, std::span<const Value> args);
Value js_tapeSoftmaxXentLoss(Value self, std::span<const Value> args);
Value js_tapeMaskedMseLoss(Value self, std::span<const Value> args);
Value js_tapeCharbonnierLoss(Value self, std::span<const Value> args);

// Differentiable 3D EWA Gaussian splatting (host_diff_tape_splat.cpp).
Value js_tapeSplatRender(Value self, std::span<const Value> args);
bool backwardSplatRenderOp(DiffTapeState& st, const TapeOp& op, std::string* err);

} // namespace bro::bronze_host::diff_tape_detail
