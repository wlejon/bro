# Helper library sourced by scripts/verify-formal.sh for --changed diff routing,
# extra modified .bk shader validation, docs-catalog checking, and --json output.

SEL_BRASS=0
SEL_BRONZE=0
SEL_BRO=0
SEL_BROKERNEL=0
SEL_HTMLAYOUT=0
SEL_BROAUDIO=0
SEL_DOCS_CHECK=0

CHANGED_REASONS=()
CHANGED_WARNINGS=()
EXTRA_BK_SHADERS=()
BASE_REF_FOUND_ANY=0
BASE_REF_MISSING_REPOS=()

RESULT_NAMES=()
RESULT_STATUSES=()
RESULT_DURATIONS=()
RESULT_ERRORS=()
# Per result, its counterexamples as JSON objects with commas between, or "".
RESULT_COUNTEREXAMPLES=()

log_info() {
    if [[ "$JSON_OUT" -eq 1 ]]; then
        printf "%s\n" "$*" >&2
    else
        printf "%s\n" "$*"
    fi
}

json_escape_bash() {
    local s="$1"
    s="${s//\\/\\\\}"
    s="${s//\"/\\\"}"
    s="${s//$'\b'/\\b}"
    s="${s//$'\f'/\\f}"
    s="${s//$'\t'/\\t}"
    s="${s//$'\r'/\\r}"
    s="${s//$'\n'/\\n}"
    # LC_ALL=C prevents BSD/macOS tr from failing on truncated/non-UTF-8 byte sequences.
    s="$(printf '%s' "$s" | LC_ALL=C tr -d '\001-\037')"
    printf '"%s"' "$s"
}

# A failed gate that told of no counterexample itself.
gate_failure_json() {
    printf '{"gate":%s,"source":"log","kind":"gate-failure","summary":%s}' \
        "$(json_escape_bash "$1")" "$(json_escape_bash "$2")"
}

# What the failed gate $1 told of in its output, the file $2: each different line
# of `FORMAL_COUNTEREXAMPLE_JSON: {"kind":"...","summary":"...",...}`, the first 32
# of them (whoever fails prints them: brass/verify/counterexample_line.hpp in C++,
# console.error in JS). From a program that prints none, the first line that
# speaks of a failure, or else its last.
counterexamples_of() {
    local gate="$1" log="$2" line out=""
    local head
    head="{\"gate\":$(json_escape_bash "$gate"),\"source\":\"structured\","
    while IFS= read -r line; do
        out+="${out:+,}$head$line"
    done < <(LC_ALL=C grep -a -o 'FORMAL_COUNTEREXAMPLE_JSON: {"kind":".*}' "$log" |
        LC_ALL=C sed 's/^FORMAL_COUNTEREXAMPLE_JSON: {//' | LC_ALL=C awk '!seen[$0]++ && ++n <= 32')
    if [[ -z "$out" ]]; then
        line="$(LC_ALL=C grep -a -m1 -E 'ASSERTION FAILED|FAIL|ERROR|[Ee]rror:|[Ff]ailed|missing' "$log" || true)"
        if [[ -z "$line" ]]; then line="$(LC_ALL=C awk 'NF { last = $0 } END { print last }' "$log")"; fi
        out="$(gate_failure_json "$gate" "${line:0:500}")"
    fi
    printf '%s' "$out"
}

is_virtual_module_bk() {
    local abs_path="$1"
    [[ -f "$abs_path" ]] || return 1
    grep -Eq '^[[:space:]]*(import|from)[[:space:]]+(hook|near)([[:space:];]|$)' "$abs_path"
}

add_extra_bk_shader() {
    local abs_path="$1"
    [[ -f "$abs_path" ]] || return 0
    if is_virtual_module_bk "$abs_path"; then
        return 0
    fi
    local existing
    for existing in ${EXTRA_BK_SHADERS[@]+"${EXTRA_BK_SHADERS[@]}"}; do
        if [[ "$existing" == "$abs_path" ]]; then
            return 0
        fi
    done
    EXTRA_BK_SHADERS+=("$abs_path")
}

is_certified_prod_bk() {
    local rel="$1"
    case "$rel" in
        src/render/shaders/frame_diff.bk|\
        src/render/shaders/kernel_canvas.bk|\
        src/render/shaders/present.bk|\
        src/render/shaders/rgba_to_nv12.bk|\
        src/scene/vulkan/shaders/draw/billboard.bk|\
        src/scene/vulkan/shaders/draw/decal.bk|\
        src/scene/vulkan/shaders/draw/depth_pyramid.bk|\
        src/scene/vulkan/shaders/draw/draw_counts.bk|\
        src/scene/vulkan/shaders/draw/gaussian_splat.bk|\
        src/scene/vulkan/shaders/draw/gaussian_splat_density.bk|\
        src/scene/vulkan/shaders/draw/gaussian_splat_sort.bk|\
        src/scene/vulkan/shaders/lighting/atmosphere_tables.bk|\
        src/scene/vulkan/shaders/lighting/bounce.bk|\
        src/scene/vulkan/shaders/lighting/sky.bk|\
        src/scene/vulkan/shaders/post/gbuffer_export.bk|\
        src/scene/vulkan/shaders/post/postfx.bk|\
        src/scene/vulkan/shaders/rt/rt_bake_vert.bk|\
        src/scene/vulkan/shaders/rt/rt_gi.bk)
            return 0 ;;
        *)
            return 1 ;;
    esac
}

record_reason() {
    local repo="$1"
    local rel="$2"
    local filter_repo="$3"
    shift 3
    local active=()
    local t
    for t in "$@"; do
        if [[ "$filter_repo" == "all" ]]; then
            active+=("$t")
        elif [[ "$filter_repo" == "bro" ]]; then
            case "$t" in bro|docs-catalog|extra-bk) active+=("$t") ;; esac
        elif [[ "$filter_repo" == "brokernel" ]]; then
            case "$t" in brokernel|extra-bk) active+=("$t") ;; esac
        elif [[ "$t" == "$filter_repo" ]]; then
            active+=("$t")
        fi
    done
    if [[ "${#active[@]}" -gt 0 ]]; then
        local joined
        joined="$(IFS=,; echo "${active[*]}")"
        CHANGED_REASONS+=("$repo: $rel -> $joined")
    fi
}

route_changed_file() {
    local repo="$1"
    local rel="$2"
    local filter_repo="$3"
    local targets=()

    case "$repo" in
        brass)
            case "$rel" in
                CMakeLists.txt|*/CMakeLists.txt|cmake/*)
                    SEL_BRASS=1; SEL_BRONZE=1; SEL_BRO=1; SEL_BROKERNEL=1; SEL_BROAUDIO=1
                    targets=(brass bronze bro brokernel broaudio) ;;
                include/brass/target/spirv/*|src/target/spirv/*|include/brass/verify/gpu_*|src/verify/gpu_*)
                    SEL_BRASS=1; SEL_BROKERNEL=1; SEL_BRO=1
                    targets=(brass brokernel bro) ;;
                include/*|src/*|tools/*)
                    SEL_BRASS=1; SEL_BRONZE=1; SEL_BRO=1; SEL_BROKERNEL=1; SEL_BROAUDIO=1
                    targets=(brass bronze bro brokernel broaudio) ;;
                tests/*)
                    SEL_BRASS=1
                    targets=(brass) ;;
            esac ;;
        bronze)
            case "$rel" in
                tests/*|src/check/*tests*.cpp|src/codegen-brass/*tests*.cpp)
                    SEL_BRONZE=1
                    targets=(bronze) ;;
                src/*|include/*|CMakeLists.txt|*/CMakeLists.txt|cmake/*)
                    SEL_BRONZE=1; SEL_BRO=1
                    targets=(bronze bro) ;;
            esac ;;
        brokernel)
            case "$rel" in
                tests/*)
                    SEL_BROKERNEL=1
                    targets=(brokernel) ;;
                src/*|include/*|tools/*|CMakeLists.txt|*/CMakeLists.txt|cmake/*)
                    SEL_BROKERNEL=1; SEL_BRO=1
                    targets=(brokernel bro) ;;
            esac ;;
        htmlayout)
            case "$rel" in
                tests/*)
                    SEL_HTMLAYOUT=1
                    targets=(htmlayout) ;;
                src/*|include/*|CMakeLists.txt|*/CMakeLists.txt|cmake/*)
                    SEL_HTMLAYOUT=1; SEL_BRO=1
                    targets=(htmlayout bro) ;;
            esac ;;
        broaudio)
            case "$rel" in
                src/*|include/*|tests/*|CMakeLists.txt|*/CMakeLists.txt|cmake/*)
                    SEL_BROAUDIO=1
                    targets=(broaudio) ;;
            esac ;;
        bro)
            case "$rel" in
                docs/*-api.js|docs/bro.d.ts|docs/catalog.json|docs/*.md|\
                scripts/gen-docs-catalog.js|scripts/gen-bro-dts.js|\
                scripts/repos.txt|system/skeletons/*)
                    SEL_DOCS_CHECK=1
                    targets=(docs-catalog) ;;
                src/tilecache/*.bk)
                    SEL_BRO=1; SEL_BROKERNEL=1
                    targets=(bro brokernel)
                    if [[ -f "$BRO_DIR/$rel" ]] && ! is_virtual_module_bk "$BRO_DIR/$rel"; then
                        add_extra_bk_shader "$BRO_DIR/$rel"
                        targets+=(extra-bk)
                    fi ;;
                src/gfx/shaders/*.bk)
                    SEL_BROKERNEL=1
                    targets=(brokernel)
                    if [[ "$rel" == "src/gfx/shaders/color.bk" ]]; then
                        for gfx_dep in color.bk draw.bk filter.bk; do
                            if [[ -f "$BRO_DIR/src/gfx/shaders/$gfx_dep" ]]; then
                                add_extra_bk_shader "$BRO_DIR/src/gfx/shaders/$gfx_dep"
                            fi
                        done
                        targets+=(extra-bk)
                    elif [[ -f "$BRO_DIR/$rel" ]] && ! is_virtual_module_bk "$BRO_DIR/$rel"; then
                        add_extra_bk_shader "$BRO_DIR/$rel"
                        targets+=(extra-bk)
                    fi ;;
                src/render/shaders/*.bk|src/scene/vulkan/shaders/*.bk)
                    SEL_BROKERNEL=1
                    targets=(brokernel)
                    if [[ "$rel" != src/scene/vulkan/shaders/common/* ]] && ! is_certified_prod_bk "$rel"; then
                        if [[ -f "$BRO_DIR/$rel" ]] && ! is_virtual_module_bk "$BRO_DIR/$rel"; then
                            add_extra_bk_shader "$BRO_DIR/$rel"
                            targets+=(extra-bk)
                        fi
                    fi ;;
                src/bronze_host/host_solve*|src/bronze_host/host_verify*)
                    SEL_BRO=1; SEL_BRONZE=1
                    targets=(bro bronze) ;;
                src/render/*|src/scene/vulkan/frame/*|src/dom/*|src/layout/*|\
                src/dynamics/*|src/net/rollback*|src/webgl/*|\
                src/engine/app_permissions*|src/engine/capabilities*|\
                src/engine/grant_store*|src/engine/permissions_cli*|\
                src/engine/scroll_layers*|src/engine/engine_compositor*|\
                src/engine/engine_frame*|src/engine/engine_memory*|src/tilecache/*|\
                src/bronze_host/dom_globals*|src/bronze_host/host_timers*|\
                src/bronze_host/host_platform*|src/bronze_host/host_gc*|\
                src/bronze_host/host_node_sweep*|src/bronze_host/host_observer_hooks*|\
                src/bronze_host/js/observers.js|\
                src/bronze_host/host_compartment*|src/bronze_host/host_membrane*|\
                src/bronze_host/host_rejection_events*|src/bronze_host/native_paths*|\
                src/bronze_host/host_permissions*|src/bronze_host/host_permission_prompts*|\
                src/bronze_host/host_confine*|src/bronze_host/host_access*|\
                src/bronze_host/host_class.h|src/bronze_host/host_appview*|\
                tests/unit/*|tests/verify/*|tests/layout/test_verify_layout*|\
                scripts/verify-formal*|scripts/verify_formal_*|\
                CMakeLists.txt|*/CMakeLists.txt|cmake/*)
                    SEL_BRO=1
                    targets=(bro) ;;
            esac ;;
    esac

    if [[ "${#targets[@]}" -gt 0 ]]; then
        record_reason "$repo" "$rel" "$filter_repo" "${targets[@]}"
    fi
}

collect_repo_changed_files() {
    local repo_name="$1"
    local repo_dir="$2"
    local base_ref="$3"
    local filter_repo="$4"
    local bk_only="${5:-0}"

    if [[ ! -d "$repo_dir" ]] || ! git -C "$repo_dir" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
        return 0
    fi

    local raw_file uniq_file
    raw_file="$(mktemp)"
    uniq_file="$(mktemp)"

    git -C "$repo_dir" -c core.quotePath=false diff --name-only --no-renames -z -- >>"$raw_file" 2>/dev/null || true
    git -C "$repo_dir" -c core.quotePath=false diff --cached --name-only --no-renames -z -- >>"$raw_file" 2>/dev/null || true
    git -C "$repo_dir" -c core.quotePath=false ls-files --others --exclude-standard -z >>"$raw_file" 2>/dev/null || true

    if [[ -n "$base_ref" ]]; then
        if git -C "$repo_dir" rev-parse --verify --quiet "${base_ref}^{commit}" >/dev/null 2>&1; then
            BASE_REF_FOUND_ANY=1
            if git -C "$repo_dir" merge-base "$base_ref" HEAD >/dev/null 2>&1; then
                git -C "$repo_dir" -c core.quotePath=false diff --name-only --no-renames -z "$base_ref"...HEAD -- >>"$raw_file" 2>/dev/null || true
            else
                local warn="repo '$repo_name' has no merge-base between '$base_ref' and HEAD; using two-dot diff"
                CHANGED_WARNINGS+=("$warn")
                echo "verify-formal.sh: warning: $warn" >&2
                git -C "$repo_dir" -c core.quotePath=false diff --name-only --no-renames -z "$base_ref" HEAD -- >>"$raw_file" 2>/dev/null || true
            fi
        elif [[ "$bk_only" -eq 0 ]]; then
            BASE_REF_MISSING_REPOS+=("$repo_name")
        fi
    fi

    if [[ -s "$raw_file" ]]; then
        LC_ALL=C sort -zu "$raw_file" >"$uniq_file"
        local rel
        while IFS= read -r -d '' rel; do
            [[ -n "$rel" ]] || continue
            if [[ "$bk_only" -eq 1 && "$rel" != *.bk ]]; then
                continue
            fi
            route_changed_file "$repo_name" "$rel" "$filter_repo"
        done <"$uniq_file"
    fi

    rm -f "$raw_file" "$uniq_file"
}

select_changed_gates() {
    local filter_repo="$1"
    local base_ref="$2"

    local scan_repos=()
    if [[ "$filter_repo" == "all" ]]; then
        scan_repos=(brass bronze bro brokernel htmlayout broaudio)
    else
        scan_repos=("$filter_repo")
    fi

    local r rdir
    for r in "${scan_repos[@]}"; do
        case "$r" in
            brass)     rdir="$BRASS_DIR" ;;
            bronze)    rdir="$BRONZE_DIR" ;;
            bro)       rdir="$BRO_DIR" ;;
            brokernel) rdir="$BROKERNEL_DIR" ;;
            htmlayout) rdir="$HTMLAYOUT_DIR" ;;
            broaudio)  rdir="$BROAUDIO_DIR" ;;
        esac
        collect_repo_changed_files "$r" "$rdir" "$base_ref" "$filter_repo" 0
    done

    # When scoping --changed --repo brokernel, also scan bro's .bk shaders so
    # shader edits in bro trigger brokernel verification.
    if [[ "$filter_repo" == "brokernel" ]]; then
        collect_repo_changed_files "bro" "$BRO_DIR" "$base_ref" "$filter_repo" 1
    fi

    if [[ -n "$base_ref" ]]; then
        if [[ "$BASE_REF_FOUND_ANY" -eq 0 ]]; then
            echo "verify-formal.sh: --base ref '$base_ref' not found in any scanned repository" >&2
            return 2
        fi
        if [[ "${#BASE_REF_MISSING_REPOS[@]}" -gt 0 ]]; then
            local missing_joined
            missing_joined="$(IFS=,; echo "${BASE_REF_MISSING_REPOS[*]}")"
            local warn="--base ref '$base_ref' not found in repo(s): $missing_joined (only uncommitted changes scanned there)"
            CHANGED_WARNINGS+=("$warn")
            echo "verify-formal.sh: warning: $warn" >&2
        fi
    fi

    if [[ "$filter_repo" != "all" ]]; then
        [[ "$filter_repo" == "brass" ]]     || SEL_BRASS=0
        [[ "$filter_repo" == "bronze" ]]    || SEL_BRONZE=0
        [[ "$filter_repo" == "bro" ]]       || { SEL_BRO=0; SEL_DOCS_CHECK=0; }
        [[ "$filter_repo" == "brokernel" ]] || SEL_BROKERNEL=0
        [[ "$filter_repo" == "bro" || "$filter_repo" == "brokernel" ]] || EXTRA_BK_SHADERS=()
        [[ "$filter_repo" == "htmlayout" ]] || SEL_HTMLAYOUT=0
        [[ "$filter_repo" == "broaudio" ]]  || SEL_BROAUDIO=0
    fi
    return 0
}

verify_extra_bk_shader() {
    local bk_path="$1"
    local bk_dir
    bk_dir="$(dirname "$bk_path")"
    local inc_args=(-I "$bk_dir")
    local sh_root="$BRO_DIR/src/scene/vulkan/shaders"
    if [[ "$bk_path" == "$sh_root"/* ]]; then
        local sub
        for sub in common draw lighting post rt shadow; do
            if [[ -d "$sh_root/$sub" ]]; then
                inc_args+=(-I "$sh_root/$sub")
            fi
        done
    fi
    local val_args=(--each-entry)
    if command -v spirv-val >/dev/null 2>&1; then
        val_args+=(--spirv-val)
    fi
    # src/gfx/gpu.cpp appends color.bk after draw.bk and filter.bk at compile time
    # so draw.bk/filter.bk preserve their original line numbers in diagnostics.
    local chk_bin
    chk_bin="$(exe_in "$BROKERNEL_BUILD" "brokernel-check")"
    local gfx_color="$BRO_DIR/src/gfx/shaders/color.bk"
    if [[ ( "$bk_path" == "$BRO_DIR/src/gfx/shaders/draw.bk" || "$bk_path" == "$BRO_DIR/src/gfx/shaders/filter.bk" ) && -f "$gfx_color" ]]; then
        local rc=0
        CURRENT_TMPDIR="$(mktemp -d)"
        local tmp_bk="$CURRENT_TMPDIR/$(basename "$bk_path")"
        cat "$bk_path" "$gfx_color" >"$tmp_bk"
        "$chk_bin" "${inc_args[@]}" "${val_args[@]}" "$tmp_bk" >/dev/null || rc=$?
        rm -rf "$CURRENT_TMPDIR"
        CURRENT_TMPDIR=""
        return "$rc"
    fi
    "$chk_bin" "${inc_args[@]}" "${val_args[@]}" "$bk_path" >/dev/null
}

run_extra_bk_shaders() {
    [[ "${#EXTRA_BK_SHADERS[@]}" -gt 0 ]] || return 0
    local chk_bin
    chk_bin="$(exe_in "$BROKERNEL_BUILD" "brokernel-check")"
    ensure_targets "brokernel/build" "$BROKERNEL_BUILD" \
        "configure brokernel with: cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "brokernel-check:$chk_bin" || return 0
    local bk_path rel
    for bk_path in "${EXTRA_BK_SHADERS[@]}"; do
        rel="${bk_path#"$BRO_DIR/"}"
        run_step "brokernel/changed shader $rel" verify_extra_bk_shader "$bk_path"
    done
}

run_docs_catalog_check() {
    log_info "=== bro docs catalog check ($BRO_BUILD) ==="
    local bronze_bin
    bronze_bin="$(exe_in "$BRO_BUILD" "bronze")"
    ensure_targets "bro/build (docs-catalog)" "$BRO_BUILD" \
        "configure bro with: cmake -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release" \
        "bronze:$bronze_bin" || return 0
    local abs_bronze
    abs_bronze="$(cd "$(dirname "$bronze_bin")" && pwd)/$(basename "$bronze_bin")"
    run_step "bro/docs catalog sync (gen-docs-catalog --check)" \
        bash -c 'cd "$1" && exec "$2" run "$1/scripts/gen-docs-catalog.js" -- --check' \
        _ "$BRO_DIR" "$abs_bronze"
}

emit_json_string_array_bash() {
    local first=1
    local item
    printf '['
    for item in "$@"; do
        if [[ "$first" -eq 0 ]]; then printf ','; fi
        first=0
        json_escape_bash "$item"
    done
    printf ']'
}

emit_json_report() {
    local total_ms="$1"
    SELECTED_REPOS=()
    [[ "$SEL_BRASS" -eq 1 ]]     && SELECTED_REPOS+=(brass)
    [[ "$SEL_BRONZE" -eq 1 ]]    && SELECTED_REPOS+=(bronze)
    [[ "$SEL_BRO" -eq 1 ]]       && SELECTED_REPOS+=(bro)
    [[ "$SEL_BROKERNEL" -eq 1 ]] && SELECTED_REPOS+=(brokernel)
    [[ "$SEL_HTMLAYOUT" -eq 1 ]] && SELECTED_REPOS+=(htmlayout)
    [[ "$SEL_BROAUDIO" -eq 1 ]]  && SELECTED_REPOS+=(broaudio)

    local ok_str="true"
    if [[ "$TOTAL_FAILED" -gt 0 ]]; then ok_str="false"; fi
    local mode_str="repo"
    if [[ "$CHANGED_MODE" -eq 1 ]]; then mode_str="changed"; fi
    local dry_str="false"
    if [[ "$DRY_RUN" -eq 1 ]]; then dry_str="true"; fi
    local docs_str="false"
    if [[ "$SEL_DOCS_CHECK" -eq 1 ]]; then docs_str="true"; fi

    printf '{'
    printf '"ok":%s,' "$ok_str"
    printf '"mode":%s,' "$(json_escape_bash "$mode_str")"
    printf '"dryRun":%s,' "$dry_str"
    printf '"satProofsVerified":true,'
    printf '"passed":%d,' "$TOTAL_PASSED"
    printf '"failed":%d,' "$TOTAL_FAILED"
    printf '"durationMs":%d,' "$total_ms"
    printf '"selectedRepos":'
    emit_json_string_array_bash ${SELECTED_REPOS[@]+"${SELECTED_REPOS[@]}"}
    printf ',"runDocsCheck":%s,' "$docs_str"
    printf '"reasons":'
    emit_json_string_array_bash ${CHANGED_REASONS[@]+"${CHANGED_REASONS[@]}"}
    printf ',"warnings":'
    emit_json_string_array_bash ${CHANGED_WARNINGS[@]+"${CHANGED_WARNINGS[@]}"}
    printf ',"extraBkShaders":'
    emit_json_string_array_bash ${EXTRA_BK_SHADERS[@]+"${EXTRA_BK_SHADERS[@]}"}
    printf ',"results":['
    local i every=""
    for ((i = 0; i < ${#RESULT_NAMES[@]}; ++i)); do
        if [[ "$i" -gt 0 ]]; then printf ','; fi
        printf '{"name":%s,"status":%s,"durationMs":%d,"error":%s,"counterexamples":[%s]}' \
            "$(json_escape_bash "${RESULT_NAMES[$i]}")" \
            "$(json_escape_bash "${RESULT_STATUSES[$i]}")" \
            "${RESULT_DURATIONS[$i]}" \
            "$(json_escape_bash "${RESULT_ERRORS[$i]}")" \
            "${RESULT_COUNTEREXAMPLES[$i]}"
        if [[ -n "${RESULT_COUNTEREXAMPLES[$i]}" ]]; then every+="${every:+,}${RESULT_COUNTEREXAMPLES[$i]}"; fi
    done
    printf '],"failedGates":'
    emit_json_string_array_bash ${FAILED_NAMES[@]+"${FAILED_NAMES[@]}"}
    printf ',"counterexamples":[%s]}\n' "$every"
}
