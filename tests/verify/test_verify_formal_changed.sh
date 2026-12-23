#!/usr/bin/env bash
# Comprehensive self-test for scripts/verify-formal.sh --changed, --base, --dry-run, and --json.
# Operates solely on an isolated temporary 6-repo fixture; never modifies the real workspace.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BRO_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
TMP_ROOT="$(mktemp -d)"
trap 'rm -rf "$TMP_ROOT"' EXIT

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
cp "$BRO_DIR/scripts/verify_formal_extract.py" "$TMP_ROOT/bro/scripts/verify_formal_extract.py"
chmod +x "$TMP_ROOT/bro/scripts/verify-formal.sh" "$TMP_ROOT/bro/scripts/verify_formal_extract.py"
git -C "$TMP_ROOT/bro" add scripts/verify-formal.sh scripts/verify_formal_changed.sh scripts/verify_formal_extract.py
git -C "$TMP_ROOT/bro" commit -q -m "add verify-formal"

VF="$TMP_ROOT/bro/scripts/verify-formal.sh"

check_json() {
    local json_text="$1"
    local expr="$2"
    python3 -c '
import json, sys
expr = sys.argv[2]
d = json.loads(sys.argv[1])
if not eval(expr, {"d": d}):
    raise SystemExit(f"Assertion failed: {expr} on {d}")
' "$json_text" "$expr"
}

# 1. Clean workspace -> 0 repos selected, ok=true, valid JSON on stdout.
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "d['ok'] is True and d['mode'] == 'changed' and d['dryRun'] is True and d['selectedRepos'] == [] and d['runDocsCheck'] is False and d['extraBkShaders'] == []"

# 2. Markdown-only change outside docs/ -> still 0 repos selected.
echo "doc edit" >> "$TMP_ROOT/bro/README.md"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "d['selectedRepos'] == [] and d['runDocsCheck'] is False"
git -C "$TMP_ROOT/bro" checkout -- README.md

# 3. brass SPIR-V ISel edit -> selects brass + brokernel + bro.
mkdir -p "$TMP_ROOT/brass/src/target/spirv"
echo "// spirv edit" > "$TMP_ROOT/brass/src/target/spirv/spirv_isel_mem.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "set(d['selectedRepos']) == {'brass', 'brokernel', 'bro'}"
rm -rf "$TMP_ROOT/brass/src"

# 4. brass core solver edit -> selects brass + bronze + bro + brokernel + broaudio.
mkdir -p "$TMP_ROOT/brass/src/verify"
echo "// bv edit" > "$TMP_ROOT/brass/src/verify/bv_solver.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "set(d['selectedRepos']) == {'brass', 'bronze', 'bro', 'brokernel', 'broaudio'}"
rm -rf "$TMP_ROOT/brass/src"

# 5. bronze runtime/embed, brokernel src, broaudio src, and htmlayout src/tests routing.
mkdir -p "$TMP_ROOT/bronze/src/embed" "$TMP_ROOT/brokernel/src" "$TMP_ROOT/broaudio/src"
echo "// embed" > "$TMP_ROOT/bronze/src/embed/realm.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "set(d['selectedRepos']) == {'bronze', 'bro'}"
rm -rf "$TMP_ROOT/bronze/src"

echo "// bk" > "$TMP_ROOT/brokernel/src/lower.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "set(d['selectedRepos']) == {'brokernel', 'bro'}"
rm -rf "$TMP_ROOT/brokernel/src"

echo "// dsp" > "$TMP_ROOT/broaudio/src/synth.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "d['selectedRepos'] == ['broaudio']"
rm -rf "$TMP_ROOT/broaudio/src"

mkdir -p "$TMP_ROOT/htmlayout/src" "$TMP_ROOT/htmlayout/tests"
echo "// grid" > "$TMP_ROOT/htmlayout/src/grid.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "set(d['selectedRepos']) == {'htmlayout', 'bro'}"
rm -f "$TMP_ROOT/htmlayout/src/grid.cpp"
echo "// test" > "$TMP_ROOT/htmlayout/tests/t.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "d['selectedRepos'] == ['htmlayout']"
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
check_json "$out" "set(d['selectedRepos']) == {'bro', 'brokernel'} and d['runDocsCheck'] is True and len(d['extraBkShaders']) == 2 and any(p.endswith('lighting/light_cull.bk') for p in d['extraBkShaders']) and any(p.endswith('tilecache/tiles.bk') for p in d['extraBkShaders']) and not any('mesh_main' in p for p in d['extraBkShaders'])"

# 6b. --changed --repo brokernel still detects bro .bk shaders; --changed --repo bro keeps extraBkShaders + filters reasons.
out="$("$VF" --changed --repo brokernel --dry-run --json)"
check_json "$out" "d['selectedRepos'] == ['brokernel'] and len(d['extraBkShaders']) == 2 and all('-> brokernel' in r or 'extra-bk' in r for r in d['reasons'])"
out="$("$VF" --changed --repo bro --dry-run --json)"
check_json "$out" "d['selectedRepos'] == ['bro'] and d['runDocsCheck'] is True and len(d['extraBkShaders']) == 2"
rm -rf "$TMP_ROOT/bro/docs" "$TMP_ROOT/bro/src"

# 7. Rename out of gated dir (--no-renames), nested CMakeLists.txt, capabilities/host_permissions, spaces & non-ASCII paths.
mkdir -p "$TMP_ROOT/bro/src/render" "$TMP_ROOT/bro/src/engine" "$TMP_ROOT/bro/src/bronze_host" "$TMP_ROOT/bro/notes"
echo "// r" > "$TMP_ROOT/bro/src/render/café file.cpp"
git -C "$TMP_ROOT/bro" add "src/render/café file.cpp"
git -C "$TMP_ROOT/bro" commit -q -m "add render file"
git -C "$TMP_ROOT/bro" mv "src/render/café file.cpp" "notes/moved.txt"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "d['selectedRepos'] == ['bro']"
git -C "$TMP_ROOT/bro" reset --hard -q HEAD

echo "// cap" > "$TMP_ROOT/bro/src/engine/capabilities.cpp"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "d['selectedRepos'] == ['bro']"
rm -f "$TMP_ROOT/bro/src/engine/capabilities.cpp"

# M47 & M48 routed paths: src/dynamics/*, engine_compositor*, dom_globals*, host_gc*, host_timers*, observers.js
mkdir -p "$TMP_ROOT/bro/src/dynamics" "$TMP_ROOT/bro/src/bronze_host/js"
for f in src/dynamics/world.cpp src/engine/engine_compositor.cpp src/bronze_host/dom_globals.cpp \
         src/bronze_host/host_gc.cpp src/bronze_host/host_node_sweep.cpp src/bronze_host/js/observers.js; do
    echo "// edit" > "$TMP_ROOT/bro/$f"
    out="$("$VF" --changed --dry-run --json)"
    check_json "$out" "d['selectedRepos'] == ['bro']"
    rm -f "$TMP_ROOT/bro/$f"
done

echo "# cmake" > "$TMP_ROOT/bro/src/bronze_host/CMakeLists.txt"
out="$("$VF" --changed --dry-run --json)"
check_json "$out" "d['selectedRepos'] == ['bro']"
rm -rf "$TMP_ROOT/bro/src" "$TMP_ROOT/bro/notes"
git -C "$TMP_ROOT/bro" checkout -- .

# 8. --base committed diff + uncommitted staged change + exact exit 2 with empty stdout on bad ref.
mkdir -p "$TMP_ROOT/bro/src/bronze_host"
echo "// host_verify" > "$TMP_ROOT/bro/src/bronze_host/host_verify_formal.cpp"
git -C "$TMP_ROOT/bro" add src/bronze_host/host_verify_formal.cpp
git -C "$TMP_ROOT/bro" commit -q -m "touch host_verify"
out="$("$VF" --base HEAD~1 --dry-run --json)"
check_json "$out" "set(d['selectedRepos']) == {'bro', 'bronze'} and d['mode'] == 'changed'"
out="$("$VF" --base HEAD~1 --repo bro --dry-run --json)"
check_json "$out" "d['selectedRepos'] == ['bro'] and all(r.split(' -> ')[1] == 'bro' for r in d['reasons'])"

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

# 10. Non-dry-run --json execution: pass + fail with quotes/newlines/truncated UTF-8 + missing CMakeCache build error.
FAKE_HTML_BUILD="$TMP_ROOT/fake_html_build"
mkdir -p "$FAKE_HTML_BUILD/tests"
cat > "$FAKE_HTML_BUILD/tests/htmlayout_incremental_oracle_test" <<'SH'
#!/usr/bin/env bash
printf 'ok "line"\n'
exit 0
SH
chmod +x "$FAKE_HTML_BUILD/tests/htmlayout_incremental_oracle_test"
out="$("$VF" --repo htmlayout --htmlayout-build "$FAKE_HTML_BUILD" --json 2>/dev/null)"
check_json "$out" "d['ok'] is True and d['passed'] == 1 and d['failed'] == 0 and len(d['results']) == 1 and d['results'][0]['status'] == 'pass' and d['results'][0]['counterexamples'] == [] and d['counterexamples'] == []"

cat > "$FAKE_HTML_BUILD/tests/htmlayout_incremental_oracle_test" <<'SH'
#!/usr/bin/env bash
printf 'bad "quote" \\ slash\t\x80\xff\n'
exit 1
SH
chmod +x "$FAKE_HTML_BUILD/tests/htmlayout_incremental_oracle_test"
set +e
out="$("$VF" --repo htmlayout --htmlayout-build "$FAKE_HTML_BUILD" --json 2>/dev/null)"
fail_rc=$?
set -e
if [[ "$fail_rc" -ne 1 ]]; then
    echo "FAIL: expected exit 1 on failing gate, got $fail_rc" >&2
    exit 1
fi
check_json "$out" "d['ok'] is False and d['passed'] == 0 and d['failed'] == 1 and d['results'][0]['status'] == 'fail' and 'quote' in d['results'][0]['error'] and len(d['results'][0]['counterexamples']) == 1 and d['results'][0]['counterexamples'][0]['source'] == 'fallback'"

# 11. ensure_targets build failure in --json mode still emits valid JSON (ok=false, non-empty results) and exits 1.
set +e
out="$("$VF" --repo htmlayout --htmlayout-build "$TMP_ROOT/unconfigured_build" --json 2>/dev/null)"
bld_rc=$?
set -e
if [[ "$bld_rc" -ne 1 ]]; then
    echo "FAIL: expected exit 1 on unconfigured build dir, got $bld_rc" >&2
    exit 1
fi
check_json "$out" "d['ok'] is False and d['failed'] == 1 and d['results'][0]['name'] == 'htmlayout/build' and 'not configured' in d['results'][0]['error']"

# 12. Pure-bash json_escape_bash fallback handles quotes, backslashes, control chars, and invalid UTF-8 bytes.
bash_esc="$(bash -c 'source "$1"; json_escape_bash "$2"' _ "$BRO_DIR/scripts/verify_formal_changed.sh" $'a"b\\c\td\ne\bf\fg')"
check_json "$bash_esc" "d == 'a\"b\\\\c\\td\\ne\\bf\\fg'"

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
check_json "$out" "d['ok'] is True and d['runDocsCheck'] is True and d['passed'] == 1"

# 14. Structured counterexamples: native FORMAL_COUNTEREXAMPLE_JSON past 4 KB truncation boundary!
cat > "$FAKE_HTML_BUILD/tests/htmlayout_incremental_oracle_test" <<'SH'
#!/usr/bin/env bash
python3 -c 'print("padding " * 700)'
echo 'FORMAL_COUNTEREXAMPLE_JSON: {"kind":"layout-overflow","selector":"#toolbar","counterexampleWidth":360,"summary":"toolbar overflows by 18px at 360px"}'
exit 1
SH
chmod +x "$FAKE_HTML_BUILD/tests/htmlayout_incremental_oracle_test"
set +e
out="$("$VF" --repo htmlayout --htmlayout-build "$FAKE_HTML_BUILD" --json 2>/dev/null)"
rc14=$?
set -e
if [[ "$rc14" -ne 1 ]]; then echo "FAIL test 14: expected exit 1, got $rc14" >&2; exit 1; fi
check_json "$out" "d['ok'] is False and len(d['counterexamples']) == 1 and d['counterexamples'][0]['source'] == 'structured' and d['counterexamples'][0]['kind'] == 'layout-overflow' and d['counterexamples'][0]['selector'] == '#toolbar' and d['counterexamples'][0]['counterexampleWidth'] == 360 and d['counterexamples'][0]['gate'] == 'htmlayout/htmlayout_incremental_oracle_test' and d['results'][0]['counterexamples'] == d['counterexamples']"

# 15. Structured counterexamples: C++ oracle FAIL [suite], ASSERTION FAILED + JS stack, SMT witness, compile error, & embedded bro.verify JSON.
cat > "$FAKE_HTML_BUILD/tests/htmlayout_incremental_oracle_test" <<'SH'
#!/usr/bin/env bash
echo 'FAIL [damage_compositor_oracle]: S3 C1a clip mismatch (scale=2, diffPixels=14)'
echo 'ASSERTION FAILED: layout check failed {"status":"COUNTEREXAMPLE","violations":[{"kind":"overflow","counterexampleWidth":412,"itemIndex":2,"message":"item 2 overflows at 412px"}]}'
echo '    at /app/test.js:88:12'
echo 'COUNTEREXAMPLE: x=5 discount=100'
echo 'src/render/damage.cpp:492:13: error: undeclared identifier'
exit 1
SH
chmod +x "$FAKE_HTML_BUILD/tests/htmlayout_incremental_oracle_test"
set +e
out="$("$VF" --repo htmlayout --htmlayout-build "$FAKE_HTML_BUILD" --json 2>/dev/null)"
rc15=$?
set -e
if [[ "$rc15" -ne 1 ]]; then echo "FAIL test 15: expected exit 1, got $rc15" >&2; exit 1; fi
python3 - "$out" <<'PY'
import json, sys
d = json.loads(sys.argv[1])
cexs = d['counterexamples']
kinds = {c['kind'] for c in cexs}
assert {'oracle-failure', 'layout:overflow', 'assertion-failure', 'counterexample', 'compile-error'}.issubset(kinds), kinds
ora = next(c for c in cexs if c['kind'] == 'oracle-failure')
assert ora['suite'] == 'damage_compositor_oracle' and ora['witness']['scale'] == 2 and ora['witness']['diffPixels'] == 14, ora
lay = next(c for c in cexs if c['kind'] == 'layout:overflow')
assert lay['counterexampleWidth'] == 412 and lay['itemIndex'] == 2, lay
asr = next(c for c in cexs if c['kind'] == 'assertion-failure')
assert asr['file'] == '/app/test.js' and asr['line'] == 88 and asr['column'] == 12, asr
smt = next(c for c in cexs if c['kind'] == 'counterexample')
assert smt['witness']['x'] == 5 and smt['witness']['discount'] == 100, smt
cmp = next(c for c in cexs if c['kind'] == 'compile-error')
assert cmp['file'] == 'src/render/damage.cpp' and cmp['line'] == 492 and cmp['column'] == 13, cmp
PY

# 16. C1 temp-dir cleanup, C2 >512 KB tail scanning, C3 NaN/huge-int/ANSI/NUL robustness,
#     M1 real 6-repo formats & bro.verify.* schemas, and M4 missing-helper bash fallback.
ISO_TMP="$TMP_ROOT/iso_tmp"
mkdir -p "$ISO_TMP"
cat > "$FAKE_HTML_BUILD/tests/htmlayout_incremental_oracle_test" <<'SH'
#!/usr/bin/env bash
python3 -c '
import sys
# Emit >600 KB padding + NUL bytes + malformed/NaN/huge-int native lines + valid tail native line with ANSI suffix
sys.stdout.buffer.write(b"PASS filler line\n" * 40000)
sys.stdout.buffer.write(b"binary\x00noise\n")
sys.stdout.buffer.write(b"FORMAL_COUNTEREXAMPLE_JSON: {\"kind\":\"bad_nan\",\"v\":NaN}\n")
sys.stdout.buffer.write(b"FORMAL_COUNTEREXAMPLE_JSON: {\"kind\":\"bad_int\",\"v\":" + b"9"*5000 + b"}\n")
sys.stdout.buffer.write(b"FORMAL_COUNTEREXAMPLE_JSON: {\"kind\":null,\"summary\":\"\"}\n")
sys.stdout.buffer.write(b"FORMAL_COUNTEREXAMPLE_JSON: {\"kind\":\"tail-cex\",\"width\":320,\"summary\":\"survived 600KB log\"}\x1b[0m trailing\n")
sys.stdout.buffer.write(b"brass-lrat-check: LRAT proof ended without deriving the empty clause\n")
sys.stdout.buffer.write(b"tests/foo.cpp:42: CHECK_EQ failed (got 1, want 2)\n")
sys.stdout.buffer.write(b"src/check/t.cpp:99: ERROR: CHECK( r.ok ) is NOT correct!\n")
sys.stdout.buffer.write(b"[FAIL] @my_fn il_pass: mismatch\n")
sys.stdout.buffer.write(b"CHECK FAILED (tests/spv.cpp:21): bundle.ok\n")
sys.stdout.buffer.write(b"shaders/sky.bk: verify failed for kernel '\''skybox_frag'\'': oob read\n")
sys.stdout.buffer.write(b"  FAIL tests/rt.cpp:55: q.push(x)\n")
sys.stdout.buffer.write(b"FAIL [dom-oracle] cascade_1: expected 260 got 320\n")
sys.stdout.buffer.write(b"Error: verifyLowering {\"ok\":false,\"functions\":[{\"name\":\"f_bad\",\"ok\":false,\"diagnostic\":\"div0\",\"counterexample\":{\"stage\":\"il_mir\",\"summary\":\"a=0\"}}]}\n")
sys.stdout.buffer.write(b"Error: verifyKernel {\"ok\":false,\"kernels\":[{\"name\":\"k_oob\",\"ok\":false,\"diagnostic\":\"oob store\"}]}\n")
sys.stdout.buffer.write(b"Error: verifyFrameGraph {\"ok\":false,\"hazards\":[{\"kind\":\"waw\",\"pass\":\"blur\",\"message\":\"missing barrier\"}]}\n")
sys.stdout.buffer.write(b"Error: verifyBundle {\"ok\":false,\"error\":\"manifest sha256 mismatch\",\"entries\":[]}\n")
'
exit 1
SH
chmod +x "$FAKE_HTML_BUILD/tests/htmlayout_incremental_oracle_test"
set +e
out="$(TMPDIR="$ISO_TMP" "$VF" --repo htmlayout --htmlayout-build "$FAKE_HTML_BUILD" --json 2>/dev/null)"
rc16=$?
set -e
if [[ "$rc16" -ne 1 ]]; then echo "FAIL test 16: expected exit 1, got $rc16" >&2; exit 1; fi
# C1 check: zero leaked temp files/dirs left inside ISO_TMP!
if [[ -n "$(ls -A "$ISO_TMP")" ]]; then
    echo "FAIL test 16 (C1): leaked temp entries in ISO_TMP: $(ls -A "$ISO_TMP")" >&2
    exit 1
fi
python3 - "$out" <<'PY'
import json, sys
# Strict RFC 8259 parse (reject NaN/Infinity!)
def no_nan(tok): raise ValueError(f"invalid JSON token: {tok}")
d = json.loads(sys.argv[1], parse_constant=no_nan)
cexs = d['counterexamples']
kinds = {c['kind'] for c in cexs}
assert 'tail-cex' in kinds, f"missing >600KB tail native cex: {kinds}"
assert 'lrat-proof-failure' in kinds, f"missing brass-lrat-check failure: {kinds}"
assert 'brokernel:verify' in kinds, f"missing brokernel diag: {kinds}"
assert 'lowering-failure' in kinds, f"missing lowering failure: {kinds}"
assert 'kernel-verify-failure' in kinds, f"missing verifyKernel failure: {kinds}"
assert 'framegraph:waw' in kinds, f"missing verifyFrameGraph hazard: {kinds}"
assert 'bundle-error' in kinds, f"missing manifest-level verifyBundle error: {kinds}"
assert 'oracle-failure' in kinds, f"missing dom-oracle failure: {kinds}"
assert any(c['kind'] == 'check-failure' and c.get('file') == 'tests/foo.cpp' and c.get('line') == 42 for c in cexs), cexs
assert any(c['kind'] == 'check-failure' and c.get('file') == 'src/check/t.cpp' and c.get('line') == 99 for c in cexs), cexs
assert any(c['kind'] == 'check-failure' and c.get('file') == 'tests/spv.cpp' and c.get('line') == 21 for c in cexs), cexs
assert any(c['kind'] == 'check-failure' and c.get('file') == 'tests/rt.cpp' and c.get('line') == 55 for c in cexs), cexs
# Validate kind/summary are always non-empty strings (m4)
for c in cexs:
    assert isinstance(c.get('kind'), str) and len(c['kind']) > 0, c
    assert isinstance(c.get('summary'), str) and len(c['summary']) > 0, c
PY

# 17. Missing verify_formal_extract.py falls back cleanly to bash JSON with valid JSON + warning (M4/m5).
mv "$TMP_ROOT/bro/scripts/verify_formal_extract.py" "$TMP_ROOT/bro/scripts/verify_formal_extract.py.bak"
set +e
out="$(TMPDIR="$ISO_TMP" "$VF" --repo htmlayout --htmlayout-build "$FAKE_HTML_BUILD" --json 2>/dev/null)"
rc17=$?
set -e
mv "$TMP_ROOT/bro/scripts/verify_formal_extract.py.bak" "$TMP_ROOT/bro/scripts/verify_formal_extract.py"
if [[ "$rc17" -ne 1 ]]; then echo "FAIL test 17: expected exit 1, got $rc17" >&2; exit 1; fi
if [[ -n "$(ls -A "$ISO_TMP")" ]]; then
    echo "FAIL test 17: leaked temp entries in ISO_TMP: $(ls -A "$ISO_TMP")" >&2
    exit 1
fi
check_json "$out" "d['ok'] is False and d['failed'] == 1 and d['counterexamples'] == [] and any('counterexample extraction unavailable' in w for w in d['warnings'])"

echo "PASS test_verify_formal_changed.sh (17/17 checks)"
