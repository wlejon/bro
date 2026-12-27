#!/usr/bin/env bash
# One app with its own bro, as a folder and a zip that run on another Windows
# machine: unzip, double-click "<Name>.exe".
#
# Usage:
#   scripts/bundle-app.sh <app dir in a project> [--bin build/Release] [--out dist] [--name Name] [--readme file]
#
# Output: <out>/<Name>/ and <out>/<Name>.zip. Neither may be there already.
#
# In the folder: bro.exe under the app's name; the DLLs it needs, found by
# following imports from it through the build's folder and Visual C++'s
# redistributable ones; system/; the app where it was in its project, without
# its tests; and what its scripts and pages name of lib/.
set -euo pipefail

BIN="build/Release"
OUT="dist"
NAME=""
README=""
APP=""
while [[ $# -gt 0 ]]; do
    case "$1" in
        --bin) BIN="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        --name) NAME="$2"; shift 2 ;;
        --readme) README="$2"; shift 2 ;;
        -h|--help) sed -n '2,14p' "$0"; exit 0 ;;
        *) APP="$1"; shift ;;
    esac
done

fail() { echo "error: $*" >&2; exit 1; }

[[ -f "$APP/bro.json" ]] || fail "no bro.json in '$APP'"
[[ -x "$BIN/bro.exe" ]] || fail "no bro.exe in $BIN"
command -v objdump >/dev/null || fail "objdump is needed to follow the DLLs"
APP="$(cd "$APP" && pwd)"
if [[ -z "$NAME" ]]; then
    NAME="$(grep -m1 -oE '"name" *: *"[^"]+"' "$APP/bro.json" | cut -d'"' -f4)" || fail "the app has no name; pass --name"
fi

# The project: the nearest folder above the app that has a lib/.
PROJECT="$(dirname "$APP")"
while [[ ! -d "$PROJECT/lib" ]]; do
    [[ "$PROJECT" != "$(dirname "$PROJECT")" ]] || fail "no project with a lib/ above $APP"
    PROJECT="$(dirname "$PROJECT")"
done
REL="${APP#"$PROJECT"/}"

DEST="$OUT/$NAME"
[[ ! -e "$DEST" && ! -e "$DEST.zip" ]] || fail "$DEST or $DEST.zip is there already"
mkdir -p "$DEST"

# --- The engine -------------------------------------------------------------
cp "$BIN/bro.exe" "$DEST/$NAME.exe"
cp -r "$BIN/system" "$DEST/system"
[[ -f LICENSE ]] && cp LICENSE "$DEST/"

shopt -s nullglob
REDIST=()
for crt in "/c/Program Files/Microsoft Visual Studio"/*/*/VC/Redist/MSVC/*/x64/Microsoft.VC*.{CRT,OpenMP}; do
    REDIST+=("$crt")
done
shopt -u nullglob
[[ ${#REDIST[@]} -gt 0 ]] || fail "Visual C++'s redistributable DLLs were not found"

QUEUE=("$DEST/$NAME.exe")
while [[ ${#QUEUE[@]} -gt 0 ]]; do
    file="${QUEUE[0]}"
    QUEUE=("${QUEUE[@]:1}")
    # (The listing goes on for tens of megabytes past the imports.)
    imports="$(objdump -p "$file" | awk '/DLL Name:/ {print tolower($3)} /^The Function Table/ {exit}' || true)"
    for dll in $imports; do
        [[ -e "$DEST/$dll" ]] && continue
        for dir in "$BIN" "${REDIST[@]}"; do
            if [[ -f "$dir/$dll" ]]; then
                cp "$dir/$dll" "$DEST/$dll"
                QUEUE+=("$DEST/$dll")
                break
            fi
        done
    done
done
[[ -f "$DEST/libbro.dll" && -f "$DEST/vcruntime140.dll" ]] || fail "the DLLs were not all found"

# --- The app and the libraries it names -------------------------------------
mkdir -p "$DEST/$REL"
tar -C "$APP" --exclude=./tests -cf - . | tar -C "$DEST/$REL" -xf -

# What is named of lib/: its folders and the files beside them, as "/lib/kit/x.js"
# or "/lib/where.js" anywhere, and from inside lib/ as "../where.js" too.
libs_named_in() {
    grep -rhoE "/lib/[A-Za-z0-9_-]+(/|\.[a-z]+)" "$1" --include=*.js --include=*.html --include=*.css --include=*.json | cut -d/ -f3 | sort -u || true
}
libs_beside() {
    grep -rhoE "[\"'](\.\./)+[A-Za-z0-9_-]+(/|\.[a-z]+)" "$1" --include=*.js --include=*.html --include=*.css | sed -E "s#.*\.\./##; s#/\$##" | sort -u || true
}
WANTED="$(libs_named_in "$DEST/$REL")"
while [[ -n "$WANTED" ]]; do
    NEXT=""
    for lib in $WANTED; do
        [[ -e "$PROJECT/lib/$lib" && ! -e "$DEST/lib/$lib" ]] || continue
        mkdir -p "$DEST/lib"
        if [[ -d "$PROJECT/lib/$lib" ]]; then
            mkdir "$DEST/lib/$lib"
            tar -C "$PROJECT/lib/$lib" --exclude=./tests -cf - . | tar -C "$DEST/lib/$lib" -xf -
        else
            cp "$PROJECT/lib/$lib" "$DEST/lib/$lib"
        fi
        NEXT="$NEXT $(libs_named_in "$DEST/lib/$lib") $(libs_beside "$DEST/lib/$lib")"
    done
    WANTED="${NEXT// /}"
    [[ -n "$WANTED" ]] && WANTED="$NEXT"
done

printf '{ "title": "%s", "default_app": "%s", "lib": "lib" }\n' "$NAME" "$REL" > "$DEST/bro.json"
[[ -n "$README" ]] && cp "$README" "$DEST/README.txt"

# --- The zip ----------------------------------------------------------------
(cd "$OUT" && /c/Windows/System32/tar.exe -a -cf "$NAME.zip" "$NAME")
du -sh "$DEST" "$DEST.zip"
