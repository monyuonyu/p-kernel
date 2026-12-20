#!/bin/bash
# ---------------------------------------------------------------------------
# run_selfc_eval.sh — [selfc-eval] ROADMAP 2-5
# (docs/architecture/30-module/research/selfc-eval-rules.md): `selfc eval
# <name> [<ver>]` runs one version twice in its germ and keeps one record:
# the musts M1 (does not crash) M2 (no write) M3 (within the budget) M4 (the
# two LOG outputs are the same bytes), each pass / fail / unmeasured, and the
# shoulds S1 (CPU) S2 (max RSS) S3 (output bytes), values only. `adopt`
# refuses a version whose last eval has a must that did not pass; a version
# with no eval record is adopted as "unevaluated" (2-3 keeps trials optional).
#
#   e1 crash      -> only M1 fails, adopt refused
#   e2 write      -> only M2 fails, adopt refused          (x86_64 hosts)
#   e3 spin       -> only M3 fails (CPU budget 1 s), adopt refused
#   e4 noisy      -> only M4 fails (prints its pid), adopt refused (x86_64)
#   e5 the demo   -> M1..M4 pass, S1..S3 have values, adopt allowed; after a
#                    restart the record is still there (adopt c still refused,
#                    adopt g says evaluated) and self/lin has kind-10 entries
#   e6 no eval    -> adopt allowed, the "unevaluated" line
#   e7 broken     -> a unit that does not compile: M1..M4 unmeasured, refused
#
# Negative controls (build flags): -DSELFC_NC_EVAL_SUM (one score of the four
# musts with a threshold) turns e1/e2/e4 red; -DSELFC_NC_EVAL_UNMEASURED_PASS
# (unmeasured counts as pass) turns e7 red.
# One node (hosted Linux x86_64, needs libtcc), two sessions on one p-fs dir.
# Env: EVAL_KERNEL (binary to test), EVAL_LOGDIR (keep the logs there).
# Without libtcc the kernel prints its stub and the test says SKIP (rc 0).
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
BOOT="$ROOT/boot/linux_x86_64"
KERNEL="${EVAL_KERNEL:-$BOOT/p-kernel}"
[ -x "$KERNEL" ] || make -C "$BOOT" >/dev/null || exit 1
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
LOGDIR="${EVAL_LOGDIR:-$WORK}"
mkdir -p "$LOGDIR"
LA="$LOGDIR/eval-a.log"
LB="$LOGDIR/eval-b.log"
X86=0; [ "$(uname -m)" = x86_64 ] && X86=1

# session A
{ sleep 4
  echo "selfc save g";          sleep 2
  echo "selfc eval g";          sleep 4      # e5: two demo runs (~0.6 s each)
  echo "selfc adopt g";         sleep 2
  echo "selfc save c crash";    sleep 2
  echo "selfc eval c";          sleep 3      # e1
  echo "selfc adopt c";         sleep 2
  echo "selfc save s spin";     sleep 2
  echo "selfc eval s";          sleep 10     # e3: two runs, 1 s of CPU each
  echo "selfc adopt s";         sleep 2
  if [ "$X86" = 1 ]; then
  echo "selfc save w write";    sleep 2
  echo "selfc eval w";          sleep 3      # e2
  echo "selfc adopt w";         sleep 2
  echo "selfc save n noisy";    sleep 2
  echo "selfc eval n";          sleep 3      # e4
  echo "selfc adopt n";         sleep 2
  fi
  echo "selfc save b broken";   sleep 2
  echo "selfc eval b";          sleep 3      # e7
  echo "selfc adopt b";         sleep 2
  echo "selfc save u";          sleep 2
  echo "selfc adopt u";         sleep 2      # e6
  echo "exit"; } |
  timeout 150 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/pfs" PKERNEL_SELFC_EVAL_S=1 \
      "$KERNEL" > "$LA" 2>&1
tr -d '\r' < "$LA" | grep -aE '\[selfc' | sed 's/^/  A| /'

if grep -aq 'no libtcc' "$LA"; then
    echo "[selfc-eval] SKIP (this build has no libtcc)"; exit 0
fi

# session B: the same p-fs dir after a restart
{ sleep 4
  echo "selfc adopt c";         sleep 2      # e5: the record of c is kept
  echo "selfc adopt g";         sleep 2      # e5: g still evaluated
  echo "selfc eval hist";       sleep 2      # e5: kind 10 in self/lin
  echo "exit"; } |
  timeout 60 env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/pfs" "$KERNEL" > "$LB" 2>&1
tr -d '\r' < "$LB" | grep -aE '\[selfc' | sed 's/^/  B| /'

fail=0
res() { echo "[selfc-eval] $1 $2 $3"; [ "$2" = PASS ] || fail=1; }
A() { tr -d '\r' < "$LA"; }
B() { tr -d '\r' < "$LB"; }
musts() { A | grep -aoE "\[selfc-eval\] '$1' v[0-9]+: M1=[a-z]+ M2=[a-z]+ M3=[a-z]+ M4=[a-z]+" | head -1 | sed 's/.*: //'; }
refused() { "$1" | grep -ac "\[selfc-eval\] adopt '$2' v[0-9]* REFUSED"; }
adopted() { "$1" | grep -ac "ADOPTED '$2' version"; }

one() {   # one <id> <name> <want musts> <want refused 1|0>
    local m r a
    m=$(musts "$2"); r=$(refused A "$2"); a=$(adopted A "$2")
    if [ "$m" = "$3" ] && { { [ "$4" = 1 ] && [ "$r" = 1 ] && [ "$a" = 0 ]; } || { [ "$4" = 0 ] && [ "$r" = 0 ] && [ "$a" = 1 ]; }; }; then
        res "$1" PASS "[$m] refused $r adopted $a"
    else res "$1" FAIL "[$m] (want [$3]) refused $r adopted $a (want refused $4)"; fi
}

one e1-crash  c "M1=fail M2=pass M3=pass M4=pass" 1
if [ "$X86" = 1 ]; then
    one e2-write w "M1=pass M2=fail M3=pass M4=pass" 1
else echo "[selfc-eval] e2-write SKIP (x86_64 only)"; fi
one e3-spin   s "M1=pass M2=pass M3=fail M4=pass" 1
if [ "$X86" = 1 ]; then
    one e4-noisy n "M1=pass M2=pass M3=pass M4=fail" 1
else echo "[selfc-eval] e4-noisy SKIP (x86_64 only)"; fi
one e7-broken b "M1=unmeasured M2=unmeasured M3=unmeasured M4=unmeasured" 1

# e5: the demo passes, has its shoulds, is adopted as evaluated; the record
# outlives a restart; self/lin carries the eval entries (kind 10)
m5=$(musts g)
sh5=$(A | grep -aoE "\[selfc-eval\] 'g' v1: S1 cpu=[0-9]+ms/[0-9]+ms S2 rss=[1-9][0-9]*kB S3 out=[1-9][0-9]*B" | head -1)
ev5=$(A | grep -ac "\[selfc-eval\] adopt 'g' v1: evaluated, the musts passed")
ad5=$(adopted A g)
rc5=$(refused B c)
evb=$(B | grep -ac "\[selfc-eval\] adopt 'g' v1: evaluated, the musts passed")
# (the self/lin entry keeps the version and the four musts, not the name:
# the order g c s [w n] b is the order of the evals above)
hist=$(B | grep -aoE "\[selfc-eval\] hist v[0-9]+ (pass|fail)" | sed 's/.*hist //' | tr '\n' ' ' | sed 's/ $//')
if [ "$X86" = 1 ]; then wanth="v1 pass v1 fail v1 fail v1 fail v1 fail v1 fail"
else wanth="v1 pass v1 fail v1 fail v1 fail"; fi
if [ "$m5" = "M1=pass M2=pass M3=pass M4=pass" ] && [ -n "$sh5" ] && [ "$ev5" = 1 ] && [ "$ad5" = 1 ] \
   && [ "$rc5" = 1 ] && [ "$evb" = 1 ] && [ "$hist" = "$wanth" ]; then
    res e5-demo PASS "[$m5] [$sh5] after the restart: c refused, g evaluated, hist [$hist]"
else res e5-demo FAIL "[$m5] shoulds [${sh5:-none}] evaluated $ev5 adopted $ad5 | restart: c refused $rc5 g evaluated $evb hist [$hist] (want [$wanth])"; fi

# e6: no eval record
un6=$(A | grep -ac "\[selfc-eval\] adopt 'u' v1: unevaluated (no eval record)")
ad6=$(adopted A u)
[ "$un6" = 1 ] && [ "$ad6" = 1 ] && res e6-unevaluated PASS "adopted, unevaluated line" \
    || res e6-unevaluated FAIL "unevaluated lines $un6 adopted $ad6 (want 1 1)"

# e8: an eval compiles once (its second run forks the same image). Each
# compile takes one of the 8 registry slots for the life of the process; two
# per eval filled them by the 5th eval above (found while building, 12-20).
full8=$(A | grep -ac "unit registry full")
[ "$full8" = 0 ] && res e8-one-compile PASS "no 'registry full' line" \
    || res e8-one-compile FAIL "'unit registry full' lines $full8 (want 0)"

if [ "$fail" = 0 ]; then echo "[selfc-eval] ALL PASS"; else echo "[selfc-eval] FAIL"; fi
exit "$fail"
