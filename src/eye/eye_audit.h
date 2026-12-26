#pragma once

#include "eye/eye_types.h"

#include <string>

namespace bro::engine { class Engine; }

namespace bro::eye {

/// Audits the live rendered page (DOM + actual rendered frame pixels) for
/// contrast failures, text clipping/truncation, overlapping elements,
/// offscreen bounds, undersized hit targets, and frame-level exposure/banding/tiling issues.
EyeAuditResult auditDocument(engine::Engine& engine, const EyeAuditOptions& opts = {});

/// The selector of the box that hides a 3D scene of the page (a loading screen,
/// a menu): opaque, and over four fifths of the scene or more. "" where all are
/// seen.
std::string sceneCover(engine::Engine& engine);

}  // namespace bro::eye
