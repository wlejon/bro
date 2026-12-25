#pragma once

// navigator.permissions (js/permission_status.js): what the app was granted
// (engine/app_permissions.h) under the web's names for it.

#include "bronze_host/host_realm_link.h"

namespace bro::bronze_host {

// Enters js/permission_status.js in the current realm.
void installPermissionStatusModule();

// Has every realm with a 'change' listener whose grants differ from what it
// last heard look again. The page's thread.
void checkPermissionStatuses();

// The realm hears of no more changes.
void forgetRealmPermissionStatuses(const RealmLink& link);

}  // namespace bro::bronze_host
