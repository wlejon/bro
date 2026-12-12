#pragma once
// Unified zero-copy reverse-mode differentiable tape (`bro.tensor.createTape()`)
// bridging brotensor neural ops and brokernel `.bk` physical simulation VJPs.

namespace bro::bronze_host {

void installDiffTape();

} // namespace bro::bronze_host
