#pragma once

#include "video/picture.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bro::video {

/// One thing asked of a codec. Times are in microseconds, WebCodecs' unit.
struct CodecJob {
    enum class Kind : uint8_t { Picture, Sound, Chunk, Flush };
    Kind kind = Kind::Chunk;
    PictureRef picture;             // Picture
    std::vector<uint8_t> bytes;     // Chunk
    std::vector<float> samples;     // Sound, interleaved
    uint32_t rate = 0, channels = 0;
    int64_t timestampUs = 0, durationUs = 0;
    int64_t mediaUs = 0;            // of a stretch of a file's sound: where in the file it is
    double speed = 1.0;             // and how fast it goes
    bool key = false;               // a key chunk, or a picture to be made one
    bool last = false;              // a Flush with nothing after it
    uint32_t token = 0;             // a Flush: given back when it is done
};

/// One thing a codec gave.
struct CodecOutput {
    enum class Kind : uint8_t { Taken, Picture, Sound, Chunk, Flushed, Error };
    Kind kind = Kind::Taken;        // Taken: a job but a Flush has been done with
    PictureRef picture;
    std::vector<uint8_t> bytes;
    std::vector<float> samples;
    uint32_t rate = 0, channels = 0;
    int64_t timestampUs = 0, durationUs = 0;
    bool key = false;
    uint32_t token = 0;
    std::vector<uint8_t> description;   // what a decoder is to be set up with; the first chunk has it
    std::string text;                   // an Error's reason
};

class CodecSession;

/// What a job is done with: gives output, and tells when nobody waits for more.
class CodecSink {
public:
    void give(CodecOutput&& out) const;
    bool stopping() const;

private:
    friend class CodecSession;
    explicit CodecSink(CodecSession& s) : session_(s) {}
    CodecSession& session_;
};

/// A codec, used on its session's thread alone.
class CodecWork {
public:
    virtual ~CodecWork() = default;
    /// False, with the reason, ends the session: nothing after it is run.
    virtual bool run(CodecJob& job, const CodecSink& sink, std::string& error) = 0;
};

/// A codec on a thread of its own: jobs go in, in order, and what comes of
/// them is taken when the caller looks.
class CodecSession {
public:
    explicit CodecSession(std::unique_ptr<CodecWork> work);
    /// What is queued is dropped; waits for the job it is at.
    ~CodecSession();
    CodecSession(const CodecSession&) = delete;
    CodecSession& operator=(const CodecSession&) = delete;

    /// Waits while more than kMostQueued bytes are ahead of it.
    void post(CodecJob&& job);
    std::vector<CodecOutput> take();
    /// Half of that is ahead: a live source had better leave a picture out.
    bool busy();

    static constexpr size_t kMostQueued = size_t{256} << 20;

private:
    friend class CodecSink;
    void loop();
    static size_t sizeOf(const CodecJob& job);

    std::unique_ptr<CodecWork> work_;
    std::mutex mutex_;
    std::condition_variable wanted_, room_;
    std::deque<CodecJob> jobs_;
    std::vector<CodecOutput> outputs_;
    size_t queued_ = 0;
    std::atomic<bool> stop_{false};
    bool failed_ = false;
    std::thread thread_;
};

} // namespace bro::video
