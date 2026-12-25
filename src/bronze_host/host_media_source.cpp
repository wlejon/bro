// What js/media_source.js makes MediaSource and SourceBuffer of, on `__bro_media`:
//   pageStreamType(type)     whether such pieces are read, and what is in them decoded
//   pageStreamTimeless(type) whether such pieces say no times
//   pageStreamName(stream, url)   another URL for it
//   pageStreamRevoke(url)    the URL names nothing any more; who plays it goes on
//   timeRanges(start, end, ...)   a TimeRanges
//   pageStream(url)          a stream (video/page_stream.h), which a media element finds by that URL. It has
//     add(type) -> id        0 for a type that is not read
//     drop(id), changeType(id, type), reset(id), described(id), midway(id)
//     offer(id, bytes) -> whether there is room for them
//     append(id) -> '' | what is wrong with what was offered
//     remove(id, from, until), buffered(id) -> TimeRanges
//     rule(id, name), setRule(id, name, value)   'sequence', 'offset', 'from', 'until'
//     duration(), setDuration(seconds), latest(), highest(), setLive(start, end)
//     end(), reopen(), fail(code), clear(), known()
//     attached(), attachments(), looks(), failureTold(), ahead()   as PageStream has them
//     tracks(id) -> [{id, picture, first, language}], choose(picture, ...sounds)   of js/media_tracks.js, as are
//   trackInfos(element)      those of its file; `first`: it plays unless told otherwise
//   chooseTracks(element, picture, ...sounds)   by their ids; picture 0 for none
// Times are in seconds.

#include "bronze_host/host_element_video.h"
#include "bronze_host/host_media_hooks.h"
#include "bronze_host/host_values.h"
#include "layout/el_video.h"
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

bool readsType(const std::string& type) {
    // Of AAC by itself there is but one kind, which is not to be said.
    if (video::saysNoTimes(type)) return type.find(';') == std::string::npos;
    return !video::canPlayType(type).empty() && video::makeSegmentParser(type) != nullptr;
}

/// A method of a stream; undefined on anything else.
template <typename F>
auto method(F f) {
    return [f](Value self, std::span<const Value> a) -> Value {
        PageStream* s = streamOf(self);
        return s ? f(*s, a) : ev::undefined();
    };
}

Value offerBytes(PageStream& s, std::span<const Value> a) {
    const uint8_t* data = nullptr;
    size_t size = 0, elem = 1;
    if (!bufferBytes(argAt(a, 1), &data, &size, &elem)) return ev::throwTypeError("SourceBuffer.appendBuffer: needs an ArrayBuffer or a view of one");
    return ev::fromBool(!size || s.offer(i32At(a, 0), data, size));
}

Value appendOffered(PageStream& s, std::span<const Value> a) {
    std::string why;
    if (s.append(i32At(a, 0), why)) return ev::fromUtf8("");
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

std::vector<uint32_t> idsFrom(std::span<const Value> a, size_t first) {
    std::vector<uint32_t> ids;
    for (size_t i = first; i < a.size(); ++i) ids.push_back(u32At(a, i));
    return ids;
}

void pushTrack(ArrayBuilder& to, uint32_t id, bool picture, bool first, const std::string& language) {
    ObjectBuilder t;
    t.set("id", ev::fromDouble(id));
    t.set("picture", ev::fromBool(picture));
    t.set("first", ev::fromBool(first));
    t.set("language", ev::fromUtf8(language));
    to.push(t.get());
}

Value tracksOf(PageStream& s, std::span<const Value> a) {
    ArrayBuilder out;
    for (const video::TrackInfo& t : s.tracks(i32At(a, 0)))
        if (t.kind == video::TrackKind::Video || t.kind == video::TrackKind::Audio)
            pushTrack(out, t.id, t.kind == video::TrackKind::Video, false, t.language);
    return out.get();
}

Value trackInfos(Value, std::span<const Value> a) {
    ArrayBuilder out;
    if (const layout::ElVideo* v = mediaControlOf(argAt(a, 0), false))
        for (const layout::ElVideo::Track& t : v->tracks()) pushTrack(out, t.id, t.picture, t.first, t.language);
    return out.get();
}

void decorateStream(ObjectBuilder& b) {
    using Args = std::span<const Value>;
    b.def("tracks", 1, method(tracksOf));
    b.def("choose", 2, method([](PageStream& s, Args a) {
        s.choose({idsFrom(a, 1), u32At(a, 0)});
        return ev::undefined();
    }));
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
    b.def("offer", 2, method(offerBytes));
    b.def("append", 1, method(appendOffered));
    b.def("midway", 1, method([](PageStream& s, Args a) { return ev::fromBool(s.midway(i32At(a, 0))); }));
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
    b.def("setLive", 2, method([](PageStream& s, Args a) {
        s.setLiveRange({nsOf(numAt(a, 0)), nsOf(numAt(a, 1))});
        return ev::undefined();
    }));
    b.def("attachments", 0, method([](PageStream& s, Args) { return ev::fromDouble(s.attachments()); }));
    b.def("looks", 0, method([](PageStream& s, Args) { return ev::fromDouble(s.looks()); }));
    b.def("failureTold", 0, method([](PageStream& s, Args) { return ev::fromBool(s.failureTold()); }));
    b.def("ahead", 0, method([](PageStream& s, Args) { return ev::fromDouble(s.ahead()); }));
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
        if (const auto* held = static_cast<StreamRef*>(g_streamClass.unwrap(argAt(a, 0)))) PageStream::name(*held, ev::toUtf8(argAt(a, 1)));
        return ev::undefined();
    });
    b.def("pageStreamRevoke", 1, [](Value, std::span<const Value> a) {
        PageStream::revoke(ev::toUtf8(argAt(a, 0)));
        return ev::undefined();
    });
    b.def("pageStreamType", 1, [](Value, std::span<const Value> a) { return ev::fromBool(readsType(ev::toUtf8(argAt(a, 0)))); });
    b.def("pageStreamTimeless", 1, [](Value, std::span<const Value> a) { return ev::fromBool(video::saysNoTimes(ev::toUtf8(argAt(a, 0)))); });
    b.def("trackInfos", 1, trackInfos);
    b.def("chooseTracks", 3, [](Value, std::span<const Value> a) {
        if (layout::ElVideo* v = mediaControlOf(argAt(a, 0), false)) v->chooseTracks(idsFrom(a, 2), u32At(a, 1));
        return ev::undefined();
    });
    installTimeRangesClass();
    b.def("timeRanges", 0, [](Value, std::span<const Value> a) {
        std::vector<std::pair<double, double>> out;
        for (size_t i = 0; i + 1 < a.size(); i += 2) out.emplace_back(numAt(a, i), numAt(a, i + 1));
        return makeTimeRanges(std::move(out));
    });
}

}  // namespace bro::bronze_host
