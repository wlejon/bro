#!/usr/bin/env bash
# Publish a workflow's packaged zips as the repository's rolling "nightly"
# release. One copy of this script lives in every repo with a nightly workflow
# (bro, bronze, brass, ffmpeg-bro); scripts/sync-deps.sh keeps them identical
# to bro's.
#
#   scripts/ci/publish-nightly.sh <artifacts-dir>
#
# Environment: GH_TOKEN and GITHUB_SHA (set by Actions), NIGHTLY_NOTES (the
# repository's own paragraphs, appended below the build line).
#
# Each zip is named <name>-nightly-<YYYYMMDD>-<sha>-<platform>.zip by its build
# job and published as <name>-<platform>.zip, so a download link never
# changes: /releases/latest/download/bro-linux-x64.zip is always the newest
# night's. The zip's top folder keeps the dated name, and the notes give the
# commit.
#
# The release is deleted and created again rather than edited. An edited
# release keeps its first publish date, sends watchers nothing, and its
# "Source code" archives can be served from GitHub's cache of the tag's old
# commit; a new one has none of that. The cost is a few seconds a night in
# which the repository has no nightly release.
#
# --latest is explicit: nightly is the only release these repositories
# publish, so it must be what GitHub serves at /releases/latest. Without it,
# GitHub picks the most recent other non-prerelease, such as bro's
# skia-prebuilt-m147 build input.
set -euo pipefail

dir="${1:?usage: publish-nightly.sh <artifacts-dir>}"
: "${GITHUB_SHA:?GITHUB_SHA is not set}"

shopt -s nullglob
zips=("$dir"/*.zip)
if ((${#zips[@]} == 0)); then
    echo "publish-nightly: no zips in $dir" >&2
    exit 1
fi

stable=()
for zip in "${zips[@]}"; do
    base="$(basename "$zip")"
    name="$(sed -E 's/-nightly-[0-9]{8}-[0-9a-f]+-/-/' <<<"$base")"
    if [[ "$name" == "$base" ]]; then
        echo "publish-nightly: $base is not named <name>-nightly-<date>-<sha>-<platform>.zip" >&2
        exit 1
    fi
    mv "$zip" "$dir/$name"
    stable+=("$dir/$name")
    echo "$base -> $name"
done

today="$(date -u +%Y-%m-%d)"
committed="$(TZ=UTC git log -1 --format=%cd --date=format-local:%Y-%m-%d "$GITHUB_SHA")"
notes="Automated nightly build of \`${GITHUB_SHA::7}\` (committed $committed), built $today."
if [[ -n "${NIGHTLY_NOTES:-}" ]]; then
    notes+=$'\n\n'"$NIGHTLY_NOTES"
fi

# **Refuse before the delete, not after it.** The job's GITHUB_TOKEN has no
# `workflows` permission, and GitHub will not let such a token create a tag at
# a commit whose .github/workflows differ from main's: the create answers
# "HTTP 403: Resource not accessible by integration". A run that started on a
# commit and outlived a push that changed a workflow (2026-12-06: dispatched on
# 441a39de, 64a62524 changed nightly.yml during its two hours) deleted the
# night before's release and then could not make this one, leaving no nightly
# for install.sh to fetch. Stopping here keeps the old one up; the next run,
# at main's head, publishes.
git fetch --quiet --depth=1 origin main
if ! git diff --quiet "$GITHUB_SHA" FETCH_HEAD -- .github/workflows; then
    echo "publish-nightly: main's .github/workflows changed since ${GITHUB_SHA::7} was built;" \
         "a GITHUB_TOKEN cannot tag it, so the current nightly is left in place" >&2
    exit 1
fi

gh release delete nightly --yes --cleanup-tag 2>/dev/null || true
gh release create nightly \
    --target "$GITHUB_SHA" \
    --title "Nightly ($today)" \
    --notes "$notes" \
    --latest \
    "${stable[@]}"
