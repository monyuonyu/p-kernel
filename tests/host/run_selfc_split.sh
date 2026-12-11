#!/bin/bash
# ---------------------------------------------------------------------------
# run_selfc_split.sh — [selfc-split] ROADMAP 2-2, the first cut
# (docs/architecture/30-module/research/selfc-perm-split.md): writing code,
# letting it run and letting peers run it are three separate verbs.
#
#   save    writes unit/<name> (a new version) and nothing else
#   adopt   accepts THIS version (the head, or `adopt <name> <ver>`): its
#           number and content id are kept; `run` germinates that version
#   sign    publishes unitsig/<name> for the adopted version only
#   retire  takes the accept away; `run` refuses again
#
# One node (hosted Linux x86_64, needs libtcc), one session (the accepts are
# kept in RAM), commands a few seconds apart. Checks (lines, not exit codes):
#   q1 after `save`, `run` refuses                 (master: it runs = red)
#   q2 after `adopt`, `run` germinates version 1 and the unit compiles
#   q3 after a second `save`, `run` still runs version 1 (master: the head)
#   q4 no unitsig after the saves; one after `sign`, for version 1
#   q5 after `retire`, `run` refuses
#   q6 `adopt <name>` takes version 2, `adopt <name> 1` goes back to 1
#   q8 a node that adopted its own key: sign, retire, run refuses (the
#      signed path does not undo a retire); adopt again runs version 1
# The order of the run outcomes must be exactly R 1 1 R 2 1 (R = refused).
# Negative controls (build flags): -DSELFC_NC_SAVE_RUNS (save accepts) turns
# q1 red, -DSELFC_NC_HEAD (run takes the head) turns q3 red,
# -DSELFC_NC_RETIRE_SIGNED (run ignores the retired list) turns q8 red.
# Limit: `selfc save` writes the fixed demo source, so versions 1 and 2 have
# the same bytes; which version ran is read from the run line's number.
# Env: SPLIT_KERNEL (binary to test), SPLIT_LOGDIR (keep the log there).
# Without libtcc the kernel prints its stub and the test says SKIP (rc 0).
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BOOT="$ROOT/boot/linux_x86_64"
KERNEL="${SPLIT_KERNEL:-$BOOT/p-kernel}"
[ -x "$KERNEL" ] || make -C "$BOOT" >/dev/null || exit 1
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
LOGDIR="${SPLIT_LOGDIR:-$WORK}"
mkdir -p "$LOGDIR"
L="$LOGDIR/split.log"
U=splitu

{ sleep 4
  echo "selfc save $U";     sleep 2
  echo "selfc run $U";      sleep 4     # q1: refused
  echo "selfc adopt $U";    sleep 2
  echo "selfc run $U";      sleep 6     # q2: version 1
  echo "selfc save $U";     sleep 2
  echo "selfc run $U";      sleep 6     # q3: still version 1
  echo "selfc sign $U";     sleep 2     # q4
  echo "selfc retire $U";   sleep 2
  echo "selfc run $U";      sleep 4     # q5: refused
  echo "selfc adopt $U";    sleep 2
  echo "selfc run $U";      sleep 6     # q6: version 2
  echo "selfc adopt $U 1";  sleep 2
  echo "selfc run $U";      sleep 6     # q6: back to version 1
  echo "exit"; } |
  timeout 120 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/pfs" "$KERNEL" > "$L" 2>&1
tr -d '\r' < "$L" | grep -a '\[selfc' | sed 's/^/  | /'

if grep -aq 'no libtcc' "$L"; then
    echo "[selfc-split] SKIP (this build has no libtcc)"; exit 0
fi
fail=0
res() { echo "[selfc-split] $1 $2 $3"; [ "$2" = PASS ] || fail=1; }
cnt() { grep -ac -- "$1" "$L"; }

# the run outcomes in order: R (refused) or the version number that ran
seq=$(tr -d '\r' < "$L" | grep -aoE "REFUSING to run '$U'|\[selfc\] run '$U' version [0-9]+" \
      | sed -E "s/^REFUSING.*/R/; s/.* version //" | tr '\n' ' ' | sed 's/ $//')
want="R 1 1 R 2 1"
o() { echo "$seq" | awk -v i="$1" '{ print $i }'; }

[ "$(o 1)" = R ] && res q1-save-only PASS "save then run: refused" \
    || res q1-save-only FAIL "save then run: [$(o 1)] (want R)"
comp=$(cnt 'compiled at runtime inside the kernel')
[ "$(o 2)" = 1 ] && [ "$comp" -ge 1 ] && res q2-adopt-runs PASS "adopt then run: version 1, $comp compile(s)" \
    || res q2-adopt-runs FAIL "adopt then run: [$(o 2)] (want 1), $comp compile(s)"
[ "$(o 3)" = 1 ] && res q3-pinned PASS "a second save: run stays at version 1" \
    || res q3-pinned FAIL "a second save: run took [$(o 3)] (want 1)"
signed=$(cnt "signed unit manifest 'unitsig/$U' published")
nsign=$(grep -an "\[selfc\] sign '$U' version 1" "$L" | head -1 | cut -d: -f1)
first=$(grep -an "signed unit manifest 'unitsig/$U' published" "$L" | head -1 | cut -d: -f1)
if [ "$signed" = 1 ] && [ -n "$nsign" ] && [ -n "$first" ] && [ "$first" -gt "$nsign" ]; then
    res q4-sign-apart PASS "no unitsig from the saves, 1 after sign (version 1)"
else res q4-sign-apart FAIL "unitsig published $signed time(s), sign line at [${nsign:-none}], first publish at [${first:-none}]"; fi
[ "$(o 4)" = R ] && res q5-retire PASS "retire then run: refused" \
    || res q5-retire FAIL "retire then run: [$(o 4)] (want R)"
[ "$(o 5)" = 2 ] && [ "$(o 6)" = 1 ] && res q6-rollback PASS "adopt: version 2, adopt 1: back to 1" \
    || res q6-rollback FAIL "adopt then adopt 1: [$(o 5) $(o 6)] (want 2 1)"
[ "$seq" = "$want" ] && res q7-order PASS "[$seq]" \
    || res q7-order FAIL "run outcomes [$seq] (want [$want])"

# q8 (audit-275 A1): on a node that adopted its OWN key, a signed unit must
# still be refused after `retire` (the signed path must not undo it), and
# adopting again lifts the retire. Second session, its own p-fs.
K8=splitk
L8="$LOGDIR/split-q8.log"
mkfifo "$WORK/in8"
( timeout 60 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/pfs8" "$KERNEL" < "$WORK/in8" > "$L8" 2>&1 ) &
kp=$!
exec 3> "$WORK/in8"
sleep 4
echo "selfc pubkey" >&3; sleep 2
PK=$(tr -d '\r' < "$L8" | grep -ao 'node pubkey: [0-9a-f]*' | head -1 | awk '{print $3}')
echo "selfc adopt key $PK" >&3; sleep 2
echo "selfc save $K8"   >&3; sleep 2
echo "selfc adopt $K8"  >&3; sleep 2
echo "selfc sign $K8"   >&3; sleep 2
echo "selfc retire $K8" >&3; sleep 2
echo "selfc run $K8"    >&3; sleep 4     # q8: refused
echo "selfc adopt $K8"  >&3; sleep 2
echo "selfc run $K8"    >&3; sleep 6     # q8: version 1 again
echo "exit" >&3; exec 3>&-
wait "$kp"
tr -d '\r' < "$L8" | grep -a '\[selfc' | sed 's/^/  8| /'
seq8=$(tr -d '\r' < "$L8" | grep -aoE "REFUSING to run '$K8'|\[selfc\] run '$K8' version [0-9]+" \
       | sed -E "s/^REFUSING.*/R/; s/.* version //" | tr '\n' ' ' | sed 's/ $//')
pub8=$(grep -ac "signed unit manifest 'unitsig/$K8' published" "$L8")
if [ "${#PK}" = 64 ] && [ "$pub8" = 1 ] && [ "$seq8" = "R 1" ]; then
    res q8-retire-signed PASS "own key adopted, signed, retired: run [$seq8]"
else res q8-retire-signed FAIL "pubkey len ${#PK}, unitsig $pub8, run outcomes [$seq8] (want [R 1])"; fi
if [ "$fail" = 0 ]; then echo "[selfc-split] ALL PASS"; else echo "[selfc-split] FAIL"; fi
exit "$fail"
