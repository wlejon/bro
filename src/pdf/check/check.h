#pragma once

// Whether a PDF is what PDF/A-2 (ISO 19005-2) and PDF/UA-1 (ISO 14289-1) ask of
// one: the rules of both that a program can decide, each named by its clause.

#include "pdf/check/rules.h"
#include "pdf/read/document.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bro::pdf::check {

/// A rule broken, once for all the places it is broken in.
struct Finding {
    const Rule* rule = nullptr;
    std::string detail;   // of the first place, as are the two below
    int page = -1;        // from 0; -1 where it is on none
    int object = 0;       // 0 where it is not known
    int count = 1;
};

struct Report {
    uint8_t claimed = 0;       // the standards the file says it follows
    uint8_t asked = 0;         // those it was held to
    bool complete = true;      // false when the file was too much work to read to its end
    std::vector<Finding> findings;   // as the rules are listed
};

/// Holds the document to `standards`, or where that is 0 to those it claims (to
/// PDF/A-2b where it claims none). Level U of PDF/A-2 has all of B, and A all of U.
Report check(read::Document& doc, uint8_t standards);

} // namespace bro::pdf::check
