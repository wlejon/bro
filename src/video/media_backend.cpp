#include "video/media_backend.h"

#include "util/log.h"
#include "video/mp4_demuxer.h"
#include "video/page_stream.h"
#include "video/sound_file_source.h"
#include "video/webm_demuxer.h"

#include <algorithm>
#include <mutex>

namespace bro::video {

namespace {

std::mutex& registryMutex() {
    static std::mutex m;
    return m;
}

std::vector<MediaBackend>& registry() {
    static std::vector<MediaBackend> r;
    return r;
}

void sayNotDecoded(const TrackInfo& t) {
    LOG_WARN("media: track %u is not played: %s", t.id,
             t.encrypted ? "it is encrypted" : ("nothing here decodes '" + t.codecName + "'").c_str());
}
std::unique_ptr<VideoDecoder> videoDecoderOrWhy(const TrackInfo& t) {
    auto d = createVideoDecoder(t);
    if (!d) sayNotDecoded(t);
    return d;
}
std::unique_ptr<AudioDecoder> audioDecoderOrWhy(const TrackInfo& t) {
    auto d = createAudioDecoder(t);
    if (!d) sayNotDecoded(t);
    return d;
}

// The built-in backends, registered lazily on first access
// rather than from a static initializer. Order across translation units is
// unspecified for static init, so a host registering at startup could
// otherwise land either side of the built-in depending on link order.
void ensureBuiltinsLocked() {
    static bool done = false;
    if (done) return;
    done = true;

    registry().push_back(pageStreamBackend());

    MediaBackend webm;
    webm.name = "webm";
    webm.priority = 0;
    webm.open = [](const std::string& path) -> std::unique_ptr<MediaSource> {
        auto demux = std::make_unique<WebMDemuxer>();
        const bool open = demux->open(path);
        if (!demux->lastError().empty()) LOG_WARN("webm: '%s': %s", path.c_str(), demux->lastError().c_str());
        if (!open) return nullptr;
        return demux;
    };
    webm.makeVideoDecoder = videoDecoderOrWhy;
    webm.makeAudioDecoder = audioDecoderOrWhy;
    registry().push_back(std::move(webm));

    MediaBackend mp4;
    mp4.name = "mp4";
    mp4.priority = 0;
    mp4.open = [](const std::string& path) -> std::unique_ptr<MediaSource> {
        auto demux = std::make_unique<Mp4Demuxer>();
        const bool open = demux->open(path);
        if (!demux->lastError().empty()) LOG_WARN("mp4: '%s': %s", path.c_str(), demux->lastError().c_str());
        if (!open) return nullptr;
        return demux;
    };
    mp4.makeVideoDecoder = videoDecoderOrWhy;
    mp4.makeAudioDecoder = audioDecoderOrWhy;
    registry().push_back(std::move(mp4));

    MediaBackend sound;
    sound.name = "sound";
    sound.priority = 0;
    sound.open = openSoundFile;
    sound.makeAudioDecoder = createAudioDecoder;
    registry().push_back(std::move(sound));
}

} // namespace

void registerMediaBackend(MediaBackend backend) {
    std::lock_guard<std::mutex> lk(registryMutex());
    ensureBuiltinsLocked();
    auto& r = registry();
    // Stable within a priority: first registered is tried first, so a host
    // adding two backends at the same level gets the order it wrote them.
    auto at = std::upper_bound(r.begin(), r.end(), backend.priority,
                               [](int p, const MediaBackend& b) { return p > b.priority; });
    r.insert(at, std::move(backend));
}

std::vector<MediaBackend> mediaBackends() {
    std::lock_guard<std::mutex> lk(registryMutex());
    ensureBuiltinsLocked();
    return registry();
}

} // namespace bro::video
