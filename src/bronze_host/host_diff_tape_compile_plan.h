#pragma once
// Compiled training-step plan shared by `DiffTape.compile`
// (host_diff_tape_compile.cpp: tracing, partitioning, JS bindings) and its
// executor (host_diff_tape_compile_exec.cpp: forward, backward, optimizer).

#include "bronze_host/host_diff_tape_internal.h"

#include <brotensor/trace_autodiff.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

inline constexpr uint32_t kCompiledTapeTag = 0x43545045u; // 'CTPE'

enum class PlanStepKind {
    FusedElem,
    SingleElem,
    Linear,
    RmsNorm,
    LayerNorm,
    LoraLinear,
    KernelStep,
    KernelLoss,
    MseLoss,
    SoftmaxXentLoss,
    CharbonnierLoss,
    MaskedMseLoss,
};

struct KernelPlanData {
    brokernel::GridShape gridShape{1, 1, 1};
    std::shared_ptr<const brokernel::CompileResult> fwdRes;
    const brokernel::CompiledKernel* fwdKernel = nullptr;
    std::shared_ptr<const brokernel::CompileResult> vjpRes;
    const brokernel::CompiledKernel* vjpKernel = nullptr;
    std::vector<KernelArgSpec> kernelArgs;
    std::vector<int> diffStoreSlots;
    int knobGroupIndex = -1;
    std::vector<int> knobLocalIndices;
    std::vector<uint32_t> knobDims;

    // Pre-allocated zero-alloc buffers & dispatch arrays
    brotensor::Tensor lossSumBuf;
    std::vector<brotensor::Tensor> dStoreBufs;
    std::vector<brotensor::Tensor> zeroCotangents;
    brotensor::Tensor dKnobsBuf;
    std::vector<float> hostKnobsScratch;
    std::vector<KernelDispatchItem> fwdItems;
    std::vector<KernelDispatchItem> vjpItems;
    bool hasKnobGradsThisStep = false;
};

struct PlanStep {
    PlanStepKind kind = PlanStepKind::SingleElem;
    OpKind elemOp = OpKind::Add;
    int in0 = -1, in1 = -1, in2 = -1, in3 = -1, in4 = -1, outSlot = -1;
    int intParam = 0;
    bool linearBatched = false;
    bool hasBias = false;
    float scalar = 1.0f;

    // For FusedElem (zero-alloc primal pointer table + pre-allocated grad buffers)
    std::vector<int> fusedInputs;
    std::vector<const brotensor::Tensor*> fusedPrimalsScratch;
    std::vector<brotensor::Tensor> fusedGradScratch;
    std::shared_ptr<brotensor::VerifiedBackwardTrace> verifiedTrace;

    // Reusable per-step scratch tensors pre-allocated at compile time so
    // forward/backward/loss ops avoid per-step GPU/CPU buffer allocations.
    brotensor::Tensor scratch0;
    brotensor::Tensor scratch1;
    brotensor::Tensor scratch2;
    brotensor::Tensor scratch3;
    std::vector<brotensor::Tensor> extraScratch;
    std::vector<float> hostLossScratch;
    std::shared_ptr<KernelPlanData> kernelData;
};

struct TensorShapeMeta {
    int rows = 0;
    int cols = 0;
    brotensor::Device device = brotensor::Device::CPU;
    brotensor::Dtype dtype = brotensor::Dtype::FP32;
};

struct CompiledSlotMeta {
    TensorShapeMeta shape;
    bool requiresGrad = false;
    bool isExternalInput = false;
    int externalInputIdx = -1;
    int paramIdx = -1;
    bool isInternalFusedOnly = false;
    // A tensor the trace read that is neither an input, a param nor an op
    // output (e.g. a target captured by the closure). The plan holds the JS
    // handle and reads the tensor's current contents on every step.
    bool isLive = false;
    ev::Persistent liveJs;
};

struct CompiledTapePlan {
    uint32_t tag = kCompiledTapeTag;
    ev::Persistent tapeJs;
    DiffTapeState* tape = nullptr;

    std::vector<CompiledSlotMeta> slots;
    std::vector<PlanStep> steps;
    std::vector<TensorShapeMeta> inputMeta;

    // Per-slot buffers allocated at compile time; slotPtrs is rebuilt per step.
    std::vector<brotensor::Tensor> workVals;
    std::vector<brotensor::Tensor> workGrads;
    std::vector<bool> hasGrad;
    std::vector<brotensor::Tensor*> slotPtrs;

    // Buffer-pointer snapshots for verifying zero per-step buffer reallocation.
    std::vector<void*> expectedWorkValPtrs;
    std::vector<void*> expectedWorkGradPtrs;
    std::vector<std::vector<void*>> expectedFusedGradPtrs;
    std::vector<std::vector<void*>> expectedStepScratchPtrs;
    size_t bufferReallocs = 0;

    // Optimizer config
    std::string optimizer = "adam"; // "adam" | "sgd" | "none"
    float lr = 1e-3f;
    float beta1 = 0.9f;
    float beta2 = 0.999f;
    float eps = 1e-8f;
    float momentum = 0.0f;

    // Compilation & verification report
    size_t rawOps = 0;
    size_t fusedSubgraphs = 0;
    size_t opsFused = 0;
    size_t launchesSaved = 0;
    size_t mirEquivCount = 0;
    size_t spirvPtxEquivCount = 0;
    size_t nanSafeCount = 0;
    size_t provenSubgraphs = 0;
    size_t fusionFallbacks = 0;
    std::vector<std::string> fusionFallbackReasons;
    size_t totalSpirvWords = 0;
    size_t numInputs = 0;
};

std::string describeShape(const TensorShapeMeta& m);
TensorShapeMeta shapeOf(const brotensor::Tensor& t);
bool sameShape(const TensorShapeMeta& a, const TensorShapeMeta& b);

// Runs one forward + backward + optimizer step. Returns false with `err` set
// when an input or live tensor no longer matches the compiled shapes or a
// kernel throws.
bool executeCompiledStep(CompiledTapePlan& plan,
                         const std::vector<brotensor::Tensor*>& inputPtrs,
                         double& lossOut,
                         std::string& err);

} // namespace bro::bronze_host::diff_tape_detail
