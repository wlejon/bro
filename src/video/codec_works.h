#pragma once

#include "video/codec_session.h"
#include "video/live_encoders.h"
#include "video/media_source.h"

#include <memory>
#include <string>

namespace bro::video {

// What a CodecSession runs. Each makes its codec on the session's thread, at
// the first job that needs it, so a codec that cannot start is an Error there.

/// Picture jobs into Chunks.
std::unique_ptr<CodecWork> videoEncodeWork(const VpxSettings& settings);
/// Sound jobs into Chunks of Opus.
std::unique_ptr<CodecWork> audioEncodeWork(const OpusSettings& settings);
/// Chunk jobs into Pictures, and into Sound. A picture's durationUs is its
/// chunk's; -1 when that was, or none came with its time.
std::unique_ptr<CodecWork> videoDecodeWork(TrackInfo track);
std::unique_ptr<CodecWork> audioDecodeWork(TrackInfo track);
/// The same by a decoder that is made already.
class AudioDecoder;
std::unique_ptr<CodecWork> audioDecodeWork(std::unique_ptr<AudioDecoder> decoder);

struct VideoFrame;
/// A decoder's frame as ours: its planes.
PictureRef pictureOfFrame(const VideoFrame& frame);

/// A file's sound, by stretches: a Sound job without samples asks for what is
/// from mediaUs for durationUs, and it comes as Sound at timestampUs, at 48 kHz
/// in two channels, `speed` times as fast. `keep` is held as long as the file is.
std::unique_ptr<CodecWork> fileSoundWork(std::string path, std::shared_ptr<const void> keep);

struct RecorderSettings {
    bool video = false, vp8 = false;
    int videoBitrate = 0;    // bits a second; 0: by the size
    bool audio = false;
    int audioBitrate = 0;
};
/// Picture and Sound jobs (at 48 kHz) into a WebM, which comes as Chunks: a
/// Flush gives what there is, and one marked `last`, at the recording's
/// length, the rest. Times are from the recording's start.
std::unique_ptr<CodecWork> recorderWork(const RecorderSettings& settings);

} // namespace bro::video
