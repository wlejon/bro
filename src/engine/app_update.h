#pragma once

// An app that updates itself (docs/apps.md, "Updates"): the running copy's
// side. It is one of the versions a launcher starts (update_layout.h). A
// thread of its own looks at the address the bundle's bro.json names, checks
// the signed list (update_list.h), brings together the newer version beside
// this one, taking from its own folder every file that is the same, and
// writes down that it is ready. The launcher starts it the next time.
//
// Nothing here is the app's doing, so no capability is asked for.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bro::engine {

struct AppUpdateStatus {
    // "none": this copy does not update itself (`error` says why, if it was
    // meant to). "idle": not looked yet. "checking", "downloading".
    // "current": nothing newer. "ready": starts the next time. "failed".
    std::string state = "none";
    uint64_t number = 0;      // this version
    uint64_t newNumber = 0;   // the newer one being fetched, or ready
    std::string newVersion;   // its name for people
    uint64_t done = 0;        // packed bytes fetched,
    uint64_t total = 0;       // of these
    std::string error;
};

/// Whether this executable is a launcher's version of an app: all of its
/// arguments are the app's then.
bool isLauncherVersion();

/// Called once at a windowed launch: when the executable is a launcher's
/// version, holds its running.lock and starts the thread, which first looks
/// a few seconds after the first frame.
void startAppUpdates();
/// Ends the thread, a download included (what is there stays for the next).
void stopAppUpdates();
/// The first frame is on the screen: the launcher keeps this version.
void noteUpdateStarted();

AppUpdateStatus appUpdateStatus();
/// Look now. False when this copy does not update itself.
bool checkAppUpdate();
/// Told of every change, on the update thread; one listener.
void onAppUpdate(std::function<void()> changed);
/// Starts the launcher, which waits for this process to end. False (`error`)
/// when there is none.
bool relaunchThroughLauncher(const std::vector<std::string>& args, std::string& error);
/// The launcher of the running version, "" without one.
std::string appLauncherPath();

/// For identities (grant_store.h): `dir` without its versions/<number>, when
/// that is a launcher's, so an app keeps what it was allowed.
std::string withoutUpdateVersion(const std::string& dir);

/// `bro --update-key <file>` and `bro --publish-update <bundle> --key <file>
/// --to <dir>` (app_update_publish.cpp). -1 for another command.
int runUpdateCommand(const std::vector<std::string>& args);

}  // namespace bro::engine
