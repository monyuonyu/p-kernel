#!/bin/bash
# ---------------------------------------------------------------------------
# run_round_robust.sh - [round-robust] ROADMAP 0-4 R1
# (docs/architecture/30-module/research/numeric-rounding.md section 3):
# is the student's learning robust to rounding? The same training
# (b2_curve_test, D=3072, kmax 1536) for tier S and M, seeds 1 and 2, built
#   off   the shipped flags (-O1 -ffp-contract=off), run twice (R1b)
#   fma   -O2 -ffp-contract=fast -mfma         (fused multiply-adds)
#   fm    -O2 -ffast-math -mfma                (reassociation too)
#   nc    the shipped flags with -DST_LR=5e-4f (the negative control: half
#         the rate is a real difference, R1a must see it)
# Judge: round_robust_check.py (R1a |shipped - other| <= 0.02 bpb at every
# point, R1b, FMA, NC). Not in CI (about 25 minutes with 4 jobs on the 15 W
# laptop; M is most of it); the judge's self-test is seconds.
#
#   ./run_round_robust.sh            exit 0 = ALL PASS
#   RR_OUT=<dir> RR_JOBS=4           keep the logs, parallel arms
# Needs an x86_64 CPU with FMA (else the fma arms test nothing: red).
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CC="${CC:-cc}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
OUT="${RR_OUT:-$WORK/out}"
JOBS="${RR_JOBS:-4}"
mkdir -p "$OUT"
python3 "$HERE/round_robust_check.py" --self-test > "$OUT/self.log" 2>&1 \
    || { cat "$OUT/self.log"; echo "[result] FAIL  round-robust judge self-test"; exit 1; }
echo "[round] judge self-test ok"
grep -qw fma /proc/cpuinfo || echo "[round] this CPU has no FMA: the fma arms will be red"
L="$ROOT/arch/common/llm"
SRC="$HERE/b2_curve_test.c $L/held_indep.c $L/cradle.c $L/student.c"
CF="-std=c11 -Wall -Wextra -Werror=vla"
build() {  # build <name> <flags...>
    local n="$1"; shift
    # shellcheck disable=SC2086
    if ! $CC $CF "$@" $SRC -lm -o "$WORK/$n" > "$OUT/cc-$n.log" 2>&1; then
        grep -m1 error "$OUT/cc-$n.log"; echo "[result] FAIL  round-robust build $n"; exit 1
    fi
}
build off -O1 -ffp-contract=off
build fma -O2 -ffp-contract=fast -mfma
build fm  -O2 -ffast-math -mfma
build nc  -O1 -ffp-contract=off -DST_LR=5e-4f
{ echo "fma $(objdump -d "$WORK/fma" | grep -c vfmadd)"; echo "fm $(objdump -d "$WORK/fm" | grep -c vfmadd)"; } > "$OUT/vfmadd.txt"
echo "[round] built off fma fm nc; $(tr '\n' ' ' < "$OUT/vfmadd.txt")"
# M first (the long ones), then S
{ for t in 1 0; do for s in 1 2; do
    echo "off off1 $t $s"; echo "off off2 $t $s"; echo "fma fma $t $s"; echo "fm fm $t $s"; echo "nc nc $t $s"
  done; done; } \
  | xargs -P "$JOBS" -L 1 sh -c 'w="$0"; h="$1"; o="$2"; b="$3"; a="$4"; t="$5"; s="$6"; nice -n 5 "$w/$b" "$h" "$t" 3072 "$s" 1536 > "$o/$a-$t-$s.log" 2>&1; echo "[round] $a tier $t seed $s rc=$?"' \
      "$WORK" "$HERE/b1_held.txt" "$OUT"
python3 "$HERE/round_robust_check.py" "$OUT" | tee "$OUT/judge.txt"
tail -1 "$OUT/judge.txt" | grep -q 'ALL PASS' && { echo "[result] PASS  round-robust"; exit 0; }
echo "[result] FAIL  round-robust"; exit 1
