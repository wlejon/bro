#pragma once

// An app's identity and desktop integration, read from its bro.json
// (docs/apps.md). A folder holding bro.json and a page is a desktop
// application: the manifest names it, says where its state lives, whether a
// second launch hands off to the first, which files it opens, and which
// capabilities it may ask for. The window keys (title, width, ...) are
// config_loader.cpp's; this is everything else.

#include "engine/audio_output_policy.h"
#include "engine/video_output_policy.h"

#include <string>
#include <vector>

namespace bro::engine {

/// A kind of file the app opens: what goes into its desktop entry's MimeType=
/// and what a file manager offers it for.
struct AppFileType {
    std::string name;                     // "Shell script"
    std::vector<std::string> mimeTypes;   // "application/x-shellscript"
    std::vector<std::string> extensions;  // "sh" (no dot)
};

/// A launcher action ("New Window", "New Private Tab"): a desktop entry
/// [Desktop Action] whose Exec runs the app with `args` after its directory.
struct AppAction {
    std::string id;                  // [A-Za-z0-9-]
    std::string name;
    std::vector<std::string> args;
    std::string icon;
};

/// What bro.json says about the app itself. (Not app_loader.h's AppManifest,
/// which is the page's resources: its HTML, scripts and stylesheets.)
struct AppDescriptor {
    /// The app's id, as declared (empty when bro.json names none; the
    /// effective id is then derived from the folder name, appIdFor()).
    std::string id;
    std::string name;
    std::string version;
    std::string icon;            // relative to the app dir, as declared
    std::string description;
    std::vector<std::string> categories;   // FreeDesktop main/additional categories
    std::vector<std::string> keywords;
    /// A second launch hands its argv and working directory to the running
    /// instance (an `instance` event on bro.app) and exits.
    bool singleInstance = false;
    /// Whether the app shows in launchers (false: a helper the desktop entry
    /// marks NoDisplay=true).
    bool display = true;
    std::vector<AppFileType> fileTypes;
    std::vector<AppAction> actions;
    /// The capabilities the app may ask for (`permissions`, capabilities.h).
    /// Declaring grants nothing: app_permissions.h decides what is granted.
    std::vector<std::string> permissions;
    /// Optional runtime capability packs enabled for this app (`packs`:
    /// ["soundml", "lm"]). When `packsSpecified` is false, all installed packs
    /// are enabled; an empty list disables all optional packs.
    std::vector<std::string> packs;
    bool packsSpecified = false;
    /// What of the listener's audio output the app lets apply (`audioOutput`:
    /// false, "exact", "none" or {"dynamics": false}; audio_output_policy.h).
    AudioOutputPolicy audioOutput;
    /// What of the viewer's video settings the app lets apply (`videoOutput`:
    /// false, "exact", "none" or {"quality": false}; video_output_policy.h).
    VideoOutputPolicy videoOutput;
    /// More virtual path prefixes (`mounts`: {"tats": "../../../tats"}): each
    /// name mounted at `/<name>` over its directory, relative to the app's
    /// own (or absolute), like `/lib`. Name -> path as declared.
    std::vector<std::pair<std::string, std::string>> mounts;
};

/// Read the app keys of a bro.json. Returns false (with *error) when the file
/// cannot be read, is not a JSON object, or its `permissions` names something
/// that is not a capability: a launch then fails with that sentence. Unknown
/// keys are ignored, and any other key of the wrong type is skipped with a
/// warning.
bool parseAppManifest(const std::string& path, AppDescriptor& out, std::string* error = nullptr);

/// An id is reverse-DNS (`org.example.Editor`) or a simple slug (`notes`):
/// 1-255 chars of [A-Za-z0-9._-], not starting or ending with '.', no "..",
/// and not the reserved "bro" (isReservedAppId). It names the window's app_id
/// / WM class, the desktop entry (<id>.desktop), the single-instance channel
/// and the per-app directories, so it must be safe as a file name everywhere.
bool isValidAppId(const std::string& id);

/// "bro", in any case: bro's own config directory is where that app's would
/// be (grant_store.h). A folder named so gets the id "app.bro".
bool isReservedAppId(const std::string& id);

/// The effective id: the declared one when valid, else the app folder's name
/// reduced to [A-Za-z0-9._-] (the rule util::appUserDataDir has always used).
std::string appIdFor(const AppDescriptor& manifest, const std::string& appDir);

/// Where an app keeps its state, keyed by id. Nothing is created here.
///   config  settings the user edits     $XDG_CONFIG_HOME/<id>   %APPDATA%\<id>
///   data    state the app owns          $XDG_DATA_HOME/<id>     %APPDATA%\<id>\data
///   cache   rebuildable                 $XDG_CACHE_HOME/<id>    %LOCALAPPDATA%\<id>\cache
///   log     <state>/<id>.log            $XDG_STATE_HOME/<id>    %LOCALAPPDATA%\<id>
/// (macOS: ~/Library/Application Support/<id>[/data], ~/Library/Caches/<id>,
/// ~/Library/Logs/<id>.) BRO_APP_HOME=<dir> puts all four under
/// <dir>/{config,data,cache,log} instead: how a test or a portable install
/// keeps an app away from the user's own state.
struct AppDirs {
    std::string config;
    std::string data;
    std::string cache;
    std::string logDir;
    std::string logFile;
    /// Everybody's on this computer, at the same path on every one of its kind (Windows, macOS).
    std::string shared;
};
AppDirs appDirsFor(const std::string& id);

/// Where installed folder apps live, user first: $XDG_DATA_HOME/bro/apps
/// (%LOCALAPPDATA%\bro\apps), then the system roots ($XDG_DATA_DIRS/bro/apps,
/// so /usr/share/bro/apps and /usr/local/share/bro/apps; %ProgramFiles%\bro\apps).
/// Each app is <root>/<id>/ (a directory, or on POSIX a symlink to one).
/// Under BRO_APP_HOME=<dir> (a scratch profile) the one root is <dir>/bro/apps.
std::vector<std::string> installedAppRoots();

/// The root `bro --install` copies an app into: the user's
/// ($XDG_DATA_HOME/bro/apps, %LOCALAPPDATA%\bro\apps, ~/Library/Application
/// Support/bro/apps), or with `system` the machine's
/// (/usr/local/share/bro/apps, %ProgramFiles%\bro\apps, /Library/Application
/// Support/bro/apps). Under BRO_APP_HOME=<dir>, <dir>/bro/apps for both.
std::string installRoot(bool system);

/// The scratch profile's directory (BRO_APP_HOME, made absolute), or "" when
/// bro runs on the user's own profile. Everything an install registers with
/// the system (desktop entries, Start menu shortcuts) goes under it too, so a
/// scratch install never reaches the real launchers.
std::string scratchProfileHome();

/// The installed app directory for `id`, or "" when none is installed.
std::string findInstalledApp(const std::string& id);

}  // namespace bro::engine
