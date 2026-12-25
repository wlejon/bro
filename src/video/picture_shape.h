#pragma once

#include "video/picture.h"

#include <cstdint>
#include <vector>

namespace bro::video {

/// Part of a picture, in its own format. The corner is at a whole sample of
/// every plane, and the part is inside the picture.
PictureRef croppedPicture(const Picture& picture, int x, int y, int width, int height);

/// `rgba` turned clockwise by `rotation` (0, 90, 180 or 270), then mirrored
/// left to right where `flip`. At 90 and 270 it comes out `height` x `width`.
std::vector<uint8_t> turnedRgba(const std::vector<uint8_t>& rgba, int width, int height, int rotation, bool flip);

/// The picture as it is to be looked at, as RGBA; itself when it is so already.
PictureRef turnedPicture(const PictureRef& picture, int rotation, bool flip);

/// The nearest quarter turn, as 0, 90, 180 or 270; half way goes up.
int quarterTurn(double degrees);

} // namespace bro::video
