#!/bin/bash
# tests/host/run_st_replay_live.sh — [st-replay] second step, the callers
# (docs/architecture/30-module/research/b-replay.md §5). Written before the code
# (2026-11-30): on a tree without it `cradle probe` has no [cradle-replay] line
# and `student replaytest` is not a command, so C1 C2 C3 are red.
#
#   C1 `ark rec teach` of A (record 0, 200 B) -> `cradle probe` says
#      [cradle-replay] n=0; then record 1 consented and taught (B = A + "\n" + 1)
#      -> the ring's old lesson A went to the store: n=1 seen=1 ark=1
#   C2 `ark rec learn 1 no` -> every ark lesson leaves the store (n=0) and
#      "[ark-rec] learn: the replay store dropped 1" is printed
#   C3 `student replaytest` prints [st-replay-live] PASS: an empty store gives
#      the DMN window() byte for byte; one stored lesson gives 35..65% of a
#      batch's passes, all inside its train part; 8 passes a call and one call
#      give the same windows; a drop during a batch ends the batch; (since
#      2026-12-01, audit-253's limits) the next batch draws at other passes, and
#      a withdrawn ark consent leaves a net lesson in the store
# Falsifiers (each must turn its check red; the plain build must be ALL PASS):
#   -DSTRP_NC_NONE -> C3   -DSTRP_NC_NO_ADD -> C1   -DSTRP_NC_NO_DROP -> C2
#   -DSTRP_NC_KEEP_BATCH -> C3   -DSTRP_NC_DROPALL -> C3   -DSTRP_NC_NOBATCH -> C3
# Output: "[st-replay-live] <build> <check> PASS|FAIL", then ALL PASS (exit 0) or RED.
# Rebuilds boot/linux* with EXTRA_CFLAGS and cleans it afterwards.
# Env: STRL_ONLY=plain runs the plain build alone (no falsifiers).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
WORK="$(mktemp -d /tmp/strl.XXXXXX)"
trap 'rm -rf "$WORK"; make -C "$BOOT" clean >/dev/null 2>&1' EXIT

build() { make -C "$BOOT" clean >/dev/null 2>&1; make -C "$BOOT" EXTRA_CFLAGS="$1" > "$WORK/build.log" 2>&1; }
run() {  # <tag> <log> <commands...>: one node on the ARK image <tag>.img
    local tag="$1" log="$2"; shift 2
    printf '%s\n' "$@" exit > "$WORK/in.txt"
    timeout 180 env PKERNEL_PFS_BACKEND=ark PKERNEL_ARK_IMG="$WORK/$tag.img" PKERNEL_ARK_SECTORS=8192 \
        PKERNEL_PFS_DIR="$WORK/$tag.dir" "$BOOT/p-kernel" < "$WORK/in.txt" 2>&1 | tr -d '\r' \
        | sed 's/^\(p-kernel> \)*//' > "$log"
}
rep() { grep -ao '^\[cradle-replay\] .*' "$1" | sed -n "${2}p"; }   # the n-th store line

suite() {  # <tag> <cflags>
    local tag="$1" reds="" L="$WORK/$1"
    r() { echo "[st-replay-live] $tag $1 $2 ${3:-}"; [ "$2" = FAIL ] && reds="$reds $1"; return 0; }
    if ! build "$2"; then r build FAIL; tail -20 "$WORK/build.log"; SUITE_REDS=build; return; fi
    run "$tag" "$L.log" "ark rec fill 1 200 3" "ark rec fill 1 200 5" \
        "ark rec learn 0 yes" "ark rec learn 1 no" "ark rec teach" "cradle probe" \
        "ark rec learn 1 yes" "ark rec teach" "cradle probe" \
        "ark rec learn 1 no" "cradle probe" \
        "student replaytest"
    local p1 p2 p3
    p1=$(rep "$L.log" 1); p2=$(rep "$L.log" 2); p3=$(rep "$L.log" 3)
    if case "$p1" in *" n=0 "*) true ;; *) false ;; esac \
       && case "$p2" in *" n=1 seen=1 ark=1 "*) true ;; *) false ;; esac; then r C1 PASS
    else r C1 FAIL "[$p1] [$p2]"; fi
    if case "$p3" in *" n=0 "*) true ;; *) false ;; esac \
       && grep -aq '^\[ark-rec\] learn: the replay store dropped 1' "$L.log"; then r C2 PASS
    else r C2 FAIL "[$p3] $(grep -a 'replay store' "$L.log" | head -2 | tr '\n' ' ')"; fi
    if grep -aqF '[st-replay-live] PASS' "$L.log" && ! grep -aqF '[st-replay-live] FAIL' "$L.log"; then r C3 PASS
    else r C3 FAIL "$(grep -a '^\[st-replay-live\]' "$L.log" | head -6 | tr '\n' ' ' | cut -c1-400)"; fi
    SUITE_REDS="$reds"
}

FAIL=0
suite plain ""
[ -z "$SUITE_REDS" ] || { echo "[st-replay-live] plain red:$SUITE_REDS"; FAIL=1; }
if [ "${STRL_ONLY:-}" != plain ]; then
for nc in "STRP_NC_NONE C3" "STRP_NC_NO_ADD C1" "STRP_NC_NO_DROP C2" "STRP_NC_KEEP_BATCH C3" \
          "STRP_NC_DROPALL C3" "STRP_NC_NOBATCH C3"; do
    set -- $nc
    suite "$1" "-D$1"
    case " $SUITE_REDS " in
        *" $2 "*) echo "[st-replay-live] $1 turns $2 red (as it must)" ;;
        *) echo "[st-replay-live] $1 does NOT turn $2 red"; FAIL=1 ;;
    esac
done
fi
if [ "$FAIL" = 0 ]; then echo "[st-replay-live] ALL PASS"; exit 0; fi
echo "[st-replay-live] RED"; exit 1
