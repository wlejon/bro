#pragma once

#include "bronze_host/host_builder.h"

#include <memory>
#include <string>

namespace bro::dom { class Element; }
namespace broaudio { struct MediaElementOutput; }

namespace bro::bronze_host {

void decorateMediaProto(ObjectBuilder& b);
void decorateVideoProto(ObjectBuilder& b);

/// Writes a <video> or <audio> element's src, which always runs the load
/// algorithm. False, with nothing done, for another element.
bool setMediaSource(dom::Element* el, const std::string& src);

/// What createMediaElementSource writes to for an <audio> or <video> element; null for anything else.
std::shared_ptr<broaudio::MediaElementOutput> mediaElementOutputOf(Value element);

}  // namespace bro::bronze_host
