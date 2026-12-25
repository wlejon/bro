#include "scene/quality_override.h"

namespace bro::scene {

namespace {
QualityOverride g_override;
uint64_t g_generation = 0;
}

const QualityOverride& qualityOverride() { return g_override; }
uint64_t qualityOverrideGeneration() { return g_generation; }

void setQualityOverride(const QualityOverride& q) {
    g_override = q;
    ++g_generation;
}

} // namespace bro::scene
