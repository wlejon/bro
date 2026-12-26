// The encoders of a peer connection (video/layered_encoder.h and
// call_sound_encoder.h), and what the network tells them.

#include "bronze_host/host_rtc_codecs.h"

#include "bronze_host/host_media_devices.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_video_frame.h"

#include "video/call_sound_encoder.h"
#include "video/layered_encoder.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace bro::bronze_host {

using namespace net::rtc;

namespace {

constexpr int kMusicKbps = 64;   // from here on Opus is not asked to think of speech

video::Codec encoderOf(const std::string& codec) {
    return codec == "H264" ? video::Codec::H264 : codec == "VP9" ? video::Codec::VP9 : video::Codec::VP8;
}

video::CallPicturesOut picturesOut(const std::shared_ptr<MediaSender>& out, const std::string& codec) {
    const std::shared_ptr<SendAdvice> advice = out->advice;
    video::CallPicturesOut to;
    to.ready = [advice] { return advice->ready.load(); };
    to.behind = [advice] { return advice->behind.load(); };
    to.keys = [advice] { return advice->keyFrames.exchange(0); };
    to.kbps = [advice](size_t i) { return i < kMostEncodings ? advice->kbps[i].load() : 0; };
    to.encodings = [advice] {
        std::vector<video::CallEncoding> all;
        for (const EncodingSettings& e : advice->encodings())
            all.push_back({e.active, e.scaleDown, e.mostFps, e.temporalLayers, e.spatialLayers});
        return all;
    };
    to.size = [advice](size_t i, int width, int height) {
        if (i >= kMostEncodings) return;
        advice->widths[i] = width;
        advice->heights[i] = height;
    };
    to.spent = [advice](uint64_t us, video::CallPicturesOut::Limit limit) {
        advice->encodeUs += us;
        advice->limitedBy = static_cast<int>(limit);
    };
    to.packet = [out, codec](video::EncodedPacket&& p, const video::CallLayer& l) {
        EncodedFrame f;
        f.codec = codec;
        f.bytes = std::move(p.bytes);
        f.timestampUs = p.timestampUs;
        f.key = p.key;
        f.encoding = l.encoding;
        f.layers = {l.temporal, l.temporalCount, l.spatial, l.spatialCount, l.sync, l.onLower, l.last, l.widths, l.heights};
        out->send(std::move(f));
    };
    return to;
}

video::CallSoundOut soundOut(const std::shared_ptr<MediaSender>& out) {
    const std::shared_ptr<SendAdvice> advice = out->advice;
    video::CallSoundOut to;
    to.ready = [advice] { return advice->ready.load(); };
    to.kbps = [advice] { return advice->kbps[0].load(); };
    to.lossPercent = [advice] { return advice->lossPercent.load(); };
    to.dtx = [advice] { return advice->dtx.load(); };
    to.packet = [out](video::EncodedPacket&& p) {
        EncodedFrame f;
        f.codec = "opus";
        f.bytes = std::move(p.bytes);
        f.timestampUs = p.timestampUs;
        f.key = true;
        out->send(std::move(f));
    };
    return to;
}

}  // namespace

namespace {
int64_t steadyUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

void RtcHearing::begin(int64_t nowUs) {
    const std::lock_guard<std::mutex> lock(mutex_);
    ahead_ = nowUs - steadyUs();
}

void RtcHearing::end() {
    const std::lock_guard<std::mutex> lock(mutex_);
    to_ = nullptr;
}

void RtcHearing::put(const float* samples, int frames, int channels, int rate) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!to_ || frames <= 0 || channels < 1 || rate < 1) return;
    to_->take();
    if (to_->busy()) return;
    video::CodecJob job;
    job.kind = video::CodecJob::Kind::Sound;
    const size_t all = static_cast<size_t>(frames) * static_cast<size_t>(channels);
    if (enabled_.load(std::memory_order_relaxed)) job.samples.assign(samples, samples + all);
    else job.samples.assign(all, 0.0f);
    job.timestampUs = steadyUs() + ahead_ - int64_t{frames} * 1'000'000 / rate;
    job.rate = static_cast<uint32_t>(rate);
    job.channels = static_cast<uint32_t>(channels);
    to_->post(std::move(job));
}

RtcSending::RtcSending(std::shared_ptr<MediaSender> out, const std::string& codec, std::vector<EncodingSettings> encodings)
    : out_(std::move(out)) {
    const bool speech = encodings.empty() || encodings.front().mostKbps < kMusicKbps;
    out_->advice->setEncodings(std::move(encodings));
    out_->advice->keyFrames = ~0u;
    encoder_ = std::make_unique<video::CodecSession>(codec == "opus" ? video::callOpusWork(speech, soundOut(out_))
                                                                     : video::callLayersWork(encoderOf(codec), picturesOut(out_, codec)));
    hearing_ = std::make_shared<RtcHearing>(*encoder_);
}

RtcSending::~RtcSending() { hearing_->end(); }

void RtcSending::change(std::vector<EncodingSettings> encodings) { out_->advice->setEncodings(std::move(encodings)); }

void RtcSending::picture(video::PictureRef picture, int64_t timestampUs) {
    last_ = std::move(picture);
    // An encoder that cannot keep up gets fewer, not older ones.
    ahead_ -= std::min(ahead_, encoder_->take().size());   // one for each job
    if (ahead_ > 2 || timestampUs <= at_) return;
    ++ahead_;
    at_ = timestampUs;
    video::CodecJob job;
    job.kind = video::CodecJob::Kind::Picture;
    job.picture = last_;
    job.timestampUs = timestampUs;
    encoder_->post(std::move(job));
}

void RtcSending::sound(std::vector<float> samples, int64_t timestampUs, uint32_t rate, uint32_t channels) {
    encoder_->take();
    if (encoder_->busy()) return;
    video::CodecJob job;
    job.kind = video::CodecJob::Kind::Sound;
    job.samples = std::move(samples);
    job.timestampUs = timestampUs;
    job.rate = rate;
    job.channels = channels;
    encoder_->post(std::move(job));
}

void RtcSending::tick(int64_t nowUs) {
    if (!last_ || !out_->advice->ready) return;
    const int64_t since = nowUs - at_;
    if (since > 1'000'000 || (since > 200'000 && out_->advice->keyFrames != 0)) picture(last_, nowUs);
}

namespace {

HostClass g_sendingClass;

RtcSending* sendingOf(Value v) {
    auto* ref = static_cast<RtcSendingRef*>(g_sendingClass.unwrap(v));
    return ref ? (*ref)->get() : nullptr;
}

void decorateSending(ObjectBuilder& b) {
    // hear(input, now): the sound of an input of `__bro_media`, from its own
    // thread, by what the page's clock says now -> a token for its detachInput, or 0
    b.def("hear", 2, [](Value t, std::span<const Value> a) {
        RtcSending* s = sendingOf(t);
        if (!s) return ev::fromDouble(0);
        s->hearing()->begin(satCast<int64_t>(numAt(a, 1)));
        return ev::fromDouble(static_cast<double>(hearInput(satCast<int>(numAt(a, 0)),
            [hearing = s->hearing()](const float* samples, int frames, int channels, int rate) {
                hearing->put(samples, frames, channels, rate);
            })));
    });
    // enable(on): whether that is heard, or silence
    b.def("enable", 1, [](Value t, std::span<const Value> a) {
        if (RtcSending* s = sendingOf(t)) s->hearing()->enable(boolAt(a, 0));
        return ev::undefined();
    });
    b.def("picture", 2, [](Value t, std::span<const Value> a) {
        const HostVideoFrame* f = hostVideoFrameOf(argAt(a, 0));
        RtcSending* s = sendingOf(t);
        if (s && f && f->picture) s->picture(f->upright(), satCast<int64_t>(numAt(a, 1)));
        return ev::undefined();
    });
    b.def("sound", 4, [](Value t, std::span<const Value> a) {
        std::vector<float> samples;
        RtcSending* s = sendingOf(t);
        if (s && readFloatVector(argAt(a, 0), samples))
            s->sound(std::move(samples), satCast<int64_t>(numAt(a, 1)), u32At(a, 2), u32At(a, 3));
        return ev::undefined();
    });
    // change(encodings): as many of them, while it goes on
    b.def("change", 1, [](Value t, std::span<const Value> a) {
        std::vector<EncodingSettings> encodings = encodingsOf(argAt(a, 0));
        if (RtcSending* s = sendingOf(t)) s->change(std::move(encodings));
        return ev::undefined();
    });
    b.def("tick", 1, [](Value t, std::span<const Value> a) {
        if (RtcSending* s = sendingOf(t)) s->tick(satCast<int64_t>(numAt(a, 0)));
        return ev::undefined();
    });
    b.def("close", 0, [](Value t, std::span<const Value>) {
        if (auto* ref = static_cast<RtcSendingRef*>(g_sendingClass.unwrap(t))) (*ref)->reset();
        return ev::undefined();
    });
}

}  // namespace

void installRtcSendingClass() { g_sendingClass.install("RtcSending", 0, nullptr, decorateSending, /*global=*/false); }

Value makeRtcSending(RtcSendingRef sending) { return g_sendingClass.createInstance(std::make_unique<RtcSendingRef>(std::move(sending))); }

}  // namespace bro::bronze_host
