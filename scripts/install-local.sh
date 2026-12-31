#!/usr/bin/env bash
# Build bro, test the result, and install it on this machine for use outside
# the build tree. What runs for long (bro-ctl inbox listeners, open apps) runs
# from here, so it never holds a file the next build has to replace.
#
# Usage:
#   scripts/install-local.sh [--build-dir build] [--no-build] [--test <filter>]...
#   scripts/install-local.sh --status      what is installed, and what is current
#   scripts/install-local.sh --rollback    make the version before this one current
#   scripts/install-local.sh --use <version>   make an installed version current
#
# Layout, under BRO_INSTALL_DIR (default: %LOCALAPPDATA%/Programs/bro on
# Windows, ~/.local/opt/bro elsewhere):
#   versions/<date>-<commit>[-dirty]/   one whole runtime each (package-release.sh)
#   current                             the version in use; run <dir>/current/bro
#
# A version is staged beside the others and tested where it lies: the state
# model and tile cache tests of the build, then tests/run_tests.sh with the
# staged bro-headless (`headless/`, or each --test filter). Only when all pass
# does `current` move to it, so a failed build or test leaves the install as it
# was. A running program keeps the version it was started from until it is
# started again. The newest three versions are kept, and any still in use.

set -euo pipefail
cd "$(dirname "$0")/.."

BUILD_DIR="build"
BUILD=1
ACTION="install"
FILTERS=()
KEEP=3

while [[ $# -gt 0 ]]; do
    case "$1" in
        --build-dir) BUILD_DIR="$2"; shift 2 ;;
        --no-build) BUILD=0; shift ;;
        --test) FILTERS+=("$2"); shift 2 ;;
        --status) ACTION="status"; shift ;;
        --rollback) ACTION="rollback"; shift ;;
        --use) ACTION="use"; USE="$2"; shift 2 ;;
        -h|--help) sed -n '2,22p' "$0"; exit 0 ;;
        *) echo "unknown arg: $1" >&2; exit 1 ;;
    esac
done
[[ ${#FILTERS[@]} -gt 0 ]] || FILTERS=("headless/")

case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) WIN=1; EXE=".exe"; ROOT="${BRO_INSTALL_DIR:-$(cygpath -u "$LOCALAPPDATA")/Programs/bro}" ;;
    *)                    WIN=0; EXE="";     ROOT="${BRO_INSTALL_DIR:-$HOME/.local/opt/bro}" ;;
esac
VERSIONS="$ROOT/versions"
CURRENT="$ROOT/current"

die() { echo "install-local: $*" >&2; exit 1; }

# The version `current` names, or nothing.
current_version() { [[ -e "$CURRENT" ]] && basename "$(readlink -f "$CURRENT")" || true; }

# Newest first; the names begin with the date.
installed_versions() { [[ -d "$VERSIONS" ]] && ls -1 "$VERSIONS" | grep -v '^\.' | sort -r || true; }

# Points `current` at a version. On Windows it is a junction, which needs no
# privilege; rmdir takes away the junction and never what it points at.
make_current() {
    local target="$VERSIONS/$1"
    [[ -x "$target/bro-ctl$EXE" ]] || die "$target is not a whole version"
    if [[ "$WIN" == 1 ]]; then
        if [[ -e "$CURRENT" || -L "$CURRENT" ]]; then
            [[ -L "$CURRENT" ]] || die "$CURRENT is not a junction; not touching it"
            MSYS2_ARG_CONV_EXCL='*' cmd.exe /d /c rmdir "$(cygpath -w "$ROOT")\\current"
        fi
        MSYS2_ARG_CONV_EXCL='*' cmd.exe /d /c mklink /J "$(cygpath -w "$ROOT")\\current" "$(cygpath -w "$target")" >/dev/null
    else
        ln -sfn "$target" "$CURRENT"
    fi
    [[ "$(current_version)" == "$1" ]] || die "current does not point at $1"
}

if [[ "$ACTION" == "status" ]]; then
    now="$(current_version)"
    [[ -n "$now" ]] || { echo "nothing installed in $ROOT"; exit 0; }
    echo "$CURRENT"
    for v in $(installed_versions); do
        [[ "$v" == "$now" ]] && echo "  * $v" || echo "    $v"
    done
    exit 0
fi

if [[ "$ACTION" == "use" ]]; then
    make_current "$USE"
    echo "current is $USE"
    exit 0
fi

if [[ "$ACTION" == "rollback" ]]; then
    now="$(current_version)"
    [[ -n "$now" ]] || die "nothing installed in $ROOT"
    before="$(installed_versions | awk -v now="$now" 'found { print; exit } $0 == now { found = 1 }')"
    [[ -n "$before" ]] || die "no version before $now"
    make_current "$before"
    echo "current is $before (was $now)"
    exit 0
fi

# --- Build -----------------------------------------------------------------
if [[ "$BUILD" == 1 ]]; then
    echo ">>> Building $BUILD_DIR"
    ARGS=()
    grep -q '^CMAKE_GENERATOR:INTERNAL=Visual Studio' "$BUILD_DIR/CMakeCache.txt" &&
        ARGS=(-- -m:4 -p:CL_MPCount=4 -nodeReuse:false -v:m -nologo)
    LOG="$BUILD_DIR/install-local-build.log"
    cmake --build "$BUILD_DIR" --config Release "${ARGS[@]}" > "$LOG" 2>&1 || {
        grep -E "error" "$LOG" | sort -u | head -20 >&2 || true
        die "the build failed (all of it: $LOG)"
    }
fi
BIN="$BUILD_DIR"
[[ -x "$BUILD_DIR/Release/bro$EXE" ]] && BIN="$BUILD_DIR/Release"

# --- Stage -----------------------------------------------------------------
NAME="$(date +%Y%m%d-%H%M%S)-$(git rev-parse --short HEAD)"
[[ -z "$(git status --porcelain --untracked-files=no)" ]] || NAME="$NAME-dirty"
bash scripts/package-release.sh --build-dir "$BUILD_DIR" --version "$NAME" --no-workshop --no-archive
STAGED="$(ls -d dist/bro-"$NAME"-*)"
rm -f "$STAGED"/*.held.dll    # a library set aside because a program had it open
mkdir -p "$VERSIONS"
mv "$STAGED" "$VERSIONS/$NAME"
NEW="$VERSIONS/$NAME"

reject() {
    rm -rf "$NEW"
    die "$1; current stays ${2:-as it was}"
}

# --- Test ------------------------------------------------------------------
NOW="$(current_version)"
export BROAUDIO_BACKEND=null
for t in bro_state_model_test bro_tilecache_test; do
    echo ">>> $t"
    "$BIN/$t$EXE" > "$BUILD_DIR/$t.log" 2>&1 || { tail -5 "$BUILD_DIR/$t.log" >&2; reject "$t failed" "$NOW"; }
done
"$NEW/bro-ctl$EXE" --help >/dev/null 2>&1 || reject "the staged bro-ctl does not start" "$NOW"
"$NEW/bro$EXE" --version || reject "the staged bro does not start" "$NOW"
echo ">>> tests: ${FILTERS[*]}"
BRO_HEADLESS="$NEW/bro-headless$EXE" BRO_TEST_NATIVE=0 bash tests/run_tests.sh "${FILTERS[@]}" ||
    reject "tests failed" "$NOW"

# --- Switch ----------------------------------------------------------------
make_current "$NAME"
echo ">>> current is $NAME${NOW:+ (was $NOW)}"

# A version in use cannot be renamed on Windows, which is how it is told; the
# rest of the old ones go.
for v in $(installed_versions | tail -n +$((KEEP + 1))); do
    [[ "$v" == "$NAME" || "$v" == "$NOW" ]] && continue
    if mv "$VERSIONS/$v" "$VERSIONS/.old-$v" 2>/dev/null; then
        rm -rf "$VERSIONS/.old-$v"
    else
        echo "kept $v: in use"
    fi
done
echo "$CURRENT"
