#!/bin/bash
# Cuts a release, as camillia-mt does: works out the version, writes
# RELEASE_NOTES.md (drafted by Claude from the changes since the last tag) and
# has you review it, commits the notes, pushes, and dispatches
# .github/workflows/release.yml, which tests, builds, tags and publishes on
# GitHub. Nothing is built here.
#
# The notes are committed, not written by the workflow, because the firmware
# embeds RELEASE_NOTES.md (Settings > Release notes): the device shows the
# same text the release publishes, and you read it before anyone else does.
#
# Run it from main with the work committed. Only RELEASE_NOTES.md may be
# uncommitted; anything else would not be in the release.

set -euo pipefail

APP_NAME="Scheff for Zello"
APP_ABOUT="a Zello push-to-talk client for ESP32 handhelds (LilyGO T-Deck, T-Display P4, Seeed Wio Tracker L2, Tanmatsu, M5Stack Tab5, M5Stack Cardputer-Adv) and the M5Stack CardputerZero (a Linux .deb)"

NOTES_FILE="RELEASE_NOTES.md"
cd "$(dirname "$0")/.."

usage() {
    cat <<EOF
Usage: scripts/release.sh [options]

Writes and reviews $NOTES_FILE, commits and pushes it, and dispatches the
Release workflow, which builds, tags and publishes on GitHub.

  --version V            Release exactly V (e.g. 3.2.1). Default: asks,
                         offering the next patch after the latest tag.
  --notes-only           Write and review $NOTES_FILE, then stop: nothing is
                         committed or dispatched. Works on uncommitted work.
  --use-committed-notes  Publish $NOTES_FILE as it stands instead of drafting
                         new notes (written earlier with --notes-only).
  --force                Re-cut a version that is already released, replacing
                         it, without asking.
  -y, --yes              Accept the defaults and the drafted notes without
                         asking.
  -h, --help             This text.

Drafting needs ANTHROPIC_API_KEY or a signed-in 'claude' CLI.
EOF
}

VERSION_ARG="" NOTES_ONLY=false USE_COMMITTED=false FORCE=false YES=false
while [[ $# -gt 0 ]]; do
    case "$1" in
        --version) VERSION_ARG="${2:?--version needs a value}"; shift ;;
        --version=*) VERSION_ARG="${1#*=}" ;;
        --notes-only) NOTES_ONLY=true ;;
        --use-committed-notes) USE_COMMITTED=true ;;
        --force) FORCE=true ;;
        -y|--yes) YES=true ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $1 (see --help)" >&2; exit 1 ;;
    esac
    shift
done
if [[ "$NOTES_ONLY" == true && "$USE_COMMITTED" == true ]]; then
    echo "--notes-only writes the notes; --use-committed-notes reuses them. Pick one." >&2
    exit 1
fi

interactive() { [[ -t 0 && "$YES" != true ]]; }

confirm() {
    local ans
    interactive || return 0
    read -rp "$1 [y/N]: " ans || ans=n
    [[ "$ans" == [yY]* ]]
}

# ── Preflight ────────────────────────────────────────────────────────────────
if [[ "$NOTES_ONLY" != true ]]; then
    command -v gh >/dev/null || { echo "The GitHub CLI (gh) is needed to dispatch the release." >&2; exit 1; }
    branch=$(git rev-parse --abbrev-ref HEAD)
    if [[ "$branch" != main ]]; then
        echo "Releases are cut from main, not $branch." >&2
        exit 1
    fi
    stray=$(git status --porcelain | grep -v " ${NOTES_FILE}\$" || true)
    if [[ -n "$stray" ]]; then
        echo "Commit or stash these first; GitHub builds the pushed commit, so they would not be released:" >&2
        printf '%s\n' "$stray" | sed 's/^/  /' >&2
        exit 1
    fi
    # The workflow pushes its own "Release vX" commit, so this clone is
    # usually one behind.
    git fetch -q --tags origin main
    if ! git merge -q --ff-only origin/main; then
        echo "main has diverged from origin/main; sort that out first." >&2
        exit 1
    fi
fi
git fetch -q --tags origin 2>/dev/null || true

# ── Version ──────────────────────────────────────────────────────────────────
PREV_TAG=$(git tag --list 'v[0-9]*.[0-9]*.[0-9]*' --sort=-v:refname | head -n1)
if [[ -n "$PREV_TAG" ]]; then
    IFS=. read -r major minor patch <<<"${PREV_TAG#v}"
    SUGGESTED="$major.$minor.$((patch + 1))"
else
    SUGGESTED=$(head -n1 VERSION)
fi
VERSION="${VERSION_ARG#v}"
if [[ -z "$VERSION" ]]; then
    VERSION="$SUGGESTED"
    if interactive; then
        echo "Latest release: ${PREV_TAG:-none}"
        read -rp "Version to release [$SUGGESTED]: " ans || ans=""
        VERSION="${ans:-$SUGGESTED}"
        VERSION="${VERSION#v}"
    fi
fi
if ! [[ "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "'$VERSION' is not a MAJOR.MINOR.PATCH version." >&2
    exit 1
fi
TAG="v$VERSION"

RECREATE=false
if git rev-parse -q --verify "refs/tags/$TAG" >/dev/null; then
    if [[ "$NOTES_ONLY" == true ]]; then
        :
    elif [[ "$FORCE" == true ]]; then
        RECREATE=true
    elif [[ -t 0 && "$YES" != true ]] && confirm "$TAG is already released. Replace it?"; then
        RECREATE=true
    else
        echo "$TAG is already released. Pass --force to replace it." >&2
        exit 1
    fi
    # Re-cutting: the notes describe what changed since the release before.
    PREV_TAG=$(git tag --list 'v[0-9]*.[0-9]*.[0-9]*' --sort=-v:refname | grep -vx "$TAG" | head -n1 || true)
fi

# ── Release notes ────────────────────────────────────────────────────────────
# Put the file back as it was if this run stops before committing it.
NOTES_BACKUP=$(mktemp)
NOTES_EXISTED=false
if [[ -f "$NOTES_FILE" ]]; then
    cp "$NOTES_FILE" "$NOTES_BACKUP"
    NOTES_EXISTED=true
fi
KEEP_NOTES=false
restore_notes() {
    if [[ "$KEEP_NOTES" != true ]]; then
        if [[ "$NOTES_EXISTED" == true ]]; then cp "$NOTES_BACKUP" "$NOTES_FILE"; else rm -f "$NOTES_FILE"; fi
    fi
    rm -f "$NOTES_BACKUP"
}
trap restore_notes EXIT

# One prompt to Claude, the answer on stdout: the API when ANTHROPIC_API_KEY
# is set, else the signed-in claude CLI.
ask_model() {
    local prompt="$1"
    if [[ -n "${ANTHROPIC_API_KEY:-}" ]]; then
        jq -n --arg p "$prompt" \
            '{model:"claude-opus-5", max_tokens:16000, thinking:{type:"adaptive"},
              messages:[{role:"user",content:$p}]}' \
        | curl -sS --max-time 180 https://api.anthropic.com/v1/messages \
            -H "content-type: application/json" \
            -H "x-api-key: ${ANTHROPIC_API_KEY}" \
            -H "anthropic-version: 2023-06-01" \
            --data @- \
        | jq -r '.content[]? | select(.type=="text") | .text'
    elif command -v claude >/dev/null 2>&1; then
        claude -p "$prompt"
    else
        return 1
    fi
}

draft_notes() {
    local base="${PREV_TAG:-}" range log diffstat diff untracked
    if [[ -n "$base" ]]; then range="$base..HEAD"; else range="HEAD"; base=$(git rev-list --max-parents=0 HEAD | tail -n1); fi
    log=$(git log "$range" --no-merges --pretty=format:'- %s' | grep -v '^- Release v' | head -200 || true)
    # Against the working tree, so --notes-only on uncommitted work sees it.
    diffstat=$(git diff --stat "$base" -- . ':(exclude)dist' ':(exclude)RELEASE_NOTES.md' | tail -40 || true)
    diff=$(git diff "$base" --unified=0 -- . ':(exclude)dist' ':(exclude)*.bin' ':(exclude)RELEASE_NOTES.md' \
               ':(exclude)site' ':(exclude)components' | head -2000 || true)
    untracked=$(git ls-files --others --exclude-standard | head -40 || true)
    [[ -n "$log" || -n "$diff" ]] || return 1

    ask_model "You are writing release notes for $APP_NAME, $APP_ABOUT.

Summarize what changed in release $TAG for the people who install and use it.

Rules:
- Group under '### New', '### Changed', '### Fixed'. Omit any empty section.
- One line per user-visible change, written for a device owner, not a developer.
- Name the affected board(s) when a change is board-specific.
- Skip pure refactors, tests, CI and release tooling, dependency and version bumps.
- Commit subjects can be terse. When one is, work out what changed from the
  diff; if you still cannot tell what it means for a user, leave it out silently.
- Some of the work may not be committed yet; the diff is the authoritative record.
- This text is published verbatim and shown on the device. Never address the
  reader or the requester, never ask questions, and never explain what you left
  out. Output nothing but the section headers and their bullet lines.

Commits since ${PREV_TAG:-the start} (may be empty):
$log

Files changed:
$diffstat

New files not yet tracked by git:
$untracked

Diff (zero context, truncated):
$diff"
}

show_notes() {
    echo ""
    echo "──────── $1 ────────"
    cat "$NOTES_FILE"
    echo "────────────────────────────────"
}

if [[ "$USE_COMMITTED" == true ]]; then
    if [[ ! -s "$NOTES_FILE" ]]; then
        echo "$NOTES_FILE is empty; write it first (--notes-only), or leave off --use-committed-notes." >&2
        exit 1
    fi
    show_notes "release notes for $TAG"
else
    echo "Drafting release notes for $TAG since ${PREV_TAG:-the first commit}..."
    draft=$(draft_notes || true)
    if [[ -z "${draft//[[:space:]]/}" ]]; then
        echo "Could not draft release notes (no ANTHROPIC_API_KEY and no usable 'claude' CLI," >&2
        echo "or the request failed). $NOTES_FILE is unchanged." >&2
        exit 1
    fi
    printf '%s\n' "$draft" > "$NOTES_FILE"
    show_notes "proposed release notes for $TAG"
    while interactive; do
        read -rp "Use these notes? [Y]es / [e]dit / [n]o: " ans || ans=y
        case "${ans:-y}" in
            [yY]*) break ;;
            [eE]*) "${EDITOR:-vi}" "$NOTES_FILE"; show_notes "edited release notes" ;;
            [nN]*) echo "Discarded; $NOTES_FILE is unchanged." >&2; exit 1 ;;
        esac
    done
    if [[ ! -s "$NOTES_FILE" ]]; then
        echo "$NOTES_FILE is empty; nothing to release with." >&2
        exit 1
    fi
fi

if [[ "$NOTES_ONLY" == true ]]; then
    KEEP_NOTES=true
    echo ""
    echo "Release notes for $TAG are in $NOTES_FILE. Nothing was committed or dispatched."
    echo "To release with them, commit your work, then:"
    echo "  scripts/release.sh --version $VERSION --use-committed-notes"
    exit 0
fi

# ── Commit, push, dispatch ───────────────────────────────────────────────────
echo ""
echo "Ready to release $TAG:"
echo "  notes:    $NOTES_FILE, published as written and shown on the device"
[[ "$RECREATE" == true ]] && echo "  replaces: the existing $TAG release"
echo "  then:     push main and dispatch the Release workflow, which tests,"
echo "            builds every board, tags $TAG and publishes"
confirm "Go ahead?" || { echo "Stopped; nothing was committed." >&2; exit 1; }

git add -- "$NOTES_FILE"
if ! git diff --cached --quiet; then
    # [skip ci]: the Release workflow builds this commit itself.
    git commit -q -m "Prepare release $TAG [skip ci]"
fi
KEEP_NOTES=true
git push -q origin main

prev_run=$(gh run list --workflow=release.yml --limit 1 --json databaseId -q '.[0].databaseId' 2>/dev/null || true)
gh workflow run release.yml --ref main -f version="$VERSION" -f recreate="$RECREATE"
echo "Dispatched $TAG. Waiting for the run to appear..."
run_id=""
for _ in $(seq 1 15); do
    sleep 2
    run_id=$(gh run list --workflow=release.yml --limit 1 --json databaseId -q '.[0].databaseId' 2>/dev/null || true)
    [[ -n "$run_id" && "$run_id" != "$prev_run" ]] && break
    run_id=""
done
if [[ -n "$run_id" ]]; then
    gh run view "$run_id" --json url -q .url
    echo "Follow it with:  gh run watch $run_id"
else
    echo "Not visible yet; check: gh run list --workflow=release.yml"
fi
