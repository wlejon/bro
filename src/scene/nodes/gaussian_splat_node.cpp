#include "scene/nodes/gaussian_splat_node.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bro::scene {

namespace {
constexpr float kShC0 = 0.28209479177387814f;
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

void GaussianSplatNode::writeRows(float* out) const {
    const size_t n = cloud_.count();
    const size_t stride = static_cast<size_t>(cloud_.shStride());
    const bool scaled = cloud_.scales.size() >= n * 3;
    const bool turned = cloud_.rotations.size() >= n * 4;
    const bool faded = cloud_.opacities.size() >= n;
    const bool coloured = cloud_.sh.size() >= n * stride;
    for (size_t i = 0; i < n; ++i, out += kRowFloats) {
        std::memcpy(out, &cloud_.positions[i * 3], 3 * sizeof(float));
        out[3] = faded ? cloud_.opacities[i] : 1.0f;
        for (int c = 0; c < 3; ++c) out[4 + c] = scaled ? cloud_.scales[i * 3 + c] : 0.0f;
        out[7] = 0.0f;
        for (int c = 0; c < 4; ++c) out[8 + c] = turned ? cloud_.rotations[i * 4 + c] : (c == 3 ? 1.0f : 0.0f);
        for (int c = 0; c < 3; ++c) out[12 + c] = 0.5f + (coloured ? kShC0 * cloud_.sh[i * stride + c] : 0.0f);
        out[15] = 0.0f;
    }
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
