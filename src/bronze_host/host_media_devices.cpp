// What js/media_devices.js knows of audio devices, on `__bro_media`:
//   devices()                 [{kind: "audioinput" | "audiooutput", id, name, isDefault, channels, sampleRate}]
//   mayRecord()               "", or why the page may not
//   openInput(device, echo, noise, gain, channels, rate)
//                             an id, or why not; `device` "" is the default, followed as it changes
//   readInput(id)             its samples since the last time, interleaved; null when it was taken back
//   inputState(id)            {open, revoked, device, name, error, latency, echoBySystem, echoReference,
//                             echoDelay, echoLoss}
//   setInput(id, echo, noise, gain), closeInput(id)
//   attachInput(id, sound)    a playSound (host_media_play.cpp) it feeds itself -> a token for
//                             detachInput(id, token)
//   openMeter(device)         an id, or why not; readMeter(id) -> [rms, peak, open]; closeMeter(id)
//   output(), setOutput(id)   the output the page's audio goes to; "" is the default
//   elementOutput(element, id)   a media element's own; "" is the page's. "", or why not

#include "bronze_host/host_media_devices.h"

#include "bronze_host/host_element_video.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "broaudio/audio_system.h"
#include "broaudio/bus_output.h"
#include "broaudio/capture_gate.h"
#include "broaudio/engine.h"
#include "broaudio/null_audio.h"
#include "broaudio/voice_capture.h"
#include "engine/engine.h"
#include "layout/el_video.h"
#include "layout/live_sound.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

using broaudio::AudioSystem;
using broaudio::DeviceFlow;

struct Input {
    std::unique_ptr<broaudio::VoiceCapture> capture;
    std::shared_ptr<std::atomic<bool>> revoked;
};

/// What is open for the page, emptied by closeInputs.
struct Open {
    std::map<int, Input> inputs;
    std::map<int, std::unique_ptr<broaudio::InputMeter>> meters;
    std::shared_ptr<AudioSystem> system;                                // where the engine has none of its own
    std::map<std::string, std::weak_ptr<broaudio::BusOutput>> outputs;  // of media elements, by device
    int next = 1;
};

Open& opened() {
    static auto* all = new Open();
    return *all;
}

/// The devices: the audio engine's. Before there is one, the machine's, so
/// that a page that only looks at the list opens no output; headless, the null
/// system's.
std::shared_ptr<AudioSystem> deviceSystem() {
    engine::Engine* eng = hostEngine();
    if (!eng) return nullptr;
    broaudio::Engine* audio = eng->existingAudioEngine();
    const bool windowed =
        eng->displayMode() == engine::DisplayMode::Windowed || eng->displayMode() == engine::DisplayMode::Drm;
    if (!audio && !windowed) audio = eng->audioEngine();
    if (audio && audio->audioSystem()) return audio->audioSystem();
    auto& own = opened().system;
    if (!own) own = windowed && !audio ? AudioSystem::shared() : AudioSystem::create(broaudio::AudioApi::Null);
    return own;
}

/// The null system's first two devices stand for having none.
bool isDevice(const broaudio::DeviceInfo& d) { return d.id != "null"; }

std::vector<broaudio::DeviceInfo> deviceList() {
    std::vector<broaudio::DeviceInfo> all;
    if (const auto system = deviceSystem())
        for (DeviceFlow flow : {DeviceFlow::Input, DeviceFlow::Output})
            for (auto& d : system->devices(flow))
                if (isDevice(d)) all.push_back(std::move(d));
    return all;
}

broaudio::Engine* audioEngine() {
    engine::Engine* eng = hostEngine();
    return eng ? eng->audioEngine() : nullptr;
}

std::string strAt(std::span<const Value> a, size_t i) {
    return i < a.size() && ev::isString(a[i]) ? ev::toUtf8(a[i]) : std::string();
}

/// An id, or the reason as text.
Value openInput(const broaudio::VoiceCaptureConfig& wanted) {
    const auto system = deviceSystem();
    if (!system) return ev::fromUtf8("there is no audio system");
    Input in;
    in.revoked = std::make_shared<std::atomic<bool>>(false);
    broaudio::VoiceCaptureConfig config = wanted;
    config.onRevoked = [revoked = in.revoked](const std::string&) { revoked->store(true, std::memory_order_release); };
    if (broaudio::Engine* audio = audioEngine()) config.echoDevice = audio->outputDevice();
    std::string error;
    in.capture = broaudio::VoiceCapture::open(system, config, &error);
    if (!in.capture) return ev::fromUtf8(error);
    const int id = opened().next++;
    opened().inputs.emplace(id, std::move(in));
    return ev::fromDouble(id);
}

Input* inputAt(std::span<const Value> a) {
    auto& all = opened().inputs;
    const auto it = all.find(satCast<int>(numAt(a, 0)));
    return it == all.end() ? nullptr : &it->second;
}

Value readInput(Input& in) {
    if (in.revoked->load(std::memory_order_acquire)) return ev::null();
    const int channels = in.capture->channels();
    // Half a second, which is all it keeps.
    std::vector<float> samples(static_cast<size_t>(in.capture->sampleRate() / 2) * channels);
    const int frames = in.capture->read(samples.data(), static_cast<int>(samples.size()) / channels);
    return makeFloat32Array(samples.data(), static_cast<size_t>(frames) * channels);
}

Value inputState(Input& in) {
    const broaudio::VoiceCaptureInfo i = in.capture->info();
    ObjectBuilder o;
    o.set("open", i.open);
    o.set("revoked", in.revoked->load(std::memory_order_acquire));
    o.set("device", i.deviceId);
    o.set("name", i.deviceName);
    o.set("error", i.error);
    o.set("latency", i.latencySeconds);
    o.set("echoBySystem", i.echoBySystem);
    o.set("echoReference", i.echoReference);
    o.set("echoDelay", i.voice.echoFound ? i.voice.echoDelaySeconds : 0.0);
    o.set("echoLoss", static_cast<double>(i.voice.echoLossDb));
    return o.get();
}

/// The bus a media element plays into to be heard on `device`: one output for
/// all of them on it, open while one of them is.
std::shared_ptr<broaudio::BusOutput> outputOn(const std::string& device, std::string* error) {
    auto& known = opened().outputs[device];
    if (auto there = known.lock()) return there;
    broaudio::Engine* audio = audioEngine();
    const auto system = deviceSystem();
    if (!audio || !system) {
        *error = "there is no audio here";
        return nullptr;
    }
    std::shared_ptr<broaudio::BusOutput> made = broaudio::BusOutput::open(*audio, *system, device, error);
    known = made;
    return made;
}

}  // namespace

uint64_t hearInput(int id, std::function<void(const float* samples, int frames, int channels, int rate)> sink) {
    const auto it = opened().inputs.find(id);
    return it == opened().inputs.end() ? 0 : it->second.capture->addSink(std::move(sink));
}

void closeInputs() {
    Open& all = opened();
    all.inputs.clear();
    all.meters.clear();
    all.outputs.clear();
    all.system.reset();
}

void addDeviceHooks(ObjectBuilder& b) {
    b.def("devices", 0, [](Value, std::span<const Value>) {
        const auto list = deviceList();
        return hostArrayOf(list.size(), [&](size_t i) -> Value {
            const broaudio::DeviceInfo& d = list[i];
            ObjectBuilder o;
            o.set("kind", d.flow == DeviceFlow::Input ? "audioinput" : "audiooutput");
            o.set("id", d.id);
            o.set("name", d.name);
            o.set("isDefault", d.isDefault);
            o.set("channels", static_cast<double>(d.channels));
            o.set("sampleRate", static_cast<double>(d.sampleRate));
            return o.get();
        });
    });
    b.def("mayRecord", 0, [](Value, std::span<const Value>) {
        return ev::fromUtf8(broaudio::checkCaptureGate("getUserMedia"));
    });
    b.def("openInput", 6, [](Value, std::span<const Value> a) {
        broaudio::VoiceCaptureConfig c;
        c.device = strAt(a, 0);
        c.settings = {boolAt(a, 1), boolAt(a, 2), boolAt(a, 3)};
        c.channels = satCast<int>(numAt(a, 4));
        c.sampleRate = satCast<int>(numAt(a, 5));
        return openInput(c);
    });
    b.def("readInput", 1, [](Value, std::span<const Value> a) {
        Input* in = inputAt(a);
        return in ? readInput(*in) : ev::null();
    });
    b.def("inputState", 1, [](Value, std::span<const Value> a) {
        Input* in = inputAt(a);
        return in ? inputState(*in) : ev::null();
    });
    b.def("setInput", 4, [](Value, std::span<const Value> a) {
        if (Input* in = inputAt(a)) in->capture->setSettings({boolAt(a, 1), boolAt(a, 2), boolAt(a, 3)});
        return ev::undefined();
    });
    b.def("closeInput", 1, [](Value, std::span<const Value> a) {
        opened().inputs.erase(satCast<int>(numAt(a, 0)));
        return ev::undefined();
    });
    b.def("attachInput", 2, [](Value, std::span<const Value> a) {
        Input* in = inputAt(a);
        auto sound = liveSoundOf(argAt(a, 1));
        if (!in || !sound) return ev::fromDouble(0);
        const uint64_t token = in->capture->addSink(
            [sound = std::move(sound)](const float* samples, int frames, int channels, int rate) {
                sound->put(samples, static_cast<size_t>(frames), channels, rate);
            });
        return ev::fromDouble(static_cast<double>(token));
    });
    b.def("detachInput", 2, [](Value, std::span<const Value> a) {
        if (Input* in = inputAt(a)) in->capture->removeSink(satCast<uint64_t>(numAt(a, 1)));
        return ev::undefined();
    });

    b.def("openMeter", 1, [](Value, std::span<const Value> a) {
        const auto system = deviceSystem();
        std::string error = "there is no audio system";
        auto meter = system ? broaudio::InputMeter::open(*system, strAt(a, 0), &error) : nullptr;
        if (!meter) return ev::fromUtf8(error);
        const int id = opened().next++;
        opened().meters.emplace(id, std::move(meter));
        return ev::fromDouble(id);
    });
    b.def("readMeter", 1, [](Value, std::span<const Value> a) {
        auto& all = opened().meters;
        const auto it = all.find(satCast<int>(numAt(a, 0)));
        if (it == all.end()) return ev::null();
        const double values[3] = {it->second->rms(), it->second->peak(), it->second->isOpen() ? 1.0 : 0.0};
        return hostArrayOf(3, [&](size_t i) { return ev::fromDouble(values[i]); });
    });
    b.def("closeMeter", 1, [](Value, std::span<const Value> a) {
        opened().meters.erase(satCast<int>(numAt(a, 0)));
        return ev::undefined();
    });

    b.def("output", 0, [](Value, std::span<const Value>) {
        engine::Engine* eng = hostEngine();
        broaudio::Engine* audio = eng ? eng->existingAudioEngine() : nullptr;
        return ev::fromUtf8(audio ? audio->outputDevice() : std::string());
    });
    b.def("setOutput", 1, [](Value, std::span<const Value> a) {
        const std::string device = strAt(a, 0);
        if (broaudio::Engine* audio = audioEngine()) audio->setOutputDevice(device);
        // What is played there is what the microphones are to leave out.
        for (auto& [id, in] : opened().inputs) in.capture->setEchoDevice(device);
        return ev::undefined();
    });
    b.def("elementOutput", 2, [](Value, std::span<const Value> a) {
        layout::ElVideo* v = mediaControlOf(argAt(a, 0), true);
        if (!v) return ev::throwTypeError("setSinkId: needs an <audio> or <video> element");
        const std::string device = strAt(a, 1);
        std::string error;
        std::shared_ptr<broaudio::BusOutput> output;
        if (!device.empty() && !(output = outputOn(device, &error))) return ev::fromUtf8(error);
        v->setOutput(std::move(output));
        return ev::fromUtf8("");
    });
}

void installAudioInputApi(ObjectBuilder& audioObj) {
    audioObj.def("inputLevel", 1, [](Value, std::span<const Value> a) -> Value {
        const ev::CallResult r = callMediaHook("inputLevel", argAt(a, 0));
        return r.thrown ? ev::throwValue(r.value) : r.value;
    });
}

Value setTestAudioDevices(Value list) {
    if (!hostIsArray(list)) {
        broaudio::setNullDevices(std::nullopt);
        return ev::undefined();
    }
    const ev::Persistent all(list);
    const auto count = satCast<uint32_t>(ev::toDouble(ev::getProperty(all.get(), "length")));
    std::vector<broaudio::NullDevice> devices;
    for (uint32_t i = 0; i < count; ++i) {
        const ev::Persistent d(ev::getElement(all.get(), i));
        if (!ev::isObject(d.get())) return ev::throwTypeError("audioDevices: a device is an object");
        const auto text = [&](const char* name) {
            const Value v = ev::getProperty(d.get(), name);
            return ev::isString(v) ? ev::toUtf8(v) : std::string();
        };
        const auto number = [&](const char* name, double otherwise) {
            const Value v = ev::getProperty(d.get(), name);
            return ev::isNumber(v) ? ev::toDouble(v) : otherwise;
        };
        broaudio::NullDevice n;
        n.info.id = text("id");
        n.info.name = text("name");
        const std::string kind = text("kind");
        if (n.info.id.empty() || (kind != "audioinput" && kind != "audiooutput"))
            return ev::throwTypeError("audioDevices: a device has an id, and is an audioinput or an audiooutput");
        n.info.flow = kind == "audioinput" ? DeviceFlow::Input : DeviceFlow::Output;
        n.info.isDefault = ev::toBool(ev::getProperty(d.get(), "isDefault"));
        n.toneHz = number("tone", 0.0);
        n.toneGain = static_cast<float>(number("gain", 0.25));
        n.noiseGain = static_cast<float>(number("noise", 0.0));
        n.hears = text("hears");
        n.hearsGain = static_cast<float>(number("hearsGain", 0.0));
        n.hearsDelaySeconds = number("hearsDelay", 0.02);
        n.chirpEverySeconds = number("chirpEvery", 0.0);
        devices.push_back(std::move(n));
    }
    broaudio::setNullDevices(std::move(devices));
    return ev::undefined();
}

double testAudioDevicePeak(const std::string& id) { return broaudio::nullOutputPeak(id); }

double testAudioDeviceClock() { return broaudio::nullClock(); }

std::vector<float> testAudioDeviceSound(const std::string& id, double from, double seconds) {
    std::vector<float> s(static_cast<size_t>(std::clamp(seconds, 0.0, 1.0) * 48000.0));
    broaudio::nullOutputSound(id, from, 48000, s.data(), static_cast<int>(s.size()));
    return s;
}

}  // namespace bro::bronze_host
