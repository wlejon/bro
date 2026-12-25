#pragma once

// Deferred groups: what a realm installs when a program first touches it.
// A group runs once, from whichever trigger a program reaches first: one of
// its globals (bronze forces a lazy global on its first read), one of its
// `bro.<ns>` accessors, or a host path that needs it (ensure3DModules). Its
// install is the same sequence of entries an eager boot would run, in the
// same order. What the groups are is installDeferredModules and
// deferWebWorkerModules (host_js_modules.cpp).

#include "embed/embed.h"

namespace bro::bronze_host {

struct ModuleGroup;

// A group of the current compartment. `label` and `install` are kept as given.
ModuleGroup& newGroup(const char* label, void (*install)());
// The current compartment's, or null.
ModuleGroup* findGroup(const char* label);
void runGroup(ModuleGroup& g);

// The first read of global `name` runs `g`.
void deferGlobal(ModuleGroup& g, const char* name);
// parent[member] is an accessor that runs `g`, until it has run. Nothing for a
// parent that is no object.
void deferMember(ModuleGroup& g, bronze::Value parent, const char* member);

// bro.<sub>, or undefined.
bronze::Value broMember(const char* sub);

}  // namespace bro::bronze_host
