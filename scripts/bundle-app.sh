#!/usr/bin/env bash
# One app with its own bro, as a folder and a zip that run on another Windows
# machine: unzip, double-click "<Name>.exe".
#
# Usage:
#   scripts/bundle-app.sh <app dir in a project> [--bin build/Release] [--out dist] [--name Name] [--readme file]
#                         [--with <app in the project>]... [--headless] [--bro] [--no-zip]
#                         [--update <address> <public key>] [--no-engine]
#
# Output: <out>/<Name>/ and <out>/<Name>.zip. Neither may be there already.
# --with adds another app of the project, as demos/orrery, for the first to run;
# --headless adds bro-headless.exe, --bro a plain bro.exe that runs other apps;
# --no-zip leaves the folder to be signed first.
#
# With --update, or an `update` in the app's bro.json (docs/apps.md, "Updates"),
# the folder updates itself: <Name>.exe is the launcher, and all that is listed below
# lies in versions/<number>/, the number being the time. --no-engine leaves the
# engine and the launcher out, for an app that another one fetches and keeps
# (bro.app.versions).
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
WITH=()
HEADLESS=""
PLAIN=""
ENGINE=1
URL=""
KEY=""
ZIP=1
while [[ $# -gt 0 ]]; do
    case "$1" in
        --bin) BIN="$2"; shift 2 ;;
        --out) OUT="$2"; shift 2 ;;
        --name) NAME="$2"; shift 2 ;;
        --readme) README="$2"; shift 2 ;;
        --with) WITH+=("$2"); shift 2 ;;
        --headless) HEADLESS=1; shift ;;
        --bro) PLAIN=1; shift ;;
        --no-engine) ENGINE=""; shift ;;
        --update) URL="$2"; KEY="$3"; shift 3 ;;
        --no-zip) ZIP=""; shift ;;
        -h|--help) sed -n '2,29p' "$0"; exit 0 ;;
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

# The project: the nearest folder above the app that has a lib/; for one that uses
# none, the folder it stands in.
PROJECT="$(dirname "$APP")"
while [[ ! -d "$PROJECT/lib" ]]; do
    [[ "$PROJECT" != "$(dirname "$PROJECT")" ]] || { PROJECT="$(dirname "$APP")"; break; }
    PROJECT="$(dirname "$PROJECT")"
done
REL="${APP#"$PROJECT"/}"
for app in ${WITH[@]+"${WITH[@]}"}; do
    [[ -f "$PROJECT/$app/bro.json" ]] || fail "no app '$app' in $PROJECT"
done

TOP="$OUT/$NAME"
[[ ! -e "$TOP" && ! -e "$TOP.zip" ]] || fail "$TOP or $TOP.zip is there already"
DEST="$TOP"
[[ -n "$ENGINE" || -n "$URL" ]] || fail "--no-engine is for an app with --update"
if [[ -n "$URL" ]] || grep -q '"update" *: *{' "$APP/bro.json"; then
    NUMBER="$(date +%s)"
    DEST="$TOP/versions/$NUMBER"
fi
mkdir -p "$DEST"
if [[ "$DEST" != "$TOP" ]]; then
    [[ -z "$ENGINE" ]] || cp "$BIN/bro-launcher.exe" "$TOP/$NAME.exe"
    printf 'exe=%s\ncurrent=%s\n' "${ENGINE:+$NAME.exe}" "$NUMBER" > "$TOP/versions/state.txt"
fi

# --- The engine -------------------------------------------------------------
if [[ -n "$ENGINE" ]]; then
cp "$BIN/bro.exe" "$DEST/$NAME.exe"
[[ -z "$HEADLESS" ]] || cp "$BIN/bro-headless.exe" "$DEST/"
[[ -z "$PLAIN" ]] || cp "$BIN/bro.exe" "$DEST/"
cp -r "$BIN/system" "$DEST/system"
[[ -f LICENSE ]] && cp LICENSE "$DEST/"

shopt -s nullglob
REDIST=()
for crt in "/c/Program Files/Microsoft Visual Studio"/*/*/VC/Redist/MSVC/*/x64/Microsoft.VC*.{CRT,OpenMP}; do
    REDIST+=("$crt")
done
shopt -u nullglob
[[ ${#REDIST[@]} -gt 0 ]] || fail "Visual C++'s redistributable DLLs were not found"

QUEUE=("$DEST"/*.exe)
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
fi

# --- The apps and the libraries they name -------------------------------------
for app in "$REL" ${WITH[@]+"${WITH[@]}"}; do
    mkdir -p "$DEST/$app"
    tar -C "$PROJECT/$app" --exclude=./tests --exclude=./.git -cf - . | tar -C "$DEST/$app" -xf -
done

# What is named of lib/: its folders and the files beside them, as "/lib/kit/x.js"
# or "/lib/where.js" anywhere, and from inside lib/ as "../where.js" too.
libs_named_in() {
    grep -rhoE "/lib/[A-Za-z0-9_-]+(/|\.[a-z]+)" "$1" --include=*.js --include=*.html --include=*.css --include=*.json | cut -d/ -f3 | sort -u || true
}
libs_beside() {
    grep -rhoE "[\"'](\.\./)+[A-Za-z0-9_-]+(/|\.[a-z]+)" "$1" --include=*.js --include=*.html --include=*.css | sed -E "s#.*\.\./##; s#/\$##" | sort -u || true
}
WANTED="$(for app in "$REL" ${WITH[@]+"${WITH[@]}"}; do libs_named_in "$DEST/$app"; done | sort -u)"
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

# Skies are megabytes each. Of the .hdr files in lib/ those stay whose name (without
# its _2k) stands in a script or page the apps reach by the names of modules.
if [[ -d "$DEST/lib" && -n "$(find "$DEST/lib" -name '*.hdr' -print -quit)" ]]; then
    declare -A REACHED=()
    QUEUE=()
    while IFS= read -r f; do QUEUE+=("$f"); done < <(for app in "$REL" ${WITH[@]+"${WITH[@]}"}; do find "$DEST/$app" -type f \( -name '*.js' -o -name '*.html' -o -name '*.json' \); done)
    while (( ${#QUEUE[@]} )); do
        f="${QUEUE[0]}"
        QUEUE=("${QUEUE[@]:1}")
        [[ -z "${REACHED[$f]:-}" ]] || continue
        REACHED[$f]=1
        while IFS= read -r to; do
            case "$to" in
                /lib/*) to="$DEST$to" ;;
                ./* | ../*) to="$(dirname "$f")/$to" ;;
                *) continue ;;
            esac
            [[ -f "$to" ]] && QUEUE+=("$(realpath "$to")")
        done < <(grep -ohE "[\"'\`](/lib/|\.\.?/)[A-Za-z0-9_./-]+\.js" "$f" | cut -c2- | sort -u)
    done
    while IFS= read -r sky; do
        name="$(basename "$sky" .hdr | sed -E 's/_[0-9]+k$//')"
        grep -qF -- "$name" "${!REACHED[@]}" || rm "$sky"
    done < <(find "$DEST/lib" -name '*.hdr')
fi

UPDATE=""
if [[ -n "$URL" ]]; then
    ID="$(grep -m1 -oE '"id" *: *"[^"]+"' "$APP/bro.json" | cut -d'"' -f4)" || fail "the app has no id"
    UPDATE=", \"update\": { \"app\": \"$ID\", \"url\": \"$URL\", \"key\": \"$KEY\" }"
fi
[[ -d "$DEST/lib" ]] && LIB=', "lib": "lib"' || LIB=""
printf '{ "title": "%s", "default_app": "%s"%s%s }\n' "$NAME" "$REL" "$LIB" "$UPDATE" > "$DEST/bro.json"
[[ -n "$README" ]] && cp "$README" "$TOP/README.txt"

# --- The zip ----------------------------------------------------------------
[[ -z "$ZIP" ]] || (cd "$OUT" && /c/Windows/System32/tar.exe -a -cf "$NAME.zip" "$NAME")
du -sh "$TOP"*
