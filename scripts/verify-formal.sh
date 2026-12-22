#!/usr/bin/env bash
# Ecosystem-wide fast formal verification gate for coding agents (brass, bronze, bro).
# Always runs with BRASS_VERIFY_SAT_PROOFS=1 so every SAT/UNSAT certificate is
# independently re-checked. Default mode runs warm binaries in ~2-4 seconds and
# automatically builds any missing formal target.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BRO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
ECOSYSTEM_DIR="$(cd "$BRO_DIR/.." && pwd)"
BRASS_DIR="$ECOSYSTEM_DIR/brass"
BRONZE_DIR="$ECOSYSTEM_DIR/bronze"

REPO="all"
FORCE_BUILD=0
JOBS="${BRO_COMPILE_JOBS:-4}"
BRASS_BUILD=""
BRONZE_BUILD=""
BRO_BUILD=""
CURRENT_TMP=""

cleanup_tmp() {
    if [[ -n "$CURRENT_TMP" && -f "$CURRENT_TMP" ]]; then
        rm -f "$CURRENT_TMP"
    fi
}
trap cleanup_tmp EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

usage() {
    cat <<'EOF'
Usage: scripts/verify-formal.sh [options]

Fast deterministic formal verification gate across brass, bronze, and bro.
Always enforces BRASS_VERIFY_SAT_PROOFS=1.

Options:
  --repo <brass|bronze|bro|all>   Select repo(s) to verify (default: all)
  --build                         Rebuild formal test targets before running
  --jobs <N>                      Build parallelism when building (default: $BRO_COMPILE_JOBS or 4)
  --brass-build <dir>             Override brass build directory
  --bronze-build <dir>            Override bronze build directory
  --bro-build <dir>               Override bro build directory
  -h, --help                      Show this help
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
        --repo)         require_arg "$1" "$#"; REPO="$2"; shift 2 ;;
        --build)        FORCE_BUILD=1; shift ;;
        --jobs)         require_arg "$1" "$#"; JOBS="$2"; shift 2 ;;
        --brass-build)  require_arg "$1" "$#"; BRASS_BUILD="$2"; shift 2 ;;
        --bronze-build) require_arg "$1" "$#"; BRONZE_BUILD="$2"; shift 2 ;;
        --bro-build)    require_arg "$1" "$#"; BRO_BUILD="$2"; shift 2 ;;
        -h|--help)      usage; exit 0 ;;
        *)              echo "verify-formal.sh: unknown option: $1" >&2; usage >&2; exit 2 ;;
    esac
done

case "$REPO" in
    brass|bronze|bro|all) ;;
    *) echo "verify-formal.sh: invalid --repo '$REPO' (expected brass|bronze|bro|all)" >&2; exit 2 ;;
esac

if ! [[ "$JOBS" =~ ^[1-9][0-9]*$ ]]; then
    echo "verify-formal.sh: invalid --jobs '$JOBS' (expected positive integer)" >&2
    exit 2
fi

pick_build_dir() {
    local override="$1"; shift
    if [[ -n "$override" ]]; then
        echo "$override"
        return 0
    fi
    for cand in "$@"; do
        if [[ -f "$cand/CMakeCache.txt" ]]; then
            echo "$cand"
            return 0
        fi
    done
    echo "$1"
}

BRASS_BUILD="$(pick_build_dir "$BRASS_BUILD" "$BRASS_DIR/build" "$BRASS_DIR/build-release")"
BRONZE_BUILD="$(pick_build_dir "$BRONZE_BUILD" "$BRONZE_DIR/build/dev" "$BRONZE_DIR/build" "$BRONZE_DIR/build/release")"
BRO_BUILD="$(pick_build_dir "$BRO_BUILD" "$BRO_DIR/build-release" "$BRO_DIR/build")"

export BRASS_VERIFY_SAT_PROOFS=1

TOTAL_PASSED=0
TOTAL_FAILED=0
FAILED_NAMES=()

# Portable millisecond clock: GNU date supports %s%3N, whereas BSD/macOS date
# prints literal '...3N' with exit 0 — validate purely numeric output first!
now_ms() {
    local v=""
    v="$(date +%s%3N 2>/dev/null || true)"
    if [[ "$v" =~ ^[0-9]+$ ]]; then
        echo "$v"
        return 0
    fi
    if command -v python3 >/dev/null 2>&1; then
        python3 -c 'import time; print(int(time.time() * 1000))'
        return 0
    fi
    echo $(( $(date +%s) * 1000 ))
}

run_step() {
    local label="$1"; shift
    local t0 t1 dt
    t0="$(now_ms)"
    CURRENT_TMP="$(mktemp)"
    if "$@" >"$CURRENT_TMP" 2>&1; then
        t1="$(now_ms)"
        dt=$((t1 - t0))
        printf "  [PASS] %-46s (%d ms)\n" "$label" "$dt"
        TOTAL_PASSED=$((TOTAL_PASSED + 1))
    else
        t1="$(now_ms)"
        dt=$((t1 - t0))
        printf "  [FAIL] %-46s (%d ms)\n" "$label" "$dt"
        sed 's/^/         /' "$CURRENT_TMP" >&2
        TOTAL_FAILED=$((TOTAL_FAILED + 1))
        FAILED_NAMES+=("$label")
    fi
    rm -f "$CURRENT_TMP"
    CURRENT_TMP=""
}

ensure_targets() {
    local build_dir="$1"; shift
    local hint="$1"; shift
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
        if [[ ! -f "$build_dir/CMakeCache.txt" ]]; then
            echo "verify-formal.sh: CMake build directory not configured: $build_dir" >&2
            if [[ -n "$hint" ]]; then echo "  hint: $hint" >&2; fi
            return 1
        fi
        if ! cmake --build "$build_dir" --target "${targets[@]}" -j "$JOBS"; then
            if [[ -n "$hint" ]]; then echo "  hint: $hint" >&2; fi
            return 1
        fi
    fi
}

run_brass() {
    echo "=== brass formal gates ($BRASS_BUILD) ==="
    local tests=(
        test_formal_proof_core
        test_formal_vc_and_raw_bv
        test_formal_mir_and_bitblast
        test_formal_backend_and_lrat_text
        test_formal_lowering_soundness
        test_formal_pipeline_tv
        test_formal_regalloc_stackmap_deopt
        test_gc_protocol_model
    )
    local specs=("brass-opt:$BRASS_BUILD/tools/brass-opt")
    for t in "${tests[@]}"; do
        specs+=("$t:$BRASS_BUILD/tests/$t")
    done
    ensure_targets "$BRASS_BUILD" \
        "configure brass with: cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "${specs[@]}"

    for t in "${tests[@]}"; do
        run_step "brass/$t" "$BRASS_BUILD/tests/$t"
    done

    local smoke_mir
    smoke_mir=$'module @verify_formal_smoke\nfunc @f(%x: i64, %y: i64) -> i64 {\nbb0:\n  %a = add.i64 %x, %y\n  %b = add.i64 %x, %y\n  %z = iconst.i64 0\n  %c = add.i64 %a, %z\n  %d = sub.i64 %b, %c\n  %r = add.i64 %d, %a\n  ret %r\n}\n'
    run_step "brass/brass-opt --verify-passes --verify-isel" \
        bash -c 'printf "%s" "$1" | "$2" - --gvn --sccp --cfg-simplify --verify-passes --verify-isel --tv --tv-strict -o /dev/null' \
        _ "$smoke_mir" "$BRASS_BUILD/tools/brass-opt"
}

run_bronze() {
    echo "=== bronze formal gates ($BRONZE_BUILD) ==="
    local bin="$BRONZE_BUILD/src/check/bronze_check_tests"
    ensure_targets "$BRONZE_BUILD" \
        "configure bronze with: cmake --preset dev -DBRONZE_BUILD_TESTS=ON" \
        "bronze_check_tests:$bin"
    run_step "bronze/bronze_check_tests" "$bin"
}

run_bro() {
    echo "=== bro formal gates ($BRO_BUILD) ==="
    local sm_bin="$BRO_BUILD/bro_state_model_test"
    local tc_bin="$BRO_BUILD/bro_tilecache_test"
    ensure_targets "$BRO_BUILD" \
        "configure bro with: cmake -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "bro_state_model_test:$sm_bin" \
        "bro_tilecache_test:$tc_bin"
    run_step "bro/bro_state_model_test" "$sm_bin"
    run_step "bro/bro_tilecache_test" "$tc_bin"
}

START_MS="$(now_ms)"
if [[ "$REPO" == "brass" || "$REPO" == "all" ]]; then run_brass; fi
if [[ "$REPO" == "bronze" || "$REPO" == "all" ]]; then run_bronze; fi
if [[ "$REPO" == "bro" || "$REPO" == "all" ]]; then run_bro; fi
END_MS="$(now_ms)"

echo "============================================================"
printf "verify-formal: %d passed, %d failed (BRASS_VERIFY_SAT_PROOFS=1, %d ms)\n" \
    "$TOTAL_PASSED" "$TOTAL_FAILED" "$((END_MS - START_MS))"
if [[ "$TOTAL_FAILED" -gt 0 ]]; then
    echo "Failed gates: ${FAILED_NAMES[*]}" >&2
    exit 1
fi
