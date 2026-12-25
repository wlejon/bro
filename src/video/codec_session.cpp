#include "video/codec_session.h"

#include <exception>
#include <utility>

namespace bro::video {

void CodecSink::give(CodecOutput&& out) const {
    std::lock_guard<std::mutex> lock(session_.mutex_);
    session_.outputs_.push_back(std::move(out));
}

bool CodecSink::stopping() const { return session_.stop_.load(std::memory_order_relaxed); }

CodecSession::CodecSession(std::unique_ptr<CodecWork> work) : work_(std::move(work)) {
    thread_ = std::thread([this] { loop(); });
}

CodecSession::~CodecSession() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_.store(true, std::memory_order_relaxed);
        jobs_.clear();
    }
    wanted_.notify_all();
    room_.notify_all();
    if (thread_.joinable()) thread_.join();
}

size_t CodecSession::sizeOf(const CodecJob& job) {
    return job.bytes.size() + job.samples.size() * sizeof(float) + (job.picture ? job.picture->bytes.size() : 0);
}

void CodecSession::post(CodecJob&& job) {
    const size_t size = sizeOf(job);
    {
        std::unique_lock<std::mutex> lock(mutex_);
        room_.wait(lock, [&] { return failed_ || queued_ == 0 || queued_ + size <= kMostQueued; });
        if (failed_) return;
        queued_ += size;
        jobs_.push_back(std::move(job));
    }
    wanted_.notify_one();
}

std::vector<CodecOutput> CodecSession::take() {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(outputs_, {});
}

bool CodecSession::busy() {
    std::lock_guard<std::mutex> lock(mutex_);
    return queued_ > kMostQueued / 2;
}

void CodecSession::loop() {
    const CodecSink sink(*this);
    for (;;) {
        CodecJob job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wanted_.wait(lock, [&] { return stop_.load(std::memory_order_relaxed) || !jobs_.empty(); });
            if (stop_.load(std::memory_order_relaxed)) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        const size_t size = sizeOf(job);
        const bool flush = job.kind == CodecJob::Kind::Flush;
        const uint32_t token = job.token;

        std::string error;
        bool ok = false;
        try {
            ok = work_->run(job, sink, error);
        } catch (const std::exception& e) {
            error = e.what();
        }

        std::lock_guard<std::mutex> lock(mutex_);
        queued_ -= size;
        if (!ok) {
            failed_ = true;
            jobs_.clear();
            queued_ = 0;
            CodecOutput out;
            out.kind = CodecOutput::Kind::Error;
            out.text = error.empty() ? "the codec failed" : error;
            outputs_.push_back(std::move(out));
            room_.notify_all();
            return;
        }
        CodecOutput done;
        done.kind = flush ? CodecOutput::Kind::Flushed : CodecOutput::Kind::Taken;
        done.token = token;
        outputs_.push_back(std::move(done));
        room_.notify_all();
    }
}

} // namespace bro::video
