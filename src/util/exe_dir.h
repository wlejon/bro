#pragma once

#include <string>

namespace bro::util {

/// The file holding the engine's code, absolute and UTF-8: libbro
/// (libbro.so, libbro.dll, libbro.dylib) for the stock executables and an
/// app's own, or the executable itself when the engine is linked into it
/// statically.
std::string engineImagePath();

/// The directory holding the engine image: where bro, bro-headless,
/// bro-app-stub and libbro are installed. For bro and bro-headless it is
/// executableDir(); an installed app's own executable (engine/app_exe.h) or
/// an embedder that links libbro from another tree runs somewhere else, and
/// this is still bro's.
std::string engineDir();

/// The running executable's own file, absolute and UTF-8; empty if the platform
/// query fails.
std::string executablePath();

/// Absolute path of the directory containing the running executable. Falls
/// back to "." if the platform query fails.
std::string executableDir();

/// Where the read-only data shipped with bro lives — `system/`, the bundled
/// Vulkan driver manifest. That is `Bro.app/Contents/Resources` when the
/// executable runs from a macOS app bundle (code signing wants code in
/// Contents/MacOS and data in Contents/Resources), and executableDir()
/// everywhere else, bro-headless beside the bundle included.
std::string resourceDir();

/// Where the ENGINE's own read-only data lives (`system/`, `docs/`, bundled
/// MoltenVK ICD): derived from engineDir() (`libbro`'s directory) so an
/// installed standalone app executable or `<Name>.app` bundle still finds
/// `Bro.app/Contents/Resources` or bro's install share directory.
std::string engineResourceDir();

/// True when the executable runs from a macOS app bundle's Contents/MacOS.
bool inAppBundle();

/// The default `.bro_settings.json`: beside the executable, so a portable
/// install keeps its settings with it — except inside an app bundle, whose
/// contents its signature seals, where it is the one in userDataDir().
std::string defaultSettingsPath();

} // namespace bro::util
