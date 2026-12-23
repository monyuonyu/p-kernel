#!/bin/bash
# tests/host/run_st_replay_persist.sh — [st-replay-persist] the third step of
# the replay store (docs/architecture/30-module/research/b-replay.md §7): the
# store survives a restart, an ark lesson never reaches the disk, a bad file
# gives an empty store (never a crash). Written before the code (2026-12-06):
# on a tree without it `student replayseed` is not a command, so P1-P3 are red.
#
# Three processes on one PKERNEL_PFS_DIR:
#   1  `student replayseed` (2 made-up net lessons "NETLESSON-<i>" and 1 ark-
#      tagged "ARKSECRET"), `cradle probe` -> [cradle-replay] n=3 ... ark=1
#   2  a fresh process: `cradle probe` -> n=2 ... ark=0
#   3  the store file with one byte of a lesson flipped: `cradle probe` -> n=0,
#      "[cradle-replay] persisted store rejected", and the process reaches exit
#   P1  process 2 has n=2 ark=0 (the net lessons came back)
#   P2  no file under the PFS dir holds "ARKSECRET", one holds "NETLESSON-0"
#   P3  process 3 as above
#   P0  (2026-12-07) a build without -DSTRP_TEST_HOOK has no replayseed (below)
# Falsifiers (each must turn its check red; the plain build must be ALL PASS):
#   -DSTRP_NC_NOPERSIST -> P1   -DSTRP_NC_PERSIST_ARK -> P2   -DSTRP_NC_NOCHECK -> P3
# Output: "[st-replay-persist] <build> <check> PASS|FAIL", then ALL PASS (exit 0) or RED.
# Rebuilds boot/linux* with EXTRA_CFLAGS and cleans it afterwards.
# Env: STRP2_ONLY=plain runs the plain build alone (no falsifiers).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
case "$(uname -m)" in
    aarch64|arm64) BOOT="$ROOT/boot/linux" ;;
    *)             BOOT="$ROOT/boot/linux_x86_64" ;;
esac
unset PKERNEL_RELAY PKERNEL_RELAY_HOST PKERNEL_RELAY_PORT PKERNEL_LAN PKERNEL_AUTONET
WORK="$(mktemp -d /tmp/strp2.XXXXXX)"
trap 'rm -rf "$WORK"; make -C "$BOOT" clean >/dev/null 2>&1' EXIT

build() { make -C "$BOOT" clean >/dev/null 2>&1; make -C "$BOOT" EXTRA_CFLAGS="$1" > "$WORK/build.log" 2>&1; }
run() {  # <tag> <log> <commands...>: one process on the PFS dir <tag>.dir
    local tag="$1" log="$2"; shift 2
    printf '%s\n' "$@" exit > "$WORK/in.txt"
    timeout "${RUN_TMO:-180}" env PKERNEL_PFS_DIR="$WORK/$tag.dir" "$BOOT/p-kernel" < "$WORK/in.txt" 2>&1 \
        | tr -d '\r' | sed 's/^\(p-kernel> \)*//' > "$log"
    # only a process that ended by itself: 139 = a crash, 124 = cut by timeout
    local rc=${PIPESTATUS[0]}
    if [ "$rc" = 0 ]; then echo "[exit-reached]" >> "$log"; else echo "[exit-rc] $rc" >> "$log"; fi
}
rep() { grep -ao '^\[cradle-replay\] n=.*' "$1" | sed -n "${2}p"; }

suite() {  # <tag> <cflags>
    local tag="$1" reds="" L="$WORK/$1"
    r() { echo "[st-replay-persist] $tag $1 $2 ${3:-}"; [ "$2" = FAIL ] && reds="$reds $1"; return 0; }
    rm -rf "$WORK/$tag.dir"; mkdir -p "$WORK/$tag.dir"
    if ! build "$2"; then r build FAIL; tail -20 "$WORK/build.log"; SUITE_REDS=build; return; fi
    run "$tag" "$L-1.log" "student replayseed" "cradle probe"
    run "$tag" "$L-2.log" "cradle probe"
    local p1 p2
    p1=$(rep "$L-1.log" 1); p2=$(rep "$L-2.log" 1)
    if case "$p1" in *"n=3 "*" ark=1 "*) true ;; *) false ;; esac \
       && case "$p2" in *"n=2 "*" ark=0 "*) true ;; *) false ;; esac; then r P1 PASS
    else r P1 FAIL "[$p1] [$p2]"; fi
    if ! grep -rlaq 'ARKSECRET' "$WORK/$tag.dir" && grep -rlaq 'NETLESSON-0' "$WORK/$tag.dir"; then r P2 PASS
    else r P2 FAIL "ark in: $(grep -rla 'ARKSECRET' "$WORK/$tag.dir" | tr '\n' ' ') net in: $(grep -rla 'NETLESSON-0' "$WORK/$tag.dir" | tr '\n' ' ')"; fi
    # flip one byte inside the first net lesson of the store file
    local f; f=$(grep -rla 'NETLESSON-0' "$WORK/$tag.dir" | head -1)
    if [ -n "$f" ]; then
        python3 -I -c 'import sys
p=sys.argv[1]; b=bytearray(open(p,"rb").read()); i=b.find(b"NETLESSON-0")
b[i+3]^=0x20; open(p,"wb").write(bytes(b))' "$f"
    fi
    run "$tag" "$L-3.log" "cradle probe"
    local p3; p3=$(rep "$L-3.log" 1)
    if [ -n "$f" ] && case "$p3" in *"n=0 "*) true ;; *) false ;; esac \
       && grep -aqF '[cradle-replay] persisted store rejected' "$L-3.log" \
       && grep -aqF '[exit-reached]' "$L-3.log" && ! grep -aqiE 'segmentation|core dumped|sanitizer' "$L-3.log"; then r P3 PASS
    else r P3 FAIL "[$p3] file=${f:-none}"; fi
    SUITE_REDS="$reds"
}

FAIL=0
# P0 (2026-12-07, b-replay §7 limit 3; written before the fix): `student
# replayseed` writes made-up lessons through the product offer, so to the disk:
# in a shipped build a person who types it keeps fake lessons across restarts.
# The hook is in test builds only (-DSTRP_TEST_HOOK, which every suite below
# adds). A build without it: the command prints no "[st-replay-seed]", no file
# under the PFS dir holds NETLESSON-0, and `cradle probe` is n=0.
rm -rf "$WORK/p0.dir"; mkdir -p "$WORK/p0.dir"
if build ""; then
    # STRP-P0-SLOW (2026-12-13): without the hook `student replayseed` is the
    # verb `student`, 8 rounds of distill (768 passes): 228 and 231 s in the
    # container at load 8 (two at a time), over the 180 s cap, so no probe
    # line and P0 red on master too. This run alone gets 900 s.
    RUN_TMO=900 run p0 "$WORK/p0-1.log" "student replayseed" "cradle probe"
    p0=$(rep "$WORK/p0-1.log" 1)
    if ! grep -aqF '[st-replay-seed]' "$WORK/p0-1.log" && ! grep -rlaq 'NETLESSON-0' "$WORK/p0.dir" \
       && case "$p0" in *"n=0 "*) true ;; *) false ;; esac; then
        echo "[st-replay-persist] shipped P0 PASS"
    else
        echo "[st-replay-persist] shipped P0 FAIL [$p0] seed=$(grep -ac '\[st-replay-seed\]' "$WORK/p0-1.log") files=$(grep -rla 'NETLESSON-0' "$WORK/p0.dir" | wc -l)"
        FAIL=1
    fi
else
    echo "[st-replay-persist] shipped build FAIL"; tail -20 "$WORK/build.log"; FAIL=1
fi
suite plain "-DSTRP_TEST_HOOK"
[ -z "$SUITE_REDS" ] || { echo "[st-replay-persist] plain red:$SUITE_REDS"; FAIL=1; }
if [ "${STRP2_ONLY:-}" != plain ]; then
for nc in "STRP_NC_NOPERSIST P1" "STRP_NC_PERSIST_ARK P2" "STRP_NC_NOCHECK P3"; do
    set -- $nc
    suite "$1" "-DSTRP_TEST_HOOK -D$1"
    case " $SUITE_REDS " in
        *" $2 "*) echo "[st-replay-persist] $1 turns $2 red (as it must)" ;;
        *) echo "[st-replay-persist] $1 does NOT turn $2 red"; FAIL=1 ;;
    esac
done
fi
if [ "$FAIL" = 0 ]; then echo "[st-replay-persist] ALL PASS"; exit 0; fi
echo "[st-replay-persist] RED"; exit 1
