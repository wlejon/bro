#pragma once

#include "bronze_host/host_builder.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::dom { class Element; }
namespace bro::layout { class ElVideo; }
namespace broaudio { struct MediaElementOutput; }

namespace bro::bronze_host {

void decorateMediaProto(ObjectBuilder& b);
void decorateVideoProto(ObjectBuilder& b);

/// Writes a <video> or <audio> element's src, which always runs the load
/// algorithm. False, with nothing done, for another element.
bool setMediaSource(dom::Element* el, const std::string& src);

/// The page's TimeRanges.
void installTimeRangesClass();
/// A TimeRanges of these, in seconds.
Value makeTimeRanges(std::vector<std::pair<double, double>> ranges);
/// Setting an element's currentTime: the seek and its events.
void seekMedia(dom::Element* el, double seconds);

/// What createMediaElementSource writes to for an <audio> or <video> element; null for anything else.
std::shared_ptr<broaudio::MediaElementOutput> mediaElementOutputOf(Value element);

/// The control of an <audio> or <video> element, made when it has none and
/// `create` says so; null for anything else.
layout::ElVideo* mediaControlOf(Value element, bool create);

}  // namespace bro::bronze_host
