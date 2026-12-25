#pragma once

// navigator.setAppBadge / clearAppBadge, on the page and in its workers, over
// platform/desktop_badge.h. An app has one badge, whoever sets it.

#include "bronze_host/host_builder.h"

namespace bro::bronze_host {

// Puts both on `navigator` where the desktop has a place for a badge.
void installAppBadge(Value navigator);

}  // namespace bro::bronze_host
