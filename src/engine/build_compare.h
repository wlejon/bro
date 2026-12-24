#pragma once

// Two builds of bro run on one script and told apart (bro-headless
// --against, docs/headless.md "What a change changed").

#include <string>
#include <vector>

namespace bro::engine {

/// Copy this build, its executable and the libraries beside it, to `dir`.
/// The process's exit code.
int keepBuild(const std::string& dir);

/// Run `args` (a bro-headless command line without its executable) in the
/// build at `other` (its executable, or the directory it is in) and in this
/// one, `rounds` times each in turn, and print what differs: the pictures
/// taken, and the lines printed. What differs between two runs of one build
/// is told apart from what the builds differ by. The comparison pictures and
/// both builds' output are left in `outDir` ("" for a new temporary one).
/// 0 when nothing differs, 3 when something does, 1 when it could not be run.
int compareBuilds(const std::string& other, const std::vector<std::string>& args, int rounds,
                  const std::string& outDir);

}  // namespace bro::engine
