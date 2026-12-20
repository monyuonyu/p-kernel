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
#   e10 oom       -> only M1 fails: 128 MiB mmap over the 64 MiB AS limit =
#                    ENOMEM, the unit exits 12 (no signal), adopt refused (x86_64)
#   e5 the demo   -> M1..M4 pass, S1..S3 have values, adopt allowed; after a
#                    restart the record is still there (adopt c still refused,
#                    adopt g says evaluated) and self/lin has kind-10 entries
#   e6 no eval    -> adopt allowed, the "unevaluated" line
#   e7 broken     -> a unit that does not compile: M1..M4 unmeasured, refused
#
#   e8 an eval compiles once (the registry of compiled units holds 8)
#   e9 a running germ is not evaluated and leaves no record
#
# Negative controls (build flags): -DSELFC_NC_EVAL_SUM (one score of the four
# musts with a threshold) turns e1-e4 red; -DSELFC_NC_EVAL_UNMEASURED_PASS
# (unmeasured counts as pass) turns e7 red; -DSELFC_NC_EVAL_COMPILE_TWICE
# turns e8 red; -DSELFC_NC_EVAL_BUSY (evaluates a running one) turns e9 red;
# -DSELFC_NC_EVAL_DROP (the eval drops rate-limited LOG lines) turns e5 red;
# -DSELFC_NC_EVAL_EXIT_PASS (M1 reads signals only) turns e10 red (SEV-EXIT).
# The records of a node are one p-fs object, uev/<node>.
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

# session A: each line is sent after the answer to the one before (an eval
# blocks the shell for its two runs; fixed sleeps fell behind under load)
mkfifo "$WORK/fa"
env PKERNEL_NODE_ID=1 PKERNEL_PFS_DIR="$WORK/pfs" PKERNEL_SELFC_EVAL_S=1 \
    "$KERNEL" < "$WORK/fa" > "$LA" 2>&1 & KP=$!
exec 7<>"$WORK/fa"
waitre() {   # waitre <ERE> <seconds>: 0 when a line of the log matches
    local t=0
    while [ "$t" -lt "$2" ]; do
        tr -d '\r' < "$LA" | grep -aqE -- "$1" && return 0
        sleep 1; t=$((t + 1))
    done
    echo "  (no line matching [$1] in $2 s)"; return 1
}
say() { printf '%s\n' "$1" >&7; }
unit() {     # unit <name> [<kind>]: save, eval, adopt
    say "selfc save $1${2:+ $2}"
    waitre "saved as p-fs object 'unit/$1'|pfs save failed|x86_64 hosts only" 30
    say "selfc eval $1"
    waitre "\[selfc-eval\] '$1' v[0-9]+: (the musts passed|a must did not pass)|\[selfc-eval\] '$1': no such|usage: selfc" 40
    say "selfc adopt $1"
    waitre "ADOPTED '$1' version|adopt '$1'.*(REFUSED|not adopted)" 30
}
sleep 4
unit g                 # e5
unit c crash           # e1
unit s spin            # e3
if [ "$X86" = 1 ]; then
    unit w write       # e2
    unit n noisy       # e4
    unit o oom         # e10
fi
unit b broken          # e7
say "selfc save u"     # e6: no eval
waitre "saved as p-fs object 'unit/u'|pfs save failed" 30
say "selfc adopt u"
waitre "ADOPTED 'u' version|adopt 'u'.*not adopted" 30
say "selfc save l long"  # e9: a running germ is not evaluated, and no record
waitre "saved as p-fs object 'unit/l'|pfs save failed" 30
say "selfc adopt l"
waitre "ADOPTED 'l' version|adopt 'l'.*not adopted" 30
say "selfc run l"
waitre "\[unit:l\] tick" 20
say "selfc eval l"
waitre "\[selfc-eval\] 'l' (is running|v[0-9]+: (the musts passed|a must did not pass))|usage: selfc" 40
say "selfc retire l"
waitre "RETIRED 'l'|retire 'l'" 20
say "exit"
for t in 1 2 3 4 5 6 7 8 9 10; do kill -0 "$KP" 2>/dev/null || break; sleep 1; done
kill -9 "$KP" 2>/dev/null; exec 7>&-; wait 2>/dev/null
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
if [ "$X86" = 1 ]; then
    one e10-oom o "M1=fail M2=pass M3=pass M4=pass" 1
else echo "[selfc-eval] e10-oom SKIP (x86_64 only)"; fi
one e7-broken b "M1=unmeasured M2=unmeasured M3=unmeasured M4=unmeasured" 1

# e5: the demo passes, has its shoulds, is adopted as evaluated; the record
# outlives a restart; self/lin carries the eval entries (kind 10)
m5=$(musts g)
# S3 must be the demo's whole output, 249 bytes (6 lines): the LOG proxy drops
# a line sent within 50 ms of the one before, so a dropping eval (negative
# EVAL_DROP) reads 175 or 204 and its M4 then depends on the clock
sh5=$(A | grep -aoE "\[selfc-eval\] 'g' v1: S1 cpu=[0-9]+ms/[0-9]+ms S2 rss=[1-9][0-9]*kB S3 out=249B" | head -1)
ev5=$(A | grep -ac "\[selfc-eval\] adopt 'g' v1: evaluated, the musts passed")
ad5=$(adopted A g)
rc5=$(refused B c)
evb=$(B | grep -ac "\[selfc-eval\] adopt 'g' v1: evaluated, the musts passed")
# (the self/lin entry keeps the version and the four musts, not the name:
# the order g c s [w n o] b is the order of the evals above)
hist=$(B | grep -aoE "\[selfc-eval\] hist v[0-9]+ (pass|fail)" | sed 's/.*hist //' | tr '\n' ' ' | sed 's/ $//')
if [ "$X86" = 1 ]; then wanth="v1 pass v1 fail v1 fail v1 fail v1 fail v1 fail v1 fail"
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

# e9: `selfc eval` of a version whose germ runs says so and keeps no record
# (an "unmeasured" record would make adopt refuse a version never run here)
busy9=$(A | grep -ac "\[selfc-eval\] 'l' is running — not evaluated")
rec9=$(A | grep -acE "\[selfc-eval\] 'l' v[0-9]+: M1=")
[ "$busy9" = 1 ] && [ "$rec9" = 0 ] && res e9-busy-no-record PASS "running line, no musts line" \
    || res e9-busy-no-record FAIL "running lines $busy9 (want 1), musts lines $rec9 (want 0)"

if [ "$fail" = 0 ]; then echo "[selfc-eval] ALL PASS"; else echo "[selfc-eval] FAIL"; fi
exit "$fail"
