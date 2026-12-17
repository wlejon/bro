#!/bin/bash
# Build Skia for Linux from source.
#
# Prerequisites (Debian/Ubuntu):
#   sudo apt install build-essential clang python3 ninja-build \
#                    libfreetype-dev libfontconfig-dev
#
# Ganesh is built for Vulkan only (bro has no GL). The Vulkan headers come from
# Skia's own third_party tree, so no Vulkan SDK is needed to build the lib.
#
# Usage:
#   cd third_party/skia
#   ./build_skia_linux.sh          # builds Release
#   ./build_skia_linux.sh Debug    # builds Debug
#   ./build_skia_linux.sh all      # builds both
#
# SKIA_SRC=/path/to/checkout builds from a full Skia checkout elsewhere —
# third_party/skia/src normally holds the trimmed source bundle, which is not
# a buildable tree. Either way the checkout is pinned to SKIA_COMMIT, the
# chrome/m147 commit the source bundle was cut from.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
SKIA_SRC="${SKIA_SRC:-$SCRIPT_DIR/src}"
SKIA_COMMIT="abbe599fb3c0ef2fa82bfadbb0ddcd321f22faf0"   # chrome/m147
CONFIG="${1:-Release}"

build_config() {
    local config="$1"
    local is_debug="false"
    local is_official="true"
    local extra_cflags=""

    if [ "$config" = "Debug" ]; then
        is_debug="true"
        is_official="false"
        extra_cflags='extra_cflags=["-g"]'
    else
        extra_cflags='extra_cflags=["-DNDEBUG"]'
    fi

    echo "=== Building Skia ($config) ==="

    cd "$SKIA_SRC"

    local args="
        is_official_build=$is_official
        is_debug=$is_debug
        skia_use_freetype=true
        skia_use_fontconfig=true
        skia_use_system_freetype2=true
        skia_use_system_harfbuzz=false
        skia_use_gl=false
        skia_use_vulkan=true
        skia_enable_ganesh=true
        skia_enable_pdf=false
        skia_enable_svg=true
        skia_use_expat=true
        skia_use_x11=false
        skia_use_dng_sdk=false
        skia_use_piex=false
        skia_use_system_libjpeg_turbo=true
        skia_use_system_libpng=true
        skia_use_system_libwebp=true
        skia_use_wuffs=true
        skia_use_libwebp_encode=false
        skia_use_libwebp_decode=true
        cc=\"clang\"
        cxx=\"clang++\"
        extra_cflags_cc=[\"-frtti\"]
        $extra_cflags
    "

    bin/gn gen "out/$config" --args="$args"
    # BRO_COMPILE_JOBS bounds it as it bounds bro's own build (a shared
    # machine, or one short of RAM); unset, ninja uses every core.
    ninja ${BRO_COMPILE_JOBS:+-j "$BRO_COMPILE_JOBS"} -C "out/$config" skia pathops

    # Place the built library where CMake expects it. Skia's GN "skia" target
    # excludes pathops; bro's SVG module needs SkPathOps::Op so merge the
    # pathops objects into the archive.
    local dest="$SCRIPT_DIR/lib/$config"
    mkdir -p "$dest"
    cp "out/$config/libskia.a" "$dest/"
    if compgen -G "out/$config/obj/src/pathops/*.o" > /dev/null; then
        ar rs "$dest/libskia.a" out/"$config"/obj/src/pathops/*.o
    fi
    echo "=== Installed libskia.a to $dest ==="
}

# Clone Skia source if not present. Check for a tracked file rather than the
# directory itself — Docker bind mounts / named volumes create an empty dir
# that would otherwise fool the check. Clone-in-place (git init + fetch) so
# the existing mount point is reused without the "destination not empty" error.
if [ ! -f "$SKIA_SRC/BUILD.gn" ]; then
    echo "=== Cloning Skia source ==="
    mkdir -p "$SKIA_SRC"
    cd "$SKIA_SRC"
    if [ ! -d .git ]; then
        git init -q
        git remote add origin https://skia.googlesource.com/skia.git 2>/dev/null || true
    fi
    git fetch --depth 1 origin "$SKIA_COMMIT"
    git checkout -f FETCH_HEAD
    cd - >/dev/null
fi

# Sync dependencies. git-sync-deps fires ~40 parallel fetches at
# googlesource.com, which rate-limits aggressively. Force HTTP/1.1 + big
# post buffer, patch the script to serialize fetches, and retry with
# exponential backoff on transient transport errors.
cd "$SKIA_SRC"
if [ "$(git rev-parse HEAD)" != "$SKIA_COMMIT" ]; then
    echo "error: $SKIA_SRC is at $(git rev-parse HEAD), expected $SKIA_COMMIT (chrome/m147)."
    echo "  The library must match the headers in the source bundle; check out $SKIA_COMMIT."
    exit 1
fi

echo "=== Syncing Skia dependencies ==="
# For every git this script and git-sync-deps run, without changing the
# user's global git config.
export GIT_CONFIG_COUNT=2
export GIT_CONFIG_KEY_0=http.version GIT_CONFIG_VALUE_0=HTTP/1.1
export GIT_CONFIG_KEY_1=http.postBuffer GIT_CONFIG_VALUE_1=524288000

# Replace the multithread() call with a serial loop so fetches go one at a
# time. Idempotent: only patches if the original form is still there.
if grep -q 'multithread(git_checkout_to_directory, list_of_arg_lists)' tools/git-sync-deps; then
    sed -i 's|multithread(git_checkout_to_directory, list_of_arg_lists)|[git_checkout_to_directory(*a) for a in list_of_arg_lists]|' tools/git-sync-deps
fi

delay=10
for attempt in 1 2 3 4 5; do
    if python3 tools/git-sync-deps; then
        break
    fi
    echo "=== git-sync-deps attempt $attempt failed; sleeping ${delay}s ==="
    sleep "$delay"
    delay=$((delay * 2))
done
python3 tools/git-sync-deps  # final check — fails build if still broken

if [ "$CONFIG" = "all" ]; then
    build_config Release
    build_config Debug
else
    build_config "$CONFIG"
fi

echo "=== Done. Run 'cmake -B build' from the project root. ==="
