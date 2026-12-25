// SVG animation's timing: reading begin and end lists, and turning them into
// the intervals an animation is active for (SMIL 3.0 5.4.5, "Computing the
// active duration" and "Evaluation of begin and end time lists").

#include "dom/svg_animation_impl.h"

#include "dom/document.h"
#include "dom/element.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace bro::dom {

namespace {

constexpr double kInf = std::numeric_limits<double>::infinity();

// A signed clock value: "2s", "+ 1.5s", "-250ms".
bool signedClock(std::string_view s, double& ms) {
    s = smilTrim(s);
    double sign = 1;
    if (!s.empty() && (s[0] == '+' || s[0] == '-')) {
        if (s[0] == '-') sign = -1;
        s = smilTrim(s.substr(1));
    }
    if (s.empty() || (!std::isdigit(static_cast<unsigned char>(s[0])) && s[0] != '.')) return false;
    if (!parseSmilClock(s, ms)) return false;
    ms *= sign;
    return true;
}

std::string unescaped(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) ++i;
        out += s[i];
    }
    return out;
}

// name(argument): the argument, or npos-like empty when it is not one.
bool call(std::string_view s, std::string_view name, std::string& argument) {
    if (s.size() < name.size() + 2 || s.substr(0, name.size()) != name || s[name.size()] != '(' || s.back() != ')')
        return false;
    argument = std::string(smilTrim(s.substr(name.size() + 1, s.size() - name.size() - 2)));
    return true;
}

bool parseCondition(std::string_view text, SmilCondition& c) {
    std::string_view s = smilTrim(text);
    if (s.empty()) return false;
    if (s == "indefinite") return true;
    if (signedClock(s, c.offset)) {
        c.kind = SmilCondition::Kind::Offset;
        return true;
    }
    // An offset after the name: the last sign with a clock value behind it
    // (an id may have a '-' of its own).
    for (size_t i = s.size(); i-- > 1;) {
        if ((s[i] != '+' && s[i] != '-') || s[i - 1] == '\\') continue;
        if (double ms = 0; signedClock(s.substr(i), ms)) {
            c.offset = ms;
            s = smilTrim(s.substr(0, i));
            break;
        }
    }
    std::string argument;
    if (call(s, "accessKey", argument)) {
        c.kind = SmilCondition::Kind::Key;
        c.event = argument;
        return !argument.empty();
    }
    std::string start(s.substr(0, 10));
    for (char& ch : start) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (start == "wallclock(" || start == "accesskey(") return false;   // (nor an event of that name)
    size_t dot = std::string_view::npos;
    for (size_t i = s.size(); i-- > 0;)
        if (s[i] == '.' && (i == 0 || s[i - 1] != '\\')) { dot = i; break; }
    std::string_view name = s;
    if (dot != std::string_view::npos) {
        c.id = unescaped(s.substr(0, dot));
        name = s.substr(dot + 1);
    }
    if (!c.id.empty() && (name == "begin" || name == "end")) {
        c.kind = name == "begin" ? SmilCondition::Kind::SyncBegin : SmilCondition::Kind::SyncEnd;
        return true;
    }
    if (call(name, "repeat", argument)) {
        c.kind = SmilCondition::Kind::Repeat;
        c.count = std::atoi(argument.c_str());
        return c.count > 0;
    }
    c.kind = SmilCondition::Kind::Event;
    c.event = unescaped(name);
    if (c.event == "activate" || c.event == "DOMActivate") c.event = "click";
    return !c.event.empty();
}

} // namespace

std::vector<SmilCondition> parseSmilConditions(std::string_view list, bool emptyIsZero) {
    std::vector<SmilCondition> out;
    for (const std::string& part : smilSplit(list, ';')) {
        SmilCondition c;
        if (parseCondition(part, c)) out.push_back(std::move(c));
    }
    if (out.empty() && emptyIsZero && smilTrim(list).empty()) {
        SmilCondition zero;
        zero.kind = SmilCondition::Kind::Offset;
        out.push_back(zero);
    }
    return out;
}

double SmilTiming::repeating() const {
    if (repeatCount < 0 && repeatDur < 0) return dur;
    const double byCount = repeatCount < 0 ? kInf : std::isinf(repeatCount) || std::isinf(dur) ? kInf : repeatCount * dur;
    const double byDur = repeatDur < 0 ? kInf : repeatDur;
    return std::min(byCount, byDur);
}

double SmilTiming::activeEnd(double begin, double end) const {
    double active = std::min(repeating(), end - begin);
    if (min <= max) active = std::min(max, std::max(min, active));
    return begin + active;
}

void SmilTiming::place(double activeTime, bool atEnd, double& iteration, double& progress) const {
    iteration = 0;
    progress = 0;
    if (!(dur > 0) || std::isinf(dur)) return;
    const double lasts = repeating();
    if (activeTime >= lasts) { activeTime = lasts; atEnd = true; }
    const double at = activeTime / dur;
    iteration = std::floor(at + 1e-9);
    progress = std::clamp(at - iteration, 0.0, 1.0);
    if (atEnd && progress < 1e-9 && iteration > 0) {
        iteration -= 1;
        progress = 1;
    }
}

// ---------------------------------------------------------------------------
// Intervals
// ---------------------------------------------------------------------------

void SvgAnimations::instances(const Animation& a, bool begin, std::vector<double>& out) const {
    out = begin ? a.beginTimes : a.endTimes;
    for (const SmilCondition& c : begin ? a.timing.begin : a.timing.end) {
        using K = SmilCondition::Kind;
        if (c.kind == K::Offset) { out.push_back(c.offset); continue; }
        if (c.kind != K::SyncBegin && c.kind != K::SyncEnd && c.kind != K::Repeat) continue;
        const Element* base = elementById(c.id);
        const Animation* b = base ? find(base) : nullptr;
        if (!b) continue;
        const auto add = [&](const SmilInterval& iv) {
            double at = c.kind == K::SyncBegin ? iv.begin : iv.end;
            if (c.kind == K::Repeat) {
                at = iv.begin + c.count * b->timing.dur;
                if (!(at < iv.end)) return;
            }
            if (std::isfinite(at)) out.push_back(at + c.offset);
        };
        for (const SmilInterval& iv : b->past) add(iv);
        if (b->hasCurrent) add(b->current);
    }
    std::sort(out.begin(), out.end());
}

// The first interval after the last one, with what is known now.
bool SvgAnimations::nextInterval(Animation& a, SmilInterval& out) const {
    const bool first = a.past.empty();
    if (!first && a.timing.restart == SmilTiming::Restart::Never) return false;
    std::vector<double> begins, ends;
    instances(a, true, begins);
    if (begins.empty()) return false;
    const bool ended = a.timing.hasEnd || !a.endTimes.empty();   // (endElement() works without the attribute)
    if (ended) instances(a, false, ends);
    // An end still to come from an event, a call or another animation leaves
    // the interval open.
    const bool openEnd = std::any_of(a.timing.end.begin(), a.timing.end.end(), [](const SmilCondition& c) {
        return c.kind != SmilCondition::Kind::Offset;
    });
    double after = first ? -kInf : a.past.back().end;
    const bool lastWasEmpty = !first && a.past.back().end <= a.past.back().begin;
    for (size_t i = 0; i < begins.size(); ++i) {
        const double begin = begins[i];
        if (begin < after || (lastWasEmpty && begin <= a.past.back().begin)) continue;
        double end = kInf;
        if (ended) {
            const auto e = std::upper_bound(ends.begin(), ends.end(), begin);
            if (e != ends.end()) end = *e;
            else if (a.timing.hasEnd && !ends.empty() && !openEnd) return false;
        }
        end = a.timing.activeEnd(begin, end);
        // Over before the document began.
        if (first && end <= 0 && end > begin) { after = end; continue; }
        out = {begin, end};
        return true;
    }
    return false;
}

// Bring `a` to the container's time `t`, one interval at most: what follows
// one that ended may depend on others, so the caller goes round until nothing
// moves. True when an interval of it began, ended or changed.
bool SvgAnimations::advance(Animation& a, double t) {
    bool moved = false;
    if (!a.hasCurrent || !a.begun) {
        SmilInterval iv;
        const bool found = nextInterval(a, iv);
        if (found != a.hasCurrent || (found && (iv.begin != a.current.begin || iv.end != a.current.end))) moved = true;
        a.hasCurrent = found;
        a.current = iv;
        if (!found || t < iv.begin) return moved;
        a.begun = true;
        a.lastIteration = 0;
        fire(a, "beginEvent");
        moved = true;
    } else if (a.timing.hasEnd || !a.endTimes.empty()) {
        // An end instance that came since it began.
        std::vector<double> ends;
        instances(a, false, ends);
        const auto e = std::upper_bound(ends.begin(), ends.end(), a.current.begin);
        const double end = a.timing.activeEnd(a.current.begin, e != ends.end() ? *e : kInf);
        if (end != a.current.end) {
            a.current.end = end;
            moved = true;
        }
    }
    if (a.timing.restart == SmilTiming::Restart::Always) {
        std::vector<double> begins;
        instances(a, true, begins);
        const auto b = std::upper_bound(begins.begin(), begins.end(), a.current.begin);
        if (b != begins.end() && *b <= t && *b < a.current.end) a.current.end = *b;
    }
    // The iterations begun since.
    if (std::isfinite(a.timing.dur) && a.timing.dur > 0) {
        const double until = std::min(t, a.current.end) - a.current.begin;
        double iteration = 0, progress = 0;
        a.timing.place(until, t >= a.current.end, iteration, progress);
        const int last = static_cast<int>(std::min(iteration, 1.0e9));
        // (A long absence owes the last of them, not a thousand.)
        if (last > a.lastIteration + 64) a.lastIteration = last - 64;
        while (a.lastIteration < last) fire(a, "repeatEvent", ++a.lastIteration);
    }
    if (t < a.current.end) return moved;
    a.past.push_back(a.current);
    if (a.past.size() > 64) a.past.erase(a.past.begin());
    a.hasCurrent = a.begun = false;
    fire(a, "endEvent");
    // Instances behind the interval have no more to say.
    const double done = a.past.back().begin;
    std::erase_if(a.beginTimes, [done](double v) { return v < done; });
    std::erase_if(a.endTimes, [done](double v) { return v < done; });
    return true;
}

void SvgAnimations::fire(Animation& a, const char* type, int repeat) {
    if (a.quiet) return;
    if (fired_.size() < 4096) fired_.push_back({a.element, a.nodeId, type, repeat});
}

// Time was set back to `t`: what the animation did after it has not happened.
void SvgAnimations::rewind(Animation& a, double t) {
    a.past.clear();
    a.hasCurrent = a.begun = false;
    a.lastIteration = 0;
    std::erase_if(a.beginTimes, [t](double v) { return v > t; });
    std::erase_if(a.endTimes, [t](double v) { return v > t; });
}

} // namespace bro::dom
