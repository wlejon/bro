// `bro.audio.createGpuStream(...)`: GPU excitation buffer ring, compiled
// `brokernel` reset + dual top-K/cluster compaction kernels, non-blocking
// async `readLater` harvesting, and persistent body-to-emitter identity
// (`setBodyInfo`, `inheritBody`) feeding `engine::WorldAudio`.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_runtime.h"
#include "engine/audio_emitter_manager.h"
#include "engine/audio_materials.h"
#include "engine/audio_timeline.h"
#include "engine/engine.h"

#include <brokernel/api.h>
#include <brokernel/brokernel.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host {

namespace {

constexpr int kExStride = 8;
constexpr int kExcHeader = 16;
constexpr int kClusterBuckets = 128;
constexpr int kClusterStride = 8;
constexpr int kExcInts = kExcHeader + kClusterBuckets * kClusterStride; // 1040
constexpr int kRingSlots = 4;

constexpr const char* kAudioCompactKernelSource = R"BK(
import std::audio;

@kernel @grid(1)
fn k_audio_reset(
    g: grid<1>,
    EXC: rw_store<i32, 1>,
    max_discrete: i32,
    lx: f32,
    ly: f32,
    lz: f32,
    cell_size: f32,
    min_aud: f32,
    small_thresh: f32
) {
    let i: i32 = g.x();
    if i >= 1040 {
        return;
    }
    if i == 0 {
        EXC[0] = 0;
        EXC[1] = max_discrete;
        EXC[2] = bitcast<i32>(lx);
        EXC[3] = bitcast<i32>(ly);
        EXC[4] = bitcast<i32>(lz);
        EXC[5] = bitcast<i32>(cell_size);
        EXC[6] = bitcast<i32>(min_aud);
        EXC[7] = bitcast<i32>(small_thresh);
        EXC[8] = 0;
        EXC[9] = 0;
        return;
    }
    if i >= 10 {
        EXC[i] = 0;
    }
}

@kernel @grid(1)
fn k_audio_select_and_fold(
    g: grid<1>,
    EX: read_store<f32, 1>,
    EXC: rw_store<i32, 1>,
    OUT_EX: write_store<f32, 1>,
    top_k: i32
) {
    let i: i32 = g.x();
    let cap: i32 = EXC[1];
    let raw_n: i32 = EXC[0];
    let n: i32 = (raw_n < cap) ? raw_n : cap;
    if i >= n {
        return;
    }
    let oi: i32 = i * 8;
    let pi: vec3<f32> = vec3<f32>(EX[oi + 0], EX[oi + 1], EX[oi + 2]);
    let szi: f32 = EX[oi + 3];
    let magi: f32 = EX[oi + 4];
    let packed_i: i32 = bitcast<i32>(EX[oi + 7]);
    let kind_i: i32 = packed_i & 255;
    let mat_i: i32 = packed_i >> 8;

    var rank: i32 = i;
    if n > top_k {
        let audi: f32 = audio::audibility(EXC, magi, pi, szi) * ((kind_i == audio::BLAST) ? 16.0 : 1.0);
        rank = 0;
        for j in 0..n {
            if j == i {
                continue;
            }
            let oj: i32 = j * 8;
            let pj: vec3<f32> = vec3<f32>(EX[oj + 0], EX[oj + 1], EX[oj + 2]);
            let szj: f32 = EX[oj + 3];
            let magj: f32 = EX[oj + 4];
            let kind_j: i32 = bitcast<i32>(EX[oj + 7]) & 255;
            let audj: f32 = audio::audibility(EXC, magj, pj, szj) * ((kind_j == audio::BLAST) ? 16.0 : 1.0);
            if audj > audi || (audj == audi && j < i) {
                rank = rank + 1;
                if rank >= top_k {
                    break;
                }
            }
        }
    }

    if rank < top_k {
        let dst: i32 = rank * 8;
        OUT_EX[dst + 0] = EX[oi + 0];
        OUT_EX[dst + 1] = EX[oi + 1];
        OUT_EX[dst + 2] = EX[oi + 2];
        OUT_EX[dst + 3] = EX[oi + 3];
        OUT_EX[dst + 4] = EX[oi + 4];
        OUT_EX[dst + 5] = EX[oi + 5];
        OUT_EX[dst + 6] = EX[oi + 6];
        OUT_EX[dst + 7] = EX[oi + 7];
    } else {
        audio::fold_cluster(EXC, mat_i, magi, pi, szi);
    }
}

@kernel @grid(1)
fn k_audio_export_clusters(
    g: grid<1>,
    EXC: read_store<i32, 1>,
    OUT_CL: write_store<i32, 1>,
    top_k: i32
) {
    let i: i32 = g.x();
    if i >= 1040 {
        return;
    }
    if i == 10 {
        let cap: i32 = EXC[1];
        let raw_n: i32 = EXC[0];
        let n: i32 = (raw_n < cap) ? raw_n : cap;
        OUT_CL[10] = (n < top_k) ? n : top_k;
        return;
    }
    OUT_CL[i] = EXC[i];
}
)BK";

struct CompactPrograms {
    std::shared_ptr<brokernel::api::GpuDevice> device;
    brokernel::CompileResult compiled;
    const brokernel::CompiledKernel* kReset = nullptr;
    const brokernel::CompiledKernel* kSelect = nullptr;
    const brokernel::CompiledKernel* kExport = nullptr;
    std::shared_ptr<brokernel::api::GpuProgram> pReset;
    std::shared_ptr<brokernel::api::GpuProgram> pSelect;
    std::shared_ptr<brokernel::api::GpuProgram> pExport;
    bool valid = false;

    bool init(std::shared_ptr<brokernel::api::GpuDevice> dev, std::string* err) {
        if (!dev || !dev->available()) {
            if (err) *err = "GPU device unavailable";
            return false;
        }
        if (valid && device == dev) return true;
        device = std::move(dev);
        brokernel::Compiler comp;
        brokernel::CompileOptions copts;
        copts.compile_cpu = false;
        copts.unchecked_indices = true;
        compiled = comp.compile_source(kAudioCompactKernelSource, "<bro:audio_gpu_compact.bk>", copts);
        if (!compiled.ok) {
            if (err) *err = compiled.error_message();
            return false;
        }
        kReset = compiled.find_kernel("k_audio_reset");
        kSelect = compiled.find_kernel("k_audio_select_and_fold");
        kExport = compiled.find_kernel("k_audio_export_clusters");
        if (!kReset || !kSelect || !kExport) {
            if (err) *err = "missing audio compaction kernel entry point";
            return false;
        }
        pReset = device->createProgram(*kReset, err);
        if (!pReset) return false;
        pSelect = device->createProgram(*kSelect, err);
        if (!pSelect) return false;
        pExport = device->createProgram(*kExport, err);
        if (!pExport) return false;
        valid = true;
        return true;
    }

    void reset() {
        pReset.reset();
        pSelect.reset();
        pExport.reset();
        kReset = kSelect = kExport = nullptr;
        device.reset();
        valid = false;
    }
};

struct BodyMeta {
    std::string material;
    float sizeMetres = 1.0f;
    float massKg = 1.0f;
    dynamics::BodyShape shape = dynamics::BodyShape::Box;
    bool hasCustomMaterial = false;
    bool hasCustomSize = false;
    uint32_t emitterId = 0;
};

struct GpuAudioStream {
    enum class SlotState : uint8_t { Free = 0, Recording = 1, ReadbackPending = 2 };

    struct Slot {
        SlotState state = SlotState::Free;
        std::shared_ptr<brokernel::api::GpuBuffer> exBuf;
        std::shared_ptr<brokernel::api::GpuBuffer> excBuf;
        std::shared_ptr<brokernel::api::GpuBuffer> outExBuf;
        std::shared_ptr<brokernel::api::GpuBuffer> outClBuf;
        std::shared_ptr<brokernel::api::GpuReadback> rbEx;
        std::shared_ptr<brokernel::api::GpuReadback> rbCl;
    };

    engine::Engine* engine = nullptr;
    std::shared_ptr<brokernel::api::GpuDevice> device;
    uint32_t clockId = engine::AudioTimeline::kEngineClockId;
    int maxDiscrete = 2048;
    int topK = 256;
    float clusterCellSize = 12.0f;
    float minAudible = 0.0005f;
    float smallClusterThreshold = 0.004f;
    bool destroyed = false;

    Slot slots[kRingSlots];
    int nextSlot = 0;

    std::unordered_map<int32_t, BodyMeta> bodies;

    // Telemetry
    uint64_t submittedBatches = 0;
    uint64_t harvestedBatches = 0;
    uint64_t totalSubmittedGpu = 0;
    uint64_t totalDiscreteHarvested = 0;
    uint64_t totalClusterEvents = 0;
    uint64_t totalClusterBucketsUsed = 0;
    double totalClusterEnergy = 0.0;

    bool init(engine::Engine* eng, std::shared_ptr<brokernel::api::GpuDevice> dev, std::string* err) {
        engine = eng;
        device = std::move(dev);
        if (!device || !device->available()) {
            if (err) *err = "GPU device unavailable";
            return false;
        }
        const size_t exBytes = static_cast<size_t>(maxDiscrete) * kExStride * sizeof(float);
        const size_t excBytes = static_cast<size_t>(kExcInts) * sizeof(int32_t);
        const size_t outExBytes = static_cast<size_t>(topK) * kExStride * sizeof(float);
        for (int s = 0; s < kRingSlots; ++s) {
            slots[s].exBuf = device->createBuffer(exBytes, err);
            slots[s].excBuf = device->createBuffer(excBytes, err);
            slots[s].outExBuf = device->createBuffer(outExBytes, err);
            slots[s].outClBuf = device->createBuffer(excBytes, err);
            if (!slots[s].exBuf || !slots[s].excBuf || !slots[s].outExBuf || !slots[s].outClBuf) {
                destroy();
                return false;
            }
        }
        return true;
    }

    bool resetSlot(int slotIdx, CompactPrograms& progs, std::string* err) {
        if (destroyed || slotIdx < 0 || slotIdx >= kRingSlots || !device || !progs.valid) return false;
        float lp[3] = {0.0f, 0.0f, 0.0f};
        if (engine) engine->worldAudio().listenerPosition(lp);
        auto& sl = slots[slotIdx];
        brokernel::KernelArg args[9] = {
            brokernel::KernelArg::device(sl.excBuf->address(), sl.excBuf->bytes(), sl.excBuf->capacity()),
            brokernel::KernelArg(static_cast<int32_t>(maxDiscrete)),
            brokernel::KernelArg(lp[0]),
            brokernel::KernelArg(lp[1]),
            brokernel::KernelArg(lp[2]),
            brokernel::KernelArg(clusterCellSize),
            brokernel::KernelArg(minAudible),
            brokernel::KernelArg(smallClusterThreshold),
            brokernel::KernelArg(0) // unused sentinel
        };
        brokernel::GpuLaunch launch;
        if (!progs.kReset->gpu_launch(brokernel::GridShape(kExcInts), std::span<const brokernel::KernelArg>(args, 8),
                                      0, launch, err)) {
            return false;
        }
        return device->dispatch(*progs.pReset, *progs.kReset, launch, err);
    }

    int acquireSlot() {
        if (destroyed) return -1;
        for (int k = 0; k < kRingSlots; ++k) {
            const int idx = (nextSlot + k) % kRingSlots;
            if (slots[idx].state == SlotState::Free) {
                slots[idx].state = SlotState::Recording;
                nextSlot = (idx + 1) % kRingSlots;
                return idx;
            }
        }
        return -1;
    }

    bool submitSlot(int slotIdx, CompactPrograms& progs, std::string* err) {
        if (destroyed || slotIdx < 0 || slotIdx >= kRingSlots || !device || !progs.valid) return false;
        auto& sl = slots[slotIdx];
        if (sl.state != SlotState::Recording) return false;

        // Pass 1: select top-K discrete excitations and fold rank >= K into EXC cluster buckets.
        {
            brokernel::KernelArg args[4] = {
                brokernel::KernelArg::device(sl.exBuf->address(), sl.exBuf->bytes(), sl.exBuf->capacity()),
                brokernel::KernelArg::device(sl.excBuf->address(), sl.excBuf->bytes(), sl.excBuf->capacity()),
                brokernel::KernelArg::device(sl.outExBuf->address(), sl.outExBuf->bytes(), sl.outExBuf->capacity()),
                brokernel::KernelArg(static_cast<int32_t>(topK)),
            };
            brokernel::GpuLaunch launch;
            if (!progs.kSelect->gpu_launch(brokernel::GridShape(maxDiscrete), args, 0, launch, err)) return false;
            if (!device->dispatch(*progs.pSelect, *progs.kSelect, launch, err)) return false;
        }
        // Pass 2: export header + 128 cluster buckets after all fold_cluster atomics complete.
        {
            brokernel::KernelArg args[3] = {
                brokernel::KernelArg::device(sl.excBuf->address(), sl.excBuf->bytes(), sl.excBuf->capacity()),
                brokernel::KernelArg::device(sl.outClBuf->address(), sl.outClBuf->bytes(), sl.outClBuf->capacity()),
                brokernel::KernelArg(static_cast<int32_t>(topK)),
            };
            brokernel::GpuLaunch launch;
            if (!progs.kExport->gpu_launch(brokernel::GridShape(kExcInts), args, 0, launch, err)) return false;
            if (!device->dispatch(*progs.pExport, *progs.kExport, launch, err)) return false;
        }

        sl.rbEx = sl.outExBuf->readLater(0, sl.outExBuf->bytes(), err);
        sl.rbCl = sl.outClBuf->readLater(0, sl.outClBuf->bytes(), err);
        if (!sl.rbEx || !sl.rbCl) {
            sl.rbEx.reset();
            sl.rbCl.reset();
            sl.state = SlotState::Free;
            return false;
        }
        sl.state = SlotState::ReadbackPending;
        ++submittedBatches;
        return true;
    }

    int poll() {
        if (destroyed || !engine) return 0;
        int harvested = 0;
        auto& wa = engine->worldAudio();
        auto& mats = wa.materials();

        for (int s = 0; s < kRingSlots; ++s) {
            auto& sl = slots[s];
            if (sl.state != SlotState::ReadbackPending) continue;
            if (!sl.rbEx || !sl.rbCl || !sl.rbEx->ready() || !sl.rbCl->ready()) continue;

            const auto* cl = static_cast<const int32_t*>(sl.rbCl->data());
            const auto* ex = static_cast<const float*>(sl.rbEx->data());
            const int32_t exportedN = std::clamp(cl[10], 0, static_cast<int32_t>(topK));
            totalSubmittedGpu += static_cast<uint64_t>(std::max(0, cl[8]));

            auto bitsToFloat = [](int32_t b) {
                float f = 0.0f;
                std::memcpy(&f, &b, sizeof(f));
                return f;
            };
            auto floatToBits = [](float f) {
                int32_t b = 0;
                std::memcpy(&b, &f, sizeof(b));
                return b;
            };

            const float lx = bitsToFloat(cl[2]);
            const float ly = bitsToFloat(cl[3]);
            const float lz = bitsToFloat(cl[4]);

            // 1. Harvest discrete top-K excitations into persistent body emitters.
            for (int i = 0; i < exportedN; ++i) {
                const float* rec = ex + i * kExStride;
                const float px = rec[0], py = rec[1], pz = rec[2];
                const float sizeM = std::max(0.05f, rec[3]);
                const float mag = rec[4];
                const float simT = rec[5];
                const int32_t bodyId = floatToBits(rec[6]);
                const int32_t packed = floatToBits(rec[7]);
                const int32_t kindInt = std::clamp(packed & 255, 0, 4);
                const int32_t matIdx = std::max(0, packed >> 8);
                if (!(mag > 0.0f) || !std::isfinite(mag)) continue;

                uint32_t eid = 0;

                if (bodyId >= 0) {
                    auto& bm = bodies[bodyId];
                    if (bm.emitterId == 0 || !wa.hasEmitter(bm.emitterId)) {
                        engine::EmitterDesc desc;
                        if (bm.hasCustomMaterial && !bm.material.empty()) {
                            desc.material = bm.material;
                        } else if (static_cast<size_t>(matIdx) < mats.count()) {
                            desc.material = mats.get(static_cast<uint16_t>(matIdx)).name;
                        } else {
                            desc.material = "concrete";
                        }
                        desc.sizeMetres = bm.hasCustomSize ? bm.sizeMetres : sizeM;
                        desc.massKg = bm.massKg;
                        desc.shape = bm.shape;
                        desc.clockId = clockId;
                        desc.position[0] = px; desc.position[1] = py; desc.position[2] = pz;
                        bm.emitterId = wa.createEmitter(desc);
                    }
                    // No setEmitterPose here: the excitation's point below moves the emitter
                    // only while it is silent, so a ringing body does not jump between contact
                    // points (a jump the propagation delay line hears as a pitch sweep).
                    eid = bm.emitterId;
                } else {
                    engine::EmitterDesc desc;
                    desc.material = (static_cast<size_t>(matIdx) < mats.count())
                                        ? mats.get(static_cast<uint16_t>(matIdx)).name
                                        : "concrete";
                    desc.sizeMetres = sizeM;
                    desc.clockId = clockId;
                    desc.autoPrune = true;
                    desc.position[0] = px; desc.position[1] = py; desc.position[2] = pz;
                    eid = wa.createEmitter(desc);
                }

                engine::EmitterExciteInput in;
                in.kind = static_cast<engine::AudioExciteKind>(kindInt);
                in.magnitude = mag;
                in.simTime = static_cast<double>(simT);
                in.hasPoint = true;
                in.point[0] = px; in.point[1] = py; in.point[2] = pz;
                wa.exciteEmitter(eid, in);
                ++totalDiscreteHarvested;
            }

            // 2. Harvest all 128 spatial cluster buckets so energy is 100% conserved.
            for (int b = 0; b < kClusterBuckets; ++b) {
                const int base = kExcHeader + b * kClusterStride;
                const int32_t cnt = cl[base + 0];
                if (cnt <= 0) continue;
                const float energy = static_cast<float>(cl[base + 1]) * 0.001f;
                const float wSum = std::max(0.01f, static_cast<float>(cl[base + 7]) * 0.01f);
                const float cx = lx + (static_cast<float>(cl[base + 2]) * 0.125f) / wSum;
                const float cy = ly + (static_cast<float>(cl[base + 3]) * 0.125f) / wSum;
                const float cz = lz + (static_cast<float>(cl[base + 4]) * 0.125f) / wSum;
                const float meanSize = std::max(0.05f, (static_cast<float>(cl[base + 5]) * 0.01f) / wSum);
                const uint16_t matId = static_cast<uint16_t>(
                    std::clamp<int32_t>(cl[base + 6], 0, static_cast<int32_t>(mats.count() ? mats.count() - 1 : 0)));
                const float cpos[3] = {cx, cy, cz};
                wa.submitClusterEnergy(matId, cpos, energy, static_cast<float>(cnt), meanSize);
                totalClusterEvents += static_cast<uint64_t>(cnt);
                ++totalClusterBucketsUsed;
                totalClusterEnergy += static_cast<double>(energy);
            }

            sl.rbEx.reset();
            sl.rbCl.reset();
            sl.state = SlotState::Free;
            ++harvested;
            ++harvestedBatches;
        }
        return harvested;
    }

    void destroy() {
        if (destroyed) return;
        destroyed = true;
        if (engine) {
            if (auto* wa = engine->existingWorldAudio()) {
                for (const auto& [bid, bm] : bodies) {
                    (void)bid;
                    if (bm.emitterId != 0) wa->destroyEmitter(bm.emitterId);
                }
            }
        }
        bodies.clear();
        for (int s = 0; s < kRingSlots; ++s) {
            slots[s].rbEx.reset();
            slots[s].rbCl.reset();
            if (slots[s].exBuf) { slots[s].exBuf->destroy(); slots[s].exBuf.reset(); }
            if (slots[s].excBuf) { slots[s].excBuf->destroy(); slots[s].excBuf.reset(); }
            if (slots[s].outExBuf) { slots[s].outExBuf->destroy(); slots[s].outExBuf.reset(); }
            if (slots[s].outClBuf) { slots[s].outClBuf->destroy(); slots[s].outClBuf.reset(); }
            slots[s].state = SlotState::Free;
        }
        device.reset();
        engine = nullptr;
    }

    ~GpuAudioStream() { destroy(); }
};

struct GpuAudioRegistry {
    CompactPrograms progs;
    std::vector<std::weak_ptr<GpuAudioStream>> streams;
    engine::Engine* hookedEngine = nullptr;
};

GpuAudioRegistry& gpuAudioRegistry() {
    static GpuAudioRegistry reg;
    return reg;
}

void ensureEngineHooks(engine::Engine* eng) {
    if (!eng) return;
    auto& reg = gpuAudioRegistry();
    if (reg.hookedEngine == eng) return;
    reg.hookedEngine = eng;
    eng->addFramePump([] {
        auto& r = gpuAudioRegistry();
        for (auto it = r.streams.begin(); it != r.streams.end();) {
            if (auto sp = it->lock(); sp && !sp->destroyed) {
                sp->poll();
                ++it;
            } else {
                it = r.streams.erase(it);
            }
        }
    });
    eng->addShutdownHook([] {
        auto& r = gpuAudioRegistry();
        for (auto& wk : r.streams) {
            if (auto sp = wk.lock()) sp->destroy();
        }
        r.streams.clear();
        r.progs.reset();
        r.hookedEngine = nullptr;
    });
}

dynamics::BodyShape parseShapeStr(Value v) {
    if (ev::isString(v)) {
        const std::string s = ev::toUtf8(v);
        if (s == "slab") return dynamics::BodyShape::Slab;
        if (s == "rod") return dynamics::BodyShape::Rod;
        if (s == "sphere") return dynamics::BodyShape::Sphere;
        if (s == "capsule") return dynamics::BodyShape::Capsule;
        if (s == "mesh") return dynamics::BodyShape::Mesh;
    }
    return dynamics::BodyShape::Box;
}

} // namespace

void installWorldAudioGpuApi(ObjectBuilder& audioObj) {
    audioObj.def("createGpuStream", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        auto dev = brokernel::api::gpuDevice();
        if (!eng || !dev || !dev->available()) {
            return ev::null();
        }
        ensureEngineHooks(eng);
        auto& reg = gpuAudioRegistry();
        std::string err;
        if (!reg.progs.init(dev, &err)) {
            return ev::throwTypeError("bro.audio.createGpuStream: " + err);
        }

        auto stream = std::make_shared<GpuAudioStream>();
        if (!a.empty() && ev::isObject(a[0])) {
            ev::Persistent opts(a[0]);
            Value v;
            v = ev::getProperty(opts.get(), "clock");
            if (ev::isNumber(v)) stream->clockId = static_cast<uint32_t>(std::max(0.0, ev::toDouble(v)));
            v = ev::getProperty(opts.get(), "maxDiscrete");
            if (ev::isNumber(v)) stream->maxDiscrete = std::clamp(static_cast<int>(ev::toDouble(v)), 64, 16384);
            v = ev::getProperty(opts.get(), "topK");
            if (ev::isNumber(v)) stream->topK = std::clamp(static_cast<int>(ev::toDouble(v)), 16, 1024);
            v = ev::getProperty(opts.get(), "clusterCellSize");
            if (ev::isNumber(v)) stream->clusterCellSize = std::max(1.0f, static_cast<float>(ev::toDouble(v)));
            v = ev::getProperty(opts.get(), "minAudible");
            if (ev::isNumber(v)) stream->minAudible = std::max(0.0f, static_cast<float>(ev::toDouble(v)));
            v = ev::getProperty(opts.get(), "smallClusterThreshold");
            if (ev::isNumber(v)) stream->smallClusterThreshold = std::max(0.0f, static_cast<float>(ev::toDouble(v)));
        }
        stream->topK = std::min(stream->topK, stream->maxDiscrete);

        if (!stream->init(eng, dev, &err)) {
            return ev::throwTypeError("bro.audio.createGpuStream: " + err);
        }
        reg.streams.push_back(stream);

        ObjectBuilder handle;
        handle.set("clock", ev::fromDouble(static_cast<double>(stream->clockId)));
        handle.set("maxDiscrete", ev::fromDouble(static_cast<double>(stream->maxDiscrete)));
        handle.set("topK", ev::fromDouble(static_cast<double>(stream->topK)));

        handle.def("beginSlot", 0, [stream](Value, std::span<const Value>) -> Value {
            const int idx = stream->acquireSlot();
            if (idx < 0) return ev::null();
            ObjectBuilder sl;
            sl.set("index", ev::fromDouble(static_cast<double>(idx)));
            sl.set("ex", brokernel::api::bufferValue(stream->slots[idx].exBuf));
            sl.set("exc", brokernel::api::bufferValue(stream->slots[idx].excBuf));
            sl.def("reset", 0, [stream, idx](Value, std::span<const Value>) -> Value {
                std::string e;
                const bool ok = stream->resetSlot(idx, gpuAudioRegistry().progs, &e);
                if (!ok && !e.empty()) return ev::throwTypeError("GpuAudioStream.slot.reset: " + e);
                return ev::fromBool(ok);
            });
            return sl.get();
        });

        handle.def("submitSlot", 1, [stream](Value, std::span<const Value> args) -> Value {
            if (args.empty()) return ev::fromBool(false);
            int idx = -1;
            if (ev::isNumber(args[0])) {
                idx = static_cast<int>(ev::toDouble(args[0]));
            } else if (ev::isObject(args[0])) {
                Value vi = ev::getProperty(args[0], "index");
                if (ev::isNumber(vi)) idx = static_cast<int>(ev::toDouble(vi));
            }
            std::string e;
            const bool ok = stream->submitSlot(idx, gpuAudioRegistry().progs, &e);
            if (!ok && !e.empty()) return ev::throwTypeError("GpuAudioStream.submitSlot: " + e);
            return ev::fromBool(ok);
        });

        handle.def("poll", 0, [stream](Value, std::span<const Value>) -> Value {
            return ev::fromDouble(static_cast<double>(stream->poll()));
        });

        handle.def("setBodyInfo", 2, [stream](Value, std::span<const Value> args) -> Value {
            if (stream->destroyed || args.size() < 2 || !ev::isObject(args[1])) return ev::undefined();
            const int32_t bodyId = static_cast<int32_t>(ev::toDouble(args[0]));
            ev::Persistent info(args[1]);
            auto& bm = stream->bodies[bodyId];
            Value vm = ev::getProperty(info.get(), "material");
            if (ev::isString(vm)) { bm.material = ev::toUtf8(vm); bm.hasCustomMaterial = true; }
            Value vsz = ev::getProperty(info.get(), "size");
            if (ev::isNumber(vsz)) { bm.sizeMetres = std::max(0.05f, static_cast<float>(ev::toDouble(vsz))); bm.hasCustomSize = true; }
            Value vmass = ev::getProperty(info.get(), "mass");
            if (ev::isNumber(vmass)) bm.massKg = std::max(0.01f, static_cast<float>(ev::toDouble(vmass)));
            Value vsh = ev::getProperty(info.get(), "shape");
            if (ev::isString(vsh)) bm.shape = parseShapeStr(vsh);
            if (stream->engine && bm.emitterId != 0 && stream->engine->worldAudio().hasEmitter(bm.emitterId)) {
                auto& wa = stream->engine->worldAudio();
                wa.setEmitterMaterial(bm.emitterId, bm.material);
                wa.setEmitterGeometry(bm.emitterId, bm.sizeMetres, bm.shape, bm.massKg);
            }
            return ev::undefined();
        });

        handle.def("inheritBody", 3, [stream](Value, std::span<const Value> args) -> Value {
            if (stream->destroyed || args.size() < 2) return ev::fromBool(false);
            const int32_t childId = static_cast<int32_t>(ev::toDouble(args[0]));
            const int32_t parentId = static_cast<int32_t>(ev::toDouble(args[1]));
            auto pit = stream->bodies.find(parentId);
            BodyMeta child;
            if (pit != stream->bodies.end()) {
                child.material = pit->second.material;
                child.hasCustomMaterial = pit->second.hasCustomMaterial;
                child.sizeMetres = pit->second.sizeMetres;
                child.hasCustomSize = pit->second.hasCustomSize;
                child.massKg = pit->second.massKg;
                child.shape = pit->second.shape;
            }
            if (args.size() >= 3 && ev::isObject(args[2])) {
                ev::Persistent opts(args[2]);
                Value vm = ev::getProperty(opts.get(), "material");
                if (ev::isString(vm)) { child.material = ev::toUtf8(vm); child.hasCustomMaterial = true; }
                Value vsz = ev::getProperty(opts.get(), "size");
                if (ev::isNumber(vsz)) { child.sizeMetres = std::max(0.05f, static_cast<float>(ev::toDouble(vsz))); child.hasCustomSize = true; }
                Value vmass = ev::getProperty(opts.get(), "mass");
                if (ev::isNumber(vmass)) child.massKg = std::max(0.01f, static_cast<float>(ev::toDouble(vmass)));
                Value vsh = ev::getProperty(opts.get(), "shape");
                if (ev::isString(vsh)) child.shape = parseShapeStr(vsh);
            }
            auto existing = stream->bodies.find(childId);
            if (existing != stream->bodies.end()) {
                child.emitterId = existing->second.emitterId;
            }
            stream->bodies[childId] = child;
            if (stream->engine && child.emitterId != 0 && stream->engine->worldAudio().hasEmitter(child.emitterId)) {
                auto& wa = stream->engine->worldAudio();
                wa.setEmitterMaterial(child.emitterId, child.material);
                wa.setEmitterGeometry(child.emitterId, child.sizeMetres, child.shape, child.massKg);
            }
            return ev::fromBool(pit != stream->bodies.end());
        });

        handle.def("stats", 0, [stream](Value, std::span<const Value>) -> Value {
            ObjectBuilder st;
            st.set("submittedBatches", ev::fromDouble(static_cast<double>(stream->submittedBatches)));
            st.set("harvestedBatches", ev::fromDouble(static_cast<double>(stream->harvestedBatches)));
            st.set("totalSubmittedGpu", ev::fromDouble(static_cast<double>(stream->totalSubmittedGpu)));
            st.set("totalDiscreteHarvested", ev::fromDouble(static_cast<double>(stream->totalDiscreteHarvested)));
            st.set("totalClusterEvents", ev::fromDouble(static_cast<double>(stream->totalClusterEvents)));
            st.set("totalClusterBucketsUsed", ev::fromDouble(static_cast<double>(stream->totalClusterBucketsUsed)));
            st.set("totalClusterEnergy", ev::fromDouble(stream->totalClusterEnergy));
            st.set("trackedBodies", ev::fromDouble(static_cast<double>(stream->bodies.size())));
            return st.get();
        });

        handle.def("destroy", 0, [stream](Value, std::span<const Value>) -> Value {
            stream->destroy();
            return ev::undefined();
        });

        return handle.get();
    });
}

} // namespace bro::bronze_host
