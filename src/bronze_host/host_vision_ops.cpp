// DepthEstimator and NormalEstimator on bro's job machine.
//
// Both were `estimate(image, opts?)` returning typed-array planes; both get
// their `image` ImageBitmap back and an `opts.onDone` that moves the model
// pass off the JS thread. Everything else — the option names, the plane
// names, the refusals (no model loaded, no image, an image that does not
// decode) and their error text — is the sibling's, read from
// brovisionml/src/api/native_vision_models.cpp so the two agree.

#include "bronze_host/host_vision_ops_internal.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_runtime.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace bro::bronze_host {

namespace {

// ---------------------------------------------------------------------------
// DepthEstimator.estimate(image, opts?)
//   -> { width, height, depth, gray, min, max, image }
// ---------------------------------------------------------------------------

struct DepthJob {
    bvm::DepthEstimatorWrapper* w = nullptr;
    brovisionml::ImageInput input;
    bool invert = false;
    bvm::VisionOutputMode outMode = bvm::VisionOutputMode::Host;
    bool isAsync = false;
    brovisionml::depth::DepthMap dm;
    brotensor::Tensor outTensor;
    int outW = 0;
    int outH = 0;
};

// Each op roots its receiver first: reading the image and the options
// allocates, and the receiver is what runVisionOp keeps as the job's selfRef.
Value depthEstimate(Value thisIn, std::span<const Value> args) {
    const Rooted thisVal(thisIn);
    auto* w = visionSelf<bvm::DepthEstimatorWrapper>(bvm::g_depthEstimatorClass, thisVal,
                                                     bvm::kHostDepthEstimatorTag);
    if (!w) {
        return ev::throwTypeError("DepthEstimator.prototype.estimate: not a DepthEstimator");
    }

    // The sibling's refusals, in the sibling's order and words: no model, no
    // image, an image that does not decode. There is no placeholder answer.
    if (!w->loaded || !w->estimator) {
        return ev::throwError("DepthEstimator.estimate: model is not initialized/loaded");
    }
    if (args.empty()) {
        return ev::throwTypeError("DepthEstimator.estimate: image argument required");
    }
    auto job = std::make_shared<DepthJob>();
    job->w = w;
    job->invert = visionBoolOpt(args.size() > 1 ? args[1] : ev::undefined(), "invert", false);

    Value inputKeepRaw = ev::undefined();
    std::string err;
    if (!readVisionImageInput(args[0], job->input, &inputKeepRaw, err)) {
        return ev::throwTypeError(std::string("DepthEstimator.estimate: ") + err);
    }
    ev::Persistent inputKeep(inputKeepRaw);

    BRO_VISION_BEGIN(w, "estimate")
    ev::Persistent optsRoot(args.size() > 1 ? args[1] : ev::undefined());
    job->outMode = bvm::parseVisionOutputMode(optsRoot.get());
    Value onDone = visionOnDone(optsRoot.get());
    job->isAsync = ev::isFunction(onDone);
    if (job->isAsync) syncVisionInputForWorker(job->input);

    auto compute = [job](const std::atomic<bool>&) {
        brotensor::DeviceScope scope(job->w->device);
        if (job->outMode == bvm::VisionOutputMode::Host) {
            job->dm = job->w->estimator->estimate(job->input);
            return;
        }
        job->outTensor = job->w->estimator->estimate_tensor(job->input);
        job->outH = job->outTensor.rows;
        job->outW = job->outTensor.cols;
        if (job->outMode == bvm::VisionOutputMode::Both) {
            job->dm.width = job->outW;
            job->dm.height = job->outH;
            job->dm.depth = job->outTensor.to_host_vector();
        }
        syncVisionOutputFromWorker(job->isAsync, job->w->device);
    };

    auto build = [job]() -> Value {
        if (job->outMode == bvm::VisionOutputMode::Tensor) {
            ObjectBuilder res;
            res.set("width", ev::fromDouble(job->outW));
            res.set("height", ev::fromDouble(job->outH));
            ev::Persistent tv(brotensor::api::createGpuTensorValue(std::move(job->outTensor)));
            res.set("tensor", tv.get());
            return res.get();
        }
        const auto& dm = job->dm;
        float lo = 0.0f;
        float hi = 1.0f;
        ev::Persistent bmp(
            visionBitmapGrayNormalized(dm.depth, dm.width, dm.height, job->invert, lo, hi));

        // `gray` is the same normalization as the bitmap, as bytes — the
        // plane the sibling hands a caller that rasterizes for itself.
        const float span = (hi > lo) ? (hi - lo) : 1.0f;
        std::vector<uint8_t> gray(dm.depth.size());
        for (std::size_t i = 0; i < dm.depth.size(); ++i) {
            float t = (dm.depth[i] - lo) / span;
            if (job->invert) t = 1.0f - t;
            gray[i] = static_cast<uint8_t>(std::clamp(t * 255.0f, 0.0f, 255.0f));
        }

        ObjectBuilder res;
        res.set("width", ev::fromDouble(dm.width));
        res.set("height", ev::fromDouble(dm.height));
        {
            ev::Persistent d(bvm::makeFloat32Array(dm.depth.data(), dm.depth.size()));
            res.set("depth", d.get());
        }
        {
            ev::Persistent g(bvm::makeUint8Array(gray.data(), gray.size()));
            res.set("gray", g.get());
        }
        res.set("min", ev::fromDouble(lo));
        res.set("max", ev::fromDouble(hi));
        res.set("image", bmp.get());
        if (job->outMode == bvm::VisionOutputMode::Both) {
            ev::Persistent tv(brotensor::api::createGpuTensorValue(std::move(job->outTensor)));
            res.set("tensor", tv.get());
        }
        return res.get();
    };

    auto release = [w]() { visionClearBusy(w); };
    return runVisionOp(onDone, thisVal, std::move(compute), std::move(build),
                       std::move(release), inputKeep.get());
}

// ---------------------------------------------------------------------------
// NormalEstimator.estimate(image, opts?)
//   -> { width, height, normals, normal, image }
// ---------------------------------------------------------------------------

struct NormalJob {
    bvm::NormalEstimatorWrapper* w = nullptr;
    brovisionml::ImageInput input;
    bool hasIntrinsics = false;
    float fx = 0.0f;
    float fy = 0.0f;
    float cx = 0.0f;
    float cy = 0.0f;
    bvm::VisionOutputMode outMode = bvm::VisionOutputMode::Host;
    bool isAsync = false;
    brovisionml::dsine::NormalMap nm;
    brotensor::Tensor outTensor;
    int outW = 0;
    int outH = 0;
};

Value normalEstimate(Value thisIn, std::span<const Value> args) {
    const Rooted thisVal(thisIn);
    auto* w = visionSelf<bvm::NormalEstimatorWrapper>(bvm::g_normalEstimatorClass, thisVal,
                                                      bvm::kHostNormalEstimatorTag);
    if (!w) {
        return ev::throwTypeError("NormalEstimator.prototype.estimate: not a NormalEstimator");
    }

    if (!w->loaded || !w->estimator) {
        return ev::throwError("NormalEstimator.estimate: model is not initialized/loaded");
    }
    if (args.empty()) {
        return ev::throwTypeError("NormalEstimator.estimate: image argument required");
    }
    auto job = std::make_shared<NormalJob>();
    job->w = w;

    // Every read below goes through the rooted slot: getProperty can run a
    // getter, which allocates.
    ev::Persistent optsRoot(args.size() > 1 ? args[1] : ev::undefined());

    // Passing fx is what switches DSINE off its fov-synthesized default, so
    // fx alone decides; fy/cx/cy ride along.
    if (ev::isObject(optsRoot.get())) {
        Value fxv = ev::getProperty(optsRoot.get(), "fx");
        if (ev::isNumber(fxv)) {
            job->hasIntrinsics = true;
            job->fx = static_cast<float>(ev::toDouble(fxv));
            visionFloatOpt(optsRoot.get(), "fy", job->fy);
            visionFloatOpt(optsRoot.get(), "cx", job->cx);
            visionFloatOpt(optsRoot.get(), "cy", job->cy);
        }
    }

    Value inputKeepRaw = ev::undefined();
    std::string err;
    if (!readVisionImageInput(args[0], job->input, &inputKeepRaw, err)) {
        return ev::throwTypeError(std::string("NormalEstimator.estimate: ") + err);
    }
    ev::Persistent inputKeep(inputKeepRaw);

    BRO_VISION_BEGIN(w, "estimate")
    job->outMode = bvm::parseVisionOutputMode(optsRoot.get());
    Value onDone = visionOnDone(optsRoot.get());
    job->isAsync = ev::isFunction(onDone);
    if (job->isAsync) syncVisionInputForWorker(job->input);

    auto compute = [job](const std::atomic<bool>&) {
        brotensor::DeviceScope scope(job->w->device);
        if (job->outMode == bvm::VisionOutputMode::Host) {
            job->nm = job->hasIntrinsics
                          ? job->w->estimator->estimate(job->input, job->fx, job->fy, job->cx, job->cy)
                          : job->w->estimator->estimate(job->input);
            return;
        }
        job->outW = job->input.width;
        job->outH = job->input.height;
        job->outTensor = job->hasIntrinsics
                             ? job->w->estimator->estimate_tensor(job->input, job->fx, job->fy, job->cx, job->cy)
                             : job->w->estimator->estimate_tensor(job->input);
        if (job->outMode == bvm::VisionOutputMode::Both) {
            job->nm.width = job->outW;
            job->nm.height = job->outH;
            job->nm.normals = job->outTensor.to_host_vector();
        }
        syncVisionOutputFromWorker(job->isAsync, job->w->device);
    };

    auto build = [job]() -> Value {
        if (job->outMode == bvm::VisionOutputMode::Tensor) {
            ObjectBuilder res;
            res.set("width", ev::fromDouble(job->outW));
            res.set("height", ev::fromDouble(job->outH));
            res.set("channels", ev::fromDouble(3));
            res.set("layout", ev::fromUtf8("nchw"));
            ev::Persistent tv(brotensor::api::createGpuTensorValue(std::move(job->outTensor)));
            res.set("tensor", tv.get());
            return res.get();
        }
        const auto& nm = job->nm;
        ev::Persistent bmp(visionBitmapNormals(nm.normals, nm.width, nm.height));
        ObjectBuilder res;
        res.set("width", ev::fromDouble(nm.width));
        res.set("height", ev::fromDouble(nm.height));
        {
            ev::Persistent n(bvm::makeFloat32Array(nm.normals.data(), nm.normals.size()));
            res.set("normals", n.get());
            // `normal` is the second name for the same plane; both
            // spellings are published, as they are in the sibling.
            res.set("normal", n.get());
        }
        res.set("image", bmp.get());
        if (job->outMode == bvm::VisionOutputMode::Both) {
            ev::Persistent tv(brotensor::api::createGpuTensorValue(std::move(job->outTensor)));
            res.set("tensor", tv.get());
        }
        return res.get();
    };

    auto release = [w]() { visionClearBusy(w); };
    return runVisionOp(onDone, thisVal, std::move(compute), std::move(build),
                       std::move(release), inputKeep.get());
}

// Wrap a sibling method whose arg[0] is an image so engine ImageBitmaps
// seamlessly convert to { width, height, data } while GpuTensor, ImageData,
// and file paths pass straight through untouched.
void wrapBitmapArg0(Value protoVal, const char* methodName, uint32_t arity) {
    ev::Persistent protoP(protoVal);
    Value orig = ev::getProperty(protoP.get(), methodName);
    if (!ev::isFunction(orig)) return;
    auto origFn = makeDeferredPersistent(orig);
    ObjectBuilder proto(protoP.get());
    proto.def(methodName, arity, [origFn](Value thisIn, std::span<const Value> args) -> Value {
        ev::Persistent selfP(thisIn);
        std::vector<ev::Persistent> rooted;
        rooted.reserve(args.size());
        for (Value a : args) rooted.emplace_back(a);
        if (!args.empty()) {
            if (const HostImageBitmap* bmp = hostImageBitmapOf(rooted[0].get())) {
                const uint8_t* px = bmp->rgba();
                if (!px || bmp->closed || bmp->width <= 0 || bmp->height <= 0) {
                    return ev::throwTypeError("ImageBitmap is closed or empty");
                }
                const size_t n = static_cast<size_t>(bmp->width) * static_cast<size_t>(bmp->height) * 4;
                ev::Persistent dataP(bvm::makeUint8Array(px, n));
                ObjectBuilder img;
                img.set("width", ev::fromDouble(bmp->width));
                img.set("height", ev::fromDouble(bmp->height));
                img.set("data", dataP.get());
                rooted[0].set(img.get());
            }
        }
        std::vector<Value> fwd;
        fwd.reserve(rooted.size());
        for (const auto& p : rooted) fwd.push_back(p.get());
        ev::CallResult r = ev::call(origFn->get(), selfP.get(), fwd);
        if (r.thrown) return ev::throwValue(r.value);
        return r.value;
    });
}

}  // namespace

void installVisionDepthOps() {
    {
        ObjectBuilder proto(bvm::g_depthEstimatorClass.prototype());
        proto.def("estimate", 2, depthEstimate);
    }
    {
        ObjectBuilder proto(bvm::g_normalEstimatorClass.prototype());
        proto.def("estimate", 2, normalEstimate);
    }
    wrapBitmapArg0(bvm::g_dinov2Class.prototype(), "encode", 2);
    wrapBitmapArg0(bvm::g_dinov3Class.prototype(), "encode", 2);
    Value broVal = ev::globalValue("bro").value;
    if (ev::isObject(broVal)) {
        ev::Persistent visP(ev::getProperty(broVal, "vision"));
        if (ev::isObject(visP.get())) {
            ev::Persistent owlCtor(ev::getProperty(visP.get(), "Owlv2"));
            if (ev::isObject(owlCtor.get())) {
                Value owlProto = ev::getProperty(owlCtor.get(), "prototype");
                if (ev::isObject(owlProto)) wrapBitmapArg0(owlProto, "detect", 2);
            }
        }
    }
}

}  // namespace bro::bronze_host
