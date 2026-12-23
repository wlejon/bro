#pragma once

// How the formal tests tell of a failed check: in words, and as the line of
// JSON scripts/verify-formal.sh --json gathers.

#include <brass/verify/counterexample_line.hpp>

#include <iostream>
#include <string>
#include <string_view>

/// `suite`: whose check it is; `what`: what was expected, or what came instead.
inline void tellFormalFailure(std::string_view suite, std::string_view what, std::string_view file = {}, int line = 0) {
    std::string words = "  FAIL [" + std::string(suite) + "]: " + std::string(what);
    if (line > 0) words += " (" + std::string(file.substr(file.find_last_of("/\\") + 1)) + ":" + std::to_string(line) + ")";
    std::cerr << words + "\n" << std::flush;
    brass::verify::print_counterexample_line({"check-failure", what, suite, file, line});
}
