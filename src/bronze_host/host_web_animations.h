#pragma once

#include "bronze_host/host_class.h"
#include <vector>
#include <cstdint>

namespace bro::bronze_host {

void installWebAnimationGlobals();
void decorateElementWebAnimations(ObjectBuilder& b);
void decorateDocumentWebAnimations(ObjectBuilder& b);
// Settle the promises of what a tick made ready, finished, cancelled or
// removed, and queue the events of it.
void deliverWebAnimationFinishEvents();
// Before a frame's requestAnimationFrame callbacks (Web Animations §4.4.18):
// every animation brought to the frame's time, the promises' reactions, then
// the finish, cancel and remove events with the animation* and transition*
// ones, in the order they were due.
void updateAnimationsAndSendEvents();

} // namespace bro::bronze_host
