#include "render/bidi_levels.h"

#include <algorithm>
#include <array>
#include <utility>

namespace bro::render::bidi {

Class classOf(uint32_t c) {
    static const std::array<Class, 0x590> low = [] {
        std::array<Class, 0x590> t{};
        size_t k = 0;
        for (uint32_t i = 0; i < t.size(); ++i) {
            while (k + 1 < std::size(kClassRuns) && kClassRuns[k + 1] >> 5 <= i) ++k;
            t[i] = Class(kClassRuns[k] & 31);
        }
        return t;
    }();
    if (c < low.size()) return low[c];
    const auto* after = std::upper_bound(std::begin(kClassRuns), std::end(kClassRuns), c << 5 | 31u);
    return Class(after[-1] & 31);
}

namespace {

constexpr int kDeepest = 125;     // BD2
constexpr size_t kPending = 63;   // BD16

constexpr uint32_t bit(Class c) { return 1u << unsigned(c); }
template <typename... C>
constexpr bool in(Class c, C... of) { return ((bit(of) | ...) & bit(c)) != 0; }

constexpr bool initiates(Class c) { return in(c, Class::LRI, Class::RLI, Class::FSI); }
// What X9 takes out of the text.
constexpr bool removed(Class c) { return in(c, Class::LRE, Class::RLE, Class::LRO, Class::RLO, Class::PDF, Class::BN); }
constexpr bool neutral(Class c) {
    return in(c, Class::B, Class::S, Class::WS, Class::ON, Class::LRI, Class::RLI, Class::FSI, Class::PDI);
}
constexpr Class towards(int level) { return level & 1 ? Class::R : Class::L; }

const Bracket* bracketOf(uint32_t c) {
    if (c > 0xFFFF) return nullptr;
    const auto* b = std::lower_bound(std::begin(kBrackets), std::end(kBrackets), c,
                                     [](const Bracket& a, uint32_t v) { return a.is < v; });
    return b != std::end(kBrackets) && b->is == c ? b : nullptr;
}
// The angle brackets that are another two's canonical equivalents.
uint32_t canonical(uint32_t c) { return c == 0x2329 ? 0x3008 : c == 0x232A ? 0x3009 : c; }

class Resolver {
public:
    Resolver(std::span<const Class> classes, std::span<const uint32_t> text, std::span<uint8_t> levels)
        : was_(classes), text_(text), levels_(levels), now_(classes.begin(), classes.end()) {}

    int run(int base) {
        findPartners();
        base_ = base == kAutoLevel ? directionOf(0, int(was_.size())) : base;
        explicitLevels();
        sequences();
        endOfLine();
        return base_;
    }

private:
    // BD9: each isolate initiator's PDI and the other way round, else -1.
    void findPartners() {
        partner_.assign(was_.size(), -1);
        std::vector<int> open;
        for (int i = 0; i < int(was_.size()); ++i) {
            if (initiates(was_[i])) open.push_back(i);
            else if (was_[i] == Class::PDI && !open.empty()) {
                partner_[i] = open.back(), partner_[open.back()] = i;
                open.pop_back();
            }
        }
    }

    // P2, P3: the first strong character's, what is isolated left aside.
    int directionOf(int from, int to) const {
        for (int i = from; i < to; ++i) {
            if (was_[i] == Class::L) return 0;
            if (in(was_[i], Class::R, Class::AL)) return 1;
            if (initiates(was_[i])) {
                if (partner_[i] < 0) break;
                i = partner_[i];
            }
        }
        return 0;
    }

    // X1 to X8.
    void explicitLevels() {
        struct Status {
            uint8_t level;
            Class override_;   // ON: none
            bool isolate;
        };
        std::vector<Status> stack{{uint8_t(base_), Class::ON, false}};
        int isolatesOver = 0, embedsOver = 0, isolates = 0;
        const auto next = [&](bool rtl) {
            const int l = stack.back().level;
            return rtl ? (l + 1) | 1 : (l + 2) & ~1;
        };
        for (int i = 0; i < int(was_.size()); ++i) {
            const Class c = was_[i];
            switch (c) {
            case Class::RLE: case Class::LRE: case Class::RLO: case Class::LRO: {
                levels_[i] = stack.back().level;
                const int l = next(in(c, Class::RLE, Class::RLO));
                if (l <= kDeepest && !isolatesOver && !embedsOver) {
                    stack.push_back({uint8_t(l), c == Class::RLO ? Class::R : c == Class::LRO ? Class::L : Class::ON, false});
                } else if (!isolatesOver) {
                    ++embedsOver;
                }
                break;
            }
            case Class::RLI: case Class::LRI: case Class::FSI: {
                put(i, stack.back().level, stack.back().override_);
                const bool rtl = c == Class::RLI ||
                                 (c == Class::FSI && directionOf(i + 1, partner_[i] < 0 ? int(was_.size()) : partner_[i]));
                const int l = next(rtl);
                if (l <= kDeepest && !isolatesOver && !embedsOver) {
                    ++isolates;
                    stack.push_back({uint8_t(l), Class::ON, true});
                } else {
                    ++isolatesOver;
                }
                break;
            }
            case Class::PDI:
                if (isolatesOver) {
                    --isolatesOver;
                } else if (isolates) {
                    embedsOver = 0;
                    while (!stack.back().isolate) stack.pop_back();
                    stack.pop_back();
                    --isolates;
                }
                put(i, stack.back().level, stack.back().override_);
                break;
            case Class::PDF:
                if (!isolatesOver) {
                    if (embedsOver) --embedsOver;
                    else if (!stack.back().isolate && stack.size() > 1) stack.pop_back();
                }
                levels_[i] = stack.back().level;
                break;
            case Class::B: levels_[i] = uint8_t(base_); break;
            case Class::BN: levels_[i] = stack.back().level; break;
            default: put(i, stack.back().level, stack.back().override_);
            }
        }
    }
    void put(int i, uint8_t level, Class override_) {
        levels_[i] = level;
        if (override_ != Class::ON) now_[i] = override_;
    }

    // X10: the isolating run sequences, each resolved.
    void sequences() {
        struct Run { int first, last; };   // indices into kept_
        kept_.clear();
        for (int i = 0; i < int(was_.size()); ++i) {
            if (!removed(was_[i])) kept_.push_back(i);
        }
        std::vector<Run> runs;
        std::vector<int> startsRun(was_.size(), -1);
        for (int k = 0; k < int(kept_.size()); ++k) {
            if (k && levels_[kept_[k]] == levels_[kept_[k - 1]]) {
                runs.back().last = k;
            } else {
                startsRun[kept_[k]] = int(runs.size());
                runs.push_back({k, k});
            }
        }
        const std::vector<uint8_t> embedded(levels_.begin(), levels_.end());   // before I1 and I2 raise any
        for (const Run& first : runs) {
            const int head = kept_[first.first];
            if (was_[head] == Class::PDI && partner_[head] >= 0) continue;   // goes on from another
            at_.clear();
            const Run* r = &first;
            const int level = embedded[size_t(head)];
            int after = base_;
            for (;;) {
                at_.insert(at_.end(), kept_.begin() + r->first, kept_.begin() + r->last + 1);
                const int tail = kept_[r->last];
                if (initiates(was_[tail])) {
                    if (partner_[tail] < 0) break;
                    r = &runs[size_t(startsRun[partner_[tail]])];
                    continue;
                }
                if (r->last + 1 < int(kept_.size())) after = embedded[size_t(kept_[r->last + 1])];
                break;
            }
            const int before = first.first ? embedded[size_t(kept_[first.first - 1])] : base_;
            level_ = level;
            sos_ = towards(std::max(level, before));
            eos_ = towards(std::max(level, after));
            weak();
            if (!text_.empty()) brackets();
            neutrals();
            for (const int i : at_) {   // I1, I2
                const Class c = now_[i];
                if (level & 1) levels_[i] = uint8_t(level + (c != Class::R));
                else levels_[i] = uint8_t(level + (c == Class::R ? 1 : c == Class::L ? 0 : 2));
            }
        }
    }

    Class& at(size_t k) { return now_[size_t(at_[k])]; }

    void weak() {
        const size_t n = at_.size();
        Class before = sos_, strong = sos_;
        for (size_t k = 0; k < n; ++k) {   // W1 to W3
            Class& c = at(k);
            const Class stood = c;
            if (c == Class::NSM) c = initiates(before) || before == Class::PDI ? Class::ON : before;
            // The next mark takes what this one came to by W1.
            before = stood == Class::NSM ? c : stood;
        }
        for (size_t k = 0; k < n; ++k) {
            Class& c = at(k);
            if (in(c, Class::L, Class::R, Class::AL)) strong = c;
            else if (c == Class::EN && strong == Class::AL) c = Class::AN;
        }
        for (size_t k = 0; k < n; ++k) if (at(k) == Class::AL) at(k) = Class::R;
        for (size_t k = 1; k + 1 < n; ++k) {   // W4
            Class& c = at(k);
            const Class l = at(k - 1), r = at(k + 1);
            if (l != r) continue;
            if (in(c, Class::ES, Class::CS) && l == Class::EN) c = Class::EN;
            else if (c == Class::CS && l == Class::AN) c = Class::AN;
        }
        for (size_t k = 0; k < n;) {   // W5
            if (at(k) != Class::ET) { ++k; continue; }
            size_t e = k;
            while (e < n && at(e) == Class::ET) ++e;
            if ((k && at(k - 1) == Class::EN) || (e < n && at(e) == Class::EN)) {
                for (size_t j = k; j < e; ++j) at(j) = Class::EN;
            }
            k = e;
        }
        strong = sos_;
        for (size_t k = 0; k < n; ++k) {   // W6, W7
            Class& c = at(k);
            if (in(c, Class::ES, Class::ET, Class::CS)) c = Class::ON;
            else if (in(c, Class::L, Class::R)) strong = c;
            else if (c == Class::EN && strong == Class::L) c = Class::L;
        }
    }

    // N0.
    void brackets() {
        struct Open { uint32_t closes; size_t k; };
        std::array<Open, kPending> open;
        size_t depth = 0;
        std::vector<std::pair<size_t, size_t>> pairs;
        for (size_t k = 0; k < at_.size(); ++k) {
            if (at(k) != Class::ON) continue;
            const Bracket* b = bracketOf(text_[size_t(at_[k])]);
            if (!b) continue;
            if (b->opens) {
                if (depth == kPending) break;
                open[depth++] = {canonical(b->other), k};
                continue;
            }
            for (size_t d = depth; d-- > 0;) {
                if (open[d].closes != canonical(b->is)) continue;
                pairs.emplace_back(open[d].k, k);
                depth = d;
                break;
            }
        }
        std::sort(pairs.begin(), pairs.end());

        const Class e = towards(level_), o = e == Class::L ? Class::R : Class::L;
        const auto strong = [](Class c) {
            return c == Class::L ? c : in(c, Class::R, Class::EN, Class::AN) ? Class::R : Class::ON;
        };
        Class before = sos_;   // the last strong one before the pair looked at
        size_t seen = 0;
        for (const auto& [from, to] : pairs) {
            for (; seen < from; ++seen) if (const Class c = strong(at(seen)); c != Class::ON) before = c;
            bool along = false, against = false;
            for (size_t k = from + 1; k < to && !along; ++k) {
                const Class c = strong(at(k));
                along = c == e, against = against || c == o;
            }
            if (!along && !against) continue;
            const Class c = along ? e : before == o ? o : e;
            for (size_t k : {from, to}) {
                at(k) = c;
                while (++k < at_.size() && was_[size_t(at_[k])] == Class::NSM) at(k) = c;
            }
        }
    }

    // N1, N2.
    void neutrals() {
        const auto side = [](Class c) { return c == Class::L ? c : Class::R; };
        const size_t n = at_.size();
        for (size_t k = 0; k < n;) {
            if (!neutral(at(k))) { ++k; continue; }
            size_t e = k;
            while (e < n && neutral(at(e))) ++e;
            const Class l = k ? side(at(k - 1)) : sos_, r = e < n ? side(at(e)) : eos_;
            for (size_t j = k; j < e; ++j) at(j) = l == r ? l : towards(level_);
            k = e;
        }
    }

    // L1, and what X9 removed.
    void endOfLine() {
        bool trailing = true;
        for (size_t i = was_.size(); i-- > 0;) {
            const Class c = was_[i];
            if (in(c, Class::B, Class::S)) trailing = true;
            else if (!removed(c) && c != Class::WS && !initiates(c) && c != Class::PDI) trailing = false;
            if (trailing) levels_[i] = uint8_t(base_);
        }
        for (size_t i = 0; i < was_.size(); ++i) {
            if (removed(was_[i])) levels_[i] = i ? levels_[i - 1] : uint8_t(base_);
        }
    }

    std::span<const Class> was_;
    std::span<const uint32_t> text_;
    std::span<uint8_t> levels_;
    std::vector<Class> now_;
    std::vector<int> partner_, kept_, at_;
    int base_ = 0, level_ = 0;
    Class sos_ = Class::L, eos_ = Class::L;
};

int resolve(std::span<const Class> classes, std::span<const uint32_t> text, int base, std::vector<uint8_t>& levels) {
    levels.assign(classes.size(), uint8_t(std::max(base, 0)));
    int first = std::max(base, 0);
    for (size_t from = 0; from < classes.size();) {
        size_t to = from;
        while (to < classes.size() && classes[to++] != Class::B) {}
        const int l = Resolver(classes.subspan(from, to - from), text.empty() ? text : text.subspan(from, to - from),
                               std::span(levels).subspan(from, to - from)).run(base);
        if (from == 0) first = l;
        from = to;
    }
    return first;
}

} // namespace

int resolveLevels(std::span<const uint32_t> text, int base, std::vector<uint8_t>& levels) {
    std::vector<Class> classes(text.size());
    std::transform(text.begin(), text.end(), classes.begin(), classOf);
    return resolve(classes, text, base, levels);
}

int resolveLevels(std::span<const Class> classes, int base, std::vector<uint8_t>& levels) {
    return resolve(classes, {}, base, levels);
}

} // namespace bro::render::bidi
