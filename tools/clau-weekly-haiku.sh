#!/bin/bash
# Gives every weekly its Haiku packages: GitHub cannot build them, so the owner's
# server does (tools/haiku-release.sh), from the same commit. A scheduled task on the
# main PC runs this every 5 minutes, as GitHub has no way in to the server:
#   - while GitHub builds a weekly, the server builds that commit for Haiku;
#   - once GitHub is done with the weekly's page, the packages are added to it.
#
#   tools/clau-weekly-haiku.sh           build and add what is missing
#   tools/clau-weekly-haiku.sh --check   only say what it would do
#
# Git Bash, with gh signed in. When the server is off it is tried again every time;
# after a failed build, an hour later and then once a day. A weekly older than 3 days
# gets "not built this week" instead. The log is ../Versions/Weekly/haiku.log, beside
# the last weekly's packages; the same message again is not repeated there.
set -euo pipefail
export GH_REPO=${GH_REPO:-BeigeEmu/Beige}
here=$(cd "$(dirname "$0")" && pwd)
root=$(git -C "$here" rev-parse --show-toplevel)
main=$(dirname "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir)")
out=${WEEKLY_OUT:-$main/../Versions/Weekly}
later="follows later: built separately"
check=; [ "${1:-}" != --check ] || check=1
mkdir -p "$out"
if [ -z "$check" ]; then
    # One at a time, also when started by hand. The task is stopped after 4 hours.
    find "$out" -maxdepth 1 -name lock -mmin +245 -exec rmdir {} \;
    mkdir "$out/lock" 2>/dev/null || { echo "already running (or remove $out/lock)"; exit 0; }
    exec > >(tee -a "$out/haiku.log") 2>&1
    log=$!
    # The task's hidden console closes with this script: let the log be written first.
    trap 'rmdir "$out/lock"; exec >&- 2>&-; wait $log || true' EXIT
fi
say() { echo "[$(date '+%F %T')] $*"; }
# Says why there is nothing to do, and ends.
idle() {
    last=$(tail -n 1 "$out/haiku.log" 2>/dev/null || true)
    [ -z "$check" ] && [ "${last#*] }" = "$*" ] || say "$*"
    exit 0
}
ask() { gh "$@" 2>/dev/null; }
silent="GitHub does not answer, or gh is not signed in"

# The newest weekly, and what its page still lacks.
list=$(ask release list -R "$GH_REPO" -L 50 --json tagName,isPrerelease,isDraft \
        -q '.[]|select(.isPrerelease and (.isDraft|not))|.tagName') || idle "$silent"
tag=$(echo "$list" | { grep -E '^weekly-[0-9]{4}-[0-9]{2}-[0-9]{2}(-[0-9]+)?$' || true; } | sort -V | tail -n 1)
variants= page=
if [ -n "$tag" ]; then
    body=$(ask release view "$tag" -R "$GH_REPO" --json body -q .body) || idle "$silent"
    [[ $body != *"| Haiku x86_64 (Qt) | $later"* ]] || variants="qt"
    [[ $body != *"| Haiku x86_64 (native) | $later"* ]] || variants="$variants native"
    variants=${variants# }
fi
# Weekly runs that are not done. Trials are not published, so they get no Haiku build.
runs=$(ask run list -R "$GH_REPO" -w weekly.yml -L 20 --json databaseId,number,headSha,headBranch,status,displayTitle,createdAt \
        -q '.[]|select(.status!="completed" and .headBranch=="master" and .displayTitle=="Weekly build")|"\(.databaseId) \(.number) \(.headSha) \(.createdAt[0:10])"') || idle "$silent"
read -r id number sha day <<< "$runs" || true
if [ -n "$variants" ]; then
    page=$(ask api "repos/$GH_REPO/commits/$tag" -q .sha) || idle "$silent"
    # Its run still writes to the page (macOS comes last): build, but leave the page alone.
    busy=; [ "${sha:-}" != "$page" ] || busy=1
    sha=$page number=${number:-0}
elif [ -n "${id:-}" ]; then
    # Not published yet. Nothing to do when its first job found nothing new.
    go=$(ask run view "$id" -R "$GH_REPO" --json jobs \
        -q '[.jobs[]|select((.name|startswith("Packages / ")) and .conclusion!="skipped")]|length') || idle "$silent"
    [ "$go" -gt 0 ] || idle "a weekly run has started, nothing to build yet"
    # The tag it is going to get, as "clau-weekly.sh plan" makes it.
    base=weekly-$day new=weekly-$day n=2
    while grep -qx -- "$new" <<< "$list"; do new=$base-$n; n=$((n + 1)); done
    if [ "$new" != "$base" ]; then
        # Published already, and only its macOS package is still to come?
        page=$(ask api "repos/$GH_REPO/commits/$tag" -q .sha) || idle "$silent"
        [ "$page" != "$sha" ] || idle "$tag has nothing to add"
    fi
    tag=$new variants="qt native" busy=1
else
    idle "${tag:-no weekly yet}${tag:+ has nothing to add}"
fi

day=${tag#weekly-}; day=${day:0:10}
age=$((($(date -u +%s) - $(date -u -d "$day" +%s)) / 86400))
pkg=$out/$tag
add() { bash "$here/clau-weekly.sh" add "$tag" "Haiku x86_64 ($1)" "$2"; }
label() { [ "$1" = qt ] && echo Qt || echo native; }
if [ $age -gt 3 ]; then
    say "$tag, $age days old, needs: $variants; too old: marking it as not built"
    [ -z "$check" ] || exit 0
    for v in $variants; do add "$(label $v)" "$pkg/none"; done
    exit 0
fi
# Packages here already were built before, but not added. Another commit's are no use.
if [ -d "$pkg" ] && [ "$(cat "$pkg/commit" 2>/dev/null || true)" != "$sha" ]; then
    [ -n "$check" ] || rm -rf "$pkg"
fi
build=
for v in $variants; do
    name=beige; [ $v = qt ] || name=beige_native
    compgen -G "$pkg/$name-*.hpkg" >/dev/null || build="$build $v"
done
build=${build# }
if [ -n "$build" ]; then
    fails=$(cat "$pkg/failed" 2>/dev/null || echo 0)
    wait=60; [ "$fails" -le 1 ] || wait=1440
    [ "$fails" = 0 ] || [ -n "$(find "$pkg/failed" -mmin +$wait)" ] || idle "$tag: the Haiku build failed, $fails so far; waiting to try again"
    [ -z "$check" ] || idle "$tag, $age days old, to build: $build (${sha:0:10})"
    ssh -o BatchMode=yes -o ConnectTimeout=10 -o LogLevel=ERROR "${HAIKU_SERVER:-server}" hostname </dev/null >/dev/null 2>&1 ||
        idle "$tag: the server does not answer"
    say "$tag: building Haiku $build from ${sha:0:10}"
    mkdir -p "$pkg"; echo "$sha" > "$pkg/commit"
    git -C "$root" fetch -q "https://github.com/$GH_REPO.git" "$sha"
    if ! HAIKU_VARIANTS=$build bash "$here/haiku-release.sh" "$tag" "$number" "$sha" "$pkg"; then
        echo $((fails + 1)) > "$pkg/failed"
        say "$tag: the Haiku build failed"
        exit 1
    fi
    say "$tag: Haiku built"
    # The page may have come meanwhile; the next time, 5 minutes later, sees it.
    [ -z "$busy" ] || exit 0
fi
[ -z "$busy" ] || idle "$tag: Haiku is built, waiting for GitHub to finish"
[ -z "$check" ] || idle "$tag, to add: $variants"
for v in $variants; do
    add "$(label $v)" "$pkg"
    say "$tag: Haiku $v added"
done
# Only the newest weekly's packages are kept here.
find "$out" -mindepth 1 -maxdepth 1 -type d -name 'weekly-*' ! -name "$tag" -exec rm -rf {} +
