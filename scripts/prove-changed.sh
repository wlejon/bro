#!/usr/bin/env bash
# Proves each JS function a change makes under src/ against its version
# before the change, with `bronze prove-equiv --changed` (only functions
# whose IL, or that of a module function they call, differs are compared).
#
#   scripts/prove-changed.sh                 the working tree against HEAD
#   scripts/prove-changed.sh <rev>           <rev> against <rev>^
#   scripts/prove-changed.sh <a>..<b>        <b> against <a>
#
# Options: --bronze <path> (else $BRONZE, else the newest build*/bronze),
# --all (print every function's verdict, not only those that are not
# EQUIVALENT). Exits 1 when a function has a counterexample: the two versions
# compute something different, which a refactor should not.
set -euo pipefail

cd "$(git rev-parse --show-toplevel)"

bronze="${BRONZE:-}"
all=0
range=""
while [ $# -gt 0 ]; do
    case "$1" in
        --bronze) bronze="$2"; shift 2 ;;
        --all) all=1; shift ;;
        -h|--help) sed -n '2,14p' "$0"; exit 0 ;;
        *) range="$1"; shift ;;
    esac
done

if [ -z "$bronze" ]; then
    bronze="$(ls -t build*/bronze build*/*/bronze 2>/dev/null | head -1 || true)"
fi
if [ -z "$bronze" ] || [ ! -x "$bronze" ]; then
    echo "prove-changed: no bronze CLI (build bro, or pass --bronze / set BRONZE)" >&2
    exit 2
fi

if [ -z "$range" ]; then
    oldRev="HEAD"; newRev=""
elif [[ "$range" == *..* ]]; then
    oldRev="${range%%..*}"; newRev="${range##*..}"
else
    oldRev="$range^"; newRev="$range"
fi

if [ -n "$newRev" ]; then
    files="$(git diff --name-only --diff-filter=M "$oldRev" "$newRev" -- 'src/*.js')"
else
    files="$(git diff --name-only --diff-filter=M "$oldRev" -- 'src/*.js')"
fi
if [ -z "$files" ]; then
    echo "prove-changed: no JS under src/ changed"
    exit 0
fi

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

status=0
counts=""
while IFS= read -r f; do
    base="$(basename "$f")"
    mkdir -p "$tmp/old" "$tmp/new"
    git show "$oldRev:$f" > "$tmp/old/$base"
    if [ -n "$newRev" ]; then
        git show "$newRev:$f" > "$tmp/new/$base"
    else
        cp "$f" "$tmp/new/$base"
    fi
    out="$("$bronze" prove-equiv "$tmp/old/$base" "$tmp/new/$base" --changed 2>&1 || true)"
    verdicts="$(printf '%s\n' "$out" | grep -E '^[^ ]+: (EQUIVALENT|BOUNDED|COUNTEREXAMPLE|UNKNOWN)' || true)"
    if [ -z "$verdicts" ]; then
        if grep -q 'unchanged\|not paired' <<< "$out"; then
            if grep -q 'not paired' <<< "$out"; then
                echo "$f"
                grep 'not paired' <<< "$out" | sed 's/^/    /'
            fi
            continue
        fi
        echo "$f: not compared"
        printf '%s\n' "$out" | head -3 | sed 's/^/    /'
        continue
    fi
    shown="$verdicts"
    [ "$all" = 1 ] || shown="$(grep -v ': EQUIVALENT' <<< "$verdicts" || true)"
    unpaired="$(grep 'not paired' <<< "$out" || true)"
    [ -z "$unpaired" ] || shown="${shown:+$shown$'\n'}$unpaired"
    if [ -n "$shown" ]; then
        echo "$f"
        printf '%s\n' "$shown" | sed 's/^/    /'
    fi
    counts="$counts$(printf '%s\n' "$verdicts" | sed -E 's/^[^ ]+: ([A-Z]+).*/\1/')"$'\n'
    if grep -q ': COUNTEREXAMPLE' <<< "$verdicts"; then status=1; fi
done <<< "$files"

summary="$( (grep -v '^$' <<< "$counts" || true) | sort | uniq -c | awk '{printf "%s%d %s", sep, $1, $2; sep=", "}')"
echo "prove-changed: ${summary:-nothing compared}"
exit $status
