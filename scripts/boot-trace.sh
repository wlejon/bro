#!/usr/bin/env bash
# Runs an app in a window with the boot trace on (src/util/boot_trace.h) and
# prints what a user in front of the window saw: the boot's phases, what the
# splash said and when, and the longest stretches with no frame presented and
# with no events pumped. The window is closed when the trace ends.
#
#   scripts/boot-trace.sh [--cold] [--secs N] [--bro PATH] [-v] <appdir> [bro args...]
#
#   --cold      empty code, kernel and pipeline caches (a first launch)
#   --secs N    how long the trace runs (default 30)
#   --bro PATH  the bro executable (default build-release/bro)
#   -v          every mark, not only the phases and the gaps
#
# The trace's JSON lines are kept at $BOOT_TRACE_OUT (default a temp file),
# whose path is printed last.
set -u

secs=30
cold=0
verbose=0
here="$(cd "$(dirname "$0")/.." && pwd)"
bro="$here/build-release/bro"
while [ $# -gt 0 ]; do
    case "$1" in
        --cold) cold=1; shift ;;
        --secs) secs="$2"; shift 2 ;;
        --bro) bro="$2"; shift 2 ;;
        -v) verbose=1; shift ;;
        *) break ;;
    esac
done
[ $# -ge 1 ] || { sed -n '2,16p' "$0"; exit 2; }
app="$1"; shift

out="${BOOT_TRACE_OUT:-$(mktemp "${TMPDIR:-/tmp}/boot-trace.XXXXXX")}"
tmp=""
if [ "$cold" = 1 ]; then
    tmp="$(mktemp -d "${TMPDIR:-/tmp}/boot-trace-caches.XXXXXX")"
    export BRO_CODE_CACHE_DIR="$tmp/code" BRO_KERNEL_CACHE_DIR="$tmp/kernel" BRO_PIPELINE_CACHE_DIR="$tmp/pipeline"
fi
export BRO_BOOT_TRACE="$out" BRO_BOOT_TRACE_SECS="$secs"

# bro writes bro.log into its working directory: run it from one of its own.
app="$(cd "$app" && pwd)"
bro="$(cd "$(dirname "$bro")" && pwd)/$(basename "$bro")"
run="$(mktemp -d "${TMPDIR:-/tmp}/boot-trace-run.XXXXXX")"
(cd "$run" && exec "$bro" "$app" "$@" > /dev/null 2>&1) &
pid=$!
# The trace ends itself at --secs; the window is closed a moment after.
( sleep $((secs + 3)); kill -TERM "$pid" 2> /dev/null; sleep 5; kill -KILL "$pid" 2> /dev/null ) &
killer=$!
wait "$pid" 2> /dev/null
kill "$killer" 2> /dev/null
wait "$killer" 2> /dev/null
[ -n "$tmp" ] && rm -rf "$tmp"
cat "$run"/*.log > "$out.log" 2> /dev/null
rm -rf "$run"

# One line a record: t, kind, what, detail.
fields() { sed -E 's/^\{"t":([0-9.]+),"k":"([a-z]+)","w":"([^"]*)"(,"d":"(.*)")?\}$/\1	\2	\3	\5/' "$out"; }
if [ "$verbose" = 1 ]; then
    fields | awk -F'\t' '$2 == "mark" { printf "%8.0f  %-16s %s\n", $1, $3, $4 }'
else
    # Phases, and what the splash said only when it changed its first word
    # (a percentage ticking is not a phase).
    fields | awk -F'\t' '
        $2 != "mark" { next }
        $3 == "splash" || $3 == "status" {
            split($4, w, " "); k = $3 ":" w[1] " " w[2]
            if (k == last[$3]) next
            last[$3] = k
        }
        $3 ~ /^gap / || $3 == "summary" { next }
        { printf "%8.0f  %-16s %s\n", $1, $3, $4 }'
fi
echo
fields | awk -F'\t' '$3 ~ /^gap / { printf "%-12s %s\n", $3, $4 }'
fields | awk -F'\t' '$3 == "summary" { print $4 }'
grep -E "first frame|compiled .* in [0-9]+ ms" "$out.log" | sed 's/^/log: /'
echo "trace: $out (log $out.log)"
