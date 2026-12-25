// macOS `.app` bundle generation and ad-hoc code signing for installed bro apps.

#include "engine/app_exe.h"

#include "engine/app_runtime.h"
#include "util/process_spawn.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace bro::engine {

namespace {

namespace fs = std::filesystem;

#ifdef __APPLE__

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string u8str(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

std::string sanitizeBundleName(const std::string& name) {
    std::string out;
    out.reserve(name.size());
    for (char c : name) {
        if (c == '/' || c == '\\' || c == ':' || c == '\n' || c == '\r') out.push_back('-');
        else out.push_back(c);
    }
    while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(out.begin());
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out.empty() ? std::string("Bro App") : out;
}

std::string xmlEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

bool writeBytes(const fs::path& p, const void* data, size_t n, std::string& err) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) {
        err = "cannot write " + u8str(p);
        return false;
    }
    f.write(static_cast<const char*>(data), static_cast<std::streamsize>(n));
    if (!f) {
        err = "cannot write " + u8str(p);
        return false;
    }
    return true;
}

void writeBe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xff));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    out.push_back(static_cast<uint8_t>(v & 0xff));
}

bool writePngIcns(const std::string& iconPath, const fs::path& icnsOut) {
    if (iconPath.empty()) return false;
    std::ifstream in(u8path(iconPath), std::ios::binary);
    if (!in) return false;
    std::vector<uint8_t> png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    // Verify PNG signature (89 50 4E 47 0D 0A 1A 0A).
    static constexpr uint8_t kPngSig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    if (png.size() < 24 || std::memcmp(png.data(), kPngSig, 8) != 0) return false;

    const uint32_t chunkLen = static_cast<uint32_t>(8 + png.size());
    const uint32_t totalLen = 8 + chunkLen;
    std::vector<uint8_t> icns;
    icns.reserve(totalLen);
    icns.insert(icns.end(), {'i', 'c', 'n', 's'});
    writeBe32(icns, totalLen);
    // 'ic09' embeds a PNG payload directly (supported natively on macOS >= 10.7).
    icns.insert(icns.end(), {'i', 'c', '0', '9'});
    writeBe32(icns, chunkLen);
    icns.insert(icns.end(), png.begin(), png.end());

    std::string ignored;
    return writeBytes(icnsOut, icns.data(), icns.size(), ignored);
}

#endif

}  // namespace

bool codesignMacPath(const std::string& path, std::string& err) {
#ifdef __APPLE__
    const int rc = util::runAndWait({"/usr/bin/codesign", "--force", "--sign", "-", path}, err);
    if (rc != 0) {
        if (err.empty()) err = "codesign failed for " + path + " (exit " + std::to_string(rc) + ")";
        return false;
    }
    return true;
#else
    (void)path;
    (void)err;
    return true;
#endif
}

std::string macAppBundlePath(const std::string& name, bool system) {
#ifdef __APPLE__
    const std::string safe = sanitizeBundleName(name) + ".app";
    if (std::string scratch = scratchProfileHome(); !scratch.empty()) {
        return u8str(u8path(scratch) / "Applications" / u8path(safe));
    }
    if (system) return "/Applications/" + safe;
    const char* home = std::getenv("HOME");
    return u8str(u8path(home && *home ? home : ".") / "Applications" / u8path(safe));
#else
    (void)name;
    (void)system;
    return {};
#endif
}

bool writeMacAppBundle(const std::string& appDir, const AppDescriptor& manifest, const std::string& id,
                       const std::string& binExe, bool system, std::string& err) {
#ifdef __APPLE__
    const std::string displayName = manifest.name.empty() ? id : manifest.name;
    const std::string bundleStr = macAppBundlePath(displayName, system);
    const fs::path bundle = u8path(bundleStr);
    const fs::path contents = bundle / "Contents";
    const fs::path macosDir = contents / "MacOS";
    const fs::path resDir = contents / "Resources";

    std::error_code ec;
    fs::create_directories(macosDir, ec);
    fs::create_directories(resDir, ec);
    if (ec) {
        err = "cannot create app bundle " + bundleStr + ": " + ec.message();
        return false;
    }

    const std::string exeName = appExeName(id);
    const fs::path innerExe = macosDir / u8path(exeName);
    bool rebuilt = false;
    if (!buildAppExe(appDir, manifest, u8str(innerExe), /*force=*/true, &rebuilt, err, {}, appExeAotDir(binExe))) {
        return false;
    }

    const std::string iconSrc = appIconPath(manifest, appDir);
    const bool hasIcon = writePngIcns(iconSrc, resDir / "icon.icns");

    std::ostringstream plist;
    plist << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
          << "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
             "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
          << "<plist version=\"1.0\">\n<dict>\n"
          << "  <key>CFBundleDevelopmentRegion</key><string>en</string>\n"
          << "  <key>CFBundleExecutable</key><string>" << xmlEscape(exeName) << "</string>\n"
          << "  <key>CFBundleIdentifier</key><string>" << xmlEscape(id) << "</string>\n"
          << "  <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>\n"
          << "  <key>CFBundleName</key><string>" << xmlEscape(displayName) << "</string>\n"
          << "  <key>CFBundleDisplayName</key><string>" << xmlEscape(displayName) << "</string>\n"
          << "  <key>CFBundlePackageType</key><string>APPL</string>\n"
          << "  <key>CFBundleShortVersionString</key><string>"
          << xmlEscape(manifest.version.empty() ? "1.0.0" : manifest.version) << "</string>\n"
          << "  <key>CFBundleVersion</key><string>"
          << xmlEscape(manifest.version.empty() ? "1" : manifest.version) << "</string>\n"
          // macOS ends an app that asks for these without saying why.
          << "  <key>NSMicrophoneUsageDescription</key><string>" << xmlEscape(displayName) << " listens to the microphone.</string>\n"
          << "  <key>NSCameraUsageDescription</key><string>" << xmlEscape(displayName) << " sees through the camera.</string>\n"
          << "  <key>NSBluetoothAlwaysUsageDescription</key><string>" << xmlEscape(displayName) << " talks to Bluetooth devices.</string>\n"
          << "  <key>NSAudioCaptureUsageDescription</key><string>" << xmlEscape(displayName) << " listens to what this Mac plays.</string>\n"
          << "  <key>NSHighResolutionCapable</key><true/>\n";
    if (hasIcon) {
        plist << "  <key>CFBundleIconFile</key><string>icon</string>\n";
    }
    plist << "</dict>\n</plist>\n";

    const std::string plistText = plist.str();
    if (!writeBytes(contents / "Info.plist", plistText.data(), plistText.size(), err)) return false;
    return codesignMacPath(bundleStr, err);
#else
    (void)appDir;
    (void)manifest;
    (void)id;
    (void)binExe;
    (void)system;
    (void)err;
    return true;
#endif
}

void removeMacAppBundle(const std::string& name, bool system) {
#ifdef __APPLE__
    const std::string bundleStr = macAppBundlePath(name, system);
    if (bundleStr.empty()) return;
    std::error_code ec;
    fs::remove_all(u8path(bundleStr), ec);
#else
    (void)name;
    (void)system;
#endif
}

}  // namespace bro::engine
