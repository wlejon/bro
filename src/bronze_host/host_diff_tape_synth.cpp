// Differentiable SynthGraph on DiffTape (`tape.synthGraph`, `tape.lastSynthGraphInfo`):
// Compiles any declarative `broaudio::SynthGraph` layer shape through Brass MIR
// `build_vjp` (with Revolve checkpointing) and chains into `DiffTape`'s reverse-mode
// graph (plugging directly into `audioPerceptualLoss`, `earCriticLoss`, `stft`,
// `rfft`, `mseLoss`, `fitGrad`, and `Box3D` impact forces).

#include "bronze_host/host_diff_tape_internal.h"

#include <broaudio/api.h>
#include <broaudio/synth/synth_diff.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

struct SynthGraphStepInfo {
    bool valid = false;
    bool usedMirVjp = false;
    int numSamples = 0;
    int sampleRate = 48000;
    int paramCount = 0;
};

thread_local SynthGraphStepInfo g_lastSynthInfo;

struct SynthGraphOpState {
    std::shared_ptr<broaudio::SynthDiffTape> diffTape;
    std::vector<int> paramIndices;
    int numSamples = 0;
    int paramRows = 0;
    int paramCols = 0;
    int paramSlot = -1;
    int outSlot = -1;
    brotensor::Device dev = brotensor::Device::CPU;
};

void readOfflineExcitations(const ev::Options& o, std::vector<broaudio::SynthOfflineExcitation>& out) {
    out.clear();
    Value exV = o.get("excitations");
    if (!ev::isObject(exV)) return;
    ev::Persistent arr(exV);
    Value lenV = ev::getProperty(arr.get(), "length");
    if (!ev::isNumber(lenV)) return;
    const uint32_t n = static_cast<uint32_t>(std::max(0.0, ev::toDouble(lenV)));
    out.reserve(n);
    for (uint32_t i = 0; i < n; ++i) {
        Value item = ev::getElement(arr.get(), i);
        if (!ev::isObject(item)) continue;
        ev::Persistent ip(item);
        broaudio::SynthOfflineExcitation evx;
        Value tV = ev::getProperty(ip.get(), "time");
        if (ev::isNumber(tV)) evx.time = ev::toDouble(tV);
        Value cV = ev::getProperty(ip.get(), "channel");
        if (ev::isNumber(cV)) {
            evx.channel = static_cast<uint8_t>(
                std::clamp(static_cast<int>(ev::toDouble(cV)), 0, broaudio::kSynthExciteChannels - 1));
        }
        Value aV = ev::getProperty(ip.get(), "amplitude");
        if (ev::isNumber(aV)) evx.amplitude = static_cast<float>(ev::toDouble(aV));
        Value mV = ev::getProperty(ip.get(), "mode");
        if (ev::isString(mV)) {
            std::string ms = ev::toUtf8(mV);
            if (ms == "continuous") evx.mode = broaudio::SynthExciteMode::Continuous;
            else if (ms == "seed") evx.mode = broaudio::SynthExciteMode::Seed;
            else evx.mode = broaudio::SynthExciteMode::Impulse;
        }
        out.push_back(evx);
    }
}

// tape.synthGraph(graphOrDesc, paramNames, paramTensor, opts?) -> GpuTensor (numSamples, 1)
Value js_tapeSynthGraph(Value self, std::span<const Value> args) {
    auto* st = tapeOf(self, "DiffTape.synthGraph");
    if (!st) return ev::undefined();
    if (args.size() < 3) {
        return ev::throwTypeError("DiffTape.synthGraph: expects (graphOrDesc, paramNames, paramTensor, opts?)");
    }

    std::shared_ptr<const broaudio::SynthGraph> graph = broaudio::api::synthGraphFromValue(args[0]);
    if (!graph) return ev::undefined();

    std::vector<std::string> paramNames;
    if (!readStringArray(args[1], paramNames, "DiffTape.synthGraph: paramNames")) return ev::undefined();

    brotensor::Tensor* paramT = requireTapeTensor(args[2], "DiffTape.synthGraph");
    if (!paramT) return ev::undefined();

    const size_t totalElems = static_cast<size_t>(paramT->rows) * static_cast<size_t>(paramT->cols);
    if (totalElems != paramNames.size()) {
        return ev::throwRangeError("DiffTape.synthGraph: paramTensor element count must match paramNames.length");
    }

    std::vector<int> paramIndices;
    paramIndices.reserve(paramNames.size());
    for (const std::string& name : paramNames) {
        const int idx = graph->paramIndex(name);
        if (idx < 0) {
            return ev::throwRangeError("DiffTape.synthGraph: unknown SynthGraph parameter '" + name + "'");
        }
        paramIndices.push_back(idx);
    }

    broaudio::SynthDiffOptions opts;
    opts.sampleRate = 48000;
    opts.numSamples = 4096;
    opts.trigger.seed = 0;
    opts.trigger.jitter = false;
    opts.chunkFrames = 256;
    if (args.size() >= 4 && ev::isObject(args[3])) {
        const ev::Options o(args[3], "DiffTape.synthGraph",
                            {"sampleRate", "numSamples", "seed", "jitter", "chunkFrames", "excitations"});
        opts.sampleRate = std::max(8000, readOptInt(o, "sampleRate", 48000));
        opts.numSamples = std::max(1, readOptInt(o, "numSamples", 4096));
        opts.trigger.seed = static_cast<uint32_t>(readOptInt(o, "seed", 0));
        opts.trigger.jitter = readOptBool(o, "jitter", false);
        opts.chunkFrames = std::clamp(readOptInt(o, "chunkFrames", 256), 32, 1024);
        readOfflineExcitations(o, opts.excitations);
    }

    std::vector<float> paramVals = paramT->to_host_vector();
    opts.trigger.overrides.reserve(paramIndices.size());
    for (size_t i = 0; i < paramIndices.size(); ++i) {
        opts.trigger.overrides.emplace_back(paramIndices[i], i < paramVals.size() ? paramVals[i] : 0.0f);
    }

    std::vector<float> audio;
    bool usedMirVjp = false;
    std::string err;
    auto diffTape = broaudio::renderSynthForwardForDiff(graph, opts, audio, &usedMirVjp, &err);
    if (!diffTape) {
        return ev::throwError("DiffTape.synthGraph: " + (err.empty() ? "forward render failed" : err));
    }

    g_lastSynthInfo = {true, usedMirVjp, opts.numSamples, opts.sampleRate, static_cast<int>(paramIndices.size())};

    const brotensor::Device dev = paramT->device;
    brotensor::Tensor* outPtr = nullptr;
    Value outJs = st->allocArenaOutput(dev, opts.numSamples, 1, brotensor::Dtype::FP32, outPtr);
    if (!outPtr) return ev::undefined();
    outPtr->copy_from_host_raw(audio.data(), audio.size() * sizeof(float));

    const int pSlot = st->ensureSlot(args[2], paramT, false);
    const bool req = st->slots[pSlot].requiresGrad;
    const int outSlot = st->ensureSlot(outJs, outPtr, req);

    if (req && st->recording) {
        auto opState = std::make_shared<SynthGraphOpState>();
        opState->diffTape = std::move(diffTape);
        opState->paramIndices = std::move(paramIndices);
        opState->numSamples = opts.numSamples;
        opState->paramRows = paramT->rows;
        opState->paramCols = paramT->cols;
        opState->paramSlot = pSlot;
        opState->outSlot = outSlot;
        opState->dev = dev;

        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = outSlot;
        op.customBackward = [opState](DiffTapeState& tapeSt, const TapeOp&, std::string* bwdErr) -> bool {
            if (!tapeSt.slots[opState->outSlot].hasGrad) return true;
            std::vector<float> dAudio = tapeSt.slots[opState->outSlot].grad.to_host_vector();

            std::vector<float> allGrads;
            if (!broaudio::backwardSynthDiff(*opState->diffTape, dAudio.data(), dAudio.size(), allGrads, bwdErr)) {
                return false;
            }

            const size_t P = opState->paramIndices.size();
            std::vector<float> dParams(P, 0.0f);
            for (size_t i = 0; i < P; ++i) {
                const int gi = opState->paramIndices[i];
                if (gi >= 0 && static_cast<size_t>(gi) < allGrads.size()) {
                    dParams[i] = allGrads[gi];
                }
            }
            if (tapeSt.slots[opState->paramSlot].requiresGrad) {
                tapeSt.accumulateGrad(
                    opState->paramSlot,
                    brotensor::Tensor::from_host_on(opState->dev, dParams.data(),
                                                    opState->paramRows, opState->paramCols));
            }
            return true;
        };
        st->ops.push_back(std::move(op));
    }
    return outJs;
}

Value js_tapeLastSynthGraphInfo(Value, std::span<const Value>) {
    if (!g_lastSynthInfo.valid) return ev::null();
    ev::ObjectBuilder o;
    o.set("usedMirVjp", ev::fromBool(g_lastSynthInfo.usedMirVjp));
    o.set("numSamples", ev::fromDouble(g_lastSynthInfo.numSamples));
    o.set("sampleRate", ev::fromDouble(g_lastSynthInfo.sampleRate));
    o.set("paramCount", ev::fromDouble(g_lastSynthInfo.paramCount));
    return o.get();
}

} // namespace

void registerDiffTapeSynthMethods(ev::ObjectBuilder& b) {
    b.def("synthGraph", 3, js_tapeSynthGraph);
    b.def("lastSynthGraphInfo", 0, js_tapeLastSynthGraphInfo);
    registerDiffTapeSpatialAudioMethods(b);
}

} // namespace bro::bronze_host::diff_tape_detail
