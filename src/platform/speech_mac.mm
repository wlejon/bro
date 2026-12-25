// speech.h on macOS: AVSpeechSynthesizer, writing its buffers to memory.
#include "platform/speech.h"
#include "platform/window_system.h"

#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>

namespace bro::platform::speech {

namespace {

// What the synthesizer's callbacks fill, on whatever thread they come. They
// own it with render(), which a cancelled utterance outlives.
struct Take {
    std::mutex mutex;
    std::vector<float> samples;
    int sampleRate = 0;
    std::vector<Boundary> boundaries;
    bool finished = false;
};

/// The samples so far, in seconds.
double soFar(const Take& take) {
    return take.sampleRate > 0 ? static_cast<double>(take.samples.size()) / take.sampleRate : 0;
}

void append(Take& take, AVAudioPCMBuffer* buffer) {
    const std::lock_guard<std::mutex> lock(take.mutex);
    const AVAudioFrameCount frames = buffer.frameLength;
    if (frames == 0) {
        take.finished = true;
        return;
    }
    const AudioStreamBasicDescription* format = buffer.format.streamDescription;
    take.sampleRate = static_cast<int>(format->mSampleRate);
    const size_t at = take.samples.size(), step = buffer.stride;
    take.samples.resize(at + frames);
    for (AVAudioFrameCount i = 0; i < frames; ++i) {
        float s = 0;
        if (buffer.floatChannelData) s = buffer.floatChannelData[0][i * step];
        else if (buffer.int16ChannelData) s = static_cast<float>(buffer.int16ChannelData[0][i * step]) / 32768.0f;
        else if (buffer.int32ChannelData) s = static_cast<float>(buffer.int32ChannelData[0][i * step]) / 2147483648.0f;
        take.samples[at + i] = s;
    }
}

}  // namespace

}  // namespace bro::platform::speech

// Told of each word as the samples reach it. (The markers that
// writeUtterance:toBufferCallback:toMarkerCallback: is to give never come.)
@interface BroSpeechWords : NSObject <AVSpeechSynthesizerDelegate> {
@public
    std::shared_ptr<bro::platform::speech::Take> take;
}
@end

@implementation BroSpeechWords
- (void)speechSynthesizer:(AVSpeechSynthesizer*)synthesizer
    willSpeakRangeOfSpeechString:(NSRange)range
                       utterance:(AVSpeechUtterance*)utterance {
    const std::lock_guard<std::mutex> lock(take->mutex);
    bro::platform::speech::Boundary b;
    b.seconds = bro::platform::speech::soFar(*take);
    b.index = static_cast<uint32_t>(range.location);
    b.length = static_cast<uint32_t>(range.length);
    take->boundaries.push_back(b);
}
@end

namespace bro::platform::speech {

bool pump() {
    // A window's event loop is the main thread's run loop, and needs no help.
    if (![NSThread isMainThread] || std::strcmp(windowSystem().name(), "offscreen") != 0) return false;
    for (int i = 0; i < 64; ++i)
        if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, true) != kCFRunLoopRunHandledSource) break;
    return true;
}

std::vector<Voice> voices() {
    std::vector<Voice> all;
    @autoreleasepool {
        AVSpeechSynthesisVoice* standard =
            [AVSpeechSynthesisVoice voiceWithLanguage:[AVSpeechSynthesisVoice currentLanguageCode]];
        for (AVSpeechSynthesisVoice* v in [AVSpeechSynthesisVoice speechVoices]) {
            Voice voice;
            voice.id = v.identifier.UTF8String;
            voice.name = v.name.UTF8String;
            voice.lang = v.language.UTF8String;
            voice.isDefault = standard && [v.identifier isEqualToString:standard.identifier];
            all.push_back(std::move(voice));
        }
    }
    return all;
}

bool render(const Request& request, Rendered& out, const std::atomic<bool>& cancelled) {
    @autoreleasepool {
        const std::vector<Voice> all = voices();
        const Voice* chosen = chooseVoice(all, request);
        NSString* text = [NSString stringWithUTF8String:request.text.c_str()];
        if (!chosen || !text) return false;

        AVSpeechUtterance* utterance = [AVSpeechUtterance speechUtteranceWithString:text];
        utterance.voice = [AVSpeechSynthesisVoice voiceWithIdentifier:[NSString stringWithUTF8String:chosen->id.c_str()]];
        // Its rate runs from 0 to 1 with a person's in the middle.
        const double rate = std::clamp(request.rate, 0.1, 10.0), normal = AVSpeechUtteranceDefaultSpeechRate;
        const double scaled = rate <= 1 ? normal * rate : normal + (AVSpeechUtteranceMaximumSpeechRate - normal) *
                                                                       std::log(rate) / std::log(10.0);
        utterance.rate = static_cast<float>(
            std::clamp(scaled, double(AVSpeechUtteranceMinimumSpeechRate), double(AVSpeechUtteranceMaximumSpeechRate)));
        utterance.pitchMultiplier = static_cast<float>(std::clamp(request.pitch, 0.5, 2.0));

        const auto take = std::make_shared<Take>();
        AVSpeechSynthesizer* synthesizer = [[AVSpeechSynthesizer alloc] init];
        void (^onBuffer)(AVAudioBuffer*) = ^(AVAudioBuffer* buffer) {
          if ([buffer isKindOfClass:[AVAudioPCMBuffer class]]) append(*take, (AVAudioPCMBuffer*)buffer);
        };
        BroSpeechWords* words = [[BroSpeechWords alloc] init];
        words->take = take;
        synthesizer.delegate = words;
        [synthesizer writeUtterance:utterance toBufferCallback:onBuffer];

        // An utterance that gives nothing for ten seconds has failed.
        size_t had = 0;
        double idle = 0;
        for (;;) {
            [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
            [NSThread sleepForTimeInterval:0.01];
            {
                const std::lock_guard<std::mutex> lock(take->mutex);
                if (take->finished) break;
                idle = take->samples.size() == had ? idle + 0.01 : 0;
                had = take->samples.size();
            }
            if (cancelled.load(std::memory_order_relaxed) || idle > 10) {
                [synthesizer stopSpeakingAtBoundary:AVSpeechBoundaryImmediate];
                return false;
            }
        }
        const std::lock_guard<std::mutex> lock(take->mutex);
        out.samples = std::move(take->samples);
        out.sampleRate = take->sampleRate;
        out.boundaries = std::move(take->boundaries);
        return out.sampleRate > 0;
    }
}

}  // namespace bro::platform::speech
