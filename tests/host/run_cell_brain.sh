#!/bin/bash
# [cell-brain]: one hosted node with a trained dtr brain.
#   B1 noting something on the self chain (`body`) leaves the trained weights alone
#   B2 `genome publish` writes the signed companion genome/sig
#   B3 a node that adopted the signer installs those weights
#   B4 the self-tests give the adopted signers back: weights trained and saved
#      after that, not signed, are refused, and sprout does not say it grew
#   bash tests/host/run_cell_brain.sh [kernel]     exit 0 = PASS
# About 15 s, no network (standalone node).
set -u
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
K="${1:-$R/boot/linux_x86_64/p-kernel}"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
mkdir "$W/pfs"
node() { # node <log> <verb>...
    local log="$1"; shift
    printf '%s\n' "$@" exit | env -u PKERNEL_NODE_ID PKERNEL_PFS_DIR="$W/pfs" timeout 120 "$K" > "$W/$log" 2>&1
}
fail=0
check() { if [ "$1" = 1 ]; then echo "[cell-brain] PASS $2"; else echo "[cell-brain] FAIL $2"; fail=1; fi; }
has()  { grep -aqF -- "$2" "$W/$1" && echo 1 || echo 0; }
hasnt(){ grep -aqF -- "$2" "$W/$1" && echo 0 || echo 1; }
acc()  { grep -a 'eval held-out: acc' "$W/$1" | grep -a 'ret off' | sed 's/.*acc \([0-9.]*\)%.*/\1/' | sed -n "$2p"; }

node a "dtr train" "dtr save" "dtr eval" "body" "dtr eval" "genome publish cell" "genome pubkey"
a="$(acc a 2)"; b="$(acc a 3)"
echo "[cell-brain] held-out accuracy before 'body' ${a:-?}%, after ${b:-?}%"
check "$([ -n "$a" ] && [ "$a" = "$b" ] && [ "${a%.*}" -ge 80 ] && echo 1 || echo 0)" "B1 an entry on the self chain does not change the trained brain"
check "$(has a "signed weights manifest 'genome/sig' published")" "B2 publish signs the weights"
key="$(grep -a 'node pubkey: ' "$W/a" | sed 's/.*pubkey: \([0-9a-f]*\).*/\1/' | head -1)"

node b "genome adopt $key" "genome sprout" "dtr eval" "sign test" "dtr train 5" "dtr save" "genome sprout"
c="$(acc b 1)"
check "$(has b 'weights signature VERIFIED against an adopted key')" "B3 signed weights are verified"
check "$([ -n "$c" ] && [ "$c" = "$a" ] && echo 1 || echo 0)" "B3 and installed (held-out ${c:-?}%)"
check "$(has b '[sign-genome] PASS')" "B4 the self-test ran"
sed -n '/\[sign-genome\] PASS/,$p' "$W/b" > "$W/b2"
check "$(has b2 'weights REFUSED')" "B4 unsigned weights are refused after it"
check "$([ "$(has b2 'germination INCOMPLETE')" = 1 ] && hasnt b2 'sprouted: a full cell')" "B4 a refused sprout does not say it grew"
[ "$fail" = 0 ] && { echo "[cell-brain] PASS"; exit 0; }
echo "[cell-brain] FAIL"; [ -n "${KEEP:-}" ] && cp "$W"/a "$W"/b "$KEEP"; exit 1
