#pragma once
// A length and a percentage together: what calc() comes to when its
// percentages have no basis yet.

#include <optional>
#include <string>
#include <string_view>

namespace bro::dom {

struct LengthSum {
    double px = 0;
    double percent = 0;
    bool hasPercent = false;  // `0%` is still a percentage

    /// `12px`, `50%`, `calc(50% + 12px)`: one number where one will do, the
    /// percentage first where it takes both.
    std::string text() const;
};

/// `12px`, `1in`, `50%`, `0`, or a calc() over those with + - * / and
/// parentheses. Nothing for a unit that needs the element or the page (em, vw),
/// or for any other function.
std::optional<LengthSum> parseLengthSum(std::string_view text);

/// a + (b - a) * t.
LengthSum mixLengthSums(const LengthSum& a, const LengthSum& b, double t);

/// Every calc() in `value` that parseLengthSum() reads, as text() writes it.
void canonicalLengthSums(std::string& value);

}  // namespace bro::dom
