#include "scene/nodes/gaussian_splat_node.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene {

namespace {
constexpr float kShC0 = 0.28209479177387814f;

struct Place {
    float at[3];
    uint32_t splat;
};

// Splits the places in two across their longest side, and each half again,
// down to one: at whole chunks while there are several.
void halve(Place* p, size_t n) {
    while (n > 1) {
        float lo[3] = {p[0].at[0], p[0].at[1], p[0].at[2]}, hi[3] = {lo[0], lo[1], lo[2]};
        for (size_t i = 1; i < n; ++i) {
            for (int c = 0; c < 3; ++c) {
                lo[c] = std::min(lo[c], p[i].at[c]);
                hi[c] = std::max(hi[c], p[i].at[c]);
            }
        }
        int axis = 0;
        for (int c = 1; c < 3; ++c)
            if (hi[c] - lo[c] > hi[axis] - lo[axis]) axis = c;
        constexpr size_t kChunk = GaussianSplatNode::kChunkSplats;
        const size_t mid = n > kChunk ? ((n + kChunk - 1) / kChunk + 1) / 2 * kChunk : (n + 1) / 2;
        std::nth_element(p, p + mid, p + n,
                         [axis](const Place& a, const Place& b) { return a.at[axis] < b.at[axis]; });
        halve(p + mid, n - mid);
        n = mid;
    }
}
}

GaussianSplatNode::GaussianSplatNode(const std::string& name) : SceneNode(name) {}

GaussianSplatNode::~GaussianSplatNode() = default;

void GaussianSplatNode::setCloud(const bromesh::GaussianSplatCloud& cloud) {
    setCloud(bromesh::GaussianSplatCloud(cloud));
}

void GaussianSplatNode::setCloud(bromesh::GaussianSplatCloud&& cloud) {
    externalSplatBuffer_.reset();
    externalSplatCount_ = 0;
    cloud_ = std::move(cloud);
    refreshBounds();
    ++sourceGeneration_;
    bumpChangeGeneration();
}

void GaussianSplatNode::setExternalSplatBuffer(std::shared_ptr<render::ComputeBuffer> buffer, size_t count,
                                               std::optional<bromath::AABB3> bounds, float maxSigma) {
    externalSplatBuffer_ = std::move(buffer);
    externalSplatCount_ = externalSplatBuffer_ ? count : 0;
    if (externalSplatBuffer_) {
        bounds_ = bounds ? *bounds : bromath::AABB3{{-1e4f, -1e4f, -1e4f}, {1e4f, 1e4f, 1e4f}};
        maxSigma_ = maxSigma > 0.0f ? maxSigma : 1.0f;
    } else {
        refreshBounds();
    }
    ++sourceGeneration_;
    bumpChangeGeneration();
}

void GaussianSplatNode::clearExternalSplatBuffer() {
    externalSplatBuffer_.reset();
    externalSplatCount_ = 0;
    refreshBounds();
    ++sourceGeneration_;
    bumpChangeGeneration();
}

void GaussianSplatNode::refreshBounds() {
    bounds_ = cloud_.bounds();
    maxSigma_ = 0.0f;
    for (float s : cloud_.scales) {
        maxSigma_ = std::max(maxSigma_, std::fabs(s));
    }
}

void GaussianSplatNode::writeRow(size_t i, float* out) const {
    const size_t n = cloud_.count();
    const size_t stride = static_cast<size_t>(cloud_.shStride());
    const bool scaled = cloud_.scales.size() >= n * 3;
    const bool turned = cloud_.rotations.size() >= n * 4;
    const bool faded = cloud_.opacities.size() >= n;
    const bool coloured = cloud_.sh.size() >= n * stride;
    std::memcpy(out, &cloud_.positions[i * 3], 3 * sizeof(float));
    out[3] = faded ? cloud_.opacities[i] : 1.0f;
    for (int c = 0; c < 3; ++c) out[4 + c] = scaled ? cloud_.scales[i * 3 + c] : 0.0f;
    out[7] = 0.0f;
    for (int c = 0; c < 4; ++c) out[8 + c] = turned ? cloud_.rotations[i * 4 + c] : (c == 3 ? 1.0f : 0.0f);
    for (int c = 0; c < 3; ++c) out[12 + c] = 0.5f + (coloured ? kShC0 * cloud_.sh[i * stride + c] : 0.0f);
    out[15] = 0.0f;
}

void GaussianSplatNode::writeRows(float* out) const {
    for (size_t i = 0; i < cloud_.count(); ++i, out += kRowFloats) writeRow(i, out);
}

GaussianSplatNode::Solid GaussianSplatNode::solid() const {
    const size_t n = cloud_.count();
    const bool faded = cloud_.opacities.size() >= n;
    std::vector<Place> places;
    places.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        const float* p = &cloud_.positions[i * 3];
        if ((faded && !(cloud_.opacities[i] > 0.5f)) || !std::isfinite(p[0] + p[1] + p[2])) continue;
        places.push_back({{p[0], p[1], p[2]}, static_cast<uint32_t>(i)});
    }
    halve(places.data(), places.size());

    Solid out;
    out.rows.resize(places.size() * kRowFloats);
    out.chunks.resize((places.size() + kChunkSplats - 1) / kChunkSplats * kChunkFloats);
    float* row = out.rows.data();
    float* chunk = out.chunks.data();
    for (size_t from = 0; from < places.size(); from += kChunkSplats, chunk += kChunkFloats) {
        const size_t held = std::min(places.size() - from, kChunkSplats);
        const float* const first = row;
        float lo[3] = {INFINITY, INFINITY, INFINITY}, hi[3] = {-INFINITY, -INFINITY, -INFINITY};
        // Neighbours are near in the halved order, so its places taken with
        // their bits reversed are far apart.
        for (uint32_t r = 0; r < kChunkSplats; ++r) {
            uint32_t at = 0;
            for (uint32_t b = 0; b < 8; ++b) at |= ((r >> b) & 1u) << (7 - b);
            if (at >= held) continue;
            const Place& p = places[from + at];
            for (int c = 0; c < 3; ++c) {
                lo[c] = std::min(lo[c], p.at[c]);
                hi[c] = std::max(hi[c], p.at[c]);
            }
            writeRow(p.splat, row);
            row += kRowFloats;
        }
        for (int c = 0; c < 3; ++c) chunk[c] = 0.5f * (lo[c] + hi[c]);
        double area = 0.0;
        for (const float* s = first; s != row; s += kRowFloats) {
            const float sigmas = std::sqrt(2.0f * std::log(2.0f * std::min(s[3], 1.0f)));
            float r[3] = {std::fabs(s[4]), std::fabs(s[5]), std::fabs(s[6])};
            std::sort(r, r + 3);
            const float d[3] = {s[0] - chunk[0], s[1] - chunk[1], s[2] - chunk[2]};
            chunk[3] = std::max(chunk[3], std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + r[2] * sigmas);
            area += static_cast<double>(r[1]) * r[2] * sigmas * sigmas;
        }
        chunk[4] = static_cast<float>(std::sqrt(area / static_cast<double>(held)));
    }
    return out;
}

uint32_t GaussianSplatNode::harmonicCoefficients() const {
    if (externalSplatBuffer_ || cloud_.sh.size() < cloud_.count() * static_cast<size_t>(cloud_.shStride())) return 0;
    const auto degree = static_cast<uint32_t>(std::clamp(cloud_.shDegree, 0, 3));
    return (degree + 1) * (degree + 1) - 1;
}

uint32_t GaussianSplatNode::harmonicWords() const {
    const uint32_t k = harmonicCoefficients();
    return k == 0 ? 0 : 1 + (k * 3 + 3) / 4;
}

void GaussianSplatNode::writeHarmonics(uint32_t* out) const {
    const uint32_t values = harmonicCoefficients() * 3;
    const uint32_t words = harmonicWords();
    const size_t stride = static_cast<size_t>(cloud_.shStride());
    for (size_t i = 0; i < cloud_.count(); ++i, out += words) {
        const float* sh = &cloud_.sh[i * stride + 3];
        float most = 0.0f;
        for (uint32_t v = 0; v < values; ++v) most = std::max(most, std::fabs(sh[v]));
        std::memcpy(out, &most, sizeof(most));
        uint8_t bytes[48];
        std::memset(bytes, 128, sizeof(bytes));
        if (most > 0.0f) {
            for (uint32_t v = 0; v < values; ++v)
                bytes[v] = static_cast<uint8_t>(128 + std::lround(sh[v] / most * 127.0f));
        }
        std::memcpy(out + 1, bytes, (words - 1) * sizeof(uint32_t));
    }
}

} // namespace bro::scene
