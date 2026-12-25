#pragma once

// WebRTC for the page: `__bro_rtc` (host_rtc.cpp), over which js/rtc_*.js are
// RTCPeerConnection and its family, and what its connections encode and decode
// (host_rtc_codecs.h).

#include "bronze_host/host_builder.h"
#include "bronze_host/host_rtc_codecs.h"
#include "net/rtc/connection.h"

namespace bro::bronze_host {

/// `__bro_rtc`, and the classes over it: the page's.
void installRtcModule();
/// `__bro_rtc_transform` and what is over it (host_rtc_transform.cpp), of a
/// worker or of the page.
void installRtcTransforms(bool worker);
/// Frames for the readables of this worker's transformers; from its loop.
void tickRtcTransforms();
/// The tap an object of it stands for, or null.
std::shared_ptr<net::rtc::FrameTap> rtcFrameTapOf(Value v);
/// Every connection is closed, and what it played and encoded with it.
void closeRtcConnections();
/// The same for a reload: js/rtc_connection.js, which outlives the page, forgets them too.
void resetRtcModule();

}  // namespace bro::bronze_host
