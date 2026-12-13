#!/bin/bash
# tests/host/run_b6s6_shelf.sh - B6 step 6, first slice (research/b6-step6.md §3):
# the corpus shelf on the product DMN path, one node, no round. Written before
# the code (2026-12-13): on a tree without it `student shelftest` is not a
# command and `cradle probe` has no [b6s6-shelf] line, so every check is red.
#
#   S1 the lessons leaving the ring also go to the shelf: after two `ark rec
#      teach` of a consented record, `cradle probe` says [b6s6-shelf] segs=1 ark=1
#   S2 `ark rec learn 1 no` -> the shelf has no ark bytes (ark=0)
#   D1 (`student shelftest`) an empty shelf: the DMN pass windows are byte for
#      byte the ones with the shelf branch skipped (the store drawing too)
#   D2 a 1.5 MB shelf on one node: of 4,096 DMN passes at least 1/4 take a
#      window from the shelf, at least 1,000 distinct starts, each window a
#      slice of the shelf
#   D3 (second slice, feat/b6s6-shard) the same 1.5 MB shelf on 4 members of a
#      round: member r's first shelf window starts at st_shard_start(r, 4, W),
#      the 4 starts differ; 1 member (no round) starts at 0
#   DET6 (slice 2b) members 0..3 of 4 on the 1.5 MB shelf and on a shelf of
#      W 387: member r's c-th shelf window is (st_shard_start(r,4,W)+c) mod W,
#      b6_pair_test shardn's order, and the 4 walks cover every window once
#      (the order only; the product's merge is not shardn's, b6-step6.md §6)
#   D4 a withdrawn ark record: its bytes are 0 times in the shelf, in the file
#      image (and in ns1_corpus.bin when persistence is on), and in the windows
#      of 4,096 DMN passes after; the net records beside it stay
# Falsifiers (each must turn its checks red; the plain build must be ALL PASS):
#   -DB6S6_NC_NONE -> D2 D3 DET6     -DB6S6_NC_KEEP_ON_DROP -> D4 S2
#   -DB6S6_NC_NO_SHARD -> D3 DET6 (every member from window 0)
#   -DB6S6_NC_CUR_ALL -> DET6 (a ring pass moves the shelf cursor too)
# Output: "[b6s6] <build> <check> PASS|FAIL", then ALL PASS (exit 0) or RED (1).
# Rebuilds boot/linux* with EXTRA_CFLAGS and cleans it afterwards.
# Env: B6S6_ONLY=plain runs the plain build alone.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
WORK="$(mktemp -d /tmp/b6s6.XXXXXX)"
trap 'rm -rf "$WORK"; make -C "$BOOT" clean >/dev/null 2>&1' EXIT

build() { make -C "$BOOT" clean >/dev/null 2>&1; make -C "$BOOT" -j3 EXTRA_CFLAGS="$1" > "$WORK/build.log" 2>&1; }
run() {  # <tag> <log> <commands...>: one node on the ARK image <tag>.img, persistence on
    local tag="$1" log="$2"; shift 2
    printf '%s\n' "$@" exit > "$WORK/in.txt"
    timeout 300 env PKERNEL_PFS_BACKEND=ark PKERNEL_ARK_IMG="$WORK/$tag.img" PKERNEL_ARK_SECTORS=8192 \
        PKERNEL_PFS_DIR="$WORK/$tag.dir" "$BOOT/p-kernel" < "$WORK/in.txt" 2>&1 | tr -d '\r' \
        | sed 's/^\(p-kernel> \)*//' > "$log"
}
shelf() { grep -ao '^\[b6s6-shelf\] .*' "$1" | sed -n "${2}p"; }

suite() {  # <tag> <cflags>
    local tag="$1" reds="" L="$WORK/$1"
    r() { echo "[b6s6] $tag $1 $2 ${3:-}"; [ "$2" = FAIL ] && reds="$reds $1"; return 0; }
    if ! build "$2"; then r build FAIL; tail -20 "$WORK/build.log"; SUITE_REDS=build; return; fi
    run "$tag" "$L.log" "ark rec fill 1 200 3" "ark rec fill 1 200 5" \
        "ark rec learn 0 yes" "ark rec learn 1 no" "ark rec teach" \
        "ark rec learn 1 yes" "ark rec teach" "cradle probe" \
        "ark rec learn 1 no" "cradle probe" \
        "student shelftest"
    local s1 s2
    s1=$(shelf "$L.log" 1); s2=$(shelf "$L.log" 2)
    case "$s1" in *" segs=1 "*" ark=1 "*) r S1 PASS ;; *) r S1 FAIL "[$s1]" ;; esac
    case "$s2" in *" ark=0 "*) r S2 PASS ;; *) r S2 FAIL "[$s2]" ;; esac
    for d in D1 D2 D3 DET6 D4; do
        if grep -aq "^\[b6s6\] $d PASS" "$L.log"; then r "$d" PASS
        else r "$d" FAIL "$(grep -a "^\[b6s6\] $d" "$L.log" | head -2 | tr '\n' ' ' | cut -c1-300)"; fi
    done
    grep -a '^\[b6s6\] .*reading' "$L.log" | sed "s/^/[b6s6] $tag /"
    SUITE_REDS="$reds"
}

FAIL=0
suite plain ""
[ -z "$SUITE_REDS" ] || { echo "[b6s6] plain red:$SUITE_REDS"; FAIL=1; }
if [ "${B6S6_ONLY:-}" != plain ]; then
for nc in "B6S6_NC_NONE D2 D3 DET6" "B6S6_NC_KEEP_ON_DROP D4 S2" "B6S6_NC_NO_SHARD D3 DET6" \
          "B6S6_NC_CUR_ALL DET6"; do
    set -- $nc
    m="$1"; shift
    suite "$m" "-D$m"
    for want in "$@"; do
        case " $SUITE_REDS " in
            *" $want "*) echo "[b6s6] $m turns $want red (as it must)" ;;
            *) echo "[b6s6] $m does NOT turn $want red"; FAIL=1 ;;
        esac
    done
done
fi
if [ "$FAIL" = 0 ]; then echo "[b6s6] ALL PASS"; exit 0; fi
echo "[b6s6] RED"; exit 1
