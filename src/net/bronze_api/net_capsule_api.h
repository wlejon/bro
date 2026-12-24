#pragma once

#include "embed/embed.h"

namespace bro::bronze_host {

// Verified P2P code capsule JS bindings (`bro.net.createVerifiedCapsule`,
// `bro.net.verifyCapsule`, `bro.net.loadVerifiedCapsule`).
bronze::Value createVerifiedCapsuleValue(std::span<const bronze::Value> args);
bronze::Value verifyCapsuleValue(std::span<const bronze::Value> args);
bronze::Value loadVerifiedCapsuleValue(std::span<const bronze::Value> args);

// Puts them and `verifyDeterministic` on `bro.net`.
void installNetCapsules();

}  // namespace bro::bronze_host
