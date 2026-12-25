#pragma once

// Letters as the machine's fonts draw them, and a stretch of a line read by
// them: which letters, set one behind the other, look most like the ink. Where
// one ends and the next begins comes out of that, so that letters that touch or
// are broken are read as those that stand apart are.
//
// Everything is compared at one size: the low letters kHigh pixels high.

#include "gfx/font.h"
#include "ocr/language.h"

#include <memory>
#include <string>
#include <vector>

namespace bro::ocr {

constexpr int kHigh = 14;
constexpr int kAbove = 30, kBelow = 12, kRows = kAbove + kBelow;   // of the baseline

struct Shape {
    char32_t c = 0;
    int cols = 0;            // from where it begins to where the next does
    float advance = 0;
    float energy = 0;        // the sum of its squares
    std::vector<float> ink;  // column by column, each from the top
    std::vector<float> sums; // of each column
    void settle();           // works out the last two of these from the ink
};

struct Bank {
    gfx::FaceRef face;
    float blur = 0;
    float em = 0;            // the font's size at which its low letters are kHigh
    float space = 0;
    float lean = 0;          // how far its letters lean, taken out of them and of the ink
    float gain = 1;          // what the ink of thin letters is multiplied by
    std::vector<Shape> shapes;
};
using BankRef = std::shared_ptr<const Bank>;

/// The face's letters, softened by `blur`. Null for one without them. Kept for the next time.
BankRef bankOf(const gfx::FaceRef& face, float blur, const std::u32string& characters);

/// A stretch of a line at that size.
struct Strip {
    int cols = 0;
    std::vector<float> ink;  // as in a Shape
    std::vector<float> sums;
    std::vector<float> power;   // of the columns before each: the sum of squares
    int first = 0, last = 0;    // the columns with ink in them; last is behind them
    void settle();
};

struct Letter {
    int shape = -1;          // in the bank; -1 for a space
    char32_t c = ' ';
    int at = 0, cols = 0;
    float off = 0;           // how much of the ink it does not explain, and the other way round
};
struct Reading {
    std::vector<Letter> letters;
    float score = 1e9f;      // what is left unexplained, and how unlikely it is to be written
    float off = 0;           // the former alone
    float share = 1;         // of the ink's power: about 0.1 for a font that fits
};
/// `weight`: of the language against the look.
Reading readStrip(const Strip& strip, const Bank& bank, const Language& language, float weight);

/// Words the dictionary does not know become ones it does, where these look all
/// but the same on the page.
void chooseWords(const Strip& strip, const Bank& bank, const Language& language, Reading& reading);

/// Of each letter read: by how much it beats the next best in its place, as
/// scores go. A space has 100.
std::vector<float> marginsOf(const Strip& strip, const Bank& bank, const Language& language, float weight, const Reading& reading);

} // namespace bro::ocr
