#include "scene/quality_override.h"

namespace bro::scene {

namespace {
QualityOverride g_override;
}

const QualityOverride& qualityOverride() { return g_override; }

void setQualityOverride(const QualityOverride& q) { g_override = q; }

} // namespace bro::scene
