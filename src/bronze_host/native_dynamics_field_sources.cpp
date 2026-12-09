// bro.dynamics kernel fields' sources: the @cpu bro.kernel sampler behind a
// field, with the kernel and arguments it was made from. The sampler holds
// copies of the arguments' bytes and the kernel's runtime @knobs (the physics
// threads read nothing the script can change); an update copies them again,
// and a field follows bro.kernel.reload() and setKnobs() as a Kernel does.

#include "bronze_host/native_dynamics_internal.h"

#include <brokernel/api.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host::dynamics_detail {

using bro::dynamics::FieldDomain;
using bro::dynamics::FieldSampler;

struct KernelFieldSource {
    ev::Persistent kernel;
    std::vector<ev::Persistent> args;
    FieldDomain domain = FieldDomain::Plane;
    std::shared_ptr<brokernel::api::CpuPointSampler> sampler;
    // A reload the kernel's new code could not follow (its arity changed,
    // say): the field keeps the sampler it has until it is given another.
    bool unfollowable = false;
};

namespace {

class KernelFieldSamplerAdapter final : public FieldSampler {
public:
    explicit KernelFieldSamplerAdapter(std::shared_ptr<brokernel::api::CpuPointSampler> s)
        : sampler_(std::move(s)) {}

    double eval2(double x, double z) const noexcept override { return sampler_->eval2(x, z); }
    double eval3(double x, double y, double z) const noexcept override { return sampler_->eval3(x, y, z); }
    void evalBatch2(const double* xz, std::size_t count, double* out) const noexcept override {
        sampler_->evalBatch2(xz, count, out);
    }
    void evalBatch3(const double* xyz, std::size_t count, double* out) const noexcept override {
        sampler_->evalBatch3(xyz, count, out);
    }

private:
    std::shared_ptr<brokernel::api::CpuPointSampler> sampler_;
};

using SourceMap = std::unordered_map<std::uint64_t, std::shared_ptr<KernelFieldSource>>;
thread_local SourceMap* t_sources = nullptr;

std::uint64_t keyOf(int32_t worldId, std::uint32_t body) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(worldId)) << 32) | body;
}

const char* domainName(FieldDomain d) noexcept {
    return d == FieldDomain::Sphere ? "sphere" : d == FieldDomain::Sdf ? "sdf" : "plane";
}

// The sampler of the source's kernel and args; null with `err` set when it
// cannot be one.
std::shared_ptr<brokernel::api::CpuPointSampler> samplerOf(const KernelFieldSource& src, std::string& err) {
    std::vector<ev::Value> args;
    args.reserve(src.args.size());
    for (const auto& a : src.args) args.push_back(a.get());
    auto s = brokernel::api::pointSamplerOf(src.kernel.get(), args, &err);
    if (!s) return nullptr;
    const uint32_t want = (src.domain == FieldDomain::Plane) ? 2u : 3u;
    if (s->arity() != want) {
        err = std::string("domain '") + domainName(src.domain) + "' expects " + std::to_string(want) +
              " unbound coordinate(s), got " + std::to_string(s->arity());
        return nullptr;
    }
    return s;
}

}  // namespace

KernelField makeKernelField(ev::Value kernel, ev::Value args, const char* what, FieldDomain domain) {
    auto src = std::make_shared<KernelFieldSource>();
    src->kernel.set(kernel);
    src->domain = domain;
    if (!ev::isUndefined(args) && !ev::isNull(args) && ev::isObject(args)) {
        ev::Persistent ap(args);
        const uint32_t len = static_cast<uint32_t>(std::max(0.0, ev::toDouble(ev::getProperty(ap.get(), "length"))));
        src->args.reserve(len);
        for (uint32_t i = 0; i < len; ++i) src->args.emplace_back(ev::getElement(ap.get(), i));
    }
    std::string err;
    src->sampler = samplerOf(*src, err);
    if (!src->sampler) ev::throwTypeError(std::string("bro.dynamics: ") + what + ": " + err);
    KernelField out;
    out.sampler = std::make_shared<KernelFieldSamplerAdapter>(src->sampler);
    out.source = std::move(src);
    return out;
}

void rememberKernelField(int32_t worldId, std::uint32_t body, std::shared_ptr<KernelFieldSource> source) {
    if (!source) return;
    if (!t_sources) t_sources = new SourceMap();
    (*t_sources)[keyOf(worldId, body)] = std::move(source);
}

std::shared_ptr<const FieldSampler> recopyKernelField(int32_t worldId, std::uint32_t body, const char* what) {
    if (!t_sources) return nullptr;
    auto it = t_sources->find(keyOf(worldId, body));
    if (it == t_sources->end()) return nullptr;
    KernelFieldSource& src = *it->second;
    std::string err;
    auto next = samplerOf(src, err);
    if (!next) ev::throwTypeError(std::string("bro.dynamics: ") + what + ": " + err);
    src.sampler = next;
    src.unfollowable = false;
    return std::make_shared<KernelFieldSamplerAdapter>(std::move(next));
}

FieldDomain kernelFieldDomain(int32_t worldId, std::uint32_t body) noexcept {
    if (!t_sources) return FieldDomain::Plane;
    auto it = t_sources->find(keyOf(worldId, body));
    return it == t_sources->end() ? FieldDomain::Plane : it->second->domain;
}

void followKernelFields(int32_t worldId, bro::dynamics::World& w) noexcept {
    if (!t_sources || t_sources->empty()) return;
    for (auto& [key, src] : *t_sources) {
        if (static_cast<int32_t>(key >> 32) != worldId) continue;
        if (src->unfollowable || !src->sampler || !src->sampler->stale()) continue;
        std::string err;
        auto next = samplerOf(*src, err);
        if (!next) {
            src->unfollowable = true;
            continue;
        }
        src->sampler = next;
        w.updateField(static_cast<std::uint32_t>(key & 0xffffffffu),
                      std::make_shared<KernelFieldSamplerAdapter>(std::move(next)), nullptr, -1.0, nullptr);
    }
}

void forgetKernelField(int32_t worldId, std::uint32_t body) noexcept {
    if (t_sources) t_sources->erase(keyOf(worldId, body));
}

void forgetKernelFields(int32_t worldId) noexcept {
    if (!t_sources) return;
    for (auto it = t_sources->begin(); it != t_sources->end();) {
        if (static_cast<int32_t>(it->first >> 32) == worldId) it = t_sources->erase(it);
        else ++it;
    }
}

void releaseKernelFields() noexcept {
    delete t_sources;
    t_sources = nullptr;
}

}  // namespace bro::bronze_host::dynamics_detail
