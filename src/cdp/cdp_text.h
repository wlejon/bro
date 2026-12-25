#pragma once

// Paths, URLs and the text of files, as the endpoint's domains share them.

#include <string>

namespace bro::cdp {

struct Call;

/// `path` with forward slashes only.
std::string slashes(std::string path);
/// Whether `path` is inside the directory `root` (both with forward slashes).
bool startsWithPath(const std::string& path, const std::string& root);
/// `path` as it stands in a URL.
std::string encoded(const std::string& path);
/// A file's bytes; empty when it cannot be read.
std::string readText(const std::string& path);

/// The lines of `text` that have the call's `query`, or match it (`isRegex`),
/// as CDP's list of SearchMatch; false when it is no regular expression.
bool searchLines(const std::string& text, const Call& c, std::string& list);

}  // namespace bro::cdp
