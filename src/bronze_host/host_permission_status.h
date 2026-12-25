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

// What a tool (src/cdp) has one compartment's document told of the permission
// `name`, whether bro has it or not: 'granted', 'denied' or 'prompt'; empty:
// bro's own answer again. The page's thread.
void overridePermissionStatus(uint64_t compartment, const std::string& name, const std::string& state);

// The realm hears of no more changes.
void forgetRealmPermissionStatuses(const RealmLink& link);

}  // namespace bro::bronze_host
