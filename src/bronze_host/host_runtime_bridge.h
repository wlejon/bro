#pragma once

namespace bro::bronze_host {

// Registers the Bronze-backed HostRuntimeBridge with bro::engine.
// Safe to call multiple times (idempotent). Also auto-registered at static init
// when bronze_host is linked in.
void registerHostRuntimeBridge();

} // namespace bro::bronze_host
