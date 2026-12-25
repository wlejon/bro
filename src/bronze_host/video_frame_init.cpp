#include "bronze_host/video_frame_init.h"

#include "bronze_host/host_numeric.h"
#include "bronze_host/host_values.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <utility>

namespace bro::bronze_host {

namespace {

using video::PictureFormat;

constexpr std::pair<const char*, PictureFormat> kFormats[] = {
    {"I420", PictureFormat::I420}, {"I420A", PictureFormat::I420A}, {"I422", PictureFormat::I422},
    {"I422A", PictureFormat::I422A}, {"I444", PictureFormat::I444}, {"I444A", PictureFormat::I444A},
    {"NV12", PictureFormat::NV12}, {"RGBA", PictureFormat::RGBA},   {"RGBX", PictureFormat::RGBX},
    {"BGRA", PictureFormat::BGRA}, {"BGRX", PictureFormat::BGRX},
};

/// Of the formats that are held with 10 and 12 bits too.
bool deepens(PictureFormat f) { return !video::pictureIsRgb(f) && f != PictureFormat::NV12; }

/// A member that is one of a few names; empty where it is missing.
std::string oneOf(Value from, const char* key, std::initializer_list<const char*> names) {
    const Value v = frameMember(from, key);
    if (!frameGiven(v)) return {};
    const std::string said = ev::isObject(v) ? std::string("[object Object]") : ev::toUtf8(v);
    for (const char* name : names)
        if (said == name) return said;
    ev::throwTypeError(std::string("VideoFrame: '") + said + "' is not a colour space's " + key);
}

}  // namespace

std::optional<FrameFormat> frameFormatNamed(const std::string& name) {
    FrameFormat out;
    std::string base = name;
    if (name.size() > 3) {
        const std::string end = name.substr(name.size() - 3);
        if (end == "P10") out.depth = 10;
        if (end == "P12") out.depth = 12;
        if (out.depth > 8) base.resize(base.size() - 3);
    }
    // ("I420AP10" is I420A of ten bits.)
    for (const auto& [known, format] : kFormats) {
        if (base != known) continue;
        if (out.depth > 8 && !deepens(format)) return std::nullopt;
        out.format = format;
        return out;
    }
    return std::nullopt;
}

std::string frameFormatName(PictureFormat format, int depth) {
    for (const auto& [name, known] : kFormats)
        if (known == format) return depth > 8 ? std::string(name) + "P" + std::to_string(depth) : std::string(name);
    return {};
}

Value frameMember(Value from, const char* key) { return ev::isObject(from) ? ev::getProperty(from, key) : ev::undefined(); }

std::optional<double> frameNumber(Value from, const char* key) {
    const Value v = frameMember(from, key);
    if (!frameGiven(v)) return std::nullopt;
    const double d = ev::isObject(v) ? std::nan("") : ev::toDouble(v);
    if (!std::isfinite(d)) ev::throwTypeError(std::string("VideoFrame: ") + key + " is not a number");
    return d;
}

std::string frameText(Value from, const char* key) {
    const Value v = frameMember(from, key);
    return frameGiven(v) && !ev::isObject(v) ? ev::toUtf8(v) : std::string();
}

FrameRect frameRectWithin(Value v, const video::Picture& picture, const char* what) {
    const ev::Persistent rect(v);
    const double x = frameNumber(rect.get(), "x").value_or(0), y = frameNumber(rect.get(), "y").value_or(0);
    const double w = frameNumber(rect.get(), "width").value_or(0), h = frameNumber(rect.get(), "height").value_or(0);
    if (x < 0 || y < 0 || w < 1 || h < 1 || x + w > picture.width || y + h > picture.height)
        ev::throwTypeError(std::string("VideoFrame: ") + what + " is not inside the picture");
    const FrameRect r{satCast<int>(x), satCast<int>(y), satCast<int>(w), satCast<int>(h)};
    video::PicturePlane planes[4];
    const int n = video::picturePlanes(picture.format, picture.width, picture.height, planes, picture.colour.depth);
    for (int i = 0; i < n; ++i)
        if ((r.x & ((1 << planes[i].acrossShift) - 1)) || (r.y & ((1 << planes[i].downShift) - 1)))
            ev::throwTypeError(std::string("VideoFrame: ") + what + " begins between two samples of colour");
    return r;
}

std::vector<PlaneLayout> frameLayout(Value v, const video::PicturePlane* planes, int count, size_t& total) {
    std::vector<PlaneLayout> out(static_cast<size_t>(count));
    const ev::Persistent list(v);
    const bool said = ev::isObject(v);
    if (said && satCast<int>(ev::toDouble(ev::getProperty(list.get(), "length"))) != count)
        ev::throwTypeError("VideoFrame: the layout is not of " + std::to_string(count) + " planes");
    total = 0;
    size_t at = 0;
    for (int i = 0; i < count; ++i) {
        PlaneLayout& l = out[static_cast<size_t>(i)];
        const auto rows = static_cast<size_t>(planes[i].rows);
        l.offset = at;
        l.stride = static_cast<size_t>(planes[i].rowBytes);
        if (said) {
            const ev::Persistent e(ev::getElement(list.get(), static_cast<uint32_t>(i)));
            const double offset = frameNumber(e.get(), "offset").value_or(-1);
            const double stride = frameNumber(e.get(), "stride").value_or(-1);
            if (offset < 0 || offset > 4294967295.0 || stride < static_cast<double>(planes[i].rowBytes) ||
                stride > 4294967295.0 || offset + stride * static_cast<double>(rows) > 4294967295.0)
                ev::throwTypeError("VideoFrame: the layout's plane " + std::to_string(i) + " cannot hold its rows");
            l.offset = static_cast<size_t>(offset);
            l.stride = static_cast<size_t>(stride);
        }
        at += static_cast<size_t>(planes[i].rowBytes) * rows;
        const size_t end = l.offset + l.stride * rows;
        for (int j = 0; j < i; ++j) {
            const PlaneLayout& o = out[static_cast<size_t>(j)];
            if (l.offset < o.offset + o.stride * static_cast<size_t>(planes[j].rows) && o.offset < end)
                ev::throwTypeError("VideoFrame: the layout's planes " + std::to_string(j) + " and " + std::to_string(i) +
                                   " overlap");
        }
        total = std::max(total, end);
    }
    return out;
}

FrameSpace frameSpaceOf(Value init) {
    const ev::Persistent from(init);
    FrameSpace s;
    s.primaries = oneOf(from.get(), "primaries", {"bt709", "bt470bg", "smpte170m", "bt2020", "smpte432"});
    s.transfer = oneOf(from.get(), "transfer", {"bt709", "smpte170m", "iec61966-2-1", "linear", "pq", "hlg"});
    s.matrix = oneOf(from.get(), "matrix", {"rgb", "bt709", "bt470bg", "smpte170m", "bt2020-ncl"});
    if (const Value full = frameMember(from.get(), "fullRange"); frameGiven(full)) s.full = ev::toBool(full);
    return s;
}

util::YuvColour frameColourOf(const FrameSpace& s) {
    using C = util::YuvColour;
    C c = video::encodedColour();
    if (s.matrix == "smpte170m" || s.matrix == "bt470bg") c.matrix = C::Matrix::Bt601;
    if (s.matrix == "bt2020-ncl") c.matrix = C::Matrix::Bt2020;
    if (s.transfer == "pq") c.transfer = C::Transfer::Pq;
    if (s.transfer == "hlg") c.transfer = C::Transfer::Hlg;
    c.wide = s.primaries == "bt2020";
    c.full = s.full.value_or(false);
    return c;
}

FrameSpace frameSpaceOfPicture(const video::Picture& p) {
    if (video::pictureIsRgb(p.format)) return {"bt709", "iec61966-2-1", "rgb", true};
    using C = util::YuvColour;
    const C& c = p.colour;
    FrameSpace s;
    s.matrix = c.matrix == C::Matrix::Bt601 ? "smpte170m" : c.matrix == C::Matrix::Bt2020 ? "bt2020-ncl" : "bt709";
    s.primaries = c.wide ? "bt2020" : c.matrix == C::Matrix::Bt601 ? "smpte170m" : "bt709";
    s.transfer = c.transfer == C::Transfer::Pq ? "pq" : c.transfer == C::Transfer::Hlg ? "hlg" : "bt709";
    s.full = c.full;
    return s;
}

Value frameSpaceValue(const FrameSpace* space) {
    ObjectBuilder init;
    if (space) {
        if (!space->primaries.empty()) init.set("primaries", space->primaries);
        if (!space->transfer.empty()) init.set("transfer", space->transfer);
        if (!space->matrix.empty()) init.set("matrix", space->matrix);
        if (space->full) init.set("fullRange", *space->full);
    }
    const ev::GlobalValue ctor = ev::globalValue("VideoColorSpace");
    if (!ctor.found || !ev::isFunction(ctor.value)) return init.get();
    const Value arg = init.get();
    const ev::CallResult made = ev::construct(ctor.value, std::span<const Value>(&arg, 1));
    return made.thrown ? init.get() : made.value;
}

FrameMetadata frameMetadataOf(Value init) {
    FrameMetadata m;
    if (!ev::isObject(init)) return m;
    const ev::Persistent from(init);
    m.captureTime = frameNumber(from.get(), "captureTime");
    m.receiveTime = frameNumber(from.get(), "receiveTime");
    m.rtpTimestamp = frameNumber(from.get(), "rtpTimestamp");
    return m;
}

Value frameMetadataValue(const FrameMetadata& m) {
    ObjectBuilder o;
    if (m.captureTime) o.set("captureTime", *m.captureTime);
    if (m.receiveTime) o.set("receiveTime", *m.receiveTime);
    if (m.rtpTimestamp) o.set("rtpTimestamp", *m.rtpTimestamp);
    return o.get();
}

bool frameBuffer(Value v, uint8_t*& data, size_t& size) {
    data = nullptr;
    size = 0;
    if (!ev::isObject(v)) return false;
    if (const auto view = ev::typedArrayInfo(v)) {
        data = view.data;
        size = view.byteLength;
        return true;
    }
    if (const auto buffer = ev::arrayBufferInfo(v)) {
        data = buffer.data;
        size = buffer.byteLength;
        return true;
    }
    if (ev::isArrayBuffer(v) || ev::isTypedArray(v)) return true;   // an empty or a detached one
    const ev::Persistent view(v);
    const ev::Persistent buffer(ev::getProperty(view.get(), "buffer"));
    if (!ev::isObject(buffer.get())) return false;
    const Value from = ev::getProperty(view.get(), "byteOffset");
    const double at = ev::isNumber(from) ? ev::toDouble(from) : -1;
    const Value length = ev::getProperty(view.get(), "byteLength");
    const double count = ev::isNumber(length) ? ev::toDouble(length) : -1;
    const auto whole = ev::arrayBufferInfo(buffer.get());
    if (!whole || at < 0 || count < 0 || at + count > static_cast<double>(whole.byteLength)) return false;
    data = whole.data + static_cast<size_t>(at);
    size = static_cast<size_t>(count);
    return true;
}

std::vector<ev::Persistent> frameTransferList(Value init) {
    std::vector<ev::Persistent> out;
    const ev::Persistent list(frameMember(init, "transfer"));
    if (!ev::isObject(list.get())) return out;
    uint32_t n = 0;
    if (!lengthWithin(ev::toDouble(ev::getProperty(list.get(), "length")), kMaxHostListLength, n))
        ev::throwTypeError("VideoFrame: transfer is not a list");
    for (uint32_t i = 0; i < n; ++i) {
        const Value v = ev::getElement(list.get(), i);
        const bool buffer = ev::isArrayBuffer(v) && !ev::isSharedArrayBuffer(v);
        const bool twice = std::any_of(out.begin(), out.end(), [&](const ev::Persistent& o) {
            return o.get().rawBits() == v.rawBits();
        });
        if (!buffer || twice || ev::isDetachedArrayBuffer(v))
            ev::throwValue(hostMakeDomError("DataCloneError", !buffer ? "VideoFrame: only an ArrayBuffer is transferred"
                                                              : twice ? "VideoFrame: a buffer is transferred twice"
                                                                      : "VideoFrame: a buffer to transfer is detached"));
        out.emplace_back(v);
    }
    return out;
}

void detachFrameBuffers(const std::vector<ev::Persistent>& buffers) {
    for (const ev::Persistent& b : buffers)
        if (!ev::isDetachedArrayBuffer(b.get())) ev::detachArrayBuffer(b.get());
}

}  // namespace bro::bronze_host
