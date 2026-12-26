#!/usr/bin/env bash
# The steps of scripts/verify-formal.sh, run side by side: `run_step` starts
# one, `wait_step` waits for one that a later step reads the output of, and
# `finish_steps` waits for all. A step is reported when it ends.

STEP_DIR="$(mktemp -d)"
STEP_LABELS=()
STEP_PIDS=()
STEP_OPEN=()   # indices of the steps started and not yet reported

# Half the processors: other work is usually running beside this.
default_step_jobs() {
    local n
    n="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)"
    n=$((n / 2))
    if [[ "$n" -lt 1 ]]; then n=1; fi
    if [[ "$n" -gt 16 ]]; then n=16; fi
    echo "$n"
}

cleanup_steps() {
    local n
    for n in ${STEP_OPEN[@]+"${STEP_OPEN[@]}"}; do
        kill -- "-${STEP_PIDS[$n]}" 2>/dev/null || true
    done
    rm -rf "$STEP_DIR" 2>/dev/null || true
}

record_result() {
    local label="$1" status="$2" dt="$3" error="$4" counterexamples="$5"
    if [[ "$status" == "pass" ]]; then
        TOTAL_PASSED=$((TOTAL_PASSED + 1))
    else
        TOTAL_FAILED=$((TOTAL_FAILED + 1))
        FAILED_NAMES+=("$label")
    fi
    RESULT_NAMES+=("$label")
    RESULT_STATUSES+=("$status")
    RESULT_DURATIONS+=("$dt")
    RESULT_ERRORS+=("$error")
    RESULT_COUNTEREXAMPLES+=("$counterexamples")
}

report_step() {
    local n="$1" rc=1 dt=0
    local label="${STEP_LABELS[$n]}" log="$STEP_DIR/$n.log"
    if [[ -f "$STEP_DIR/$n.done" ]]; then
        read -r rc dt <"$STEP_DIR/$n.done"
    else
        echo "the step was stopped before it ended" >>"$log"
    fi
    if [[ "$rc" -eq 0 ]]; then
        log_info "$(printf "  [PASS] %-50s (%d ms)" "$label" "$dt")"
        record_result "$label" pass "$dt" "" ""
    else
        log_info "$(printf "  [FAIL] %-50s (%d ms)" "$label" "$dt")"
        sed 's/^/         /' "$log" >&2
        record_result "$label" fail "$dt" "$(head -c 4000 "$log" || true)" "$(counterexamples_of "$label" "$log")"
    fi
    rm -f "$log"
}

# Reports the steps that have ended.
poll_steps() {
    local n open=()
    for n in ${STEP_OPEN[@]+"${STEP_OPEN[@]}"}; do
        # (The process is asked first: one that has gone has written its end.)
        if kill -0 "${STEP_PIDS[$n]}" 2>/dev/null && [[ ! -f "$STEP_DIR/$n.done" ]]; then
            open+=("$n")
        else
            report_step "$n"
        fi
    done
    STEP_OPEN=(${open[@]+"${open[@]}"})
}

run_step() {
    local label="$1"; shift
    local n="${#STEP_LABELS[@]}"
    poll_steps
    while [[ "${#STEP_OPEN[@]}" -ge "$STEP_JOBS" ]]; do
        sleep 0.1
        poll_steps
    done
    # (A process group of its own, so that all of it can be stopped.)
    set -m
    (
        t0="$(now_ms)"
        if "$@" >"$STEP_DIR/$n.log" 2>&1; then rc=0; else rc=$?; fi
        echo "$rc $(($(now_ms) - t0))" >"$STEP_DIR/$n.ending"
        mv "$STEP_DIR/$n.ending" "$STEP_DIR/$n.done"
    ) </dev/null &
    STEP_PIDS+=("$!")
    set +m
    STEP_LABELS+=("$label")
    STEP_OPEN+=("$n")
}

# Every case of a brass test program as a step of its own.
run_cases() {
    local label="$1" bin="$2" list name
    if ! list="$("$bin" --list)" || [[ -z "$list" ]]; then
        run_step "$label" "$bin"
        return 0
    fi
    while IFS= read -r name; do
        name="${name%$'\r'}"
        run_step "$label: $name" "$bin" "--exact=$name"
    done <<<"$list"
}

wait_step() {
    local label="$1" n waiting=1
    while [[ "$waiting" -eq 1 ]]; do
        poll_steps
        waiting=0
        for n in ${STEP_OPEN[@]+"${STEP_OPEN[@]}"}; do
            if [[ "${STEP_LABELS[$n]}" == "$label" ]]; then waiting=1; fi
        done
        if [[ "$waiting" -eq 1 ]]; then sleep 0.1; fi
    done
}

finish_steps() {
    poll_steps
    while [[ "${#STEP_OPEN[@]}" -gt 0 ]]; do
        sleep 0.1
        poll_steps
    done
}
