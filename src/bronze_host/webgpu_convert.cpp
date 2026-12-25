#include "bronze_host/webgpu_convert.h"

#include "bronze_host/host_values.h"

#include "embed/embed_typed_array.h"

#include <cstdio>

namespace bro::bronze_host {

namespace {

std::string numberText(double v) {
    if (std::isnan(v)) return "NaN";
    if (std::isinf(v)) return v > 0 ? "Infinity" : "-Infinity";
    char text[40];
    std::snprintf(text, sizeof text, "%.17g", v);
    double back = 0.0;
    // The shortest that reads back as the same number.
    for (int digits = 1; digits < 17; ++digits) {
        char shorter[40];
        std::snprintf(shorter, sizeof shorter, "%.*g", digits, v);
        if (std::sscanf(shorter, "%lf", &back) == 1 && back == v) return shorter;
    }
    return text;
}

// f(v) of a global function or class, a throw of it passed on.
Value callGlobal(const char* object, const char* method, Value v) {
    const Value owner = ev::globalValue(object).value;
    const Value fn = method ? ev::getProperty(owner, method) : owner;
    const ev::CallResult r = ev::call(fn, method ? owner : ev::undefined(), std::span<const Value>(&v, 1));
    if (r.thrown) ev::throwValue(r.value);
    return r.value;
}

bool isListLike(Value v) { return ev::isArray(v) || ev::isTypedArray(v); }

}  // namespace

std::string GpuPath::text() const {
    if (!parent) return name ? name : "";
    std::string out = parent->text();
    if (!name) return out + "[" + std::to_string(index) + "]";
    out += parent->parent ? "." : ": ";
    return out + name;
}

void gpuTypeError(const GpuPath& at, const std::string& what) { ev::throwTypeError(at.text() + " " + what); }

void gpuRangeError(const char* call, const char* argument, double value) {
    ev::throwTypeError(std::string(call) + ": " + argument + " is " + numberText(value) + ", out of its type's range");
}

void gpuDomError(const char* name, const std::string& message) { ev::throwValue(hostMakeDomError(name, message)); }

void gpuNotEnum(const GpuPath& at, const std::string& text, const char* type) {
    gpuTypeError(at, "is \"" + text + "\", not a " + type);
}

double gpuNumber(Value v, const GpuPath& at) {
    if (v.isNumber()) return v.asNumber();
    if (ev::isSymbol(v) || ev::isBigInt(v)) gpuTypeError(at, "is not a number");
    if (ev::isObject(v) || ev::isFunction(v)) v = callGlobal("Number", nullptr, v);
    return ev::toDouble(v);
}

double gpuInteger(Value v, const GpuPath& at, double least, double most) {
    const double number = gpuNumber(v, at);
    const double t = std::trunc(number);
    if (!(t >= least && t <= most))
        gpuTypeError(at, "is " + numberText(number) + ", not an integer from " + numberText(least) + " to " +
                             numberText(most));
    return t;
}

webgpu::TextureFormat gpuFormat(Value v, const GpuPath& at) {
    const std::string text = ev::isObject(v) || ev::isSymbol(v) ? std::string("[object]") : ev::toUtf8(v);
    const std::optional<webgpu::TextureFormat> format = webgpu::parseTextureFormat(text);
    if (!format) gpuNotEnum(at, text, "GPUTextureFormat");
    return *format;
}

void gpuAllow(const webgpu::GPUDevice& device, webgpu::TextureFormat format, const GpuPath& at) {
    if (format != webgpu::TextureFormat::Undefined && !device.allows(format))
        gpuTypeError(at, "is " + std::string(webgpu::nameOf(format)) + ", which needs a feature the device has not");
}

// --------------------------------------------------------------------- GpuDict

GpuDict::GpuDict(Value v, const GpuPath& at) : v_(v), at_(at), there_(ev::isObject(v) || ev::isFunction(v)) {
    if (!there_ && !ev::isUndefined(v) && !ev::isNull(v)) gpuTypeError(at, "is not an object");
}

Value GpuDict::need(const char* name) const {
    const Value v = get(name);
    if (ev::isUndefined(v)) gpuTypeError(path(name), "is missing");
    return v;
}

std::string GpuDict::string(const char* name) const {
    const Value v = get(name);
    return ev::isUndefined(v) ? std::string() : hostDomString(v);
}

std::optional<float> GpuDict::optF32(const char* name) const {
    const Value v = get(name);
    if (ev::isUndefined(v)) return std::nullopt;
    const GpuPath at = path(name);
    const double number = gpuNumber(v, at);
    if (!std::isfinite(number) || std::fabs(number) > 3.4028235677973366e38)
        gpuTypeError(at, "is " + numberText(number) + ", not a finite number");
    return static_cast<float>(number);
}

// --------------------------------------------------------------------- GpuList

GpuList::GpuList(Value v, const GpuPath& at) : v_(v), at_(at) {
    if (!isListLike(v)) {
        if (!ev::isObject(v)) gpuTypeError(at, "is not a sequence");
        v_ = callGlobal("Array", "from", v);
        // Array.from answers [] for any object at all.
        if (ev::toDouble(ev::getProperty(v_, "length")) == 0 && ev::isUndefined(ev::getProperty(v, "size")) &&
            ev::isUndefined(ev::getProperty(v, "length")) && ev::isUndefined(ev::getProperty(v, "next")))
            gpuTypeError(at, "is not a sequence");
    }
    size_ = static_cast<uint32_t>(ev::toDouble(ev::getProperty(v_, "length")));
}

std::vector<std::string> gpuKeys(Value record, const GpuPath& at) {
    if (!ev::isObject(record)) gpuTypeError(at, "is not an object");
    const Value keys = callGlobal("Object", "keys", record);
    const uint32_t count = static_cast<uint32_t>(ev::toDouble(ev::getProperty(keys, "length")));
    std::vector<std::string> out;
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) out.push_back(ev::toUtf8(ev::getElement(keys, i)));
    return out;
}

// --------------------------------------------- What is a sequence or a dictionary

namespace {

// A sequence of `least` to `most` integers over `out`, which has the defaults.
void integers(Value v, const GpuPath& at, uint32_t least, uint32_t most, uint32_t* out) {
    const GpuList list(v, at);
    if (list.size() < least || list.size() > most)
        gpuTypeError(at, "has " + std::to_string(list.size()) + " elements, not " + std::to_string(least) + " to " +
                             std::to_string(most));
    for (uint32_t i = 0; i < list.size(); ++i)
        out[i] = static_cast<uint32_t>(gpuInteger(list[i], list.path(i), 0, 4294967295.0));
}

}  // namespace

webgpu::Extent3D gpuExtent(Value v, const GpuPath& at) {
    webgpu::Extent3D e;
    if (isListLike(v)) {
        uint32_t n[3] = {0, 1, 1};
        integers(v, at, 1, 3, n);
        e.width = n[0];
        e.height = n[1];
        e.depthOrArrayLayers = n[2];
        return e;
    }
    const GpuDict d(v, at);
    e.width = d.needU32("width");
    e.height = d.u32("height", 1);
    e.depthOrArrayLayers = d.u32("depthOrArrayLayers", 1);
    return e;
}

webgpu::Origin3D gpuOrigin(Value v, const GpuPath& at) {
    webgpu::Origin3D o;
    if (isListLike(v)) {
        uint32_t n[3] = {0, 0, 0};
        integers(v, at, 0, 3, n);
        o.x = n[0];
        o.y = n[1];
        o.z = n[2];
        return o;
    }
    const GpuDict d(v, at);
    o.x = d.u32("x", 0);
    o.y = d.u32("y", 0);
    o.z = d.u32("z", 0);
    return o;
}

webgpu::Color gpuColor(Value v, const GpuPath& at) {
    const auto channel = [](Value value, const GpuPath& where) {
        const double number = gpuNumber(value, where);
        if (!std::isfinite(number)) gpuTypeError(where, "is " + numberText(number) + ", not a finite number");
        return number;
    };
    if (isListLike(v)) {
        const GpuList list(v, at);
        if (list.size() != 4) gpuTypeError(at, "has " + std::to_string(list.size()) + " elements, not 4");
        return {channel(list[0], list.path(0)), channel(list[1], list.path(1)), channel(list[2], list.path(2)),
                channel(list[3], list.path(3))};
    }
    const GpuDict d(v, at);
    return {channel(d.need("r"), d.path("r")), channel(d.need("g"), d.path("g")), channel(d.need("b"), d.path("b")),
            channel(d.need("a"), d.path("a"))};
}

}  // namespace bro::bronze_host
