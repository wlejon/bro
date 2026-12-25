// What js/media_source.js makes MediaSource and SourceBuffer of, on `__bro_media`:
//   pageStreamType(type)     whether such pieces are read, and what is in them decoded
//   pageStreamName(stream, url)   another URL for one whose URL was revoked
//   pageStreamRevoke(url)    the URL names nothing any more; who plays it goes on
//   pageStream(url)          a stream (video/page_stream.h), which a media element finds by that URL. It has
//     add(type) -> id        0 for a type that is not read
//     drop(id), changeType(id, type), reset(id), described(id)
//     append(id, bytes) -> '' | 'full' | what is wrong with them
//     remove(id, from, until), buffered(id) -> TimeRanges
//     rule(id, name), setRule(id, name, value)   'sequence', 'offset', 'from', 'until'
//     duration(), setDuration(seconds), latest(), highest()
//     end(), reopen(), fail(code), clear(), attached(), known()
// Times are in seconds.

#include "bronze_host/host_element_video.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_values.h"
#include "video/media_support.h"
#include "video/page_stream.h"
#include "video/page_stream_parser.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

using video::PageStream;
using video::TimeNs;
using StreamRef = std::shared_ptr<PageStream>;

HostClass g_streamClass;

PageStream* streamOf(Value self) {
    auto* held = static_cast<StreamRef*>(g_streamClass.unwrap(self));
    return held ? held->get() : nullptr;
}

TimeNs nsOf(double seconds) {
    if (seconds >= 9e9) return INT64_MAX;
    return static_cast<TimeNs>(std::llround(std::max(seconds, -9e9) * 1e9));
}

double secondsOf(TimeNs ns) { return ns == INT64_MAX ? std::numeric_limits<double>::infinity() : static_cast<double>(ns) / 1e9; }

bool readsType(const std::string& type) { return !video::canPlayType(type).empty() && video::makeSegmentParser(type) != nullptr; }

/// A method of a stream; undefined on anything else.
template <typename F>
auto method(F f) {
    return [f](Value self, std::span<const Value> a) -> Value {
        PageStream* s = streamOf(self);
        return s ? f(*s, a) : ev::undefined();
    };
}

Value appendBytes(PageStream& s, std::span<const Value> a) {
    const uint8_t* data = nullptr;
    size_t size = 0, elem = 1;
    if (!bufferBytes(argAt(a, 1), &data, &size, &elem)) return ev::throwTypeError("SourceBuffer.appendBuffer: needs an ArrayBuffer or a view of one");
    if (!size) return ev::fromUtf8("");
    std::string why;
    switch (s.append(i32At(a, 0), data, size, why)) {
        case video::Appended::Yes: return ev::fromUtf8("");
        case video::Appended::Full: return ev::fromUtf8("full");
        case video::Appended::Damaged: break;
    }
    return ev::fromUtf8(why.empty() ? "it cannot be read" : why);
}

Value rule(PageStream& s, std::span<const Value> a) {
    const video::AppendRules rules = s.rules(i32At(a, 0));
    const std::string name = ev::toUtf8(argAt(a, 1));
    if (name == "sequence") return ev::fromBool(rules.sequence);
    if (name == "offset") return ev::fromDouble(secondsOf(rules.offset));
    if (name == "from") return ev::fromDouble(secondsOf(rules.from));
    return ev::fromDouble(secondsOf(rules.until));
}

Value setRule(PageStream& s, std::span<const Value> a) {
    const int id = i32At(a, 0);
    video::AppendRules rules = s.rules(id);
    const std::string name = ev::toUtf8(argAt(a, 1));
    if (name == "sequence") {
        rules.sequence = boolAt(a, 2);
        if (!rules.sequence) rules.place = -1;
    } else if (name == "offset") {
        rules.offset = nsOf(numAt(a, 2));
        if (rules.sequence) rules.place = std::max<TimeNs>(0, rules.offset);
    } else if (name == "from") {
        rules.from = nsOf(numAt(a, 2));
    } else {
        rules.until = nsOf(numAt(a, 2));
    }
    s.setRules(id, rules);
    return ev::undefined();
}

Value bufferedOf(PageStream& s, std::span<const Value> a) {
    std::vector<std::pair<double, double>> out;
    for (const video::StreamRange& r : s.buffered(i32At(a, 0))) out.emplace_back(secondsOf(r.start), secondsOf(r.end));
    return makeTimeRanges(std::move(out));
}

void decorateStream(ObjectBuilder& b) {
    using Args = std::span<const Value>;
    b.def("add", 1, method([](PageStream& s, Args a) {
        const std::string type = ev::toUtf8(argAt(a, 0));
        return ev::fromDouble(readsType(type) ? s.addBuffer(type) : 0);
    }));
    b.def("drop", 1, method([](PageStream& s, Args a) {
        s.removeBuffer(i32At(a, 0));
        return ev::undefined();
    }));
    b.def("changeType", 2, method([](PageStream& s, Args a) { return ev::fromBool(s.changeType(i32At(a, 0), ev::toUtf8(argAt(a, 1)))); }));
    b.def("reset", 1, method([](PageStream& s, Args a) {
        s.resetParser(i32At(a, 0));
        return ev::undefined();
    }));
    b.def("described", 1, method([](PageStream& s, Args a) { return ev::fromBool(s.described(i32At(a, 0))); }));
    b.def("append", 2, method(appendBytes));
    b.def("remove", 3, method([](PageStream& s, Args a) {
        s.remove(i32At(a, 0), nsOf(numAt(a, 1)), nsOf(numAt(a, 2)));
        return ev::undefined();
    }));
    b.def("buffered", 1, method(bufferedOf));
    b.def("rule", 2, method(rule));
    b.def("setRule", 3, method(setRule));
    b.def("duration", 0, method([](PageStream& s, Args) { return ev::fromDouble(s.duration()); }));
    b.def("setDuration", 1, method([](PageStream& s, Args a) {
        s.setDuration(numAt(a, 0));
        return ev::undefined();
    }));
    b.def("latest", 0, method([](PageStream& s, Args) { return ev::fromDouble(secondsOf(s.latestStart())); }));
    b.def("highest", 0, method([](PageStream& s, Args) { return ev::fromDouble(secondsOf(s.highestEnd())); }));
    b.def("end", 0, method([](PageStream& s, Args) {
        s.end();
        return ev::undefined();
    }));
    b.def("reopen", 0, method([](PageStream& s, Args) {
        s.reopen();
        return ev::undefined();
    }));
    b.def("fail", 1, method([](PageStream& s, Args a) {
        s.failWith(i32At(a, 0));
        return ev::undefined();
    }));
    b.def("clear", 0, method([](PageStream& s, Args) {
        s.failWith(0);
        s.reopen();
        s.setDuration(std::numeric_limits<double>::quiet_NaN());
        return ev::undefined();
    }));
    b.def("attached", 0, method([](PageStream& s, Args) { return ev::fromBool(s.attached()); }));
    b.def("known", 0, method([](PageStream& s, Args) { return ev::fromBool(s.described()); }));
}

}  // namespace

void addMediaSourceHooks(ObjectBuilder& b) {
    g_streamClass.install("PageStream", 0, nullptr, decorateStream, /*global=*/false);
    b.def("pageStream", 1, [](Value, std::span<const Value> a) {
        return g_streamClass.createInstance(std::make_unique<StreamRef>(PageStream::create(ev::toUtf8(argAt(a, 0)))));
    });
    b.def("pageStreamName", 2, [](Value, std::span<const Value> a) {
        if (const auto* held = static_cast<StreamRef*>(g_streamClass.unwrap(argAt(a, 0)))) PageStream::rename(*held, ev::toUtf8(argAt(a, 1)));
        return ev::undefined();
    });
    b.def("pageStreamRevoke", 1, [](Value, std::span<const Value> a) {
        PageStream::revoke(ev::toUtf8(argAt(a, 0)));
        return ev::undefined();
    });
    b.def("pageStreamType", 1, [](Value, std::span<const Value> a) { return ev::fromBool(readsType(ev::toUtf8(argAt(a, 0)))); });
}

}  // namespace bro::bronze_host
