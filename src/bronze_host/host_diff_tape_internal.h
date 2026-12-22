#pragma once
// Internal state shared across DiffTape modules:
//   - host_diff_tape.cpp           (core tape, param/knob tracking, backward, optimizers)
//   - host_diff_tape_kernel.cpp    (zero-copy `.bk` kernel forward/loss/VJP steps)
//   - host_diff_tape_nn.cpp        (matmul, conv, norm, attention, resblock, rope, swiglu, gather)
//   - host_diff_tape_ops.cpp       (elementwise math/activations, spatial/pooling, reductions, spectral)
//   - host_diff_tape_advanced.cpp  (customVjp, checkpoint, fixedPoint, trace, hvp, vmap, AMP/clip, captureStep)
//   - host_diff_tape_losses.cpp    (MSE, masked MSE, Charbonnier, softmax xent)
//   - host_diff_tape_compile*.cpp  (tape.compile → CompiledTapeStep plans)
//   - host_diff_tape_splat.cpp     (differentiable 3D EWA Gaussian splatting)
//   - host_diff_tape_perceptual.cpp (bro.eye differentiable perceptual loss)
//   - host_diff_tape_audio.cpp     (differentiable modal synth + bro.ear perceptual loss)

#include "bronze_host/host_kernel_tensor.h"

#include "embed/embed.h"
#include "embed/embed_host_class.h"
#include "embed/embed_options.h"

#include <brokernel/api.h>
#include <brokernel/brokernel.h>
#include <brotensor/api.h>
#include <brotensor/cuda_graph.h>
#include <brotensor/ops.h>
#include <brotensor/runtime.h>
#include <brotensor/trace_autodiff.h>

#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::dom { class Element; }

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
    RmsNorm,
    LayerNorm,
    LoraLinear,
    KernelStep,
    KernelLoss,
    MseLoss,
    SoftmaxXentLoss,
    CharbonnierLoss,
    MaskedMseLoss,
    CachedGradLoss,
    AsymmetricGradLoss,
    SplatRender,
    ModalSynth,
    CustomBackward,
};

struct ModalSynthOpData {
    int numModes = 0;
    int numSamples = 0;
    float invSampleRate = 1.0f / 48000.0f;
    float invContactTau = 1.0f / 0.0015f;
};

struct SplatRenderOpData {
    int width = 0;
    int height = 0;
    int splatCount = 0;
    brotensor::Tensor camParams;
    brotensor::Tensor projBuf;
    brotensor::Tensor sortKeys;
    brotensor::Tensor sortIdx;
    int tileSize = 0;
    brotensor::Tensor tileStarts;
    brotensor::Tensor tileSplats;
    // Rows of the image the backward pass takes in one piece: each band's
    // first row, then the image's height (splatBands).
    std::vector<int> bands;
    brotensor::Tensor outT;
};

struct KernelArgSpec {
    bool isTensor = false;
    bool isWriteStore = false;
    int slot = -1;
    std::string paramName;
    brokernel::KernelArg scalarArg{0};
};

struct DiffTapeState;
struct TapeOp;

using CustomBackwardFn = std::function<bool(DiffTapeState&, const TapeOp&, std::string*)>;

struct TapeOp {
    OpKind kind = OpKind::Add;
    int outSlot = -1;
    int in0 = -1;
    int in1 = -1;
    int in2 = -1;
    int in3 = -1;
    int in4 = -1;
    int intParam = 0;
    bool linearBatched = false;
    bool hasBias = false;
    float scalar = 1.0f;

    // For MseLoss / SoftmaxXentLoss / CachedGradLoss / AsymmetricGradLoss
    ev::Persistent targetJs;
    brotensor::Tensor* targetPtr = nullptr;
    brotensor::Tensor cachedGrad;
    brotensor::Tensor cachedGrad1;
    bool hasCachedGrad1 = false;

    // For KernelStep / KernelLoss
    brokernel::GridShape gridShape{1, 1, 1};
    std::vector<KernelArgSpec> kernelArgs;
    std::vector<int> diffStoreSlots;
    std::shared_ptr<const brokernel::CompileResult> fwdRes;
    const brokernel::CompiledKernel* fwdKernel = nullptr;
    std::shared_ptr<const brokernel::CompileResult> vjpRes;
    const brokernel::CompiledKernel* vjpKernel = nullptr;
    int knobGroupIndex = -1;
    std::vector<int> knobLocalIndices;
    std::vector<uint32_t> knobDims;

    // For SplatRender & ModalSynth
    std::shared_ptr<SplatRenderOpData> splatData;
    std::shared_ptr<ModalSynthOpData> modalData;

    // For modular neural/spectral/spatial/advanced ops (OpKind::CustomBackward)
    CustomBackwardFn customBackward;
};

struct PendingKnobGrad {
    int knobGroupIndex = -1;
    std::vector<int> localIndices;
    std::vector<uint32_t> dims;
    brotensor::Tensor buf;
};

struct LiveBinding {
    std::string label;
    ev::Persistent paramJs;
    brotensor::Tensor* paramTensor = nullptr;
    std::function<void()> pullFromLive;
    std::function<void()> pushToLive;
};

struct ScenePropBinding {
    uint32_t nodeId = 0;
    std::string prop;
    ev::Persistent paramJs;
    brotensor::Tensor* paramTensor = nullptr;
};

struct DynamicsPropBinding {
    int32_t worldId = -1;
    uint32_t bodyId = 0;
    std::string prop;
    ev::Persistent paramJs;
    brotensor::Tensor* paramTensor = nullptr;
};

struct DomPropBinding {
    const bro::dom::Element* el = nullptr;
    std::string kebabProp;
    ev::Persistent paramJs;
    brotensor::Tensor* paramTensor = nullptr;
    // grid-template-columns/rows: one entry per track, true for `fr`, false for `px`.
    std::vector<bool> trackIsFr;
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
    std::vector<LiveBinding> liveBindings;
    std::vector<ScenePropBinding> sceneBindings;
    std::vector<DynamicsPropBinding> dynamicsBindings;
    std::vector<DomPropBinding> domBindings;

    std::vector<ev::Persistent> arena;
    size_t arenaCursor = 0;

    std::unordered_map<std::string, std::shared_ptr<const brokernel::CompileResult>> vjpCache;
    std::unordered_map<std::string, std::shared_ptr<const brokernel::CompileResult>> sumCache;
    std::unordered_map<std::string, std::shared_ptr<brotensor::VerifiedBackwardTrace>> traceCache;
    brotensor::BackwardTraceVerificationReport lastTraceReport;
    bool hasLastTraceReport = false;

    int adamStepCount = 0;
    float lossScale = 1.0f;
    bool recording = true;
    // True while DiffTape.compile records its trace; begin/zeroGrad/backward/
    // optimizer steps throw instead of running on the compile trace.
    bool compiling = false;
    brotensor::Device lastDevice = brotensor::Device::CPU;

    void resetForward();
    void zeroGrads();
    int ensureSlot(Value jsVal, brotensor::Tensor* ptr, bool forceRequiresGrad = false);
    Value allocArenaOutput(brotensor::Device dev, int rows, int cols, brotensor::Dtype dt,
                           brotensor::Tensor*& outPtr);
    void accumulateGrad(int slotId, const brotensor::Tensor& contrib);
    void accumulateScaledGrad(int slotId, const brotensor::Tensor& contrib, float alpha);
    int findKnobGroup(const brokernel::CompileResult* res) const;
    bool runBackwardRange(int fromOpInclusive, int toOpInclusive, std::string* err);
    void flushKnobGrads();
    bool stepKnobsAdam(float lr, float beta1, float beta2, float eps, std::string* err);
    bool stepKnobsSgd(float lr, float momentum, std::string* err);
    void syncParamGradsFromSlots();
    Value registerLiveParam(const std::string& label, brotensor::Tensor&& initVal,
                            std::function<void()> pullFn, std::function<void()> pushFn,
                            brotensor::Tensor*& outPtr);
    void pullLiveBindings();
    void pushLiveBindings();
};

brotensor::Tensor* requireTapeTensor(Value v, const char* fnName);
bool readStringArray(Value v, std::vector<std::string>& out, const char* errPrefix);
double readOptDouble(Value opts, const char* key, double fallback);
int readOptInt(Value opts, const char* key, int fallback);
bool readOptBool(Value opts, const char* key, bool fallback);
// The same reads from an options object whose names are declared.
inline double readOptDouble(const ev::Options& o, const char* key, double fallback) { return o.number(key, fallback); }
inline int readOptInt(const ev::Options& o, const char* key, int fallback) { return static_cast<int>(o.number(key, fallback)); }
inline bool readOptBool(const ev::Options& o, const char* key, bool fallback) { return o.flag(key, fallback); }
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
bool evalMaskedMseLossInto(const brotensor::Tensor& pred, const brotensor::Tensor& target,
                           const brotensor::Tensor& mask, int maskChannel,
                           brotensor::Tensor& dPred, brotensor::Tensor& statsBuf,
                           double& lossOut, std::string* err);
bool evalCharbonnierLossInto(const brotensor::Tensor& pred, const brotensor::Tensor& target,
                             float eps, brotensor::Tensor& dPred, brotensor::Tensor& sumBuf,
                             double& lossOut, std::string* err);

// Differentiable 3D EWA Gaussian splatting (host_diff_tape_splat.cpp).
Value js_tapeSplatRender(Value self, std::span<const Value> args);
bool backwardSplatRenderOp(DiffTapeState& st, const TapeOp& op, std::string* err);

// Differentiable visual perceptual critic matching bro.eye (host_diff_tape_perceptual.cpp).
Value js_tapePerceptualLoss(Value self, std::span<const Value> args);

// Differentiable physical modal synthesis & bro.ear spectral critic (host_diff_tape_audio.cpp).
Value js_tapeModalSynth(Value self, std::span<const Value> args);
bool backwardModalSynthOp(DiffTapeState& st, const TapeOp& op, std::string* err);
Value js_tapeAudioPerceptualLoss(Value self, std::span<const Value> args);

// Registration hooks for modular DiffTape op suites.
void registerDiffTapeNnMethods(ev::ObjectBuilder& b);
void registerDiffTapeOpsMethods(ev::ObjectBuilder& b);
void registerDiffTapeAdvancedMethods(ev::ObjectBuilder& b);
void registerDiffTapeRasterMethods(ev::ObjectBuilder& b);
Value executeGpuMeshRasterize(
    DiffTapeState& st,
    Value vertsJs, brotensor::Tensor* vertsT,
    const std::vector<int32_t>& idxHost,
    Value pbrJs, brotensor::Tensor* pbrT,
    Value lightJs, brotensor::Tensor* lightT,
    Value camJs, brotensor::Tensor* camT,
    Value uvsJs, brotensor::Tensor* uvsT,
    Value texJs, brotensor::Tensor* texT,
    int texW, int texH,
    int W, int H, float sigma, float gamma, float zRef,
    const std::array<float, 3>& bg);
void registerDiffTapePathTraceMethods(ev::ObjectBuilder& b);
Value executeGpuPathTrace(
    DiffTapeState& st,
    Value spheresJs, brotensor::Tensor* spheresT,
    Value vertsJs, brotensor::Tensor* vertsT,
    const std::vector<int32_t>& idxHost,
    const std::vector<int32_t>& triMatHost,
    Value matsJs, brotensor::Tensor* matsT,
    Value lightJs, brotensor::Tensor* lightT,
    Value camJs, brotensor::Tensor* camT,
    int W, int H, int spp, int maxBounces, int seed, float shadowSoft);
void registerDiffTapePhysicsMethods(ev::ObjectBuilder& b);
void registerDiffTapeCriticMethods(ev::ObjectBuilder& b);
void registerDiffTapeVectorLayoutMethods(ev::ObjectBuilder& b);
void registerDiffTapeSceneMethods(ev::ObjectBuilder& b);
void registerDiffTapeSplatFitMethods(ev::ObjectBuilder& b);
void registerDiffTapeDynamicsMethods(ev::ObjectBuilder& b);

// Shared GPU splat render & camera parser (host_diff_tape_splat.cpp)
bool parseSplatCameraPublic(Value camVal, int width, int height, std::array<float, 24>& outCam, std::string& err);
Value executeGpuSplatRender(DiffTapeState& st, Value splatsJs, brotensor::Tensor* splats,
                            const std::array<float, 24>& camArr, int width, int height);
void registerDiffTapeDomMethods(ev::ObjectBuilder& b);
void registerDiffTapeSynthMethods(ev::ObjectBuilder& b);
void registerDiffTapeSpatialAudioMethods(ev::ObjectBuilder& b);
void registerDiffTapeSkinMethods(ev::ObjectBuilder& b);
void registerDiffTapeFkMethods(ev::ObjectBuilder& b);
void registerDiffTapeLoraMethods(ev::ObjectBuilder& b);
void registerDiffTapeCompileMethods(ev::ObjectBuilder& b);
Value js_eyeFitGradBridge(Value self, std::span<const Value> args);

} // namespace bro::bronze_host::diff_tape_detail
