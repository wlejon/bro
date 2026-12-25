#pragma once

// A scanned page made better to read: turned straight, and rid of its specks.
// Pictures are RGBA, rows packed, on white paper.

#include <cstdint>
#include <vector>

namespace bro::pdf::read {

/// How far its lines of text are turned, in degrees clockwise, from -7 to 7; 0
/// where it has none to tell by.
float skewOf(const std::vector<uint8_t>& rgba, int w, int h);

/// Turned about its middle by `degrees` clockwise, with paper where nothing was.
void turn(std::vector<uint8_t>& rgba, int w, int h, float degrees);

/// Dark spots smaller than a full stop that stand by themselves become paper;
/// `scale` is the pixels to a point. Gives how many.
int despeckle(std::vector<uint8_t>& rgba, int w, int h, float scale);

} // namespace bro::pdf::read
