#!/usr/bin/env bash
# Comprehensive self-test for scripts/verify-formal.sh --changed, --base, --dry-run, and --json.
# Operates solely on an isolated temporary 6-repo fixture; never modifies the real workspace.
# BRONZE: the bronze that reads the reports (check_report.js); else that of a build of bro's.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BRO_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
TMP_ROOT="$(mktemp -d)"
trap 'rm -rf "$TMP_ROOT"' EXIT

if [[ -z "${BRONZE:-}" ]]; then
    for b in "$BRO_DIR"/build*/bronze "$BRO_DIR"/build*/Release/bronze.exe; do
        if [[ -x "$b" && ( -z "${BRONZE:-}" || "$b" -nt "$BRONZE" ) ]]; then BRONZE="$b"; fi
    done
fi
if [[ ! -x "${BRONZE:-}" ]]; then
    echo "FAIL: no bronze to read the reports with: build bro's, or set BRONZE" >&2
    exit 1
fi

init_repo() {
    local d="$1"
    mkdir -p "$d"
    git -C "$d" init -q -b main
    git -C "$d" config user.email "test@bro.local"
    git -C "$d" config user.name "bro test"
    touch "$d/README.md"
    git -C "$d" add README.md
    git -C "$d" commit -q -m "init"
}

for r in brass bronze bro brokernel htmlayout broaudio; do
    init_repo "$TMP_ROOT/$r"
done

mkdir -p "$TMP_ROOT/bro/scripts"
cp "$BRO_DIR/scripts/verify-formal.sh" "$TMP_ROOT/bro/scripts/verify-formal.sh"
cp "$BRO_DIR/scripts/verify_formal_changed.sh" "$TMP_ROOT/bro/scripts/verify_formal_changed.sh"
cp "$BRO_DIR/scripts/verify_formal_steps.sh" "$TMP_ROOT/bro/scripts/verify_formal_steps.sh"
chmod +x "$TMP_ROOT/bro/scripts/verify-formal.sh"
git -C "$TMP_ROOT/bro" add scripts/verify-formal.sh scripts/verify_formal_changed.sh scripts/verify_formal_steps.sh
git -C "$TMP_ROOT/bro" commit -q -m "add verify-formal"

VF="$TMP_ROOT/bro/scripts/verify-formal.sh"

# check_json <report> <expression of JS, `d` the report> ...
check_json() {
    printf '%s' "$1" > "$TMP_ROOT/report.json"
    shift
    "$BRONZE" run "$SCRIPT_DIR/check_report.js" -- "$TMP_ROOT/report.json" "$@"
}

# 1. Clean workspace -> 0 repos selected, ok=true, valid JSON on stdout.
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "d.ok === true && d.mode === 'changed' && d.dryRun === true" \
    "same(d.selectedRepos, []) && d.runDocsCheck === false && same(d.extraBkShaders, [])"

# 2. Markdown-only change outside docs/ -> still 0 repos selected.
echo "readme edit" >> "$TMP_ROOT/bro/README.md"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, []) && d.runDocsCheck === false"
git -C "$TMP_ROOT/bro" checkout -- README.md

# 3. brass SPIR-V ISel edit -> selects brass + brokernel + bro.
mkdir -p "$TMP_ROOT/brass/src/target/spirv"
echo "// spirv edit" > "$TMP_ROOT/brass/src/target/spirv/spirv_isel_mem.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['brass', 'brokernel', 'bro'])"
rm -rf "$TMP_ROOT/brass/src"

# 4. brass core solver edit -> selects brass + bronze + bro + brokernel + broaudio.
mkdir -p "$TMP_ROOT/brass/src/verify"
echo "// bv edit" > "$TMP_ROOT/brass/src/verify/bv_solver.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['brass', 'bronze', 'bro', 'brokernel', 'broaudio'])"
rm -rf "$TMP_ROOT/brass/src"

# 5. bronze runtime/embed, brokernel src, broaudio src, and htmlayout src/tests routing.
mkdir -p "$TMP_ROOT/bronze/src/embed" "$TMP_ROOT/brokernel/src" "$TMP_ROOT/broaudio/src"
echo "// embed" > "$TMP_ROOT/bronze/src/embed/realm.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['bronze', 'bro'])"
rm -rf "$TMP_ROOT/bronze/src"

echo "// bk" > "$TMP_ROOT/brokernel/src/lower.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['brokernel', 'bro'])"
rm -rf "$TMP_ROOT/brokernel/src"

echo "// dsp" > "$TMP_ROOT/broaudio/src/synth.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['broaudio'])"
rm -rf "$TMP_ROOT/broaudio/src"

mkdir -p "$TMP_ROOT/htmlayout/src" "$TMP_ROOT/htmlayout/tests"
echo "// grid" > "$TMP_ROOT/htmlayout/src/grid.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['htmlayout', 'bro'])"
rm -f "$TMP_ROOT/htmlayout/src/grid.cpp"
echo "// test" > "$TMP_ROOT/htmlayout/tests/t.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['htmlayout'])"
rm -rf "$TMP_ROOT/htmlayout/src" "$TMP_ROOT/htmlayout/tests"

# 6. Virtual-module shader (import hook;), common shader, certified shader, standalone shader, tilecache shader, and docs.
mkdir -p "$TMP_ROOT/bro/docs" \
         "$TMP_ROOT/bro/src/scene/vulkan/shaders/common" \
         "$TMP_ROOT/bro/src/scene/vulkan/shaders/draw" \
         "$TMP_ROOT/bro/src/scene/vulkan/shaders/lighting" \
         "$TMP_ROOT/bro/src/tilecache"
echo "// api" > "$TMP_ROOT/bro/docs/verify-api.js"
printf "import scene;\nimport hook;\n" > "$TMP_ROOT/bro/src/scene/vulkan/shaders/draw/mesh_main.bk"
echo "// common" > "$TMP_ROOT/bro/src/scene/vulkan/shaders/common/scene.bk"
echo "// certified" > "$TMP_ROOT/bro/src/scene/vulkan/shaders/draw/depth_pyramid.bk"
echo "@compute fn c() {}" > "$TMP_ROOT/bro/src/scene/vulkan/shaders/lighting/light_cull.bk"
echo "module tiles;" > "$TMP_ROOT/bro/src/tilecache/tiles.bk"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['bro', 'brokernel']) && d.runDocsCheck === true" \
    "d.extraBkShaders.length === 2" \
    "d.extraBkShaders.some((p) => p.endsWith('lighting/light_cull.bk'))" \
    "d.extraBkShaders.some((p) => p.endsWith('tilecache/tiles.bk'))"

# 6b. --changed --repo brokernel still detects bro .bk shaders; --changed --repo bro keeps extraBkShaders + filters reasons.
out="$("$VF" --changed --repo brokernel --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['brokernel']) && d.extraBkShaders.length === 2" \
    "d.reasons.every((r) => r.includes('-> brokernel') || r.includes('extra-bk'))"
out="$("$VF" --changed --repo bro --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['bro']) && d.runDocsCheck === true && d.extraBkShaders.length === 2"
rm -rf "$TMP_ROOT/bro/docs" "$TMP_ROOT/bro/src"

# 6c. src/gfx/shaders/*.bk routing (draw.bk routes to brokernel+extraBk; color.bk pulls draw.bk & filter.bk too).
mkdir -p "$TMP_ROOT/bro/src/gfx/shaders"
echo "// color" > "$TMP_ROOT/bro/src/gfx/shaders/color.bk"
echo "// draw" > "$TMP_ROOT/bro/src/gfx/shaders/draw.bk"
echo "// filter" > "$TMP_ROOT/bro/src/gfx/shaders/filter.bk"
git -C "$TMP_ROOT/bro" add src/gfx/shaders/color.bk src/gfx/shaders/draw.bk src/gfx/shaders/filter.bk
git -C "$TMP_ROOT/bro" commit -q -m "add gfx shaders"
echo "// edit draw" >> "$TMP_ROOT/bro/src/gfx/shaders/draw.bk"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['brokernel']) && d.extraBkShaders.length === 1" \
    "d.extraBkShaders[0].endsWith('src/gfx/shaders/draw.bk')"
git -C "$TMP_ROOT/bro" checkout -- src/gfx/shaders/draw.bk
echo "// edit color" >> "$TMP_ROOT/bro/src/gfx/shaders/color.bk"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['brokernel']) && d.extraBkShaders.length === 3" \
    "d.extraBkShaders.some((p) => p.endsWith('src/gfx/shaders/color.bk'))" \
    "d.extraBkShaders.some((p) => p.endsWith('src/gfx/shaders/draw.bk'))" \
    "d.extraBkShaders.some((p) => p.endsWith('src/gfx/shaders/filter.bk'))"
git -C "$TMP_ROOT/bro" reset --hard -q HEAD~1
rm -rf "$TMP_ROOT/bro/src"

# 7. Rename out of gated dir (--no-renames), nested CMakeLists.txt, capabilities/host_permissions, spaces & non-ASCII paths.
mkdir -p "$TMP_ROOT/bro/src/render" "$TMP_ROOT/bro/src/engine" "$TMP_ROOT/bro/src/bronze_host" "$TMP_ROOT/bro/notes"
echo "// r" > "$TMP_ROOT/bro/src/render/café file.cpp"
git -C "$TMP_ROOT/bro" add "src/render/café file.cpp"
git -C "$TMP_ROOT/bro" commit -q -m "add render file"
git -C "$TMP_ROOT/bro" mv "src/render/café file.cpp" "notes/moved.txt"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['bro'])"
git -C "$TMP_ROOT/bro" reset --hard -q HEAD

echo "// cap" > "$TMP_ROOT/bro/src/engine/capabilities.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['bro'])"
rm -f "$TMP_ROOT/bro/src/engine/capabilities.cpp"

# src/dynamics/*, engine_compositor*, dom_globals*, host_gc*, host_timers*, observers.js
mkdir -p "$TMP_ROOT/bro/src/dynamics" "$TMP_ROOT/bro/src/bronze_host/js"
for f in src/dynamics/world.cpp src/engine/engine_compositor.cpp src/bronze_host/dom_globals.cpp \
         src/bronze_host/host_gc.cpp src/bronze_host/host_node_sweep.cpp src/bronze_host/js/observers.js; do
    echo "// edit" > "$TMP_ROOT/bro/$f"
    out="$("$VF" --changed --dry-run --json)"
    check_json "$out" "same(d.selectedRepos, ['bro'])"
    rm -f "$TMP_ROOT/bro/$f"
done

echo "# cmake" > "$TMP_ROOT/bro/src/bronze_host/CMakeLists.txt"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['bro'])"
rm -rf "$TMP_ROOT/bro/src" "$TMP_ROOT/bro/notes"
git -C "$TMP_ROOT/bro" checkout -- .

# 8. --base committed diff + uncommitted staged change + exact exit 2 with empty stdout on bad ref.
mkdir -p "$TMP_ROOT/bro/src/bronze_host"
echo "// host_verify" > "$TMP_ROOT/bro/src/bronze_host/host_verify_formal.cpp"
git -C "$TMP_ROOT/bro" add src/bronze_host/host_verify_formal.cpp
git -C "$TMP_ROOT/bro" commit -q -m "touch host_verify"
out="$("$VF" --base HEAD~1 --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['bro', 'bronze']) && d.mode === 'changed'"
out="$("$VF" --base HEAD~1 --repo bro --dry-run --json)"
check_json "$out" "same(d.selectedRepos, ['bro']) && d.reasons.every((r) => r.split(' -> ')[1] === 'bro')"

set +e
bad_out="$("$VF" --base nonexistent_ref_xyz --dry-run --json 2>/dev/null)"
bad_rc=$?
set -e
if [[ "$bad_rc" -ne 2 || -n "$bad_out" ]]; then
    echo "FAIL: expected exit 2 and empty stdout for nonexistent --base ref (got rc=$bad_rc out='$bad_out')" >&2
    exit 1
fi

# 9. Human-readable --dry-run output.
dry_txt="$("$VF" --base HEAD~1 --dry-run)"
grep -Fq "verify-formal dry-run:" <<<"$dry_txt"

# What stands in for htmlayout's gate: the script on stdin.
FAKE_HTML_BUILD="$TMP_ROOT/fake_html_build"
GATE="$FAKE_HTML_BUILD/tests/htmlayout_incremental_oracle_test"
mkdir -p "$FAKE_HTML_BUILD/tests"
fake_gate() {
    cat > "$GATE"
    chmod +x "$GATE"
}
# Runs it, its report in $out; fails unless it ends with $1. It leaves nothing behind in TMPDIR.
ISO_TMP="$TMP_ROOT/iso_tmp"
mkdir -p "$ISO_TMP"
run_gate() {
    local want="$1" build="${2:-$FAKE_HTML_BUILD}" rc=0
    out="$(TMPDIR="$ISO_TMP" "$VF" --repo htmlayout --htmlayout-build "$build" --json 2>/dev/null)" || rc=$?
    if [[ "$rc" -ne "$want" ]]; then
        echo "FAIL: expected exit $want, got $rc: $out" >&2
        exit 1
    fi
    if [[ -n "$(ls -A "$ISO_TMP")" ]]; then
        echo "FAIL: left behind in TMPDIR: $(ls -A "$ISO_TMP")" >&2
        exit 1
    fi
}

# 10. A gate that passes; one that fails with quotes, control characters and bytes that are no UTF-8.
fake_gate <<'SH'
#!/usr/bin/env bash
printf 'ok "line"\n'
SH
run_gate 0
check_json "$out" "d.ok === true && d.passed === 1 && d.failed === 0 && d.results.length === 1" \
    "d.results[0].status === 'pass' && d.results[0].counterexamples.length === 0 && d.counterexamples.length === 0"

fake_gate <<'SH'
#!/usr/bin/env bash
printf 'bad "quote" \\ slash\t\x80\xff\n'
exit 1
SH
run_gate 1
check_json "$out" "d.ok === false && d.passed === 0 && d.failed === 1 && d.results[0].status === 'fail'" \
    "d.results[0].error === 'bad \"quote\" \\\\ slash\\t'" \
    "d.counterexamples.length === 1 && d.counterexamples[0].source === 'log' && d.counterexamples[0].summary.includes('quote')"

# 11. A build that cannot be made still gives a report, and exit 1.
run_gate 1 "$TMP_ROOT/unconfigured_build"
check_json "$out" "d.ok === false && d.failed === 1 && d.results[0].name === 'htmlayout/build'" \
    "d.results[0].error.includes('not configured') && d.counterexamples[0].summary.includes('not configured')"

# 12. json_escape_bash: quotes, backslashes and control characters.
bash_esc="$(bash -c 'source "$1"; json_escape_bash "$2"' _ "$BRO_DIR/scripts/verify_formal_changed.sh" $'a"b\\c\td\ne\bf\fg')"
check_json "$bash_esc" "d === 'a\"b\\\\c\\td\\ne\\bf\\fg'"

# 13. run_docs_catalog_check works when invoked from outside BRO_DIR (e.g. /tmp).
FAKE_BRO_BUILD="$TMP_ROOT/fake_bro_build"
mkdir -p "$FAKE_BRO_BUILD"
cat > "$FAKE_BRO_BUILD/bronze" <<'SH'
#!/usr/bin/env bash
if [[ ! -d "$PWD/docs" ]]; then
    echo "missing docs in PWD=$PWD" >&2
    exit 1
fi
exit 0
SH
chmod +x "$FAKE_BRO_BUILD/bronze"
mkdir -p "$TMP_ROOT/bro/docs"
echo "// api" > "$TMP_ROOT/bro/docs/test-api.js"
out="$(cd /tmp && "$VF" --changed --bro-build "$FAKE_BRO_BUILD" --json 2>/dev/null)"
check_json "$out" "d.ok === true && d.runDocsCheck === true && d.passed === 1"

# 14. Counterexamples a gate tells of: far down a long log with NULs in it, after a
#     logger's timestamp and before its colour's end, one told twice, and only those.
fake_gate <<'SH'
#!/usr/bin/env bash
yes 'PASS filler line' | head -n 40000
printf 'binary\0noise\n'
echo 'CHECK failed: this is said in words too'
echo 'FORMAL_COUNTEREXAMPLE_JSON: {"kind":"layout-overflow","summary":"toolbar \"A\" overflows by 18px","selector":"#toolbar","counterexampleWidth":360}'
echo 'FORMAL_COUNTEREXAMPLE_JSON: {"kind":"layout-overflow","summary":"toolbar \"A\" overflows by 18px","selector":"#toolbar","counterexampleWidth":360}'
printf '[01:02:03.004] [ERROR] FORMAL_COUNTEREXAMPLE_JSON: {"kind":"tail","summary":"last","witness":{"x":5}}\033[0m\n'
exit 1
SH
run_gate 1
check_json "$out" "d.counterexamples.length === 2" \
    "d.counterexamples.every((c) => c.source === 'structured' && c.gate === 'htmlayout/htmlayout_incremental_oracle_test')" \
    "d.counterexamples[0].kind === 'layout-overflow' && d.counterexamples[0].counterexampleWidth === 360" \
    "d.counterexamples[0].summary === 'toolbar \"A\" overflows by 18px'" \
    "d.counterexamples[1].kind === 'tail' && d.counterexamples[1].witness.x === 5" \
    "JSON.stringify(d.results[0].counterexamples) === JSON.stringify(d.counterexamples)"

# 15. No more than 32 of them.
fake_gate <<'SH'
#!/usr/bin/env bash
for i in {1..50}; do echo "FORMAL_COUNTEREXAMPLE_JSON: {\"kind\":\"many\",\"summary\":\"no $i\"}"; done
exit 1
SH
run_gate 1
check_json "$out" "d.counterexamples.length === 32 && d.counterexamples[31].summary === 'no 32'"

# 16. A gate that tells of none: the first line that speaks of a failure; or its last; or none at all.
fake_gate <<'SH'
#!/usr/bin/env bash
echo 'compiling'
echo 'src/render/damage.cpp:492:13: error: undeclared identifier'
echo '1 error generated.'
exit 1
SH
run_gate 1
check_json "$out" "d.counterexamples.length === 1 && d.counterexamples[0].kind === 'gate-failure'" \
    "d.counterexamples[0].summary === 'src/render/damage.cpp:492:13: error: undeclared identifier'"
fake_gate <<'SH'
#!/usr/bin/env bash
printf 'one\ntwo\n\n'
exit 1
SH
run_gate 1
check_json "$out" "d.counterexamples[0].summary === 'two'"
fake_gate <<'SH'
#!/usr/bin/env bash
exit 1
SH
run_gate 1
check_json "$out" "d.counterexamples.length === 1 && d.counterexamples[0].summary === ''"

# 17. verify_extra_bk_shader appends color.bk AFTER draw.bk (matching src/gfx/gpu.cpp),
#     preserves the draw.bk basename without GNU mktemp extensions, and leaks no temp files.
rm -rf "$TMP_ROOT/bro/docs"
FAKE_BK_BUILD="$TMP_ROOT/fake_bk_build"
mkdir -p "$FAKE_BK_BUILD" "$TMP_ROOT/bro/src/gfx/shaders"
cat > "$FAKE_BK_BUILD/brokernel-check" <<'SH'
#!/usr/bin/env bash
last="${@: -1}"
if [[ "$(basename "$last")" != "draw.bk" ]]; then
    echo "expected basename draw.bk, got $last" >&2
    exit 1
fi
first_line="$(head -n 1 "$last")"
second_line="$(sed -n '2p' "$last")"
if [[ "$first_line" != "// DRAW_FIRST" || "$second_line" != "// COLOR_SECOND" ]]; then
    echo "wrong concatenation order: '$first_line' / '$second_line'" >&2
    exit 1
fi
exit 0
SH
chmod +x "$FAKE_BK_BUILD/brokernel-check"
printf '// COLOR_SECOND\n' > "$TMP_ROOT/bro/src/gfx/shaders/color.bk"
printf '// DRAW_FIRST\n' > "$TMP_ROOT/bro/src/gfx/shaders/draw.bk"
git -C "$TMP_ROOT/bro" add src/gfx/shaders/color.bk
git -C "$TMP_ROOT/bro" commit -q -m "add color.bk"
out="$(TMPDIR="$ISO_TMP" "$VF" --changed --brokernel-build "$FAKE_BK_BUILD" --json 2>/dev/null)" || true
if [[ -n "$(ls -A "$ISO_TMP")" ]]; then
    echo "FAIL: verify_extra_bk_shader left behind in TMPDIR: $(ls -A "$ISO_TMP")" >&2
    exit 1
fi
check_json "$out" \
    "d.extraBkShaders.length === 1" \
    "d.results.some((r) => r.name === 'brokernel/changed shader src/gfx/shaders/draw.bk' && r.status === 'pass')"

echo "PASS test_verify_formal_changed.sh (17/17 checks)"
