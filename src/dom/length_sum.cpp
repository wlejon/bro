#include "dom/length_sum.h"

#include <css/math_functions.h>

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace bro::dom {

namespace {

// A part of a calc(): a plain number, or a length with a percentage.
struct Term {
    double number = 0;
    LengthSum length;
    bool isLength = false;
};

double pxPer(std::string_view unit) {
    if (unit == "px") return 1;
    if (unit == "in") return 96;
    if (unit == "cm") return 96 / 2.54;
    if (unit == "mm") return 96 / 25.4;
    if (unit == "q" || unit == "Q") return 96 / 101.6;
    if (unit == "pt") return 96.0 / 72;
    if (unit == "pc") return 16;
    return 0;
}

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    std::optional<Term> whole() {
        std::optional<Term> t = product();
        skipSpace();
        return t && at_ == text_.size() ? t : std::nullopt;
    }

private:
    void skipSpace() {
        while (at_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[at_]))) ++at_;
    }

    bool take(char c) {
        skipSpace();
        if (at_ >= text_.size() || text_[at_] != c) return false;
        ++at_;
        return true;
    }

    static void scale(Term& t, double k) {
        t.number *= k;
        t.length.px *= k;
        t.length.percent *= k;
    }

    std::optional<Term> sum() {
        std::optional<Term> a = product();
        while (a) {
            const bool plus = take('+');
            if (!plus && !take('-')) return a;
            const std::optional<Term> b = product();
            if (!b || a->isLength != b->isLength) return std::nullopt;
            const double sign = plus ? 1 : -1;
            a->number += sign * b->number;
            a->length.px += sign * b->length.px;
            a->length.percent += sign * b->length.percent;
            a->length.hasPercent = a->length.hasPercent || b->length.hasPercent;
        }
        return a;
    }

    std::optional<Term> product() {
        std::optional<Term> a = one();
        while (a) {
            const bool times = take('*');
            if (!times && !take('/')) return a;
            std::optional<Term> b = one();
            if (!b) return std::nullopt;
            if (times) {
                if (a->isLength && b->isLength) return std::nullopt;
                if (b->isLength) std::swap(a, b);
                scale(*a, b->number);
            } else {
                if (b->isLength || b->number == 0) return std::nullopt;
                scale(*a, 1 / b->number);
            }
        }
        return a;
    }

    std::optional<Term> one() {
        skipSpace();
        if (++depth_ > 64) return std::nullopt;
        if (text_.substr(at_).starts_with("calc(")) at_ += 4;
        if (take('(')) {
            std::optional<Term> t = sum();
            return t && take(')') ? t : std::nullopt;
        }
        // (strtod would also read `inf` and hexadecimal.)
        size_t end = at_;
        if (end < text_.size() && (text_[end] == '+' || text_[end] == '-')) ++end;
        const size_t digits = end;
        while (end < text_.size() && (std::isdigit(static_cast<unsigned char>(text_[end])) || text_[end] == '.')) ++end;
        if (end == digits) return std::nullopt;
        if (end + 1 < text_.size() && (text_[end] == 'e' || text_[end] == 'E')) {
            size_t e = end + 1;
            if (text_[e] == '+' || text_[e] == '-') ++e;
            if (e < text_.size() && std::isdigit(static_cast<unsigned char>(text_[e]))) {
                while (e < text_.size() && std::isdigit(static_cast<unsigned char>(text_[e]))) ++e;
                end = e;
            }
        }
        const double v = std::strtod(std::string(text_.substr(at_, end - at_)).c_str(), nullptr);
        at_ = end;
        Term t;
        if (at_ < text_.size() && text_[at_] == '%') {
            ++at_;
            t.isLength = true;
            t.length.percent = v;
            t.length.hasPercent = true;
            return t;
        }
        while (end < text_.size() && std::isalpha(static_cast<unsigned char>(text_[end]))) ++end;
        const std::string_view unit = text_.substr(at_, end - at_);
        at_ = end;
        if (unit.empty()) {
            t.number = v;
            return t;
        }
        const double px = pxPer(unit);
        if (px == 0) return std::nullopt;
        t.isLength = true;
        t.length.px = v * px;
        return t;
    }

    std::string_view text_;
    size_t at_ = 0;
    int depth_ = 0;  // functions and numbers read, against a value made to be deep
};

}  // namespace

std::string LengthSum::text() const {
    using htmlayout::css::cssNumber;
    const std::string length = cssNumber(px);
    if (!hasPercent) return length + "px";
    const std::string share = cssNumber(percent) + "%";
    if (length == "0" || length == "-0") return share;
    return "calc(" + share + (px < 0 ? " - " + cssNumber(-px) : " + " + length) + "px)";
}

std::optional<LengthSum> parseLengthSum(std::string_view text) {
    const std::optional<Term> t = Parser(text).whole();
    if (!t) return std::nullopt;
    if (t->isLength) return t->length;
    // Zero is the one number that is a length.
    return t->number == 0 ? std::optional<LengthSum>(LengthSum{}) : std::nullopt;
}

LengthSum mixLengthSums(const LengthSum& a, const LengthSum& b, double t) {
    LengthSum out;
    out.px = a.px + (b.px - a.px) * t;
    out.percent = a.percent + (b.percent - a.percent) * t;
    out.hasPercent = a.hasPercent || b.hasPercent;
    return out;
}

void canonicalLengthSums(std::string& value) {
    for (size_t at = value.find("calc("); at != std::string::npos; at = value.find("calc(", at)) {
        int depth = 0;
        size_t end = at + 4;
        for (; end < value.size(); ++end) {
            if (value[end] == '(') ++depth;
            else if (value[end] == ')' && --depth == 0) break;
        }
        if (end >= value.size()) return;
        std::string now;
        // (`-webkit-calc(` and the like are other names.)
        const bool named = at == 0 || (!std::isalnum(static_cast<unsigned char>(value[at - 1])) && value[at - 1] != '-');
        if (named)
            if (const auto t = Parser(std::string_view(value).substr(at, end + 1 - at)).whole(); t && t->isLength)
                now = t->length.text();
        if (now.empty()) {
            at = end;
            continue;
        }
        value.replace(at, end + 1 - at, now);
        at += now.size();
    }
}

}  // namespace bro::dom
