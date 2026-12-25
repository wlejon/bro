#pragma once

// JPEG 2000 (ITU-T T.800), as a file (JP2, JPX) or a bare codestream: all of
// Part 1, down to eight bits a sample.

#include "pdf/read/filters.h"

#include <string>

namespace bro::pdf::read {

struct Jpx {
    int w = 0, h = 0;
    int components = 0;   // of its colours
    Bytes data;           // those, a byte each
    Bytes alpha;          // a byte to a pixel; empty when all of it is opaque
};

/// `indices`: the samples are numbers of colours, and stay as they are. False
/// with `why` when there is nothing to show; what is cut short is shown as far
/// as it goes.
bool jpxDecode(const uint8_t* data, size_t size, bool indices, Budget& budget, Jpx& out, std::string& why);

// ---- Its parts --------------------------------------------------------------

namespace jpx {

struct Failed {
    const char* why;
};

/// How a code block was written.
enum BlockStyle { Bypass = 1, Reset = 2, Terminate = 4, Causal = 8, Marked = 32 };

struct Segment {          // passes that one run of the coder made
    int passes = 0, most = 0;
    Bytes data;
};

/// The bit planes of a code block (Annex D). `out` gets w * h values, twice what
/// they are, and one half more for the bits that were not sent. `orient` is of
/// its subband: 0 LL, 1 HL, 2 LH, 3 HH.
void decodeBlock(const std::vector<Segment>& segments, int w, int h, int planes, int orient, int style, std::vector<int32_t>& out);

/// One level of the wavelet undone (Annex F), in place: a w x h part of `a` whose
/// low halves lie left and above. `x0` and `y0` are where it begins.
void synthesize(float* a, size_t stride, int w, int h, int x0, int y0);
void synthesize(int32_t* a, size_t stride, int w, int h, int x0, int y0);

} // namespace jpx

} // namespace bro::pdf::read
