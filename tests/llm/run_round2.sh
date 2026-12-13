#!/bin/bash
# ---------------------------------------------------------------------------
# run_round2.sh - [round2] ROADMAP 0-4 step 2 (research/numeric-rounding-step2.md):
# does the rounding move learning one way, or only as much as another seed?
# round_curve_test (the text once, one window a step, points 48/96/192 KB) for
# tier S seeds 1-8 and tier M seeds 1-4, built
#   off   the shipped flags (-O1 -ffp-contract=off); S seed 1 twice (off2, R2c)
#   fma   -O2 -ffp-contract=fast -mfma
#   fm    -O2 -ffast-math -mfma
#   nc    the shipped flags, -DRC_LR=5e-4f (half the rate: R2a must see it)
# Judge round2_check.py (self-test round2_selftest.py first).
#   run_round2.sh <train.txt>          exit 0 ALL PASS, 1 RED, 3 UNDECIDED
#   R2_OUT=<dir> (keep the logs)  R2_JOBS=4  R2_TIERS="0 1" (S first is "0";
#   the judge needs both)  R2_SMOKE=1 (RC_SMOKE points, the judge is skipped)
# Not in CI (M: about 40 min an arm). Needs an x86_64 CPU with FMA.
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
TEXT="${1:-}"
[ -f "$TEXT" ] || { echo "[round2] usage: run_round2.sh <train.txt>"; exit 2; }
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
OUT="${R2_OUT:-$WORK/out}"
JOBS="${R2_JOBS:-4}"
TIERS="${R2_TIERS:-1 0}"
SMOKE="${R2_SMOKE:-0}"
mkdir -p "$OUT"
python3 "$HERE/round2_selftest.py" > "$OUT/self.log" 2>&1 \
    || { cat "$OUT/self.log"; echo "[round2] FAIL judge self-test"; exit 1; }
echo "[round2] judge self-test ok"
grep -qw fma /proc/cpuinfo || echo "[round2] this CPU has no FMA: the fma arms test nothing"
sha256sum "$TEXT" | sed 's|  .*|  train.txt|' > "$OUT/text.sha256"
L="$ROOT/arch/common/llm"
SRC="$HERE/round_curve_test.c $L/held_indep.c $L/cradle.c $L/student.c"
CF="-std=c11 -Wall -Wextra -Werror=vla"
[ "$SMOKE" = 1 ] && CF="$CF -DRC_SMOKE"
build() {  # build <name> <flags...>
    local n="$1"; shift
    # shellcheck disable=SC2086
    if ! $CC $CF "$@" -DRC_BUILD="\"$n\"" $SRC -lm -o "$WORK/$n" > "$OUT/cc-$n.log" 2>&1; then
        grep -m1 error "$OUT/cc-$n.log"; echo "[round2] FAIL build $n"; exit 1
    fi
}
build off -O1 -ffp-contract=off
build fma -O2 -ffp-contract=fast -mfma
build fm  -O2 -ffast-math -mfma
build nc  -O1 -ffp-contract=off -DRC_LR=5e-4f
{ echo "fma $(objdump -d "$WORK/fma" | grep -c vfmadd)"; echo "fm $(objdump -d "$WORK/fm" | grep -c vfmadd)"; } > "$OUT/vfmadd.txt"
echo "[round2] built off fma fm nc; $(tr '\n' ' ' < "$OUT/vfmadd.txt")"
UMAX=196608; [ "$SMOKE" = 1 ] && UMAX=12288
{ for t in $TIERS; do
    if [ "$t" = 1 ]; then seeds="1 2 3 4"; else seeds="1 2 3 4 5 6 7 8"; fi
    for s in $seeds; do for b in off fma fm nc; do echo "$b $b $t $s"; done; done
    [ "$t" = 0 ] && echo "off off2 0 1"
  done; } \
  | xargs -P "$JOBS" -L 1 sh -c 'w="$0"; h="$1"; tx="$2"; o="$3"; um="$4"; b="$5"; a="$6"; t="$7"; s="$8"; nice -n 5 "$w/$b" "$h" "$tx" "$t" "$s" "$um" > "$o/$a-$t-$s.log" 2>&1; echo "[round2] $a tier $t seed $s rc=$?"' \
      "$WORK" "$HERE/b1_held.txt" "$TEXT" "$OUT" "$UMAX"
[ "$SMOKE" = 1 ] && { echo "[round2] SMOKE done (no judge)"; exit 0; }
python3 "$HERE/round2_check.py" "$OUT" | tee "$OUT/judge.txt"
rc="${PIPESTATUS[0]}"
exit "$rc"
