#include "scene/nodes/shared_texels.h"

#include <cstring>
#include <mutex>
#include <unordered_map>

namespace bro::scene {

namespace {

uint64_t hashOf(const uint8_t* data, size_t n) {
    uint64_t h = 0x9e3779b97f4a7c15ull ^ n;
    const auto take = [&h](uint64_t w) {
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
    };
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        std::memcpy(&w, data + i, 8);
        take(w);
    }
    for (; i < n; ++i) take(data[i]);
    return h;
}

}  // namespace

std::shared_ptr<const SharedTexels> shareTexels(const TexelShape& shape, const uint8_t* data) {
    static std::mutex mu;
    static std::unordered_multimap<uint64_t, std::weak_ptr<const SharedTexels>> held;
    const size_t n = shape.bytes();
    const uint64_t hash = hashOf(data, n);
    std::lock_guard<std::mutex> lock(mu);
    std::erase_if(held, [](const auto& e) { return e.second.expired(); });
    const auto [from, to] = held.equal_range(hash);
    for (auto it = from; it != to; ++it) {
        auto t = it->second.lock();
        if (t && t->shape == shape && std::memcmp(t->bytes.data(), data, n) == 0) return t;
    }
    auto t = std::make_shared<SharedTexels>();
    t->shape = shape;
    t->bytes.assign(data, data + n);
    held.emplace(hash, t);
    return t;
}

}  // namespace bro::scene
