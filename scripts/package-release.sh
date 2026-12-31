#!/usr/bin/env bash
# Stage a release directory for zipping and uploading to GitHub.
#
# Usage:
#   scripts/package-release.sh [--version X.Y.Z] [--build-dir build] [--config Release] [--workshop <dir> | --no-workshop] [--no-archive]
#
# Output: dist/bro-<version>-<platform>-<arch>/
# Zip it yourself after verifying contents.

set -euo pipefail

VERSION=""
BUILD_DIR="build"
CONFIG="Release"
WORKSHOP_DIR=""
NO_WORKSHOP=0
ARCHIVED=1

while [[ $# -gt 0 ]]; do
    case "$1" in
        --version) VERSION="$2"; shift 2 ;;
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --config) CONFIG="$2"; shift 2 ;;
        --workshop) WORKSHOP_DIR="$2"; shift 2 ;;
        --no-workshop) NO_WORKSHOP=1; shift ;;
        --no-archive) ARCHIVED=0; shift ;;
        -h|--help)
            sed -n '2,10p' "$0"; exit 0 ;;
        *) echo "unknown arg: $1" >&2; exit 1 ;;
    esac
done

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$REPO_ROOT"

if [[ -z "$VERSION" ]]; then
    VERSION="$(git describe --tags --always --dirty 2>/dev/null || echo 0.0.0)"
fi

# On single-config generators (Ninja/Make), --config is ignored; the build dir
# is locked to whatever CMAKE_BUILD_TYPE was set at configure time. Catch the
# common Linux/macOS mistake of pointing this script at a Debug build dir.
if [[ -f "$BUILD_DIR/CMakeCache.txt" ]]; then
    # `|| true`: a Visual Studio multi-config cache has no CMAKE_BUILD_TYPE, so
    # this grep legitimately matches nothing — without the guard, `set -e` kills
    # the whole script on the empty command substitution.
    CACHED_TYPE="$(grep -E '^CMAKE_BUILD_TYPE:STRING=' "$BUILD_DIR/CMakeCache.txt" | cut -d= -f2 || true)"
    CACHED_GEN="$(grep -E '^CMAKE_GENERATOR:INTERNAL=' "$BUILD_DIR/CMakeCache.txt" | cut -d= -f2 || true)"
    if [[ "$CACHED_GEN" != "Visual Studio"* ]] && [[ -n "$CACHED_TYPE" ]] && [[ "$CACHED_TYPE" != "Release" ]] && [[ "$CACHED_TYPE" != "RelWithDebInfo" ]] && [[ "$CACHED_TYPE" != "MinSizeRel" ]]; then
        echo "ERROR: $BUILD_DIR is configured as $CACHED_TYPE, not Release." >&2
        echo "  Configure a separate Release build dir:" >&2
        echo "    cmake -B build-release -DCMAKE_BUILD_TYPE=Release" >&2
        echo "    cmake --build build-release" >&2
        echo "    $0 --build-dir build-release${VERSION:+ --version $VERSION}" >&2
        exit 1
    fi
fi

# Platform detection: prefer the *build's* generator over the host shell's
# uname so this works whether you run it from git-bash, WSL, or Cygwin against
# the same Windows build. WSL bash on Windows reports `uname -s = Linux` but
# the binaries it's packaging are .exe + .dll under build/<config>/.
# MULTICONFIG: whether the generator lays binaries out under a per-config
# subdir ($BUILD_DIR/Release/) or directly in $BUILD_DIR. That's a property of
# the GENERATOR (Visual Studio / Xcode = multi-config), NOT the platform — a
# Windows build can be either VS (multi) or Ninja (single). Keying off platform
# broke Windows+Ninja, which links to build/bro.exe, not build/Release/bro.exe.
PLATFORM=""
MULTICONFIG=0
if [[ -f "$BUILD_DIR/CMakeCache.txt" ]]; then
    CACHED_GEN="$(grep -E '^CMAKE_GENERATOR:INTERNAL=' "$BUILD_DIR/CMakeCache.txt" | cut -d= -f2 || true)"
    case "$CACHED_GEN" in
        "Visual Studio"*|Xcode) MULTICONFIG=1 ;;
    esac
    if [[ "$CACHED_GEN" == "Visual Studio"* ]]; then
        PLATFORM="win" ; EXE=".exe" ; LIB_GLOB="*.dll"
    fi
fi
if [[ -z "$PLATFORM" ]]; then
    case "$(uname -s)" in
        MINGW*|MSYS*|CYGWIN*) PLATFORM="win" ; EXE=".exe" ; LIB_GLOB="*.dll" ;;
        Darwin)               PLATFORM="macos" ; EXE=""     ; LIB_GLOB="*.dylib" ;;
        Linux)                PLATFORM="linux" ; EXE=""     ; LIB_GLOB="*.so*" ;;
        *) echo "unsupported platform: $(uname -s)" >&2; exit 1 ;;
    esac
fi

case "$(uname -m)" in
    x86_64|amd64)       ARCH="x64" ;;
    arm64|aarch64)      ARCH="arm64" ;;
    *)                  ARCH="$(uname -m)" ;;
esac

# Output location depends on the generator, not the platform:
#   multi-config (Visual Studio / Xcode): $BUILD_DIR/$CONFIG/<target>.exe
#   single-config (Ninja / Makefiles):    $BUILD_DIR/<target>
bin_path() {
    local target="$1"
    if [[ "$MULTICONFIG" == "1" ]]; then
        echo "$BUILD_DIR/$CONFIG/$target$EXE"
    else
        echo "$BUILD_DIR/$target$EXE"
    fi
}

BRO_EXE="$(bin_path bro)"
BRO_HEADLESS_EXE="$(bin_path bro-headless)"
BRO_SERVER_EXE="$(bin_path bro-server)"
# The template installed apps' own executables are stamped from
# (docs/apps.md, "The app's executable"); the engine itself is libbro, which
# the shared-library glob below picks up beside the executables.
BRO_APP_STUB_EXE="$(bin_path bro-app-stub)"
# What a person starts of an app that updates itself (Windows; docs/apps.md, "Updates").
BRO_LAUNCHER_EXE=""
[[ "$PLATFORM" == "win" ]] && BRO_LAUNCHER_EXE="$(bin_path bro-launcher)"
BRO_CTL_EXE="$(bin_path bro-ctl)"
BROMUX_EXE="$(bin_path bromux)"
BRONZE_EXE=""
for cand in \
    "$(bin_path bronze)" \
    "$BUILD_DIR/_deps/bronze-build/src/cli/bronze$EXE" \
    "$BUILD_DIR/_deps/bronze-build/src/cli/$CONFIG/bronze$EXE"; do
    if [[ -x "$cand" ]]; then BRONZE_EXE="$cand"; break; fi
done

if [[ ! -x "$BRO_EXE" ]]; then
    echo "error: $BRO_EXE not found. Build first:" >&2
    echo "  cmake --build $BUILD_DIR --config $CONFIG" >&2
    exit 1
fi

OUT_NAME="bro-${VERSION}-${PLATFORM}-${ARCH}"
OUT_DIR="dist/$OUT_NAME"

echo ">>> Packaging $OUT_NAME"
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"

# --- Executables -----------------------------------------------------------
for src in "$BRO_EXE" "$BRO_HEADLESS_EXE" "$BRO_SERVER_EXE" "$BRO_APP_STUB_EXE" "$BRO_LAUNCHER_EXE" "$BRO_CTL_EXE" "$BROMUX_EXE" "$BRONZE_EXE"; do
    if [[ -n "$src" && -x "$src" ]]; then
        cp "$src" "$OUT_DIR/"
    elif [[ -n "$src" ]]; then
        echo "warning: $src not found, skipping" >&2
    fi
done

# --- Shared libraries next to exes ----------------------------------------
# Windows: *.dll copied by CMake next to the exe. Mac/Linux: any *.dylib/*.so.
# Deduplicate directories since most targets share the same output folder.
shopt -s nullglob
SEEN_BIN_DIRS=""
for bin in "$BRO_EXE" "$BRO_HEADLESS_EXE" "$BRO_SERVER_EXE"; do
    bin_dir="$(dirname "$bin")"
    case "|$SEEN_BIN_DIRS|" in
        *"|$bin_dir|"*) continue ;;
    esac
    SEEN_BIN_DIRS="${SEEN_BIN_DIRS}|${bin_dir}"
    for lib in "$bin_dir"/$LIB_GLOB; do
        cp -a "$lib" "$OUT_DIR/"
    done
done
shopt -u nullglob

# --- Strip debug symbols from our own executables (Linux/macOS) ------------
# Release ELF/Mach-O keep full symbol tables, and with the whole AI tower
# statically linked in that roughly doubles the binaries (Linux was ~108 MB
# vs Windows' 38 MB, where the PDB already stays out of the zip). Strip only our
# three executables, not the third-party shared libs. macOS uses -x (drop local
# symbols, keep external) so dylib/codesigning stays intact.
if [[ "$PLATFORM" != "win" ]]; then
    STRIP_FLAGS=()
    [[ "$PLATFORM" == "macos" ]] && STRIP_FLAGS=(-x)
    for t in bro bro-headless bro-server bro-app-stub bro-ctl bromux bronze; do
        if [[ -f "$OUT_DIR/$t" ]]; then
            strip "${STRIP_FLAGS[@]}" "$OUT_DIR/$t" 2>/dev/null \
                || echo "warning: strip failed for $t, shipping unstripped" >&2
            if [[ "$PLATFORM" == "linux" ]] && command -v patchelf >/dev/null 2>&1; then
                patchelf --set-rpath '$ORIGIN' "$OUT_DIR/$t" 2>/dev/null || true
            fi
        fi
    done
    # The engine library and modular sidecar packs: exported (dynamic) symbols
    # stay, the static symbol table and debug info go.
    shopt -s nullglob
    for t in "$OUT_DIR"/libbro.so "$OUT_DIR"/libbro.dylib "$OUT_DIR"/libbro_ext_*.so "$OUT_DIR"/libbro_ext_*.dylib; do
        if [[ -f "$t" ]]; then
            if [[ "$PLATFORM" == "macos" ]]; then strip -x "$t" 2>/dev/null; else strip --strip-unneeded "$t" 2>/dev/null; fi \
                || echo "warning: strip failed for $(basename "$t"), shipping unstripped" >&2
            if [[ "$PLATFORM" == "linux" ]] && command -v patchelf >/dev/null 2>&1; then
                patchelf --set-rpath '$ORIGIN' "$t" 2>/dev/null || true
            fi
        fi
    done
    shopt -u nullglob
fi

# --- Vulkan runtime (macOS) -------------------------------------------------
# Linux and Windows get the Vulkan loader with the GPU driver. macOS has
# neither a loader nor a Vulkan driver, so the package carries both: the loader
# bro was linked against (libvulkan.1.dylib, beside the executables) and
# MoltenVK as its driver (vulkan/icd.d/, the manifest naming the dylib beside
# it). VulkanContext adds that manifest to the loader's search
# (VK_ADD_DRIVER_FILES) unless the environment names drivers itself. The
# executables' reference to the build machine's loader is rewritten to the
# copy beside them and re-signed (arm64 refuses to run a binary whose ad-hoc
# signature install_name_tool invalidated). MoltenVK comes from
# $MOLTENVK_DYLIB, else the Vulkan SDK ($VULKAN_SDK), else Homebrew.
if [[ "$PLATFORM" == "macos" ]]; then
    # The engine library is what links the loader; the executables only link it.
    VK_REF="$(otool -L "$OUT_DIR/libbro.dylib" | awk '/libvulkan[.0-9]*dylib/ {print $1; exit}')"
    if [[ -z "$VK_REF" ]]; then
        echo "error: $OUT_DIR/libbro.dylib is not linked against a Vulkan loader" >&2
        exit 1
    fi
    MVK="${MOLTENVK_DYLIB:-}"
    for cand in "${VULKAN_SDK:-/nonexistent}/lib/libMoltenVK.dylib" \
                "$(brew --prefix molten-vk 2>/dev/null || echo /nonexistent)/lib/libMoltenVK.dylib"; do
        [[ -z "$MVK" && -f "$cand" ]] && MVK="$cand"
    done
    if [[ -z "$MVK" || ! -f "$MVK" ]]; then
        echo "error: libMoltenVK.dylib not found (brew install molten-vk, or set MOLTENVK_DYLIB)" >&2
        exit 1
    fi
    cp -L "$VK_REF" "$OUT_DIR/libvulkan.1.dylib"
    chmod u+w "$OUT_DIR/libvulkan.1.dylib"
    install_name_tool -id "@executable_path/libvulkan.1.dylib" "$OUT_DIR/libvulkan.1.dylib" 2>/dev/null
    codesign --force --sign - "$OUT_DIR/libvulkan.1.dylib"
    mkdir -p "$OUT_DIR/vulkan/icd.d"
    cp -L "$MVK" "$OUT_DIR/vulkan/icd.d/libMoltenVK.dylib"
    chmod u+w "$OUT_DIR/vulkan/icd.d/libMoltenVK.dylib"
    install_name_tool -id "@loader_path/libMoltenVK.dylib" "$OUT_DIR/vulkan/icd.d/libMoltenVK.dylib" 2>/dev/null
    codesign --force --sign - "$OUT_DIR/vulkan/icd.d/libMoltenVK.dylib"
    cat > "$OUT_DIR/vulkan/icd.d/MoltenVK_icd.json" <<ICD
{
    "file_format_version": "1.0.0",
    "ICD": {
        "library_path": "./libMoltenVK.dylib",
        "api_version": "1.3.0",
        "is_portability_driver": true
    }
}
ICD
    shopt -s nullglob
    MAC_SIGN_TARGETS=("$OUT_DIR/libbro.dylib" "$OUT_DIR/libbronze_runtime_shared.dylib"
                      "$OUT_DIR"/libbro_ext_*.dylib
                      "$OUT_DIR/bro" "$OUT_DIR/bro-headless" "$OUT_DIR/bro-server" "$OUT_DIR/bro-app-stub")
    shopt -u nullglob
    for t in "${MAC_SIGN_TARGETS[@]}"; do
        [[ -f "$t" ]] || continue
        # @loader_path: the loader beside libbro, here and in Bro.app's Frameworks.
        install_name_tool -change "$VK_REF" "@loader_path/libvulkan.1.dylib" "$t" 2>/dev/null
        # Drop the build tree's absolute rpaths: a shipped binary resolves
        # its dylibs beside itself (@loader_path) or, in Bro.app, in Frameworks.
        otool -l "$t" | awk '/cmd LC_RPATH/ {r=1} r && $1=="path" {if ($2 ~ /^\//) print $2; r=0}' |
            while read -r rp; do
                install_name_tool -delete_rpath "$rp" "$t" 2>/dev/null || true
            done
        codesign --force --sign - "$t"
    done
fi

# --- README + AGENTS.md + LICENSE -----------------------------------------
# Double-clicking bro with no app argument falls through to the built-in
# project manager at system/projects/, so no root bro.json is needed.
cp LICENSE "$OUT_DIR/"
if [[ "$PLATFORM" == "macos" ]]; then
    cat > "$OUT_DIR/README.txt" <<EOF
Bro ${VERSION} (${PLATFORM}-${ARCH})

Quick start:
  open Bro.app                                  # open the project manager
  Bro.app/Contents/MacOS/bro workshop           # browse bundled games, 3D worlds, tools & demos
  Bro.app/Contents/MacOS/bro --init hello       # scaffold a new app
  Bro.app/Contents/MacOS/bro hello              # run your app
  Bro.app/Contents/MacOS/bro --list-templates   # list starter templates
  Bro.app/Contents/MacOS/bro --install hello    # package as a standalone macOS app bundle
  ./bro-headless path/to/app script.js          # headless runner & testing

Offline API docs & guides:
  docs/reference.html (or read docs/*-api.js and docs/getting-started.md)
  AGENTS.md: quick guide for coding agents working with this build

Unsigned build
--------------
This bundle isn't codesigned or notarized, so macOS Gatekeeper will
quarantine it after download. If you see "Bro.app is damaged" or
"cannot be opened because the developer cannot be verified":

  right-click Bro.app -> Open  (one-time bypass)

or strip the quarantine flag:

  xattr -dr com.apple.quarantine Bro.app
EOF
else
    cat > "$OUT_DIR/README.txt" <<EOF
Bro ${VERSION} (${PLATFORM}-${ARCH})

Quick start:
  ./bro${EXE}                               # open the project manager
  ./bro${EXE} workshop                      # browse bundled games, 3D worlds, tools & demos
  ./bro${EXE} --init hello                  # scaffold a new app
  ./bro${EXE} hello                         # run your app
  ./bro${EXE} --list-templates              # list starter templates
  ./bro${EXE} --install hello               # package as a standalone native app
  ./bro-headless${EXE} path/to/app script.js

Offline API docs & guides:
  docs/reference.html (or read docs/*-api.js and docs/getting-started.md)
  AGENTS.md: quick guide for coding agents working with this build
EOF
fi

cat > "$OUT_DIR/AGENTS.md" <<EOF
# Building Apps with bro (${VERSION})

This folder is a self-contained bro runtime (${PLATFORM}-${ARCH}) with matching offline API docs and runnable examples.

## Core Commands
- Scaffold a new app:       \`bro --init <dir> [--template blank|canvas2d|physics|scene3d|ai|headless-tool]\`
- List templates:           \`bro --list-templates\`
- Run an app window:        \`bro <dir>\`
- Run Workshop examples:    \`bro workshop\` (or \`bro workshop/games/snake\`, etc.)
- Test headlessly:          \`bro-headless <dir> [script.js | -e "advanceTime(100); screenshot('out.png')"]\`
- Inspect a live window:    \`bro-ctl --help\` (DOM view, screenshots, input, eval)
- Build standalone binary:  \`bro --install <dir>\` or \`bro --build-exe <dir> --out <exe>\`

## Closed-Loop Verification APIs (Read First!)
Do not guess whether UI, 3D scenes, or audio came out right. \`bro\` ships deterministic in-engine critics:
- **\`bro.eye\` (\`docs/eye-api.js\`):** pixel-grounded DOM audit (\`bro.eye.audit()\`: WCAG/APCA contrast, truncation, overlap, clip, hit targets), 3D scene/BVH/geometry critics (\`scene\`, \`structure\`, \`clearance\`, \`conformance\`, \`diagnose\`, \`lookdev\`, \`closeup\`, \`probe\`), temporal stutter/flicker (\`motion\`), 4D radiometry/reflection/AV-sync (\`world\`), contact sheets (\`visualize\`), and CMA-ES parameter fitting (\`fit\`).
- **\`bro.ear\` (\`docs/ear-api.js\`):** deterministic offline audio critic (\`measure\`, \`transcribe\`, \`compare\`, \`loudness\`, \`spectrogram\`, \`cochleagram\`, \`readImpact\`, and SynthGraph parameter \`fit\`) with no audio device required.
- **\`bro-headless\` (\`docs/headless.md\`):** full Vulkan/audio pipeline with deterministic virtual time (\`advanceTime\`, \`runFrames\`, \`screenshot\`, \`ctx.startRecording\`).
- **\`bro-ctl\` (\`docs/agent-control.md\`, \`docs/agent-view.md\`):** compact revision-diffed text view (\`bro-ctl view\`), handle actions, screenshots, and JS eval on live windows.

## Where the API Docs Live
- \`docs/catalog.json\`: machine-readable index of all JS API docs, guides, and starter templates.
- \`docs/*-api.js\`: annotated JSDoc references matched to this exact build (read these instead of guessing APIs).
- Key guides: \`docs/getting-started.md\`, \`docs/apps.md\`, \`docs/headless.md\`, \`docs/hot-reload.md\`, \`docs/agent-control.md\`, \`docs/agent-view.md\`.
- Runnable patterns: \`workshop/lib/kit/\`, \`workshop/lib/arcade/\`, \`workshop/games/\`, \`workshop/tools/\`, \`workshop/demos/\`.

## Fast Edit Loop
Folder apps hot-reload automatically on file save in \`bro <dir>\` (set \`"watch": false\` in \`bro.json\` to disable). Use \`bro-headless\` with \`advanceTime(ms)\`, \`bro.eye\`, \`bro.ear\`, and \`screenshot(path)\` to verify changes deterministically.
EOF

# --- system/ (global UI: splash, menu, nav, perf, settings, project manager,
#     skeletons) ----------------------------------------------------------
# Resolved by the engine as a relative path from the exe directory.
# system/projects/ is the no-args fallback shown on naked bro.exe; it lists
# user projects and creates new ones from system/skeletons/<name>/.
cp -a system "$OUT_DIR/"

# --- docs/ (offline API references, guides, catalog.json) ----------------
BRONZE_CLI="${BRONZE_BIN:-$(bin_path bronze)}"
if [[ -x "$BRONZE_CLI" && -f scripts/gen-docs-catalog.js ]]; then
    "$BRONZE_CLI" run scripts/gen-docs-catalog.js >/dev/null
fi
cp -a docs "$OUT_DIR/"

# --- workshop/ (runnable games, tools, demos, templates from broworkshop) -
if [[ "$NO_WORKSHOP" == "0" ]]; then
    if [[ -z "$WORKSHOP_DIR" && -d "../broworkshop" ]]; then
        WORKSHOP_DIR="../broworkshop"
    fi
    if [[ -n "$WORKSHOP_DIR" && -d "$WORKSHOP_DIR" ]]; then
        echo ">>> Bundling workshop from $WORKSHOP_DIR"
        mkdir -p "$OUT_DIR/workshop"
        if [[ -d "$WORKSHOP_DIR/.git" ]] && command -v git >/dev/null 2>&1; then
            # Export tracked files only so local untracked caches/models never leak in.
            git -C "$WORKSHOP_DIR" archive HEAD | tar -x -C "$OUT_DIR/workshop"
        else
            cp -a "$WORKSHOP_DIR/." "$OUT_DIR/workshop/"
            rm -rf "$OUT_DIR/workshop/.git"
        fi
        rm -rf "$OUT_DIR/workshop/tests" "$OUT_DIR/workshop/lib-tests" "$OUT_DIR/workshop/.gitignore"
    else
        echo "note: broworkshop not found; packaging without workshop/ (pass --workshop <dir> to bundle)" >&2
    fi
fi

# --- macOS .app bundle ----------------------------------------------------
# Finder launches a Mach-O binary in Terminal; wrap the GUI binary in a bundle
# so double-click opens the app with no terminal window. The layout is the one
# code signing seals: code in Contents/MacOS, libraries in Contents/Frameworks,
# data in Contents/Resources. bro finds system/ and the MoltenVK manifest
# through util::resourceDir() (Contents/Resources) and keeps its settings in the
# user data dir, so nothing writes into the signed bundle. The CLI tools
# (bro-headless, bro-server) stay beside Bro.app with their own flat
# copies of the libraries and data, so a terminal user never reaches inside.
if [[ "$PLATFORM" == "macos" ]]; then
    APP="$OUT_DIR/Bro.app"
    rm -rf "$APP"
    mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Frameworks" "$APP/Contents/Resources"
    mv "$OUT_DIR/bro" "$APP/Contents/MacOS/"
    mv "$OUT_DIR/system" "$APP/Contents/Resources/"
    # The CLI tools' working directory resolves system/ beside them too.
    cp -a "$APP/Contents/Resources/system" "$OUT_DIR/"
    shopt -s nullglob
    for lib in "$OUT_DIR"/*.dylib; do
        cp -a "$lib" "$APP/Contents/Frameworks/"
    done
    shopt -u nullglob
    cp -a "$OUT_DIR/vulkan/icd.d/libMoltenVK.dylib" "$APP/Contents/Frameworks/"
    mkdir -p "$APP/Contents/Resources/vulkan/icd.d"
    # The loader resolves a relative library_path against the manifest's own
    # directory: Resources/vulkan/icd.d -> Contents/Frameworks.
    sed 's#"./libMoltenVK.dylib"#"../../../Frameworks/libMoltenVK.dylib"#' \
        "$OUT_DIR/vulkan/icd.d/MoltenVK_icd.json" > "$APP/Contents/Resources/vulkan/icd.d/MoltenVK_icd.json"
    BIN="$APP/Contents/MacOS/bro"
    install_name_tool -add_rpath "@executable_path/../Frameworks" "$BIN"
    cat > "$APP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleExecutable</key>        <string>bro</string>
    <key>CFBundleIdentifier</key>        <string>io.novahorizons.bro</string>
    <key>CFBundleName</key>              <string>Bro</string>
    <key>CFBundleDisplayName</key>       <string>Bro</string>
    <key>CFBundleVersion</key>           <string>${VERSION}</string>
    <key>CFBundleShortVersionString</key><string>${VERSION}</string>
    <key>CFBundlePackageType</key>       <string>APPL</string>
    <key>CFBundleSignature</key>         <string>????</string>
    <key>LSMinimumSystemVersion</key>    <string>11.0</string>
    <key>NSHighResolutionCapable</key>   <true/>
    <key>NSMicrophoneUsageDescription</key><string>An app running in bro listens to the microphone.</string>
    <key>NSCameraUsageDescription</key><string>An app running in bro sees through the camera.</string>
    <key>NSBluetoothAlwaysUsageDescription</key><string>An app running in bro talks to Bluetooth devices.</string>
    <key>NSAudioCaptureUsageDescription</key><string>An app running in bro listens to what this Mac plays.</string>
    <key>NSSupportsAutomaticGraphicsSwitching</key><true/>
</dict>
</plist>
PLIST
    # Ad-hoc signature over the whole bundle (libraries first, then the
    # executable and the resource seal); --verify --strict is the check
    # Developer ID signing and notarization apply on top.
    for lib in "$APP/Contents/Frameworks"/*.dylib; do
        codesign --force --sign - "$lib"
    done
    codesign --force --sign - "$APP"
    codesign --verify --strict --deep "$APP"
fi

if [[ "$ARCHIVED" == "0" ]]; then
    echo "Staged: $OUT_DIR"
    exit 0
fi

# --- Archive --------------------------------------------------------------
# macOS: ditto preserves extended attributes, resource forks, and symlinks
# inside .app bundles — `zip -r` can corrupt those. Elsewhere, plain zip.
ARCHIVE="dist/${OUT_NAME}.zip"
rm -f "$ARCHIVE"
echo ""
echo ">>> Archiving $ARCHIVE"
if [[ "$PLATFORM" == "macos" ]]; then
    (cd dist && ditto -c -k --keepParent "$OUT_NAME" "${OUT_NAME}.zip")
elif command -v zip >/dev/null 2>&1; then
    (cd dist && zip -rq "${OUT_NAME}.zip" "$OUT_NAME")
elif command -v powershell.exe >/dev/null 2>&1; then
    # Git-Bash on Windows typically has no `zip`; fall back to PowerShell.
    powershell.exe -NoProfile -Command \
        "Compress-Archive -Path 'dist/$OUT_NAME' -DestinationPath 'dist/${OUT_NAME}.zip' -Force"
else
    echo "error: no zip or powershell available to archive" >&2
    exit 1
fi

# --- Report ---------------------------------------------------------------
echo ""
echo "Staged: $OUT_DIR"
if command -v du >/dev/null 2>&1; then
    du -sh "$OUT_DIR" | awk '{print "Staged size:  " $1}'
    du -sh "$ARCHIVE" | awk '{print "Archive size: " $1}'
fi
echo ""
echo "Next: verify by running"
if [[ "$PLATFORM" == "macos" ]]; then
    echo "  open $OUT_DIR/Bro.app"
    echo "  $OUT_DIR/bro-headless path/to/app script.js   # CLI tools stay outside the bundle"
else
    echo "  (cd $OUT_DIR && ./bro$EXE)"
fi
echo ""
echo "Upload $ARCHIVE to your GitHub release."
