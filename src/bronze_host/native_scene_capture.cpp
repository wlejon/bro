// native_scene_capture.cpp — SceneGraph frame capture and inspection bindings
// (toImageData, captureFrame, captureToBuffer, captureTensor, inspect*).

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_shared_tensor.h"
#include "bronze_host/host_tensor_gpu_bridge.h"
#include "bronze_host/host_values.h"
#include "engine/engine.h"
#include "render/vulkan_compute.h"
#include "render/vulkan_context.h"
#include "scene/gbuffer_export_types.h"
#include "scene/vulkan/frame/scene_inspect_record.h"

#include <brokernel/api.h>
#include <brotensor/api.h>
#include <brotensor/kernel_interop.h>
#include <brotensor/runtime.h>
#include <brotensor/tensor.h>

#include <string>
#include <vector>

namespace bro::bronze_host {
namespace {

constexpr const char* kInspectStatNames[] = {
    "width", "height", "compared", "same", "rose", "sank", "appeared", "vanished",
    "newView", "sky", "normalDeg", "normalMoved", "luma", "lumaMoved", "skyLuma",
    "turnDeg", "rollDeg", "travel", "medianDist", "nearDist", "lumaSpread"
};
constexpr size_t kInspectBaseCount = std::size(kInspectStatNames);
constexpr size_t kInspectStatStride = kInspectBaseCount + 12;

Value buildInspectStats(const std::vector<double>& s, size_t at) {
    ev::ObjectBuilder out;
    for (size_t i = 0; i < kInspectBaseCount; ++i) {
        if (i == 2) out.set(kInspectStatNames[i], ev::fromBool(s[at + i] != 0.0));
        else out.set(kInspectStatNames[i], ev::fromDouble(s[at + i]));
    }
    ev::ArrayBuilder bands;
    for (size_t i = at + kInspectBaseCount; i + 2 < at + kInspectStatStride; i += 3) {
        ev::ObjectBuilder band;
        band.set("moved", ev::fromDouble(s[i]));
        band.set("normalMoved", ev::fromDouble(s[i + 1]));
        band.set("lumaMoved", ev::fromDouble(s[i + 2]));
        bands.push(band.get());
    }
    out.set("bands", bands.get());
    return out.get();
}

int inspectImageKindOf(Value opts) {
    if (!ev::isObject(opts)) return 0;
    Value imgV = ev::getProperty(opts, "image");
    if (!ev::isString(imgV)) return 0;
    std::string img = ev::toUtf8(imgV);
    if (img == "change") return 1;
    if (img == "normals") return 2;
    return 0;
}

Value sgInspectFrame(Value self, std::span<const Value> a) {
    int image = (!a.empty()) ? inspectImageKindOf(a[0]) : 0;
    if (auto* eng = hostEngine()) eng->renderPendingScenes(/*forRead=*/true);
    std::vector<double> stats;
    std::vector<uint8_t> px;
    if (auto* g = unwrapSceneGraph(self)) g->renderer().inspectFrame(image, stats, px);
    if (stats.size() < kInspectStatStride) return ev::null();

    ev::Persistent outP(buildInspectStats(stats, 0));
    if (image != 0) {
        Value imgVal = px.empty() ? ev::null() : makeUint8Array(px);
        outP.set(ev::setProperty(outP.get(), "image", imgVal));
    }
    return outP.get();
}

Value sgInspectRecording(Value, std::span<const Value> a) {
    const ev::Persistent optsP(a.size() >= 2 ? a[1] : ev::undefined());
    std::string path = a.empty() ? "undefined" : ev::toUtf8(a[0]);
    int image = inspectImageKindOf(optsP.get());
    std::vector<uint32_t> wanted;
    if (image != 0 && ev::isObject(optsP.get())) {
        std::vector<double> framesV;
        if (readSceneDoubles(ev::getProperty(optsP.get(), "frames"), framesV)) {
            for (double f : framesV) {
                if (f >= 0.0) wanted.push_back(static_cast<uint32_t>(f));
            }
        }
    }
    const auto kind = image == 2 ? scene::vk::ViewInspector::Image::Normals
                    : image == 1 ? scene::vk::ViewInspector::Image::Change
                                 : scene::vk::ViewInspector::Image::None;
    std::vector<double> stats;
    std::vector<std::vector<uint8_t>> images;
    uint32_t w = 0, h = 0;
    std::string err;
    scene::vk::inspectRecording(path, kind, wanted, stats, images, w, h, err);
    if (!err.empty()) return ev::throwError("inspectRecording: " + err);

    ev::ArrayBuilder framesArr;
    for (size_t at = 0; at + kInspectStatStride <= stats.size(); at += kInspectStatStride) {
        framesArr.push(buildInspectStats(stats, at));
    }
    ev::ObjectBuilder out;
    out.set("frames", framesArr.get());
    if (image != 0) {
        ev::ArrayBuilder imgsArr;
        for (size_t k = 0; k < wanted.size(); ++k) {
            if (k < images.size() && !images[k].empty()) {
                imgsArr.push(makeUint8Array(images[k]));
            } else {
                imgsArr.push(ev::null());
            }
        }
        out.set("images", imgsArr.get());
    }
    return out.get();
}

Value sgToImageData(Value self, std::span<const Value>) {
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::null();
    if (auto* eng = hostEngine()) eng->redrawSkippedScenes();
    int w = 0, h = 0;
    std::vector<uint8_t> pixels = g->readTonemapPixelsRGBA(w, h);
    return (pixels.empty() || w <= 0 || h <= 0) ? ev::null() : makeImageDataValue(w, h, pixels.data());
}

Value sgCaptureFrame(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || g->parked()) {
        return ev::throwError("captureFrame: the scene is detached; attachTo a canvas of the document first");
    }
    if (a.size() >= 2 && !ev::isUndefined(a[0]) && !ev::isUndefined(a[1])) {
        const ev::Persistent hP(a[1]);
        double w = ev::toDouble(a[0]);
        double h = ev::toDouble(hP.get());
        g = unwrapSceneGraph(selfP.get());
        if (!g || g->parked()) {
            return ev::throwError("captureFrame: the scene is detached; attachTo a canvas of the document first");
        }
        g->setCanvasSize(static_cast<float>(w), static_cast<float>(h));
    }
    if (auto* eng = hostEngine()) {
        eng->beginReadFrame();
        eng->redrawSkippedScenes();
    }
    const uint64_t serialBefore = g->renderer().renderSerial();
    g->renderForRead();
    // A render that did not run (its reason logged) leaves the previous
    // render's pixels to read: a capture of the scene as it was, not as it is.
    if (serialBefore != 0 && g->renderer().renderSerial() == serialBefore)
        return ev::throwError("captureFrame: the scene's render did not run (see the log)");
    if (auto* eng = hostEngine()) eng->redrawSkippedScenes();
    int w = 0, h = 0;
    std::vector<uint8_t> pixels = g->readTonemapPixelsRGBA(w, h);
    // It was rendered, so there is a picture: that it cannot be had is the
    // GPU's failure, most often its device lost under other work.
    if (pixels.empty() || w <= 0 || h <= 0)
        return ev::throwError("captureFrame: the picture could not be read back from the GPU (see the log)");
    return makeImageDataValue(w, h, pixels.data());
}

bool parseCaptureDevice(const std::string& s, brotensor::Device& out) {
    if (s == "cpu") { out = brotensor::Device::CPU; return true; }
    if (s == "vulkan" || s == "vk") { out = brotensor::Device::vulkan(0); return true; }
    if (s == "cuda") { out = brotensor::Device::cuda(0); return true; }
    if (s == "metal") { out = brotensor::Device::metal(0); return true; }
    if (s == "auto") { out = brotensor::default_device(); return true; }
    return false;
}

Value sgCaptureToBuffer(Value self, std::span<const Value> a) {
    if (a.empty()) return ev::throwTypeError("captureToBuffer: expects a KernelBuffer");
    const ev::Persistent selfP(self), bufP(a[0]);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || g->parked()) {
        return ev::throwError("captureToBuffer: the scene is detached; attachTo a canvas of the document first");
    }
    if (a.size() >= 3 && !ev::isUndefined(a[1]) && !ev::isUndefined(a[2])) {
        const ev::Persistent hP(a[2]);
        double w = ev::toDouble(a[1]);
        double h = ev::toDouble(hP.get());
        g = unwrapSceneGraph(selfP.get());
        if (!g || g->parked()) {
            return ev::throwError("captureToBuffer: the scene is detached; attachTo a canvas of the document first");
        }
        g->setCanvasSize(static_cast<float>(w), static_cast<float>(h));
    }
    if (auto* eng = hostEngine()) {
        eng->beginReadFrame();
        eng->redrawSkippedScenes();
    }
    g->renderForRead();
    if (auto* eng = hostEngine()) eng->redrawSkippedScenes();

    int w = 0, h = 0;
    std::string err;
    uint64_t off = 0;
    if (auto cb = computeBufferWithOffset(bufP.get(), off); cb && off == 0) {
        if (!g->copyTonemapToBuffer(*cb, w, h, &err)) {
            return ev::throwError("captureToBuffer: " + err);
        }
    } else if (auto kb = brokernel::api::bufferOf(bufP.get())) {
        std::vector<uint8_t> pixels = g->readTonemapPixelsRGBA(w, h);
        if (pixels.empty() || w <= 0 || h <= 0) return ev::throwError("captureToBuffer: the picture could not be read from the GPU (see the log)");
        if (kb->bytes() < pixels.size()) {
            return ev::throwRangeError("captureToBuffer: KernelBuffer is smaller than rendered frame");
        }
        if (!kb->write(0, pixels.data(), pixels.size(), &err)) {
            return ev::throwError("captureToBuffer: " + (err.empty() ? "write failed" : err));
        }
    } else {
        return ev::throwTypeError("captureToBuffer: argument 0 must be a KernelBuffer");
    }

    ev::ObjectBuilder res;
    res.set("width", ev::fromDouble(w));
    res.set("height", ev::fromDouble(h));
    res.set("byteLength", ev::fromDouble(static_cast<double>(static_cast<size_t>(w) * h * 4)));
    return res.get();
}

Value sgCaptureTensor(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || g->parked()) {
        return ev::throwError("captureTensor: the scene is detached; attachTo a canvas of the document first");
    }

    bool asFloat = false;
    bool explicitDtype = false;
    bool targetHdr = false;
    brotensor::Device dev = brotensor::default_device();
    double reqW = 0.0, reqH = 0.0;
    bool hasSize = false;
    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        Value dtV = ev::getProperty(opts.get(), "dtype");
        if (ev::isString(dtV)) {
            explicitDtype = true;
            const std::string dtStr = ev::toUtf8(dtV);
            if (dtStr == "f32" || dtStr == "fp32" || dtStr == "float32") asFloat = true;
            else if (dtStr == "u8" || dtStr == "uint8" || dtStr == "i8" || dtStr == "int8") asFloat = false;
            else return ev::throwTypeError("captureTensor: dtype must be 'u8' or 'f32'");
        }
        Value tgtV = ev::getProperty(opts.get(), "target");
        if (ev::isString(tgtV)) {
            const std::string tgt = ev::toUtf8(tgtV);
            if (tgt == "hdr") targetHdr = true;
            else if (tgt == "ldr") targetHdr = false;
            else return ev::throwTypeError("captureTensor: target must be 'ldr' or 'hdr'");
        }
        if (targetHdr) {
            if (explicitDtype && !asFloat) {
                return ev::throwTypeError("captureTensor: target 'hdr' requires dtype 'f32'");
            }
            asFloat = true;
        }
        Value devV = ev::getProperty(opts.get(), "device");
        if (ev::isString(devV) && !parseCaptureDevice(ev::toUtf8(devV), dev)) {
            return ev::throwTypeError("captureTensor: unsupported device");
        }
        Value wV = ev::getProperty(opts.get(), "width");
        Value hV = ev::getProperty(opts.get(), "height");
        if (!ev::isUndefined(wV) && !ev::isUndefined(hV)) {
            reqW = ev::toDouble(wV);
            reqH = ev::toDouble(hV);
            hasSize = true;
        }
    }

    g = unwrapSceneGraph(selfP.get());
    if (!g || g->parked()) return ev::throwError("captureTensor: the scene is detached; attachTo a canvas of the document first");
    if (hasSize && reqW > 0.0 && reqH > 0.0) {
        g->setCanvasSize(static_cast<float>(reqW), static_cast<float>(reqH));
    }
    if (auto* eng = hostEngine()) {
        eng->beginReadFrame();
        eng->redrawSkippedScenes();
    }
    g->renderForRead();
    if (auto* eng = hostEngine()) eng->redrawSkippedScenes();

    try {
        ensureTensorApi();
        int w = 0, h = 0;

        // Fast GPU-resident path for f32 (HDR or LDR): single compute unpack straight into zero-copy shared VRAM.
        if (asFloat && engineCompute() != nullptr && engineVulkanContext() != nullptr) {
            const int tw = std::max(1, g->renderer().targetWidth());
            const int th = std::max(1, g->renderer().targetHeight());
            const int rows = tw * th;
            std::string err;
            SharedTensorAllocation shared;
            if (createZeroCopySharedTensor(rows, 4, brotensor::Dtype::FP32, dev, shared, &err) &&
                shared.computeBuffer != nullptr) {
                ev::Persistent tv(shared.tensorJs);
                ev::Persistent bv(shared.bufferJs);
                scene::GBufferExportOutputs outs{};
                if (targetHdr) outs.hdr = shared.computeBuffer.get();
                else outs.ldr = shared.computeBuffer.get();
                if (g->exportGBufferToBuffers(outs, w, h, &err) && w == tw && h == th) {
                    ev::ObjectBuilder res;
                    res.set("tensor", tv.get());
                    res.set("buffer", bv.get());
                    res.set("width", ev::fromDouble(w));
                    res.set("height", ev::fromDouble(h));
                    res.set("dtype", ev::fromUtf8("f32"));
                    res.set("target", ev::fromUtf8(targetHdr ? "hdr" : "ldr"));
                    res.set("zeroCopy", ev::fromBool(shared.zeroCopy));
                    return res.get();
                }
            }
            // Fallback GPU compute unpack via temporary ComputeBuffer + D2D/host copy (e.g. CPU target or CUDA).
            const size_t nbytes = static_cast<size_t>(rows) * 16u;
            auto tmpBuf = engineCompute()->createBuffer(nbytes, &err);
            if (tmpBuf) {
                scene::GBufferExportOutputs outs{};
                if (targetHdr) outs.hdr = tmpBuf.get();
                else outs.ldr = tmpBuf.get();
                if (g->exportGBufferToBuffers(outs, w, h, &err) && w == tw && h == th) {
                    brotensor::Tensor t = brotensor::Tensor::empty_on(dev, rows, 4, brotensor::Dtype::FP32);
                    if (copyComputeBufferToTensor(engineVulkanContext(), *tmpBuf, 0, t, nbytes, &err)) {
                        ev::Persistent tv(brotensor::api::createGpuTensorValue(std::move(t)));
                        ev::ObjectBuilder res;
                        res.set("tensor", tv.get());
                        res.set("width", ev::fromDouble(w));
                        res.set("height", ev::fromDouble(h));
                        res.set("dtype", ev::fromUtf8("f32"));
                        res.set("target", ev::fromUtf8(targetHdr ? "hdr" : "ldr"));
                        res.set("zeroCopy", ev::fromBool(false));
                        return res.get();
                    }
                }
            }
            if (targetHdr) {
                return ev::throwError("captureTensor: GPU HDR export failed: " + err);
            }
        } else if (targetHdr) {
            return ev::throwError("captureTensor: target 'hdr' requires Vulkan GPU rendering");
        }

        // Fast GPU-resident path for u8 RGBA8: copy tonemap -> temp ComputeBuffer -> D2D external memory -> Tensor.
        if (!asFloat && engineCompute() != nullptr && engineVulkanContext() != nullptr) {
            const int cw = std::max(1, static_cast<int>(g->canvasWidth()));
            const int ch = std::max(1, static_cast<int>(g->canvasHeight()));
            const size_t estBytes = static_cast<size_t>(cw) * static_cast<size_t>(ch) * 4;
            std::string err;
            auto tmpBuf = engineCompute()->createBuffer(estBytes, &err);
            if (tmpBuf && g->copyTonemapToBuffer(*tmpBuf, w, h, nullptr) && w > 0 && h > 0) {
                const int rows = w * h;
                const size_t nbytes = static_cast<size_t>(rows) * 4;
                brotensor::Tensor t = brotensor::Tensor::empty_on(dev, rows, 4, brotensor::Dtype::INT8);
                if (copyComputeBufferToTensor(engineVulkanContext(), *tmpBuf, 0, t, nbytes, &err)) {
                    ev::Persistent tv(brotensor::api::createGpuTensorValue(std::move(t)));
                    ev::ObjectBuilder res;
                    res.set("tensor", tv.get());
                    res.set("width", ev::fromDouble(w));
                    res.set("height", ev::fromDouble(h));
                    res.set("dtype", ev::fromUtf8("u8"));
                    return res.get();
                }
            }
        }

        std::vector<uint8_t> pixels = g->readTonemapPixelsRGBA(w, h);
        if (pixels.empty() || w <= 0 || h <= 0) return ev::throwError("captureTensor: the picture could not be read from the GPU (see the log)");
        const int rows = w * h;
        brotensor::Tensor t;
        if (asFloat) {
            std::vector<float> fp(static_cast<size_t>(rows) * 4);
            constexpr float kInv = 1.0f / 255.0f;
            for (size_t i = 0; i < fp.size(); ++i) fp[i] = static_cast<float>(pixels[i]) * kInv;
            t = brotensor::Tensor::from_raw_bytes_on(dev, fp.data(), rows, 4, brotensor::Dtype::FP32,
                                                     fp.size() * sizeof(float));
        } else {
            t = brotensor::Tensor::from_raw_bytes_on(dev, pixels.data(), rows, 4, brotensor::Dtype::INT8,
                                                     pixels.size());
        }
        ev::Persistent tv(brotensor::api::createGpuTensorValue(std::move(t)));
        ev::ObjectBuilder res;
        res.set("tensor", tv.get());
        res.set("width", ev::fromDouble(w));
        res.set("height", ev::fromDouble(h));
        res.set("dtype", ev::fromUtf8(asFloat ? "f32" : "u8"));
        return res.get();
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("captureTensor: ") + ex.what());
    }
}

Value sgCaptureGBufferTensors(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || g->parked()) {
        return ev::throwError("captureGBufferTensors: the scene is detached; attachTo a canvas of the document first");
    }

    brotensor::Device dev = brotensor::default_device();
    double reqW = 0.0, reqH = 0.0;
    bool hasSize = false;
    if (!a.empty() && ev::isObject(a[0])) {
        const ev::Persistent opts(a[0]);
        Value devV = ev::getProperty(opts.get(), "device");
        if (ev::isString(devV) && !parseCaptureDevice(ev::toUtf8(devV), dev)) {
            return ev::throwTypeError("captureGBufferTensors: unsupported device");
        }
        Value wV = ev::getProperty(opts.get(), "width");
        Value hV = ev::getProperty(opts.get(), "height");
        if (!ev::isUndefined(wV) && !ev::isUndefined(hV)) {
            reqW = ev::toDouble(wV);
            reqH = ev::toDouble(hV);
            hasSize = true;
        }
    }

    g = unwrapSceneGraph(selfP.get());
    if (!g || g->parked()) return ev::null();
    if (hasSize && reqW > 0.0 && reqH > 0.0) {
        g->setCanvasSize(static_cast<float>(reqW), static_cast<float>(reqH));
    }
    if (auto* eng = hostEngine()) {
        eng->beginReadFrame();
        eng->redrawSkippedScenes();
    }
    g->renderForRead();
    if (auto* eng = hostEngine()) eng->redrawSkippedScenes();

    if (engineCompute() == nullptr || engineVulkanContext() == nullptr) {
        return ev::throwError("captureGBufferTensors: requires Vulkan GPU rendering");
    }

    try {
        ensureTensorApi();
        const int tw = std::max(1, g->renderer().targetWidth());
        const int th = std::max(1, g->renderer().targetHeight());
        const int rows = tw * th;
        const size_t nbytes = static_cast<size_t>(rows) * 16u;

        static constexpr const char* kNames[6] = {"hdr", "ldr", "position", "normal", "albedo", "material"};
        SharedTensorAllocation allocs[6];
        std::shared_ptr<render::ComputeBuffer> tmpBufs[6];
        ev::Persistent tensorVals[6];
        bool allZeroCopy = true;
        bool usedShared = true;
        std::string err;

        for (int i = 0; i < 6; ++i) {
            if (!createZeroCopySharedTensor(rows, 4, brotensor::Dtype::FP32, dev, allocs[i], &err) ||
                allocs[i].computeBuffer == nullptr) {
                usedShared = false;
                allZeroCopy = false;
                break;
            }
            tensorVals[i].set(allocs[i].tensorJs);
            allZeroCopy = allZeroCopy && allocs[i].zeroCopy;
        }

        scene::GBufferExportOutputs outs{};
        if (usedShared) {
            outs.hdr = allocs[0].computeBuffer.get();
            outs.ldr = allocs[1].computeBuffer.get();
            outs.position = allocs[2].computeBuffer.get();
            outs.normal = allocs[3].computeBuffer.get();
            outs.albedo = allocs[4].computeBuffer.get();
            outs.material = allocs[5].computeBuffer.get();
        } else {
            for (int i = 0; i < 6; ++i) {
                tmpBufs[i] = engineCompute()->createBuffer(nbytes, &err);
                if (!tmpBufs[i]) {
                    return ev::throwError("captureGBufferTensors: failed allocating GPU buffer: " + err);
                }
            }
            outs.hdr = tmpBufs[0].get();
            outs.ldr = tmpBufs[1].get();
            outs.position = tmpBufs[2].get();
            outs.normal = tmpBufs[3].get();
            outs.albedo = tmpBufs[4].get();
            outs.material = tmpBufs[5].get();
        }

        int w = 0, h = 0;
        if (!g->exportGBufferToBuffers(outs, w, h, &err) || w != tw || h != th) {
            return ev::throwError("captureGBufferTensors: " + (err.empty() ? "GPU export failed" : err));
        }

        if (!usedShared) {
            for (int i = 0; i < 6; ++i) {
                brotensor::Tensor t = brotensor::Tensor::empty_on(dev, rows, 4, brotensor::Dtype::FP32);
                if (!copyComputeBufferToTensor(engineVulkanContext(), *tmpBufs[i], 0, t, nbytes, &err)) {
                    return ev::throwError("captureGBufferTensors: copy failed: " + err);
                }
                tensorVals[i].set(brotensor::api::createGpuTensorValue(std::move(t)));
            }
        }

        ev::ObjectBuilder res;
        res.set("width", ev::fromDouble(w));
        res.set("height", ev::fromDouble(h));
        res.set("zeroCopy", ev::fromBool(allZeroCopy));
        for (int i = 0; i < 6; ++i) {
            res.set(kNames[i], tensorVals[i].get());
        }
        return res.get();
    } catch (const std::exception& ex) {
        return ev::throwError(std::string("captureGBufferTensors: ") + ex.what());
    }
}

}  // namespace

void installSceneCaptureMethods(ev::ClassBinding<HostSceneGraphCell>& sg) {
    sg.rawMethod("toImageData", 0, sgToImageData);
    sg.rawMethod("setInspect", 1, [](Value self, std::span<const Value> a) -> Value {
        if (auto* g = unwrapSceneGraph(self)) g->renderer().setInspect(!a.empty() && ev::toBool(a[0]));
        return ev::undefined();
    });
    sg.rawMethod("inspectFrame", 1, sgInspectFrame);
    sg.rawMethod("recordInspect", 2, [](Value self, std::span<const Value> a) -> Value {
        const ev::Persistent selfP(self), optsP(a.size() >= 2 ? a[1] : ev::undefined());
        std::string path = a.empty() ? "undefined" : ev::toUtf8(a[0]);
        int32_t scale = 2;
        if (ev::isObject(optsP.get())) {
            Value sV = ev::getProperty(optsP.get(), "scale");
            if (!ev::isUndefined(sV)) scale = satCast<int32_t>(ev::toDouble(sV));
        }
        auto* g = unwrapSceneGraph(selfP.get());
        if (!g) return ev::undefined();
        if (auto* eng = hostEngine()) eng->renderPendingScenes(/*forRead=*/true);
        std::string err;
        g->renderer().recordInspect(path, scale, err);
        if (!err.empty()) return ev::throwError("recordInspect: " + err);
        return ev::undefined();
    });
    sg.rawMethod("keepInspect", 0, [](Value self, std::span<const Value>) -> Value {
        if (auto* eng = hostEngine()) eng->renderPendingScenes(/*forRead=*/true);
        auto* g = unwrapSceneGraph(self);
        return ev::fromBool(g && g->renderer().keepInspect());
    });
    sg.rawMethod("stopInspectRecording", 0, [](Value self, std::span<const Value>) -> Value {
        auto* g = unwrapSceneGraph(self);
        return ev::fromDouble(g ? static_cast<double>(g->renderer().stopInspectRecording()) : 0.0);
    });
    sg.rawMethod("inspectRecording", 2, sgInspectRecording);
    sg.rawMethod("captureFrame", 2, sgCaptureFrame);
    sg.rawMethod("captureToBuffer", 3, sgCaptureToBuffer);
    sg.rawMethod("captureTensor", 1, sgCaptureTensor);
    sg.rawMethod("captureGBufferTensors", 1, sgCaptureGBufferTensors);
}

}  // namespace bro::bronze_host
