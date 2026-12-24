#!/bin/bash
# tests/ci/crown_base.sh <aarch64|x86> <out.bin>
# The .text of the bare-metal kernel built from the base commit with THIS host's
# toolchain. An absolute hash pinned in a test script goes stale with the first
# intended bare-metal change (and with every other gcc), so the scripts compare
# with this instead, as the CI job crown-text-identity does.
# Base = $CROWN_BASE; default: HEAD when the tree has uncommitted changes, else HEAD^.
# The sources come from `git archive` into a scratch copy: the tree is not touched.
# Exit 0 = <out.bin> written, 3 = no base commit here (shallow clone), 1 = build failed.
set -u
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
[ $# = 2 ] || { echo "usage: crown_base.sh <aarch64|x86> <out.bin>" >&2; exit 1; }
case "$1" in
    aarch64) CC_PFX=aarch64-linux-gnu- ;;
    x86)     CC_PFX=i686-linux-gnu- ;;
    *) echo "[crown-base] unknown arch $1" >&2; exit 1 ;;
esac
if [ -n "${CROWN_BASE:-}" ]; then base="$CROWN_BASE"
elif [ -n "$(git -C "$ROOT" status --porcelain --untracked-files=no 2>/dev/null)" ]; then base=HEAD
else base='HEAD^'; fi
sha=$(git -C "$ROOT" rev-parse -q --verify "$base^{commit}" 2>/dev/null) \
    || { echo "[crown-base] no commit $base here" >&2; exit 3; }
T="$(mktemp -d /tmp/crown_base.XXXXXX)"
trap 'rm -rf "$T"' EXIT
git -C "$ROOT" archive "$sha" | tar -C "$T" -xf - || exit 1
make -C "$T/boot/$1" kernel.elf > "$T/build.log" 2>&1 \
    || { tail -5 "$T/build.log" >&2; echo "[crown-base] build of $sha failed" >&2; exit 1; }
"${CC_PFX}objcopy" -O binary -j .text "$T/boot/$1/kernel.elf" "$2" || exit 1
echo "[crown-base] $1 .text of $base (${sha:0:12}): $(sha256sum "$2" | cut -d' ' -f1)"
