// native_motion.cpp — bro.motion: ARDY-G1 text-to-motion over brodiffusion's
// ardy pipeline and brolm's LLM2Vec text encoder.
//
// The pipeline: load() builds the denoiser + FSQ decoder + generator from an
// ARDY checkpoint directory and the tokenizer + encoder from a merged LLM2Vec
// directory; generate() embeds the prompt, samples the hybrid token sequence
// window by window, detokenizes it to explicit ARDY features and inverts those
// to posed joints + foot contacts. Everything is synchronous
// (docs/motion-api.js: run it in a Worker).

#include "bronze_host/host_access.h"
#include "bronze_host/host_bro_namespaces.h"
#include "embed/embed_bind.h"
#include "embed/embed_object_builder.h"
#include "embed/embed_typed_array.h"
#include "util/interrupt.h"

#include <brodiffusion/ardy/denoiser.h>
#include <brodiffusion/ardy/fsq_decoder.h>
#include <brodiffusion/ardy/motion_rep.h>
#include <brodiffusion/ardy/sampler.h>
#include <brodiffusion/ardy/text_conditioner.h>
#include <brolm/llama3_tokenizer.h>
#include <brolm/llm2vec.h>
#include <brotensor/runtime.h>
#include <brotensor/safetensors.h>
#include <brotensor/tensor.h>

#include <cstdint>
#include <exception>
#include <fstream>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace ev = bronze::embed;
namespace bt = ::brotensor;
namespace st = ::brotensor::safetensors;
namespace ardy = ::brodiffusion::ardy;

namespace bro::bronze_host::motion_detail {

struct BroArdyMotionPipelineImpl;
thread_local ev::HostClass g_motionPipelineClass;

}  // namespace bro::bronze_host::motion_detail

namespace {

// Minimal .npy reader for the ARDY stats files: skip the header (magic + version
// + little-endian header length) and read `n` contiguous scalars.
std::size_t npyDataOffset(std::ifstream& in, const std::string& path) {
    char magic[8];
    in.read(magic, 8);
    unsigned char hl[2];
    in.read(reinterpret_cast<char*>(hl), 2);
    if (!in) throw std::runtime_error("short header in " + path);
    return 10 + (static_cast<std::size_t>(hl[0]) | (static_cast<std::size_t>(hl[1]) << 8));
}

std::vector<float> loadNpyF32(const std::string& path, int n) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path);
    in.seekg(static_cast<std::streamoff>(npyDataOffset(in, path)), std::ios::beg);
    std::vector<float> v(static_cast<std::size_t>(n));
    in.read(reinterpret_cast<char*>(v.data()), static_cast<std::streamsize>(v.size() * sizeof(float)));
    if (!in) throw std::runtime_error("short read from " + path);
    return v;
}

std::vector<float> loadNpyF64AsF32(const std::string& path, int n) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path);
    in.seekg(static_cast<std::streamoff>(npyDataOffset(in, path)), std::ios::beg);
    std::vector<double> d(static_cast<std::size_t>(n));
    in.read(reinterpret_cast<char*>(d.data()), static_cast<std::streamsize>(d.size() * sizeof(double)));
    if (!in) throw std::runtime_error("short read from " + path);
    std::vector<float> v(d.size());
    for (std::size_t i = 0; i < d.size(); ++i) v[i] = static_cast<float>(d[i]);
    return v;
}

// brotensor's default device when it is a GPU, else the first GPU registered.
bt::Device autoDevice() {
    if (bt::default_device().is_gpu()) return bt::default_device();
    for (bt::Device d : {bt::Device::CUDA, bt::Device::Metal, bt::Device::VULKAN}) {
        if (bt::is_available(d)) return d;
    }
    return bt::Device::CPU;
}

const char* deviceName(bt::Device d) {
    switch (d.type) {
        case bt::DeviceType::CUDA:  return "CUDA";
        case bt::DeviceType::Metal: return "Metal";
        case bt::DeviceType::VULKAN: return "Vulkan";
        default:                    return "CPU";
    }
}

struct MotionClipData {
    int32_t frames = 0;
    int32_t joints = 0;
    double fps = 25.0;
    std::vector<float> positions;
    std::vector<int32_t> parents;
    std::vector<float> footContacts;
};

}  // namespace

namespace bro::bronze_host::motion_detail {

struct BroArdyMotionPipelineImpl {
    std::unique_ptr<brolm::llama3::Tokenizer>  tok;
    std::unique_ptr<brolm::llm2vec::Encoder>   enc;
    std::unique_ptr<ardy::ArdyDenoiser>        denoiser;
    std::unique_ptr<ardy::FsqMotionDecoder>    fsq;
    std::unique_ptr<ardy::ArdyMotionGenerator> gen;
    ardy::ArdyMotionRep                        rep{25.0};
    bt::Device                                 device = bt::Device::CPU;
    std::string                                deviceName = "CPU";

    bool loaded() const { return gen && enc && tok && denoiser; }

    std::string deviceGet() const { return deviceName; }

    ev::Value generateJs(std::optional<ev::Value> textVal, std::optional<ev::Value> optsVal);
};

}  // namespace bro::bronze_host::motion_detail

BRONZE_DECLARE_CLASS_TRAITS(bro::bronze_host::motion_detail::BroArdyMotionPipelineImpl,
                            bro::bronze_host::motion_detail::g_motionPipelineClass,
                            "ArdyMotionPipeline");

namespace {

using PipelineImpl = bro::bronze_host::motion_detail::BroArdyMotionPipelineImpl;

// Builds the whole pipeline or throws: a failed load leaves nothing behind
// (the unique_ptr members unwind), so a second attempt starts from scratch.
std::unique_ptr<PipelineImpl> loadPipeline(const std::string& ckpt,
                                           const std::string& tenc,
                                           const std::string& dev) {
    bt::init();
    bt::Device device = autoDevice();
    if (dev == "cpu")                        device = bt::Device::CPU;
    else if (dev == "cuda")                  device = bt::Device::CUDA;
    else if (dev == "metal")                 device = bt::Device::Metal;
    else if (dev == "vulkan" || dev == "vk") device = bt::Device::VULKAN;
    bt::set_default_device(device);

    auto w = std::make_unique<PipelineImpl>();
    w->device     = device;
    w->deviceName = deviceName(device);

    w->denoiser = std::make_unique<ardy::ArdyDenoiser>();
    { st::File f = st::File::open(ckpt + "/denoiser.safetensors"); w->denoiser->load_weights(f); }
    const int sdim = w->denoiser->stats_dim();
    auto mean = loadNpyF64AsF32(ckpt + "/stats/motion/mean.npy", sdim);
    auto std_ = loadNpyF64AsF32(ckpt + "/stats/motion/std.npy",  sdim);
    w->denoiser->set_motion_stats(mean.data(), std_.data(), sdim);
    w->rep.set_motion_stats(mean.data(), std_.data(), sdim);

    w->fsq = std::make_unique<ardy::FsqMotionDecoder>();
    { st::File f = st::File::open(ckpt + "/tokenizer.safetensors"); w->fsq->load_weights(f); }
    const int td = w->fsq->config().token_dim;
    auto qmean = loadNpyF32(ckpt + "/stats/post_quantization/mean.npy", td);
    auto qstd  = loadNpyF32(ckpt + "/stats/post_quantization/std.npy",  td);
    w->fsq->set_post_quant_stats(qmean.data(), qstd.data(), td);

    w->gen = std::make_unique<ardy::ArdyMotionGenerator>(*w->denoiser, *w->fsq);

    w->tok = std::make_unique<brolm::llama3::Tokenizer>(
        brolm::llama3::Tokenizer::load(tenc + "/tokenizer.json"));
    brolm::llm2vec::Config lcfg = brolm::llm2vec::Config::load(tenc + "/config.json");
    w->enc = std::make_unique<brolm::llm2vec::Encoder>(lcfg);
    { st::File f = st::File::open(tenc + "/model.safetensors"); w->enc->load_weights(f); }
    return w;
}

// The generation proper; throws std::runtime_error("interrupted") when the
// process is shutting down mid-run so a long clip does not hold teardown.
MotionClipData runGenerate(PipelineImpl& w, const std::string& text,
                           int frames, int steps, float cfg, int seed, float heading) {
    bt::DeviceScope scope(w.device);

    std::vector<float> feat;
    ardy::ardy_text_feat(*w.tok, *w.enc, text, feat);
    if (bro::util::interrupted()) throw std::runtime_error("interrupted");

    const int hyb = w.denoiser->hybrid_dim();
    const int fpt = w.denoiser->config().num_frames_per_token;
    const int G   = 52 / fpt;
    const int W   = w.gen->num_windows(frames);
    std::mt19937_64 rng(static_cast<std::uint64_t>(static_cast<std::uint32_t>(seed)));
    std::normal_distribution<float> norm(0.0f, 1.0f);
    std::vector<float> noise(static_cast<std::size_t>(W) * G * hyb);
    for (float& v : noise) v = norm(rng);

    std::vector<float> hybrid;
    int T_tok = 0;
    w.gen->generate_hybrid(feat.data(), frames, heading, steps, cfg,
                           noise.data(), hybrid, T_tok);
    if (bro::util::interrupted()) throw std::runtime_error("interrupted");

    std::vector<float> motion;
    w.gen->detokenize_to_motion(hybrid.data(), T_tok, motion);
    const int F = T_tok * fpt;

    std::vector<double> mdbl(motion.begin(), motion.end());
    ardy::ArdyMotionRep::Decoded dec = w.rep.inverse(mdbl.data(), F, /*is_normalized=*/true);
    const int J = ardy::ArdyMotionRep::kNumJoints;

    MotionClipData out;
    out.frames = F;
    out.joints = J;
    out.fps    = w.rep.fps();

    out.positions.assign(static_cast<std::size_t>(F) * J * 3, 0.0f);
    for (std::size_t i = 0; i < out.positions.size() && i < dec.posed_joints.size(); ++i)
        out.positions[i] = static_cast<float>(dec.posed_joints[i]);

    out.footContacts.assign(static_cast<std::size_t>(F) * 4, 0.0f);
    for (std::size_t i = 0; i < out.footContacts.size() && i < dec.foot_contacts.size(); ++i)
        out.footContacts[i] = static_cast<float>(dec.foot_contacts[i]);

    out.parents.resize(static_cast<std::size_t>(J));
    const int* jp = ardy::G1Skeleton::joint_parents();
    for (int j = 0; j < J; ++j) out.parents[static_cast<std::size_t>(j)] = jp[j];
    return out;
}

void motionInitFn() {
    try {
        bt::init();
    } catch (const std::exception& e) {
        ev::throwError(std::string("motion.init failed: ") + e.what());
    }
}

std::unique_ptr<PipelineImpl> motionLoadFn(std::optional<ev::Value> optsOpt) {
    if (!optsOpt || ev::isNull(*optsOpt) || !ev::isObject(*optsOpt)) {
        ev::throwTypeError(
            "load({ checkpoint, textEncoder }): checkpoint and textEncoder paths (strings) are required");
    }
    ev::Persistent opts(*optsOpt);
    ev::Value ckptV = ev::getProperty(opts.get(), "checkpoint");
    ev::Value tencV = ev::getProperty(opts.get(), "textEncoder");
    ev::Value devV  = ev::getProperty(opts.get(), "device");
    if (!ev::isString(ckptV) || !ev::isString(tencV)) {
        ev::throwTypeError(
            "load({ checkpoint, textEncoder }): checkpoint and textEncoder paths (strings) are required");
    }
    const std::string ckpt = ev::toUtf8(ckptV);
    const std::string tenc = ev::toUtf8(tencV);
    if (ckpt.empty() || tenc.empty()) {
        ev::throwTypeError(
            "load({ checkpoint, textEncoder }): checkpoint and textEncoder paths (strings) are required");
    }
    std::string dev;
    if (!ev::isUndefined(devV)) {
        dev = ev::toUtf8(devV);
    }

    // Both are read: the host's gate first (host_access.h).
    bro::bronze_host::requirePathAccess(ckpt, false);
    bro::bronze_host::requirePathAccess(tenc, false);
    try {
        return loadPipeline(ckpt, tenc, dev);
    } catch (const std::exception& e) {
        ev::throwError(std::string("motion.load failed: ") + e.what());
    }
}

}  // namespace

ev::Value bro::bronze_host::motion_detail::BroArdyMotionPipelineImpl::generateJs(
    std::optional<ev::Value> textVal, std::optional<ev::Value> optsVal) {
    if (!textVal || ev::isUndefined(*textVal)) {
        ev::throwTypeError("bro.motion.ArdyMotionPipeline.prototype.generate: text is required");
    }
    if (!loaded()) {
        ev::throwTypeError("motion: pipeline not loaded");
    }

    int32_t optFrames = 104;
    int32_t optSteps  = 10;
    double  optCfg    = 2.5;
    int32_t optSeed   = 0;
    double  optHead   = 0.0;

    ev::Persistent optsRoot(ev::undefined());
    if (optsVal && !ev::isUndefined(*optsVal) && !ev::isNull(*optsVal) && ev::isObject(*optsVal)) {
        optsRoot.set(*optsVal);
        auto numOpt = [&](const char* key, double fallback) -> double {
            ev::Value v = ev::getProperty(optsRoot.get(), key);
            return ev::isUndefined(v) ? fallback : ev::toDouble(v);
        };
        optFrames = static_cast<int32_t>(numOpt("frames", 104.0));
        optSteps  = static_cast<int32_t>(numOpt("steps", 10.0));
        optCfg    = numOpt("cfg", 2.5);
        optSeed   = static_cast<int32_t>(numOpt("seed", 0.0));
        optHead   = numOpt("heading", 0.0);
    }

    const std::string text = ev::toUtf8(*textVal);
    const int frames = optFrames < 1 ? 1 : optFrames;
    const int steps  = optSteps  < 1 ? 1 : optSteps;

    MotionClipData clip;
    try {
        clip = runGenerate(*this, text, frames, steps,
                           static_cast<float>(optCfg), optSeed,
                           static_cast<float>(optHead));
    } catch (const std::exception& e) {
        ev::throwError(std::string("motion.generate failed: ") + e.what());
    }

    auto fillF32 = [](const std::vector<float>& vec) -> ev::Value {
        ev::Value arr = ev::createTypedArray(ev::elements::Float32, static_cast<uint32_t>(vec.size()));
        if (!vec.empty()) {
            ev::fillTypedArray(arr, {reinterpret_cast<const uint8_t*>(vec.data()), vec.size() * sizeof(float)});
        }
        return arr;
    };

    ev::Persistent posRoot(fillF32(clip.positions));

    ev::Value parArr = ev::createTypedArray(ev::elements::Int32,
                                            static_cast<uint32_t>(clip.parents.size()));
    if (!clip.parents.empty()) {
        ev::fillTypedArray(parArr, {reinterpret_cast<const uint8_t*>(clip.parents.data()),
                                    clip.parents.size() * sizeof(int32_t)});
    }
    ev::Persistent parRoot(parArr);

    ev::Persistent fcRoot(fillF32(clip.footContacts));

    ev::ObjectBuilder out;
    out.set("frames", clip.frames);
    out.set("joints", clip.joints);
    out.set("fps", clip.fps);
    out.set("positions", posRoot.get());
    out.set("parents", parRoot.get());
    out.set("footContacts", fcRoot.get());
    return out.build();
}

namespace bro::bronze_host {

void installMotionApi(ev::Value broRoot) {
    ev::Persistent root(broRoot);
    ev::Value motionObj = ev::getProperty(root.get(), "motion");
    if (!ev::isObject(motionObj)) return;
    ev::Persistent motionRoot(motionObj);

    ev::Value ctor = ev::bindClass<PipelineImpl>(false)
        .nonConstructible()
        .prop<&PipelineImpl::deviceGet>("device")
        .method<&PipelineImpl::generateJs>("generate")
        .install()
        .constructor();
    ev::setProperty(motionRoot.get(), "ArdyMotionPipeline", ctor);

    ev::bindNamespace(motionRoot.get(), "bro.motion")
        .fn<&motionInitFn>("init")
        .fn<&motionLoadFn>("load");
}

}  // namespace bro::bronze_host
