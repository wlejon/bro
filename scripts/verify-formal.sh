#!/usr/bin/env bash
# Ecosystem-wide fast formal verification gate for coding agents across:
#   brass, bronze, bro, brokernel, htmlayout, and broaudio.
# Always runs with BRASS_VERIFY_SAT_PROOFS=1 so every SAT/UNSAT certificate is
# independently re-checked. Default mode runs warm binaries, side by side
# (verify_formal_steps.sh), and builds any missing formal target.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BRO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
ECOSYSTEM_DIR="$(cd "$BRO_DIR/.." && pwd)"
BRASS_DIR="$ECOSYSTEM_DIR/brass"
BRONZE_DIR="$ECOSYSTEM_DIR/bronze"
BROKERNEL_DIR="$ECOSYSTEM_DIR/brokernel"
HTMLAYOUT_DIR="$ECOSYSTEM_DIR/htmlayout"
BROAUDIO_DIR="$ECOSYSTEM_DIR/broaudio"

REPO="all"
FORCE_BUILD=0
CHANGED_MODE=0
BASE_REF=""
JSON_OUT=0
DRY_RUN=0
JOBS="${BRO_COMPILE_JOBS:-4}"
STEP_JOBS="${BRO_VERIFY_JOBS:-}"
BRASS_BUILD=""
BRONZE_BUILD=""
BRO_BUILD=""
BROKERNEL_BUILD=""
HTMLAYOUT_BUILD=""
BROAUDIO_BUILD=""
CURRENT_TMP=""
ON_WINDOWS=0
case "${OSTYPE:-}" in msys*|cygwin*) ON_WINDOWS=1 ;; esac

# shellcheck source=scripts/verify_formal_changed.sh
source "$SCRIPT_DIR/verify_formal_changed.sh"
# shellcheck source=scripts/verify_formal_steps.sh
source "$SCRIPT_DIR/verify_formal_steps.sh"

cleanup_tmp() {
    if [[ -n "$CURRENT_TMP" && -f "$CURRENT_TMP" ]]; then
        rm -f "$CURRENT_TMP"
    fi
    cleanup_steps
    if [[ -n "${VK_LAYER_DIR:-}" && -d "$VK_LAYER_DIR" ]]; then
        rm -rf "$VK_LAYER_DIR"
    fi
}
trap cleanup_tmp EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

usage() {
    cat <<'EOF'
Usage: scripts/verify-formal.sh [options]

Fast deterministic formal verification gate across brass, bronze, bro, brokernel, htmlayout, and broaudio.
Always enforces BRASS_VERIFY_SAT_PROOFS=1.

Options:
  --repo <brass|bronze|bro|brokernel|htmlayout|broaudio|all>  Select repo(s) to verify (default: all)
  --changed                                         Auto-select affected gates from git diff across repos
  --base <ref>                                      Include committed diff since <ref>...HEAD (implies --changed)
  --dry-run                                         Print selected gates without running them
  --json                                            Emit machine-readable JSON report to stdout (logs to stderr)
  --build                                           Rebuild formal test targets before running
  --jobs <N>                                        Build parallelism (default: $BRO_COMPILE_JOBS or 4)
  --step-jobs <N>                                   Steps run at once (default: $BRO_VERIFY_JOBS or half the processors, at most 16)
  --brass-build <dir>                               Override brass build directory
  --bronze-build <dir>                              Override bronze build directory
  --bro-build <dir>                                 Override bro build directory
  --brokernel-build <dir>                           Override brokernel build directory
  --htmlayout-build <dir>                           Override htmlayout build directory
  --broaudio-build <dir>                            Override broaudio build directory
  -h, --help                                        Show this help
EOF
}

require_arg() {
    local opt="$1"
    local argc="$2"
    if [[ "$argc" -lt 2 ]]; then
        echo "verify-formal.sh: option '$opt' requires a value" >&2
        usage >&2
        exit 2
    fi
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --repo)            require_arg "$1" "$#"; REPO="$2"; shift 2 ;;
        --changed)         CHANGED_MODE=1; shift ;;
        --base)            require_arg "$1" "$#"; BASE_REF="$2"; CHANGED_MODE=1; shift 2 ;;
        --dry-run)         DRY_RUN=1; shift ;;
        --json)            JSON_OUT=1; shift ;;
        --build)           FORCE_BUILD=1; shift ;;
        --jobs)            require_arg "$1" "$#"; JOBS="$2"; shift 2 ;;
        --step-jobs)       require_arg "$1" "$#"; STEP_JOBS="$2"; shift 2 ;;
        --brass-build)     require_arg "$1" "$#"; BRASS_BUILD="$2"; shift 2 ;;
        --bronze-build)    require_arg "$1" "$#"; BRONZE_BUILD="$2"; shift 2 ;;
        --bro-build)       require_arg "$1" "$#"; BRO_BUILD="$2"; shift 2 ;;
        --brokernel-build) require_arg "$1" "$#"; BROKERNEL_BUILD="$2"; shift 2 ;;
        --htmlayout-build) require_arg "$1" "$#"; HTMLAYOUT_BUILD="$2"; shift 2 ;;
        --broaudio-build)  require_arg "$1" "$#"; BROAUDIO_BUILD="$2"; shift 2 ;;
        -h|--help)         usage; exit 0 ;;
        *)                 echo "verify-formal.sh: unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

case "$REPO" in
    brass|bronze|bro|brokernel|htmlayout|broaudio|all) ;;
    *) echo "verify-formal.sh: invalid --repo '$REPO' (expected brass|bronze|bro|brokernel|htmlayout|broaudio|all)" >&2; exit 2 ;;
esac

STEP_JOBS="${STEP_JOBS:-$(default_step_jobs)}"
if ! [[ "$STEP_JOBS" =~ ^[1-9][0-9]*$ ]]; then
    echo "verify-formal.sh: invalid --step-jobs '$STEP_JOBS' (expected positive integer)" >&2
    exit 2
fi
if ! [[ "$JOBS" =~ ^[1-9][0-9]*$ ]]; then
    echo "verify-formal.sh: invalid --jobs '$JOBS' (expected positive integer)" >&2
    exit 2
fi

# Where a build directory has a program: under Release/ with .exe when Visual
# Studio made it.
exe_in() {
    local path="$1/$2"
    if grep -q "^CMAKE_GENERATOR:INTERNAL=Visual Studio" "$1/CMakeCache.txt" 2>/dev/null; then
        path="$(dirname "$path")/Release/$(basename "$path").exe"
    fi
    echo "$path"
}

pick_build_dir() {
    local override="$1"; shift
    if [[ -n "$override" ]]; then
        echo "$override"
        return 0
    fi
    for cand in "$@"; do
        if [[ -f "$cand/CMakeCache.txt" ]]; then
            # A Ninja tree on Windows builds only from a developer prompt.
            if [[ "$ON_WINDOWS" -eq 1 ]] && grep -q '^CMAKE_GENERATOR:INTERNAL=Ninja' "$cand/CMakeCache.txt"; then
                continue
            fi
            echo "$cand"
            return 0
        fi
    done
    echo "$1"
}

BRASS_BUILD="$(pick_build_dir "$BRASS_BUILD" "$BRASS_DIR/build" "$BRASS_DIR/build-release" "$BRASS_DIR/build_vs")"
BRONZE_BUILD="$(pick_build_dir "$BRONZE_BUILD" "$BRONZE_DIR/build/dev" "$BRONZE_DIR/build" "$BRONZE_DIR/build/release")"
BRO_BUILD="$(pick_build_dir "$BRO_BUILD" "$BRO_DIR/build-release" "$BRO_DIR/build")"
BROKERNEL_BUILD="$(pick_build_dir "$BROKERNEL_BUILD" "$BROKERNEL_DIR/build" "$BROKERNEL_DIR/build-release")"
HTMLAYOUT_BUILD="$(pick_build_dir "$HTMLAYOUT_BUILD" "$HTMLAYOUT_DIR/build-release" "$HTMLAYOUT_DIR/build")"
BROAUDIO_BUILD="$(pick_build_dir "$BROAUDIO_BUILD" "$BROAUDIO_DIR/build" "$BROAUDIO_DIR/build-release")"

export BRASS_VERIFY_SAT_PROOFS=1

TOTAL_PASSED=0
TOTAL_FAILED=0
FAILED_NAMES=()

# Milliseconds: bash 5's own clock, else GNU date's %3N (BSD/macOS date prints
# a literal '...3N' for it, with exit 0), else whole seconds.
now_ms() {
    if [[ -n "${EPOCHREALTIME:-}" ]]; then
        local us="${EPOCHREALTIME/[.,]/}"
        echo "${us%???}"
        return 0
    fi
    local v=""
    v="$(date +%s%3N 2>/dev/null || true)"
    if [[ "$v" =~ ^[0-9]+$ ]]; then
        echo "$v"
        return 0
    fi
    echo $(( $(date +%s) * 1000 ))
}

ensure_targets() {
    local label="$1"; shift
    local build_dir="$1"; shift
    local hint="$1"; shift
    if [[ "$ON_WINDOWS" -eq 1 ]]; then hint="${hint/ -G Ninja -DCMAKE_BUILD_TYPE=Release/}"; fi
    local need_build="$FORCE_BUILD"
    local targets=()
    while [[ $# -gt 0 ]]; do
        local spec="$1"; shift
        local tgt="${spec%%:*}"
        local bin="${spec#*:}"
        targets+=("$tgt")
        if [[ ! -x "$bin" ]]; then
            need_build=1
        fi
    done
    if [[ "$need_build" -eq 1 ]]; then
        finish_steps   # (A program that runs cannot be written over on Windows.)
        local t0 t1 dt err_excerpt
        t0="$(now_ms)"
        if [[ ! -f "$build_dir/CMakeCache.txt" ]]; then
            local msg="verify-formal.sh: CMake build directory not configured: $build_dir"
            if [[ -n "$hint" ]]; then msg+=$'\n'"  hint: $hint"; fi
            printf "%s\n" "$msg" >&2
            TOTAL_FAILED=$((TOTAL_FAILED + 1))
            FAILED_NAMES+=("$label")
            RESULT_NAMES+=("$label")
            RESULT_STATUSES+=("fail")
            RESULT_DURATIONS+=(0)
            RESULT_ERRORS+=("$msg")
            RESULT_COUNTEREXAMPLES+=("$(gate_failure_json "$label" "$msg")")
            return 1
        fi
        CURRENT_TMP="$(mktemp)"
        if cmake --build "$build_dir" --config Release --target "${targets[@]}" -j "$JOBS" >"$CURRENT_TMP" 2>&1; then
            if [[ "$JSON_OUT" -eq 1 ]]; then
                cat "$CURRENT_TMP" >&2
            else
                cat "$CURRENT_TMP"
            fi
            rm -f "$CURRENT_TMP"
            CURRENT_TMP=""
            return 0
        else
            t1="$(now_ms)"
            dt=$((t1 - t0))
            cat "$CURRENT_TMP" >&2
            if [[ -n "$hint" ]]; then echo "  hint: $hint" >&2; fi
            err_excerpt="$(head -c 4000 "$CURRENT_TMP" || true)"
            RESULT_COUNTEREXAMPLES+=("$(counterexamples_of "$label" "$CURRENT_TMP")")
            rm -f "$CURRENT_TMP"
            CURRENT_TMP=""
            TOTAL_FAILED=$((TOTAL_FAILED + 1))
            FAILED_NAMES+=("$label")
            RESULT_NAMES+=("$label")
            RESULT_STATUSES+=("fail")
            RESULT_DURATIONS+=("$dt")
            RESULT_ERRORS+=("$err_excerpt")
            return 1
        fi
    fi
    return 0
}

# A module whose optimized code is proved the same through every stage, and its
# certificates read again by the C11 checker: one of `multi`, `loop`, `slp`.
verify_brass_proof_bundle() {
    local kind="$1" out="$2" mir stage
    case "$kind" in
    multi)   # Several functions, all 8 stages and the GC stack maps
        mir=$'module @verify_formal_multi\nfunc @arith_fold(%a: i64, %b: i64) -> i64 {\nbb0:\n  %c0 = iconst.i64 0\n  %x0 = add.i64 %a, %c0\n  %x1 = sub.i64 %x0, %b\n  %x2 = add.i64 %x1, %b\n  ret %x2\n}\nfunc @branch_opt(%a: i64, %b: i64) -> i64 {\nbb0:\n  %c0 = iconst.i64 0\n  %x0 = add.i64 %a, %c0\n  %x1 = add.i64 %a, %b\n  %x2 = add.i64 %x0, %b\n  %lt = slt.i64 %x1, %x2\n  br_if %lt, bb1, bb2\nbb1:\n  %d = sub.i64 %x1, %b\n  br bb3(%d)\nbb2:\n  %e = xor.i64 %x2, %a\n  br bb3(%e)\nbb3(%v: i64):\n  ret %v\n}\nfunc @mem_rle(%p: ptr, %v: i64) -> i64 {\nbb0:\n  store.i64 %p, 0, %v\n  %r1 = load.i64 %p, 0\n  %r2 = add.i64 %r1, %v\n  ret %r2\n}\n'
        printf "%s" "$mir" | "$(exe_in "$BRASS_BUILD" "tools/brass-opt")" - \
            --gvn --sccp --cfg-simplify --verify-passes --verify-isel --tv --tv-strict \
            --emit-full-proof-bundle="$out" -o /dev/null || return 1
        "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle --require-lrat "$out" || return 1
        for stage in mir_end_to_end x64_isel x64_regalloc x64_emit arm64_isel arm64_regalloc arm64_emit bytecode_emit; do
            if ! grep -Fq "\"stage\": \"$stage\"" "$out/manifest.json"; then
                echo "missing expected stage '$stage' in $out/manifest.json" >&2
                return 1
            fi
        done
        ;;
    loop)    # A loop, by induction
        mir=$'module @verify_formal_loop\nfunc @sum_loop(%n: i64) -> i64 {\nentry:\n  %z = iconst.i64 0\n  br header(%z, %z)\nheader(%i: i64, %acc: i64):\n  %cond = slt.i64 %i, %n\n  br_if %cond, body, exit\nbody:\n  %c0 = iconst.i64 0\n  %i0 = add.i64 %i, %c0\n  %acc2 = add.i64 %acc, %i0\n  %one = iconst.i64 1\n  %i2 = add.i64 %i, %one\n  br header(%i2, %acc2)\nexit:\n  ret %acc\n}\n'
        printf "%s" "$mir" | "$(exe_in "$BRASS_BUILD" "tools/brass-opt")" - \
            --gvn --sccp --cfg-simplify --tv --tv-strict \
            --emit-proof-bundle="$out" -o /dev/null || return 1
        "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle --require-lrat "$out" || return 1
        ;;
    slp)     # Vectorized code, all 8 stages and the GC stack maps
        mir=$'module @verify_formal_slp\nfunc @slp_fadd4(%a: ptr, %b: ptr, %out: ptr) -> i32 {\nentry:\n  %a0 = load.f32 %a, 0\n  %a1 = load.f32 %a, 4\n  %a2 = load.f32 %a, 8\n  %a3 = load.f32 %a, 12\n  %b0 = load.f32 %b, 0\n  %b1 = load.f32 %b, 4\n  %b2 = load.f32 %b, 8\n  %b3 = load.f32 %b, 12\n  %s0 = add.f32 %a0, %b0\n  %s1 = add.f32 %a1, %b1\n  %s2 = add.f32 %a2, %b2\n  %s3 = add.f32 %a3, %b3\n  store.f32 %out, 0, %s0\n  store.f32 %out, 4, %s1\n  store.f32 %out, 8, %s2\n  store.f32 %out, 12, %s3\n  %z = iconst.i32 0\n  ret %z\n}\n'
        printf "%s" "$mir" | "$(exe_in "$BRASS_BUILD" "tools/brass-opt")" - \
            --slp --gvn --emit-full-proof-bundle="$out" -o /dev/null || return 1
        "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle --require-lrat "$out" || return 1
        for stage in mir_end_to_end x64_isel x64_regalloc x64_emit arm64_isel arm64_regalloc arm64_emit bytecode_emit; do
            if ! grep -Fq "\"stage\": \"$stage\"" "$out/manifest.json"; then
                echo "missing expected stage '$stage' in $out/manifest.json" >&2
                return 1
            fi
        done
        ;;
    esac
}

run_brass() {
    log_info "=== brass formal gates ($BRASS_BUILD) ==="
    local tests=(
        test_formal_proof_core
        test_formal_vc_and_raw_bv
        test_formal_fp_bitblast
        test_formal_mir_and_bitblast
        test_formal_backend_and_lrat_text
        test_formal_lowering_soundness
        test_formal_regalloc_stackmap_deopt
        test_formal_deopt_and_stackmap_certs
        test_formal_regalloc_and_arm64_tv
        test_formal_tcb_and_encoder_conformance
        test_gc_protocol_model
    )
    local by_case=(   # Too long to run whole
        test_formal_simd_and_slp_tv
        test_formal_pipeline_tv
        test_formal_mc_and_bytecode_tv
    )
    local specs=(
        "brass-opt:$(exe_in "$BRASS_BUILD" "tools/brass-opt")"
        "brass-lrat-check:$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")"
    )
    for t in "${tests[@]}" "${by_case[@]}"; do
        specs+=("$t:$(exe_in "$BRASS_BUILD" "tests/$t")")
    done
    ensure_targets "brass/build" "$BRASS_BUILD" \
        "configure brass with: cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "${specs[@]}" || return 0

    local tmp_dir; tmp_dir="$(mktemp -d "$STEP_DIR/out.XXXXXX")"
    # The longest first: the rest runs beside them.
    for t in slp multi loop; do
        run_step "brass/brass-opt --emit-full-proof-bundle + C11 TCB ($t)" \
            verify_brass_proof_bundle "$t" "$tmp_dir/$t"
    done
    for t in "${by_case[@]}"; do
        run_cases "brass/$t" "$(exe_in "$BRASS_BUILD" "tests/$t")"
    done
    for t in "${tests[@]}"; do
        run_step "brass/$t" "$(exe_in "$BRASS_BUILD" "tests/$t")"
    done
}

verify_bronze_lowering_bundle() {
    local bundle_dir="$1"
    local js_file="$2"
    cat >"$js_file" <<'EOF'
function helper_imul(x, y) {
    return Math.imul(x | 0, y | 0);
}
function clamp_mix(a, b) {
    const x = a | 0;
    const y = b | 0;
    return x < y ? ((x + y) | 0) : ((x ^ (y >>> 1)) | 0);
}
function math_helper_clamp(a, b) {
    return helper_imul(a, b) + Math.min(Math.max(Math.abs(a | 0), 0), 100);
}
function floor_half(a) {
    return Math.floor((a | 0) * 0.5);
}
function ceil_half(b) {
    return Math.ceil((b | 0) * 0.5);
}
function clz32_mix(a) {
    return Math.clz32(a | 0);
}
function trunc_half(a) {
    return Math.trunc((a | 0) * 0.5);
}
function round_half(a) {
    return Math.round((a | 0) * 0.5);
}
function sign_half(a) {
    return Math.sign((a | 0) * 0.5);
}
function fround_half(a) {
    return Math.fround((a | 0) * 0.5);
}
EOF
    "$(exe_in "$BRONZE_BUILD" "src/cli/bronze")" verify-lowering "$js_file" --verify-js-ast --mir-opts \
        --domain=-1000:1000 --emit-proof-bundle="$bundle_dir" || return 1
    if [[ ! -f "$bundle_dir/manifest.json" ]]; then
        echo "missing manifest.json in $bundle_dir" >&2
        return 1
    fi
    if ! grep -Fq '"stage": "js_ast_to_bronze_il"' "$bundle_dir/manifest.json"; then
        echo "missing js_ast_to_bronze_il stage in $bundle_dir/manifest.json" >&2
        return 1
    fi
    if ! grep -Fq '"stage": "bronze_il_pass"' "$bundle_dir/manifest.json"; then
        echo "missing bronze_il_pass stage in $bundle_dir/manifest.json" >&2
        return 1
    fi
    if ! grep -Fq '"stage": "bronze_il_to_brass_mir"' "$bundle_dir/manifest.json"; then
        echo "missing bronze_il_to_brass_mir stage in $bundle_dir/manifest.json" >&2
        return 1
    fi
    if ! grep -Fq '"cert_kind": "LratSatProof"' "$bundle_dir/manifest.json"; then
        echo "expected at least one LratSatProof entry in $bundle_dir/manifest.json" >&2
        return 1
    fi
    "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle "$bundle_dir" || return 1
}

run_bronze() {
    log_info "=== bronze formal gates ($BRONZE_BUILD) ==="
    local chk_bin="$(exe_in "$BRONZE_BUILD" src/check/bronze_check_tests)"
    local tv_bin="$(exe_in "$BRONZE_BUILD" src/codegen-brass/bronze_il_mir_tv_tests)"
    local cli_bin="$(exe_in "$BRONZE_BUILD" src/cli/bronze)"
    ensure_targets "bronze/build" "$BRONZE_BUILD" \
        "configure bronze with: cmake --preset dev -DBRONZE_BUILD_TESTS=ON" \
        "bronze_check_tests:$chk_bin" \
        "bronze_il_mir_tv_tests:$tv_bin" \
        "bronze:$cli_bin" || return 0
    ensure_targets "brass/build (for bronze)" "$BRASS_BUILD" \
        "configure brass with: cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "brass-lrat-check:$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" || return 0
    run_step "bronze/bronze_check_tests, but the limb proofs" "$chk_bin" "-tce=limb proof*"
    # The operator proofs take minutes between them: each is a step of its own,
    # and so are those of BigInt arithmetic.
    local proof proofs=0
    while IFS= read -r proof; do
        proofs=$((proofs + 1))
        run_step "bronze/$proof" "$chk_bin" "-tc=${proof//,/\\,}"
    done < <("$chk_bin" -ltc "-tc=limb proof*" | tr -d "\r" | grep "^limb proof")
    if [[ "$proofs" -eq 0 ]]; then
        run_step "bronze/limb proofs" false
    fi
    proofs=0
    while IFS= read -r proof; do
        proofs=$((proofs + 1))
        run_step "bronze/$proof" "$tv_bin" "-tc=${proof//,/\\,}"
    done < <("$tv_bin" -ltc "-tc=operator proof*" | tr -d "\r" | grep "^operator proof")
    if [[ "$proofs" -eq 0 ]]; then
        run_step "bronze/operator proofs" false
    fi
    run_step "bronze/bronze_il_mir_tv_tests, the others" "$tv_bin" "-tce=operator proof*"

    local tmp_dir; tmp_dir="$(mktemp -d "$STEP_DIR/out.XXXXXX")"
    # Each function of the test programs does what its source says (docs/verification.md).
    run_step "bronze/check-source" "$cli_bin" check-source "$BRONZE_DIR/tests/oracle/cases" --at-least 16900
    run_step "bronze/JavaScript in Lean" verify_bronze_lean "$cli_bin" "$tmp_dir"
    run_step "bronze/verify-lowering + C11 bundle check" \
        verify_bronze_lowering_bundle "$tmp_dir/bundle" "$tmp_dir/smoke.js"
}

# The proofs of ../bronze/formal, the proved checker on the same functions, and
# test262 against the definition where it is checked out beside bronze.
verify_bronze_lean() {
    local cli="$1" out="$2" lake
    lake="$(command -v lake || echo "$HOME/.elan/bin/lake")"
    if [[ ! -x "$lake" ]]; then
        echo "no Lean here: install elan (https://github.com/leanprover/elan) for this step"
        return 0
    fi
    export LEAN_NUM_THREADS=8
    # A `sorry` is a warning, which --wfail makes an error.
    (cd "$BRONZE_DIR/formal" && "$lake" build --wfail) || return 1
    "$cli" check-source "$BRONZE_DIR/tests/oracle/cases" --export "$out/functions.txt" || return 1
    "$BRONZE_DIR/formal/.lake/build/bin/check" "$out/functions.txt" --at-least 16980 --at-least-literal 16940 --at-least-in-order 16990 | tail -n 4
    [[ "${PIPESTATUS[0]}" -eq 0 ]] || return 1
    # One that is compiled from what Lean lowered, as bronze's own is not accepted whole.
    local case="$BRONZE_DIR/tests/oracle/cases/new_target"
    "$cli" build "$case.js" --proved "$BRONZE_DIR/formal/.lake/build/bin/check" -o "$out/proved" || return 1
    "$out/proved" | tr -d "\r" | diff "$case.expected" - || return 1
    local tests="$BRONZE_DIR/../test262"
    if [[ -d "$tests/test/language" ]]; then
        "$cli" check-source --scripts "$tests/harness" "$tests/test/language" --export "$out/scripts.txt" || return 1
        "$BRONZE_DIR/formal/.lake/build/bin/test262" "$out/scripts.txt" --at-least 32210 | tail -n 1
        [[ "${PIPESTATUS[0]}" -eq 0 ]] || return 1
    fi
}

run_bro() {
    log_info "=== bro formal gates ($BRO_BUILD) ==="
    local sm_bin="$(exe_in "$BRO_BUILD" bro_state_model_test)"
    local tc_bin="$(exe_in "$BRO_BUILD" bro_tilecache_test)"
    local mp_bin="$(exe_in "$BRO_BUILD" bro_match_promises)"
    local hl_bin="$(exe_in "$BRO_BUILD" bro-headless)"
    ensure_targets "bro/build" "$BRO_BUILD" \
        "configure bro with: cmake -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "bro_state_model_test:$sm_bin" \
        "bro_tilecache_test:$tc_bin" \
        "bro_match_promises:$mp_bin" \
        "bronze:$(exe_in "$BRO_BUILD" bronze)" \
        "bro-headless:$hl_bin" || return 0
    ensure_targets "brass/build (for bro)" "$BRASS_BUILD" \
        "configure brass with: cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "brass-lrat-check:$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" || return 0
    # Its live Vulkan checks run with the validation layer where there is one.
    source "$BRO_DIR/tests/vk_layer_path.sh"
    run_step "bro/bro_state_model_test" "$sm_bin"
    run_step "bro/bro_tilecache_test" "$tc_bin"
    run_step "bro/bro_match_promises" "$mp_bin"
    run_step "bro/proveLayout <-> htmlayout differential oracle" \
        "$hl_bin" --no-gpu "$BRO_DIR/tests/test_app" "$BRO_DIR/tests/layout/test_verify_layout_differential.js"

    local tmp_dir; tmp_dir="$(mktemp -d "$STEP_DIR/out.XXXXXX")"
    run_step "bro/bro.verify formal APIs (lowering+bundle+fg)" \
        "$hl_bin" --no-gpu --grant files "$BRO_DIR/tests/test_app" \
        "$BRO_DIR/tests/verify/test_verify_formal_apis.js" -- "$tmp_dir"
    wait_step "bro/bro.verify formal APIs (lowering+bundle+fg)"   # It writes the bundle.
    run_step "bro/TypedArray 3-stage bundle C11 TCB check" \
        bash -c 'grep -Fq "\"cert_kind\": \"LratSatProof\"" "$1/manifest.json" && "$2" --bundle "$1"' _ \
        "$tmp_dir/m46_typed_array_bundle" "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")"
    run_step "bro/bro.verify sandbox EACCES gate" \
        "$hl_bin" --no-gpu "$BRO_DIR/tests/test_app" \
        "$BRO_DIR/tests/verify/test_verify_formal_apis.js" -- "$tmp_dir" --sandbox-check
    run_step "bro/HostCompartment real isolation & teardown" \
        "$hl_bin" --no-gpu --grant files --grant spawn "$BRO_DIR/tests/test_app" \
        "$BRO_DIR/tests/verify/test_compartment_conformance.js"
    run_step "bro/Event-loop, fibers & GC-stress rooting oracle" \
        "$hl_bin" --no-gpu --grant files "$BRO_DIR/tests/test_app" \
        "$BRO_DIR/tests/verify/test_event_loop_gc_conformance.js"
    run_step "bro/verify-formal --changed & --json self-test" \
        env BRONZE="$(exe_in "$BRO_BUILD" "bronze")" bash "$BRO_DIR/tests/verify/test_verify_formal_changed.sh"
}

verify_brokernel_spirv_bundle() {
    local bundle_dir="$1"
    local bk_file="$2"
    cat >"$bk_file" <<'EOF'
shared var tile: array<f32, 64>;

@kernel @grid(1) fn tile_mix(g: grid1d, inp: read_store<f32, 1>, out: write_store<f32, 1>) {
    let i: i32 = g.x();
    let lid: i32 = i % 64;
    tile[lid] = inp[i];
    workgroup_barrier();
    out[i] = tile[lid] * 0.5 + tile[63 - lid] * 0.5;
}
EOF
    "$(exe_in "$BROKERNEL_BUILD" "brokernel-check")" --emit-proof-bundle="$bundle_dir" "$bk_file" >/dev/null || return 1
    if [[ ! -f "$bundle_dir/manifest.json" ]]; then
        echo "missing manifest.json in $bundle_dir" >&2
        return 1
    fi
    if ! grep -Fq '"stage": "gpu_mir_safety"' "$bundle_dir/manifest.json"; then
        echo "missing gpu_mir_safety stage in $bundle_dir/manifest.json" >&2
        return 1
    fi
    if ! grep -Fq '"stage": "gpu_mir_to_spirv"' "$bundle_dir/manifest.json"; then
        echo "missing gpu_mir_to_spirv stage in $bundle_dir/manifest.json" >&2
        return 1
    fi
    if ! grep -Fq '"cert_kind": "LratSatProof"' "$bundle_dir/manifest.json"; then
        echo "expected at least one LratSatProof entry in $bundle_dir/manifest.json" >&2
        return 1
    fi
    "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle "$bundle_dir" || return 1
    "$(exe_in "$BRO_BUILD" "bro-headless")" --no-gpu --grant files "$BRO_DIR/tests/test_app" \
        -e "const r = bro.verify.verifyBundle(scriptArgs[0]); if (!r.ok || r.lratEntries < 1) { console.error('FORMAL_COUNTEREXAMPLE_JSON: ' + JSON.stringify({kind:'bundle-verify-failure', bundle:scriptArgs[0], error:r.error || 'lratEntries < 1', failedEntries:(r.entries||[]).filter(e=>!e.ok).slice(0,8), summary:r.error || ('verifyBundle failed on ' + scriptArgs[0])})); throw new Error('verifyBundle failed: ' + (r.error || 'lratEntries < 1')); }" \
        -- "$bundle_dir" || return 1
}

verify_bro_production_render_shaders() {
    local bundle_dir="$1"
    local shader_dir="$BRO_DIR/src/render/shaders"
    "$(exe_in "$BROKERNEL_BUILD" "brokernel-check")" --emit-proof-bundle="$bundle_dir" \
        "$shader_dir/frame_diff.bk" \
        "$shader_dir/kernel_canvas.bk" \
        "$shader_dir/rgba_to_nv12.bk" >/dev/null || return 1
    if [[ ! -f "$bundle_dir/manifest.json" ]]; then
        echo "missing manifest.json in $bundle_dir" >&2
        return 1
    fi
    local kname
    for kname in frame_diff_comp blit_rgba8 blit_rgba32f pq_to_p010_comp rgba_to_nv12_comp; do
        if ! grep -Fq "$kname" "$bundle_dir/manifest.json"; then
            echo "missing expected production kernel '$kname' in $bundle_dir/manifest.json" >&2
            return 1
        fi
    done
    if ! grep -Fq '"stage": "gpu_mir_to_spirv"' "$bundle_dir/manifest.json"; then
        echo "missing gpu_mir_to_spirv stage in $bundle_dir/manifest.json" >&2
        return 1
    fi
    "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle "$bundle_dir" || return 1
    "$(exe_in "$BRO_BUILD" "bro-headless")" --no-gpu --grant files "$BRO_DIR/tests/test_app" \
        -e "const r = bro.verify.verifyBundle(scriptArgs[0]); const req = ['frame_diff_comp','blit_rgba8','blit_rgba32f','pq_to_p010_comp','rgba_to_nv12_comp']; const fail = (msg, extra) => { console.error('FORMAL_COUNTEREXAMPLE_JSON: ' + JSON.stringify(Object.assign({kind:'shader-bundle-failure', summary:msg}, extra))); throw new Error(msg); }; if (!r.ok || r.entriesVerified < 5 || !Array.isArray(r.entries) || r.entries.length !== r.entriesVerified) fail(r.error || 'render shader bundle verification failed', {failedEntries:(r.entries||[]).filter(e=>!e.ok).slice(0,8)}); for (const k of req) { if (!r.entries.some(e => e.ok && e.stage === 'gpu_mir_to_spirv' && typeof e.function === 'string' && e.function.includes(k))) fail('missing verified kernel ' + k, {kernel:k}); }" \
        -- "$bundle_dir" || return 1
}

verify_bro_production_scene_shaders() {
    local bundle_dir="$1"
    local sh_dir="$BRO_DIR/src/scene/vulkan/shaders"
    local d1="$bundle_dir/core"
    local d2="$bundle_dir/rt"
    local d3="$bundle_dir/splat_sort"
    local d4="$bundle_dir/m44_scene"
    mkdir -p "$d1" "$d2" "$d3" "$d4"
    "$(exe_in "$BROKERNEL_BUILD" "brokernel-check")" \
        -I "$sh_dir/common" -I "$sh_dir/draw" -I "$sh_dir/post" \
        --emit-proof-bundle="$d1" \
        "$sh_dir/draw/depth_pyramid.bk" \
        "$sh_dir/draw/draw_counts.bk" \
        "$sh_dir/post/gbuffer_export.bk" >/dev/null || return 1
    "$(exe_in "$BROKERNEL_BUILD" "brokernel-check")" \
        -I "$sh_dir/common" -I "$sh_dir/rt" \
        --emit-proof-bundle="$d2" \
        "$sh_dir/rt/rt_bake_vert.bk" >/dev/null || return 1
    "$(exe_in "$BROKERNEL_BUILD" "brokernel-check")" \
        -I "$sh_dir/common" -I "$sh_dir/draw" \
        --emit-proof-bundle="$d3" \
        "$sh_dir/draw/gaussian_splat_sort.bk" >/dev/null || return 1
    "$(exe_in "$BROKERNEL_BUILD" "brokernel-check")" \
        -I "$sh_dir/common" -I "$sh_dir/draw" -I "$sh_dir/lighting" -I "$sh_dir/rt" \
        --entry atmosphere_transmittance --entry bounce_gather \
        --entry splat_bounds_reduce --entry rt_gi_cache_resolve \
        --emit-proof-bundle="$d4" \
        "$sh_dir/lighting/atmosphere_tables.bk" \
        "$sh_dir/lighting/bounce.bk" \
        "$sh_dir/draw/gaussian_splat_density.bk" \
        "$sh_dir/rt/rt_gi.bk" >/dev/null || return 1
    "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle "$d1" || return 1
    "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle "$d2" || return 1
    "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle "$d3" || return 1
    "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle "$d4" || return 1
    "$(exe_in "$BRO_BUILD" "bro-headless")" --no-gpu --grant files "$BRO_DIR/tests/test_app" \
        -e "const r1 = bro.verify.verifyBundle(scriptArgs[0]); const r2 = bro.verify.verifyBundle(scriptArgs[1]); const r3 = bro.verify.verifyBundle(scriptArgs[2]); const r4 = bro.verify.verifyBundle(scriptArgs[3]); const fail = (msg, extra) => { console.error('FORMAL_COUNTEREXAMPLE_JSON: ' + JSON.stringify(Object.assign({kind:'scene-shader-bundle-failure', summary:msg}, extra))); throw new Error(msg); }; const chk = (r, req, tag) => { if (!r.ok || r.entriesVerified < req.length || !Array.isArray(r.entries) || r.entries.length !== r.entriesVerified) fail(tag + ': ' + (r.error || 'bundle verify failed'), {bundle:tag, failedEntries:(r.entries||[]).filter(e=>!e.ok).slice(0,8)}); for (const k of req) { if (!r.entries.some(e => e.ok && e.stage === 'gpu_mir_to_spirv' && typeof e.function === 'string' && e.function.includes(k))) fail('missing verified scene kernel ' + k, {bundle:tag, kernel:k}); } }; chk(r1, ['pyramid_first','pyramid_next','draw_counts','batch_draws','gbuffer_export_comp'], 'core'); chk(r2, ['rt_bake_static_tri','rt_bake_skinned','rt_emit_gpu_instances'], 'rt'); chk(r3, ['splat_sort_count','splat_sort_reduce','splat_sort_sums','splat_sort_scan','splat_sort_scatter'], 'splat_sort'); chk(r4, ['atmosphere_transmittance','bounce_gather','splat_bounds_reduce','rt_gi_cache_resolve'], 'm44_scene'); if (r1.entriesVerified < 11 || r1.lratEntries < 6 || r2.entriesVerified < 30 || r3.entriesVerified < 600 || r3.lratEntries < 200 || r4.entriesVerified < 100 || r4.lratEntries < 60) fail('unexpected scene bundle counts', {counts:{r1:r1.entriesVerified, r2:r2.entriesVerified, r3:r3.entriesVerified, r4:r4.entriesVerified}});" \
        -- "$d1" "$d2" "$d3" "$d4" || return 1
}

verify_bro_production_graphics_shaders() {
    local bundle_dir="$1"
    local r_dir="$BRO_DIR/src/render/shaders"
    local sh_dir="$BRO_DIR/src/scene/vulkan/shaders"
    local d1="$bundle_dir/present"
    local d2="$bundle_dir/draw_sky"
    local d3="$bundle_dir/postfx"
    mkdir -p "$d1" "$d2" "$d3"
    "$(exe_in "$BROKERNEL_BUILD" "brokernel-check")" \
        --entry present_quad_vert --entry present_overlay_frag --entry present_picture_frag \
        --emit-proof-bundle="$d1" \
        "$r_dir/present.bk" >/dev/null || return 1
    "$(exe_in "$BROKERNEL_BUILD" "brokernel-check")" \
        -I "$sh_dir/common" -I "$sh_dir" \
        --entry billboard_vert --entry billboard_frag \
        --entry decal_vert --entry decal_frag \
        --entry gaussian_splat_vert --entry gaussian_splat_frag \
        --entry gaussian_splat_comp_vert --entry gaussian_splat_comp_frag \
        --entry sky_vert --entry skybox_frag --entry starfield_frag \
        --emit-proof-bundle="$d2" \
        "$sh_dir/draw/billboard.bk" \
        "$sh_dir/draw/decal.bk" \
        "$sh_dir/draw/gaussian_splat.bk" \
        "$sh_dir/lighting/sky.bk" >/dev/null || return 1
    "$(exe_in "$BROKERNEL_BUILD" "brokernel-check")" \
        -I "$sh_dir/common" -I "$sh_dir" \
        --entry postfx_vert --entry bloom_bright_frag --entry blur_frag \
        --entry tilt_composite_frag --entry dof_half_frag --entry dof_gather_frag \
        --entry dof_frag --entry ssao_frag --entry ao_blur_frag \
        --emit-proof-bundle="$d3" \
        "$sh_dir/post/postfx.bk" >/dev/null || return 1
    "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle "$d1" || return 1
    "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle "$d2" || return 1
    "$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" --bundle "$d3" || return 1
    "$(exe_in "$BRO_BUILD" "bro-headless")" --no-gpu --grant files "$BRO_DIR/tests/test_app" \
        -e "const r1 = bro.verify.verifyBundle(scriptArgs[0]); const r2 = bro.verify.verifyBundle(scriptArgs[1]); const r3 = bro.verify.verifyBundle(scriptArgs[2]); const fail = (msg, extra) => { console.error('FORMAL_COUNTEREXAMPLE_JSON: ' + JSON.stringify(Object.assign({kind:'graphics-shader-bundle-failure', summary:msg}, extra))); throw new Error(msg); }; const chk = (r, req, tag) => { if (!r.ok || r.entriesVerified < req.length || !Array.isArray(r.entries) || r.entries.length !== r.entriesVerified) fail(tag + ': ' + (r.error || 'bundle verify failed'), {bundle:tag, failedEntries:(r.entries||[]).filter(e=>!e.ok).slice(0,8)}); for (const k of req) { if (!r.entries.some(e => e.ok && e.stage === 'gpu_mir_to_spirv' && typeof e.function === 'string' && (e.function === k || e.function.endsWith(':' + k)))) fail('missing verified graphics shader ' + k, {bundle:tag, kernel:k}); } }; chk(r1, ['present_quad_vert','present_overlay_frag','present_picture_frag'], 'present'); chk(r2, ['billboard_vert','billboard_frag','decal_vert','decal_frag','gaussian_splat_vert','gaussian_splat_frag','gaussian_splat_comp_vert','gaussian_splat_comp_frag','sky_vert','skybox_frag','starfield_frag'], 'draw_sky'); chk(r3, ['postfx_vert','bloom_bright_frag','blur_frag','tilt_composite_frag','dof_half_frag','dof_gather_frag','dof_frag','ssao_frag','ao_blur_frag'], 'postfx'); if (r1.entriesVerified < 3 || r2.entriesVerified < 16 || r3.entriesVerified < 9) fail('unexpected graphics bundle counts', {counts:{r1:r1.entriesVerified, r2:r2.entriesVerified, r3:r3.entriesVerified}});" \
        -- "$d1" "$d2" "$d3" || return 1
}

verify_bro_production_gfx_shaders() {
    local tmp_dir="$1"
    local gfx_dir="$BRO_DIR/src/gfx/shaders"
    local val_args=(--each-entry)
    if command -v spirv-val >/dev/null 2>&1; then
        val_args+=(--spirv-val)
    fi
    cat "$gfx_dir/draw.bk" "$gfx_dir/color.bk" >"$tmp_dir/draw.bk"
    cat "$gfx_dir/filter.bk" "$gfx_dir/color.bk" >"$tmp_dir/filter.bk"
    "$(exe_in "$BROKERNEL_BUILD" "brokernel-check")" -I "$gfx_dir" "${val_args[@]}" \
        "$gfx_dir/color.bk" "$gfx_dir/smaller.bk" "$gfx_dir/video.bk" \
        "$tmp_dir/draw.bk" "$tmp_dir/filter.bk" >/dev/null || return 1
}

run_brokernel() {
    log_info "=== brokernel formal gates ($BROKERNEL_BUILD) ==="
    local spv_bin="$(exe_in "$BROKERNEL_BUILD" tests/test_formal_spirv_proof_bundle)"
    local chk_bin="$(exe_in "$BROKERNEL_BUILD" brokernel-check)"
    ensure_targets "brokernel/build" "$BROKERNEL_BUILD" \
        "configure brokernel with: cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "test_formal_spirv_proof_bundle:$spv_bin" \
        "brokernel-check:$chk_bin" || return 0
    ensure_targets "brass/build (for brokernel)" "$BRASS_BUILD" \
        "configure brass with: cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "brass-lrat-check:$(exe_in "$BRASS_BUILD" "tools/brass-lrat-check")" || return 0
    ensure_targets "bro/build (for brokernel)" "$BRO_BUILD" \
        "configure bro with: cmake -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "bro-headless:$(exe_in "$BRO_BUILD" "bro-headless")" || return 0

    run_step "brokernel/test_formal_spirv_proof_bundle" "$spv_bin"

    local tmp_dir; tmp_dir="$(mktemp -d "$STEP_DIR/out.XXXXXX")"
    run_step "brokernel/.bk -> MIR -> SPIR-V bundle + C11 & bro TCB" \
        verify_brokernel_spirv_bundle "$tmp_dir/bundle" "$tmp_dir/smoke.bk"
    run_step "brokernel/bro production render shaders (5 kernels) + C11 & bro TCB" \
        verify_bro_production_render_shaders "$tmp_dir/prod_bundle"
    run_step "brokernel/bro production 3D scene shaders (17 kernels) + C11 & bro TCB" \
        verify_bro_production_scene_shaders "$tmp_dir/scene_bundle"
    run_step "brokernel/bro production graphics shaders (23 vert/frag) + C11 & bro TCB" \
        verify_bro_production_graphics_shaders "$tmp_dir/gfx_bundle"
    mkdir -p "$tmp_dir/gfx_2d"
    run_step "brokernel/bro production 2D gfx shaders (5 .bk)" \
        verify_bro_production_gfx_shaders "$tmp_dir/gfx_2d"
}

run_htmlayout() {
    log_info "=== htmlayout formal gates ($HTMLAYOUT_BUILD) ==="
    local ora_bin="$(exe_in "$HTMLAYOUT_BUILD" tests/htmlayout_incremental_oracle_test)"
    ensure_targets "htmlayout/build" "$HTMLAYOUT_BUILD" \
        "configure htmlayout with: cmake -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "htmlayout_incremental_oracle_test:$ora_bin" || return 0
    run_step "htmlayout/htmlayout_incremental_oracle_test" "$ora_bin"
}

run_broaudio() {
    log_info "=== broaudio formal gates ($BROAUDIO_BUILD) ==="
    local rt_bin="$(exe_in "$BROAUDIO_BUILD" tests/test_rt_protocol_formal)"
    local synth_bin="$(exe_in "$BROAUDIO_BUILD" tests/test_synth_verify)"
    local dsp_bin="$(exe_in "$BROAUDIO_BUILD" tests/test_verified_dsp_kernel)"
    ensure_targets "broaudio/build" "$BROAUDIO_BUILD" \
        "configure broaudio with: cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "test_rt_protocol_formal:$rt_bin" \
        "test_synth_verify:$synth_bin" \
        "test_verified_dsp_kernel:$dsp_bin" || return 0
    run_step "broaudio/test_rt_protocol_formal" "$rt_bin"
    run_step "broaudio/test_synth_verify" "$synth_bin"
    run_step "broaudio/test_verified_dsp_kernel" "$dsp_bin"
}

if [[ "$CHANGED_MODE" -eq 1 ]]; then
    if ! select_changed_gates "$REPO" "$BASE_REF"; then
        exit 2
    fi
else
    if [[ "$REPO" == "brass"     || "$REPO" == "all" ]]; then SEL_BRASS=1; fi
    if [[ "$REPO" == "bronze"    || "$REPO" == "all" ]]; then SEL_BRONZE=1; fi
    if [[ "$REPO" == "bro"       || "$REPO" == "all" ]]; then SEL_BRO=1; fi
    if [[ "$REPO" == "brokernel" || "$REPO" == "all" ]]; then SEL_BROKERNEL=1; fi
    if [[ "$REPO" == "htmlayout" || "$REPO" == "all" ]]; then SEL_HTMLAYOUT=1; fi
    if [[ "$REPO" == "broaudio"  || "$REPO" == "all" ]]; then SEL_BROAUDIO=1; fi
fi

START_MS="$(now_ms)"
if [[ "$DRY_RUN" -eq 0 ]]; then
    if [[ "$SEL_BRASS" -eq 1 ]];     then run_brass; fi
    if [[ "$SEL_BRONZE" -eq 1 ]];    then run_bronze; fi
    if [[ "$SEL_BRO" -eq 1 ]];       then run_bro; fi
    if [[ "$SEL_BROKERNEL" -eq 1 ]]; then run_brokernel; fi
    if [[ "${#EXTRA_BK_SHADERS[@]}" -gt 0 ]]; then run_extra_bk_shaders; fi
    if [[ "$SEL_HTMLAYOUT" -eq 1 ]]; then run_htmlayout; fi
    if [[ "$SEL_BROAUDIO" -eq 1 ]];  then run_broaudio; fi
    if [[ "$SEL_DOCS_CHECK" -eq 1 ]]; then run_docs_catalog_check; fi
elif [[ "$JSON_OUT" -eq 0 ]]; then
    log_info "verify-formal dry-run:"
    if [[ "${#CHANGED_REASONS[@]}" -gt 0 ]]; then
        local_r=""
        for local_r in "${CHANGED_REASONS[@]}"; do
            log_info "  reason: $local_r"
        done
    fi
    if [[ "${#CHANGED_WARNINGS[@]}" -gt 0 ]]; then
        local_w=""
        for local_w in "${CHANGED_WARNINGS[@]}"; do
            log_info "  warning: $local_w"
        done
    fi
    log_info "  repos: brass=$SEL_BRASS bronze=$SEL_BRONZE bro=$SEL_BRO brokernel=$SEL_BROKERNEL htmlayout=$SEL_HTMLAYOUT broaudio=$SEL_BROAUDIO docs=$SEL_DOCS_CHECK extra_bk=${#EXTRA_BK_SHADERS[@]}"
fi
finish_steps
END_MS="$(now_ms)"
TOTAL_MS=$((END_MS - START_MS))

if [[ "$JSON_OUT" -eq 1 ]]; then
    # (JSON is UTF-8, whatever bytes a gate printed; iconv says 1 when it drops some.)
    if command -v iconv >/dev/null 2>&1; then
        emit_json_report "$TOTAL_MS" | { iconv -c -f UTF-8 -t UTF-8 || true; }
    else
        emit_json_report "$TOTAL_MS"
    fi
else
    echo "============================================================"
    printf "verify-formal: %d passed, %d failed (BRASS_VERIFY_SAT_PROOFS=1, %d ms)\n" \
        "$TOTAL_PASSED" "$TOTAL_FAILED" "$TOTAL_MS"
fi
if [[ "$TOTAL_FAILED" -gt 0 ]]; then
    echo "Failed gates: ${FAILED_NAMES[*]}" >&2
    exit 1
fi
