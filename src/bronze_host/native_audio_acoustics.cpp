// `bro.audio` world-acoustics bindings: SceneGraph & occupancy-grid binding,
// ray budget / gain tuning, Kurze-Anderson diffraction telemetry, and direct
// GPU occupancy scanning (`createGpuOccupancyScanner`).

#include "bronze_host/host_builder.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/native_scene_internal.h"
#include "embed/embed_typed_array.h"
#include "engine/audio_acoustics.h"
#include "engine/audio_emitter_manager.h"
#include "engine/engine.h"
#include "engine/scene_audio_sync.h"

#include <brokernel/api.h>
#include <brokernel/brokernel.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

constexpr int kOccRingSlots = 2;
constexpr int kMaxOccCells = 262144;

constexpr const char* kOccKernelSource = R"BK(
@kernel @grid(1)
fn k_occ_clear(g: grid<1>, OCC: rw_store<i32, 1>, total: i32) {
    let i: i32 = g.x();
    if i >= total {
        return;
    }
    OCC[i] = 0;
}

@kernel @grid(1)
fn k_occ_splat_spheres(
    g: grid<1>,
    POS_RAD: read_store<f32, 1>,
    count: i32,
    OCC: rw_store<i32, 1>,
    ox: f32,
    oy: f32,
    oz: f32,
    inv_cell: f32,
    nx: i32,
    ny: i32,
    nz: i32
) {
    let i: i32 = g.x();
    if i >= count {
        return;
    }
    let b: i32 = i * 4;
    let px: f32 = POS_RAD[b + 0];
    let py: f32 = POS_RAD[b + 1];
    let pz: f32 = POS_RAD[b + 2];
    let r: f32 = POS_RAD[b + 3];
    if r <= 0.0 {
        return;
    }
    let cx: i32 = i32(floor((px - ox) * inv_cell));
    let cy: i32 = i32(floor((py - oy) * inv_cell));
    let cz: i32 = i32(floor((pz - oz) * inv_cell));
    let rx: i32 = i32(ceil(r * inv_cell));
    let rad: i32 = (rx < 2) ? rx : 2;
    let x0: i32 = (cx - rad > 0) ? (cx - rad) : 0;
    let x1: i32 = (cx + rad < nx - 1) ? (cx + rad) : (nx - 1);
    let y0: i32 = (cy - rad > 0) ? (cy - rad) : 0;
    let y1: i32 = (cy + rad < ny - 1) ? (cy + rad) : (ny - 1);
    let z0: i32 = (cz - rad > 0) ? (cz - rad) : 0;
    let z1: i32 = (cz + rad < nz - 1) ? (cz + rad) : (nz - 1);
    if x0 > x1 || y0 > y1 || z0 > z1 {
        return;
    }
    for zz in z0..(z1 + 1) {
        let zBase: i32 = zz * ny;
        for yy in y0..(y1 + 1) {
            let yBase: i32 = (zBase + yy) * nx;
            for xx in x0..(x1 + 1) {
                OCC[yBase + xx] = 1;
            }
        }
    }
}
)BK";

struct OccPrograms {
    std::shared_ptr<brokernel::api::GpuDevice> device;
    brokernel::CompileResult compiled;
    const brokernel::CompiledKernel* kClear = nullptr;
    const brokernel::CompiledKernel* kSplat = nullptr;
    std::shared_ptr<brokernel::api::GpuProgram> pClear;
    std::shared_ptr<brokernel::api::GpuProgram> pSplat;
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
        compiled = comp.compile_source(kOccKernelSource, "<bro:audio_gpu_occ.bk>", copts);
        if (!compiled.ok) {
            if (err) *err = compiled.error_message();
            return false;
        }
        kClear = compiled.find_kernel("k_occ_clear");
        kSplat = compiled.find_kernel("k_occ_splat_spheres");
        if (!kClear || !kSplat) {
            if (err) *err = "missing occupancy kernel entry point";
            return false;
        }
        pClear = device->createProgram(*kClear, err);
        if (!pClear) return false;
        pSplat = device->createProgram(*kSplat, err);
        if (!pSplat) return false;
        valid = true;
        return true;
    }

    void reset() {
        pClear.reset();
        pSplat.reset();
        kClear = kSplat = nullptr;
        device.reset();
        valid = false;
    }
};

struct GpuOccScanner {
    enum class SlotState : uint8_t { Free = 0, Recording = 1, ReadbackPending = 2 };
    struct Slot {
        SlotState state = SlotState::Free;
        std::shared_ptr<brokernel::api::GpuBuffer> occBuf;
        std::shared_ptr<brokernel::api::GpuReadback> rb;
    };

    engine::Engine* engine = nullptr;
    std::shared_ptr<brokernel::api::GpuDevice> device;
    float origin[3] = {0.0f, 0.0f, 0.0f};
    float cellSize = 1.0f;
    int dims[3] = {16, 8, 16};
    int totalCells = 0;
    Slot slots[kOccRingSlots];
    int activeSlot = -1;
    int nextSlot = 0;
    bool destroyed = false;

    uint64_t submittedScans = 0;
    uint64_t harvestedScans = 0;
    uint64_t occupiedCells = 0;

    bool init(engine::Engine* eng, std::shared_ptr<brokernel::api::GpuDevice> dev, std::string* err) {
        engine = eng;
        device = std::move(dev);
        totalCells = dims[0] * dims[1] * dims[2];
        if (!device || !device->available() || totalCells <= 0 || totalCells > kMaxOccCells) {
            if (err) *err = "invalid GPU occupancy grid dimensions";
            return false;
        }
        const size_t bytes = static_cast<size_t>(totalCells) * sizeof(int32_t);
        for (int s = 0; s < kOccRingSlots; ++s) {
            slots[s].occBuf = device->createBuffer(bytes, err);
            if (!slots[s].occBuf) {
                destroy();
                return false;
            }
        }
        return true;
    }

    int begin(OccPrograms& progs, std::string* err) {
        if (destroyed || !device || !progs.valid) return -1;
        if (activeSlot >= 0) return activeSlot;
        for (int k = 0; k < kOccRingSlots; ++k) {
            const int idx = (nextSlot + k) % kOccRingSlots;
            if (slots[idx].state == SlotState::Free) {
                auto& sl = slots[idx];
                brokernel::KernelArg args[2] = {
                    brokernel::KernelArg::device(sl.occBuf->address(), sl.occBuf->bytes(), sl.occBuf->capacity()),
                    brokernel::KernelArg(static_cast<int32_t>(totalCells)),
                };
                brokernel::GpuLaunch launch;
                if (!progs.kClear->gpu_launch(brokernel::GridShape(totalCells),
                                              std::span<const brokernel::KernelArg>(args, 2), 0, launch, err)) {
                    return -1;
                }
                if (!device->dispatch(*progs.pClear, *progs.kClear, launch, err)) return -1;
                sl.state = SlotState::Recording;
                activeSlot = idx;
                nextSlot = (idx + 1) % kOccRingSlots;
                return idx;
            }
        }
        return -1;
    }

    bool splatSpheres(OccPrograms& progs, const std::shared_ptr<brokernel::api::GpuBuffer>& posRadBuf,
                      int count, std::string* err) {
        if (destroyed || activeSlot < 0 || !posRadBuf || count <= 0 || !progs.valid) return false;
        if (!posRadBuf->prepareForGpu(err)) return false;
        auto& sl = slots[activeSlot];
        const float invCell = 1.0f / std::max(1e-4f, cellSize);
        brokernel::KernelArg args[10] = {
            brokernel::KernelArg::device(posRadBuf->address(), posRadBuf->bytes(), posRadBuf->capacity()),
            brokernel::KernelArg(static_cast<int32_t>(count)),
            brokernel::KernelArg::device(sl.occBuf->address(), sl.occBuf->bytes(), sl.occBuf->capacity()),
            brokernel::KernelArg(origin[0]),
            brokernel::KernelArg(origin[1]),
            brokernel::KernelArg(origin[2]),
            brokernel::KernelArg(invCell),
            brokernel::KernelArg(static_cast<int32_t>(dims[0])),
            brokernel::KernelArg(static_cast<int32_t>(dims[1])),
            brokernel::KernelArg(static_cast<int32_t>(dims[2])),
        };
        brokernel::GpuLaunch launch;
        if (!progs.kSplat->gpu_launch(brokernel::GridShape(count),
                                      std::span<const brokernel::KernelArg>(args, 10), 0, launch, err)) {
            return false;
        }
        return device->dispatch(*progs.pSplat, *progs.kSplat, launch, err);
    }

    bool submit(std::string* err) {
        if (destroyed || activeSlot < 0 || !device) return false;
        auto& sl = slots[activeSlot];
        const size_t bytes = static_cast<size_t>(totalCells) * sizeof(int32_t);
        sl.rb = sl.occBuf->readLater(0, bytes, err);
        if (!sl.rb) return false;
        sl.state = SlotState::ReadbackPending;
        activeSlot = -1;
        ++submittedScans;
        return true;
    }

    int poll() {
        if (destroyed || !engine) return 0;
        int harvested = 0;
        for (int s = 0; s < kOccRingSlots; ++s) {
            auto& sl = slots[s];
            if (sl.state != SlotState::ReadbackPending || !sl.rb || !sl.rb->ready()) continue;
            const auto* src = static_cast<const int32_t*>(sl.rb->data());
            const size_t n = std::min<size_t>(static_cast<size_t>(totalCells),
                                              sl.rb->bytes() / sizeof(int32_t));
            engine::AcousticOccupancyGrid grid;
            grid.origin[0] = origin[0];
            grid.origin[1] = origin[1];
            grid.origin[2] = origin[2];
            grid.cellSize = cellSize;
            grid.dims[0] = dims[0];
            grid.dims[1] = dims[1];
            grid.dims[2] = dims[2];
            grid.cells.assign(static_cast<size_t>(totalCells), 0);
            uint64_t occCount = 0;
            for (size_t i = 0; i < n; ++i) {
                if (src[i] != 0) {
                    grid.cells[i] = 1;
                    ++occCount;
                }
            }
            engine->worldAudio().acoustics().setOccupancyGrid(grid);
            occupiedCells = occCount;
            ++harvestedScans;
            ++harvested;
            sl.rb.reset();
            sl.state = SlotState::Free;
        }
        return harvested;
    }

    void destroy() {
        if (destroyed) return;
        destroyed = true;
        if (engine) engine->worldAudio().acoustics().clearOccupancyGrid();
        for (int s = 0; s < kOccRingSlots; ++s) {
            slots[s].rb.reset();
            if (slots[s].occBuf) slots[s].occBuf->destroy();
            slots[s].occBuf.reset();
            slots[s].state = SlotState::Free;
        }
        activeSlot = -1;
        device.reset();
        engine = nullptr;
    }

    ~GpuOccScanner() { destroy(); }
};

struct GpuOccRegistry {
    OccPrograms progs;
    std::vector<std::weak_ptr<GpuOccScanner>> scanners;
    engine::Engine* hookedEngine = nullptr;
};

GpuOccRegistry& gpuOccRegistry() {
    static GpuOccRegistry reg;
    return reg;
}

void ensureOccHooks(engine::Engine* eng) {
    if (!eng) return;
    auto& reg = gpuOccRegistry();
    if (reg.hookedEngine == eng) return;
    reg.hookedEngine = eng;
    eng->addFramePump([] {
        auto& r = gpuOccRegistry();
        for (auto it = r.scanners.begin(); it != r.scanners.end();) {
            if (auto sp = it->lock(); sp && !sp->destroyed) {
                sp->poll();
                ++it;
            } else {
                it = r.scanners.erase(it);
            }
        }
    });
    eng->addShutdownHook([] {
        auto& r = gpuOccRegistry();
        for (auto& wk : r.scanners) {
            if (auto sp = wk.lock()) sp->destroy();
        }
        r.scanners.clear();
        r.progs.reset();
        r.hookedEngine = nullptr;
    });
}

const char* envName(engine::AcousticEnvironment e) {
    switch (e) {
    case engine::AcousticEnvironment::Interior: return "interior";
    case engine::AcousticEnvironment::StreetCanyon: return "street_canyon";
    case engine::AcousticEnvironment::Canopy: return "canopy";
    default: return "open";
    }
}

bool readVec3(Value v, float out[3]) {
    if (!ev::isObject(v)) return false;
    ev::Persistent vp(v);
    out[0] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 0)));
    out[1] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 1)));
    out[2] = static_cast<float>(ev::toDouble(ev::getElement(vp.get(), 2)));
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

} // namespace

void installWorldAudioAcousticsApi(ObjectBuilder& audioObj) {
    audioObj.def("bindScene", 1, [](Value, std::span<const Value> a) -> Value {
        if (a.empty()) return ev::fromBool(false);
        if (auto* g = unwrapSceneGraph(a[0])) {
            if (auto* eng = hostEngine()) {
                eng->sceneAudioSync().setAcousticsScene(g->livenessToken());
                return ev::fromBool(true);
            }
        }
        return ev::fromBool(false);
    });

    audioObj.def("unbindScene", 0, [](Value, std::span<const Value>) -> Value {
        if (auto* eng = hostEngine()) eng->sceneAudioSync().clearAcousticsScene();
        return ev::undefined();
    });

    audioObj.def("setOccupancyGrid", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        if (!eng) return ev::fromBool(false);
        if (a.empty() || ev::isNull(a[0]) || ev::isUndefined(a[0])) {
            eng->worldAudio().acoustics().clearOccupancyGrid();
            return ev::fromBool(true);
        }
        if (!ev::isObject(a[0])) return ev::fromBool(false);
        ev::Persistent opts(a[0]);
        engine::AcousticOccupancyGrid g;
        if (!readVec3(ev::getProperty(opts.get(), "origin"), g.origin)) return ev::fromBool(false);
        Value vcs = ev::getProperty(opts.get(), "cellSize");
        if (!ev::isNumber(vcs)) return ev::fromBool(false);
        g.cellSize = static_cast<float>(ev::toDouble(vcs));
        Value vdims = ev::getProperty(opts.get(), "dims");
        if (!ev::isObject(vdims)) return ev::fromBool(false);
        ev::Persistent dims(vdims);
        for (uint32_t i = 0; i < 3; ++i) {
            g.dims[i] = static_cast<int>(ev::toDouble(ev::getElement(dims.get(), i)));
        }
        if (g.dims[0] <= 0 || g.dims[1] <= 0 || g.dims[2] <= 0) return ev::fromBool(false);
        const size_t need = static_cast<size_t>(g.dims[0]) * g.dims[1] * g.dims[2];
        g.cells.assign(need, 0);

        Value vdata = ev::getProperty(opts.get(), "data");
        if (auto info = ev::typedArrayInfo(vdata)) {
            const size_t n = std::min<size_t>(need, info.byteLength);
            for (size_t i = 0; i < n; ++i) g.cells[i] = info.data[i] != 0 ? 1 : 0;
        } else if (ev::isObject(vdata)) {
            ev::Persistent arr(vdata);
            const size_t n = std::min(need, static_cast<size_t>(
                std::max(0.0, ev::toDouble(ev::getProperty(arr.get(), "length")))));
            for (size_t i = 0; i < n; ++i) {
                g.cells[i] = ev::toDouble(ev::getElement(arr.get(), static_cast<uint32_t>(i))) != 0.0 ? 1 : 0;
            }
        } else {
            return ev::fromBool(false);
        }
        eng->worldAudio().acoustics().setOccupancyGrid(g);
        return ev::fromBool(true);
    });

    audioObj.def("createGpuOccupancyScanner", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        auto dev = brokernel::api::gpuDevice();
        if (!eng || !dev || !dev->available()) return ev::null();
        ensureOccHooks(eng);
        auto& reg = gpuOccRegistry();
        std::string err;
        if (!reg.progs.init(dev, &err)) {
            return ev::throwTypeError("bro.audio.createGpuOccupancyScanner: " + err);
        }

        auto sc = std::make_shared<GpuOccScanner>();
        if (!a.empty() && ev::isObject(a[0])) {
            ev::Persistent opts(a[0]);
            readVec3(ev::getProperty(opts.get(), "origin"), sc->origin);
            Value vcs = ev::getProperty(opts.get(), "cellSize");
            if (ev::isNumber(vcs)) sc->cellSize = std::clamp(static_cast<float>(ev::toDouble(vcs)), 0.1f, 32.0f);
            Value vdims = ev::getProperty(opts.get(), "dims");
            if (ev::isObject(vdims)) {
                ev::Persistent d(vdims);
                for (uint32_t i = 0; i < 3; ++i) {
                    sc->dims[i] = std::clamp(static_cast<int>(ev::toDouble(ev::getElement(d.get(), i))), 2, 128);
                }
            }
        }
        if (!sc->init(eng, dev, &err)) {
            return ev::throwTypeError("bro.audio.createGpuOccupancyScanner: " + err);
        }
        reg.scanners.push_back(sc);

        ObjectBuilder o;
        o.def("begin", 0, [sc](Value, std::span<const Value>) -> Value {
            auto& r = gpuOccRegistry();
            std::string e;
            const int idx = sc->begin(r.progs, &e);
            if (idx < 0) return ev::null();
            ObjectBuilder slot;
            slot.set("OCC", brokernel::api::bufferValue(sc->slots[idx].occBuf));
            slot.set("index", ev::fromDouble(static_cast<double>(idx)));
            return slot.get();
        });
        o.def("splatSpheres", 2, [sc](Value, std::span<const Value> args) -> Value {
            if (args.size() < 2) return ev::fromBool(false);
            auto buf = brokernel::api::bufferOf(args[0]);
            const int count = static_cast<int>(std::max(0.0, ev::toDouble(args[1])));
            if (!buf || count <= 0) return ev::fromBool(false);
            auto& r = gpuOccRegistry();
            std::string e;
            return ev::fromBool(sc->splatSpheres(r.progs, buf, count, &e));
        });
        o.def("submit", 0, [sc](Value, std::span<const Value>) -> Value {
            std::string e;
            return ev::fromBool(sc->submit(&e));
        });
        o.def("scanSpheres", 2, [sc](Value, std::span<const Value> args) -> Value {
            if (args.size() < 2) return ev::fromBool(false);
            auto buf = brokernel::api::bufferOf(args[0]);
            const int count = static_cast<int>(std::max(0.0, ev::toDouble(args[1])));
            if (!buf || count <= 0) return ev::fromBool(false);
            auto& r = gpuOccRegistry();
            std::string e;
            if (sc->begin(r.progs, &e) < 0) return ev::fromBool(false);
            if (!sc->splatSpheres(r.progs, buf, count, &e)) return ev::fromBool(false);
            return ev::fromBool(sc->submit(&e));
        });
        o.def("poll", 0, [sc](Value, std::span<const Value>) -> Value {
            return ev::fromDouble(static_cast<double>(sc->poll()));
        });
        o.def("stats", 0, [sc](Value, std::span<const Value>) -> Value {
            ObjectBuilder st;
            st.set("submittedScans", ev::fromDouble(static_cast<double>(sc->submittedScans)));
            st.set("harvestedScans", ev::fromDouble(static_cast<double>(sc->harvestedScans)));
            st.set("occupiedCells", ev::fromDouble(static_cast<double>(sc->occupiedCells)));
            st.set("totalCells", ev::fromDouble(static_cast<double>(sc->totalCells)));
            return st.get();
        });
        o.def("destroy", 0, [sc](Value, std::span<const Value>) -> Value {
            sc->destroy();
            return ev::undefined();
        });
        return o.get();
    });

    audioObj.def("setAcoustics", 1, [](Value, std::span<const Value> a) -> Value {
        auto* eng = hostEngine();
        if (!eng || a.empty() || !ev::isObject(a[0])) return ev::undefined();
        ev::Persistent opts(a[0]);
        auto cfg = eng->worldAudio().acoustics().config();
        Value v;
        v = ev::getProperty(opts.get(), "enabled");
        if (ev::isBool(v)) cfg.enabled = ev::toBool(v);
        v = ev::getProperty(opts.get(), "rayBudget");
        if (ev::isNumber(v)) cfg.rayBudgetPerFrame = std::clamp(static_cast<int>(ev::toDouble(v)), 16, 1024);
        v = ev::getProperty(opts.get(), "reflectionGain");
        if (ev::isNumber(v)) cfg.reflectionGain = std::clamp(static_cast<float>(ev::toDouble(v)), 0.0f, 3.0f);
        v = ev::getProperty(opts.get(), "reverbGain");
        if (ev::isNumber(v)) cfg.reverbGain = std::clamp(static_cast<float>(ev::toDouble(v)), 0.0f, 3.0f);
        v = ev::getProperty(opts.get(), "maxReflectionDistance");
        if (ev::isNumber(v)) cfg.maxReflectionDistanceM = std::clamp(static_cast<float>(ev::toDouble(v)), 2.0f, 150.0f);
        eng->worldAudio().acoustics().setConfig(cfg);
        return ev::undefined();
    });

    audioObj.def("acousticsStats", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = hostEngine();
        ObjectBuilder o;
        if (eng) {
            const auto& s = eng->worldAudio().acoustics().stats();
            o.set("enabled", ev::fromBool(s.enabled));
            o.set("environment", ev::fromUtf8(envName(s.environment)));
            o.set("reverbSend", ev::fromDouble(static_cast<double>(s.reverbSend)));
            o.set("roofShelter", ev::fromDouble(static_cast<double>(s.roofShelter)));
            o.set("rt60Sec", ev::fromDouble(static_cast<double>(s.rt60Sec)));
            o.set("roomSize", ev::fromDouble(static_cast<double>(s.roomSize)));
            o.set("hfDamping", ev::fromDouble(static_cast<double>(s.hfDamping)));
            o.set("meanFreePathM", ev::fromDouble(static_cast<double>(s.meanFreePathM)));
            o.set("enclosure", ev::fromDouble(static_cast<double>(s.enclosure)));
            o.set("geometryGen", ev::fromDouble(static_cast<double>(s.geometryGen)));
            o.set("raysCastLastFrame", ev::fromDouble(static_cast<double>(s.raysCastLastFrame)));
            o.set("activeReflectionTaps", ev::fromDouble(static_cast<double>(s.activeReflectionTaps)));
            o.set("meanOcclusion", ev::fromDouble(static_cast<double>(s.meanOcclusion)));
            o.set("diffractedEmitters", ev::fromDouble(static_cast<double>(s.diffractedEmitters)));
            o.set("meanDiffractionDeltaM", ev::fromDouble(static_cast<double>(s.meanDiffractionDeltaM)));
        }
        return o.get();
    });

    audioObj.def("environmentState", 0, [](Value, std::span<const Value>) -> Value {
        auto* eng = hostEngine();
        ObjectBuilder o;
        if (eng) {
            const auto& s = eng->worldAudio().acoustics().stats();
            o.set("environment", ev::fromUtf8(envName(s.environment)));
            o.set("rt60Sec", ev::fromDouble(static_cast<double>(s.rt60Sec)));
            o.set("roomSize", ev::fromDouble(static_cast<double>(s.roomSize)));
            o.set("hfDamping", ev::fromDouble(static_cast<double>(s.hfDamping)));
            o.set("meanFreePathM", ev::fromDouble(static_cast<double>(s.meanFreePathM)));
            o.set("enclosure", ev::fromDouble(static_cast<double>(s.enclosure)));
            o.set("roofShelter", ev::fromDouble(static_cast<double>(s.roofShelter)));
            o.set("reverbSend", ev::fromDouble(static_cast<double>(s.reverbSend)));
        }
        return o.get();
    });
}

} // namespace bro::bronze_host
