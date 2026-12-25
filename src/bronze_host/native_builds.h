#pragma once

namespace bro::bronze_host {

/// The first thing every main() of a bro executable does: the native modules
/// of large scripts (docs/code-cache.md) are built by the executable run again
/// with one argument of bro's own, and in that process this call does the
/// build and does not return. Every other launch goes on at once.
void serveNativeBuilds(int argc, char** argv);

}  // namespace bro::bronze_host
