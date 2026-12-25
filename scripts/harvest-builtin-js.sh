#!/usr/bin/env bash
# Two-stage PGO driver for bro's bronze-compiled built-in JS modules
# (src/bronze_host/CMakeLists.txt: bro_bronze_js).
#
# Stage 1 compiles bro_bronze_js with -DBRO_JS_HARVEST_DIR=<tmp_dir> so each
# built-in module records inline-cache & counter evidence, then runs training
# workloads through bro-headless and merges every run's <module>.tfb via
# `bronze merge-feedback` into <out_dir> (default: src/bronze_host/js/profiles)
# so sequential runs accumulate instead of overwriting one another.
# Stage 2 reconfigures with -DBRO_JS_HARVEST_DIR="" -DBRO_JS_PROFILE_DIR=<out_dir>
# and rebuilds bro_bronze_js with --feedback-in.
#
# Pass --smoke-only to verify --emit-obj --harvest-out + --feedback-in directly
# with the bronze compiler on geometry.js without reconfiguring the full build.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
OUT_DIR="${OUT_DIR:-$ROOT/src/bronze_host/js/profiles}"
SMOKE_ONLY=0

for arg in "$@"; do
    case "$arg" in
        --smoke-only) SMOKE_ONLY=1 ;;
        --help|-h)
            echo "usage: $0 [--smoke-only] [out_dir]"
            exit 0
            ;;
        *) OUT_DIR="$arg" ;;
    esac
done

mkdir -p "$OUT_DIR"

find_bronze() {
    if [[ -n "${BRONZE:-}" && -x "${BRONZE}" ]]; then echo "$BRONZE"; return; fi
    for cand in \
        "$BUILD_DIR/bronze" \
        "$BUILD_DIR/_deps/bronze-build/src/cli/bronze" \
        "$ROOT/../bronze/build/src/cli/bronze" \
        "$ROOT/../bronze/build/bronze"; do
        if [[ -x "$cand" ]]; then echo "$cand"; return; fi
    done
    command -v bronze || true
}

if [[ "$SMOKE_ONLY" == "1" ]]; then
    BRONZE="$(find_bronze)"
    if [[ -z "$BRONZE" || ! -x "$BRONZE" ]]; then
        echo "harvest-builtin-js: bronze binary not found" >&2
        exit 1
    fi
    TMP_OBJ="$(mktemp /tmp/bro_geom_XXXXXX.o)"
    trap 'rm -f "$TMP_OBJ"' EXIT
    "$BRONZE" build "$ROOT/src/bronze_host/js/geometry.js" \
        --emit-obj \
        --host-globals "$ROOT/src/bronze_host/js/module.globals" \
        --harvest-out "$OUT_DIR/geometry.tfb" \
        --entry-symbol=bro_geometry_main \
        -o "$TMP_OBJ"
    echo "harvest-builtin-js --smoke-only: emitted object with --harvest-out -> $OUT_DIR/geometry.tfb"
    exit 0
fi

HARVEST_TMP="$(mktemp -d /tmp/bro_js_harvest_XXXXXX)"
trap 'rm -rf "$HARVEST_TMP"' EXIT

echo "==> Stage 1: building bro-headless and bronze-cli with BRO_JS_HARVEST_DIR=$HARVEST_TMP"
cmake -S "$ROOT" -B "$BUILD_DIR" -DBRO_JS_HARVEST_DIR="$HARVEST_TMP" -DBRO_JS_PROFILE_DIR=""
cmake --build "$BUILD_DIR" --target bro-headless bronze-cli -j 4

BRONZE="$(find_bronze)"
if [[ -z "$BRONZE" || ! -x "$BRONZE" ]]; then
    echo "harvest-builtin-js: bronze binary not found after build" >&2
    exit 1
fi
HEADLESS="$BUILD_DIR/bro-headless"
if [[ ! -x "$HEADLESS" ]]; then
    echo "harvest-builtin-js: $HEADLESS not found" >&2
    exit 1
fi

merge_harvests() {
    shopt -s nullglob
    for tfb in "$HARVEST_TMP"/*.tfb; do
        local base
        base="$(basename "$tfb")"
        if [[ -f "$OUT_DIR/$base" ]]; then
            if "$BRONZE" merge-feedback "$OUT_DIR/$base.merged" "$OUT_DIR/$base" "$tfb" >/dev/null 2>&1; then
                mv "$OUT_DIR/$base.merged" "$OUT_DIR/$base"
            else
                rm -f "$OUT_DIR/$base.merged"
                cp "$tfb" "$OUT_DIR/$base"
            fi
        else
            cp "$tfb" "$OUT_DIR/$base"
        fi
        rm -f "$tfb"
    done
    shopt -u nullglob
}

rm -f "$OUT_DIR"/*.tfb

echo "==> Training built-in JS modules and merging per-run .tfb profiles into $OUT_DIR"
TRAIN_SCRIPTS=(
    "tests/dom/test_dom_events.js"
    "tests/dom/test_mutation_observer.js"
    "tests/dom/test_geometry.js"
    "tests/style/test_cssom.js"
    "tests/dom/test_intl.js"
    "tests/dom/test_clipboard.js"
    "tests/scene/test_scene_basic.js"
    "tests/workers/test_worker_basic.js"
    "tests/net/test_fetch.js"
)
APP="$ROOT/system/skeletons/blank"
for rel in "${TRAIN_SCRIPTS[@]}"; do
    script="$ROOT/$rel"
    [[ -f "$script" ]] || continue
    echo "  training: $rel"
    "$HEADLESS" "$APP" --test "$script" >/dev/null 2>&1 || true
    merge_harvests
done

# Fallback synthetic exercise covering geometry, observers, cssom, events, intl, attributes.
"$HEADLESS" --no-gpu "$APP" -e '
const d = document.createElement("div");
d.setAttribute("data-k", "v");
d.style.width = "120px";
d.style.height = "64px";
document.body.appendChild(d);
const mo = new MutationObserver(() => {});
mo.observe(d, { attributes: true, childList: true, subtree: true });
for (let i = 0; i < 600; i++) {
    d.setAttribute("data-i", String(i));
    const r = new DOMRect(i, i + 1, 10, 20);
    const m = new DOMMatrix().translate(r.x, r.y).scale(1.5);
    const p = new DOMPoint(1, 2).matrixTransform(m);
    if (p.x < -1e9) throw new Error("unreachable");
    const ev = new CustomEvent("tick", { detail: i, bubbles: true });
    d.dispatchEvent(ev);
}
mo.disconnect();
' >/dev/null 2>&1 || true
merge_harvests

echo "==> Stage 2: rebuilding bro_bronze_js with BRO_JS_PROFILE_DIR=$OUT_DIR"
cmake -S "$ROOT" -B "$BUILD_DIR" -DBRO_JS_HARVEST_DIR="" -DBRO_JS_PROFILE_DIR="$OUT_DIR"
cmake --build "$BUILD_DIR" --target bro_bronze_js -j 4
echo "Done: merged $(ls -1 "$OUT_DIR"/*.tfb 2>/dev/null | wc -l) PGO profile(s) in $OUT_DIR"
