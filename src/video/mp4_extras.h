#pragma once

#include "video/media_source.h"
#include "video/mp4_boxes.h"

namespace bro::video {

/// What a box of a picture's sample entry says of its HDR grade, if it is one
/// that does: mdcv and clli, or SmDm and CoLL as VP9 has them.
void readMp4Grade(uint32_t type, Mp4Boxes box, HdrGrade& into);

/// The tags (ilst) and chapters (chpl) in a movie's user data.
void readMp4Remarks(Mp4Boxes udta, MediaRemarks& into);

} // namespace bro::video
