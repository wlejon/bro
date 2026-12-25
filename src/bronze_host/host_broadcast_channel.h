#pragma once

// BroadcastChannel (js/broadcast_channel.js): one app's documents and workers,
// whatever thread they are on, hearing one another by a channel's name.

#include "bronze_host/host_realm_link.h"

namespace bro::bronze_host {

// Enters js/broadcast_channel.js in the current realm.
void installBroadcastChannelModule();

// The realm's channels close.
void closeRealmBroadcasts(const RealmLink& link);

}  // namespace bro::bronze_host
