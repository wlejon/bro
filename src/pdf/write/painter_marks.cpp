// Marked content: which operators draw what, for a tagged PDF.

#include "pdf/write/painter.h"

#include <algorithm>
#include <string>
#include <string_view>

namespace bro::pdf::write {

namespace {
constexpr std::string_view kEnd = "EMC\n";
}

void Painter::setSubject(int subject) {
    subject_ = subject;
    // In a picture there are no marks: the whole of it is of what it shows.
    if (raster_ && tags_ && tags_->isWhole(subject) &&
        std::find(raster_->subjects.begin(), raster_->subjects.end(), subject) == raster_->subjects.end())
        raster_->subjects.push_back(subject);
}

void Painter::beginMark(int subject) {
    if (marking_++ > 0 || !tags_ || masked_ > 0) return;
    Stream& s = stream();
    if (s.markEnd > 0 && s.markEnd == s.out.size() && s.marked == subject) {
        s.out.resize(s.out.size() - kEnd.size());   // goes on
        return;
    }
    s.markAt = s.out.size();
    s.marked = subject;
    if (subject == 0) {
        s.out += "/Artifact BMC\n";
    } else {
        const int id = nextMark_++;
        s.marks.push_back({id, subject});
        s.out += (tags_->isWhole(subject) ? "/Figure << /MCID " : "/Span << /MCID ") + std::to_string(id) + " >> BDC\n";
    }
    s.markFrom = s.out.size();
}

void Painter::endMark() {
    if (--marking_ > 0 || !tags_ || masked_ > 0) return;
    Stream& s = stream();
    if (s.out.size() == s.markFrom) {   // nothing was drawn
        s.out.resize(s.markAt);
        s.markEnd = 0;
        if (s.marked != 0) {
            s.marks.pop_back();
            --nextMark_;
        }
        return;
    }
    s.out += kEnd;
    s.markEnd = s.out.size();
}

void Painter::markRaster(Raster& r) {
    if (!tags_ || masked_ > 0 || marking_ > 0) return;
    // The first has the picture; the others are where it is.
    Stream& s = stream();
    for (size_t k = 1; k < r.subjects.size(); ++k) {
        const int id = nextMark_++;
        s.marks.push_back({id, r.subjects[k]});
        s.out += "/Figure << /MCID " + std::to_string(id) + " >> BDC\n" + std::string(kEnd);
    }
}

} // namespace bro::pdf::write
