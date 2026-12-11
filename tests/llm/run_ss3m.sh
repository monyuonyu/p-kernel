#!/bin/bash
# ---------------------------------------------------------------------------
# run_ss3m.sh - the Fisher-weighted merge (research/ss3-merge.md): the true
# diagonal Fisher (st_fisher_diag) weights the average of two members
# (st_merge_fisher). student_ss3m_test.c (unit = F0, one arm of one seed a
# process), judge ss3m_check.py (F1, F2, F3, NC; P is a reading). Written
# before the functions: on a tree without them the build stops at the test's
# #error = RED. Not in CI (about ten minutes an arm, and the B3 text is not in
# the repository); the unit (seconds) goes to CI with the functions.
#
#   ./run_ss3m.sh <train.txt>     exit 0 = unit green (both negatives red),
#                                 F1 F2 F3 green, NC red
#       <train.txt> = the B3 text (b3_prep.py; the 10-28 one is 1,745,213 B)
#   SS3M_MODE=self                the judge self-test and the units only
#   SS3M_SEEDS="471 ... 478"      the judgement seeds (fixed in the design)
#   SS3M_U=98304                  the corpus bytes (fixed in the design)
#   SS3M_OUT=<dir>  SS3M_JOBS=2  SS3M_NICE=0
# Builds: plain; ncflat (-DSS3M_NC_FLAT, every F ignored = the plain mean) and
# ncswap (-DSS3M_NC_SWAP, each member weighted by the next member's F) must
# turn the unit red. The arms' negative is the arm tswap (the F exchanged at
# the call), not a build.
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CC="${CC:-cc}"
CFLAGS="-std=c11 -O1 -Wall -Wextra -ffp-contract=off -Werror=vla"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
OUT="${SS3M_OUT:-$WORK/out}"
SEEDS="${SS3M_SEEDS:-471 472 473 474 475 476 477 478}"
U="${SS3M_U:-98304}"
JOBS="${SS3M_JOBS:-2}"
NICE="${SS3M_NICE:-0}"
mkdir -p "$OUT"
python3 "$HERE/ss3m_check.py" --self-test > "$OUT/self.log" 2>&1 \
    || { cat "$OUT/self.log"; echo "[result] FAIL  ss3m judge self-test"; exit 1; }
echo "[ss3m] judge self-test ok ($(grep -c ' ok ' "$OUT/self.log") cases)"
L="$ROOT/arch/common/llm"
SRC="$HERE/student_ss3m_test.c $L/held_indep.c $L/cradle.c $L/student.c"
build() {  # build <name> <flags...>
    local n="$1"; shift
    # shellcheck disable=SC2086
    if ! $CC $CFLAGS "$@" $SRC -lm -o "$WORK/$n" > "$OUT/cc-$n.log" 2>&1; then
        grep -m1 -E 'error' "$OUT/cc-$n.log"
        echo "[result] FAIL  ss3m build $n (st_fisher_diag / st_merge_fisher missing?)"; exit 1
    fi
}
echo "[build] ss3m: plain, ncflat (-DSS3M_NC_FLAT), ncswap (-DSS3M_NC_SWAP)"
build plain
build ncflat -DSS3M_NC_FLAT
build ncswap -DSS3M_NC_SWAP
"$WORK/plain" unit > "$OUT/unit.log" 2>&1 \
    || { cat "$OUT/unit.log"; echo "[result] FAIL  ss3m unit (F0)"; exit 1; }
echo "[ss3m] unit ok ($(grep -c '  PASS  ' "$OUT/unit.log") checks)"
for nc in ncflat ncswap; do
    if "$WORK/$nc" unit > "$OUT/unit-$nc.log" 2>&1; then
        echo "[result] FAIL  ss3m the $nc build passes the unit"; exit 1
    fi
    echo "[ss3m] the $nc build is red in the unit ($(grep -c '  FAIL  ' "$OUT/unit-$nc.log") checks: $(grep '  FAIL  ' "$OUT/unit-$nc.log" | sed 's/.*\[\([^]]*\)\].*/\1/' | tr '\n' ' '))"
done
if [ "${SS3M_MODE:-}" = self ]; then echo "[result] PASS  ss3m self-tests"; exit 0; fi
TRAIN="${1:?usage: run_ss3m.sh <train.txt> (the B3 text)}"
[ -r "$TRAIN" ] || { echo "[result] FAIL  ss3m no train text $TRAIN"; exit 1; }
{ for s in $SEEDS; do for a in plain tfis tswap pmore; do echo "$a $s"; done; done; } \
    | xargs -P "$JOBS" -L 1 sh -c 'w="$0"; h="$1"; t="$2"; u="$3"; o="$4"; n="$5"; a="$6"; s="$7"; nice -n "$n" "$w/plain" "$h" "$t" "$s" "$u" "$a" > "$o/$a-$s.log" 2>&1; echo "[ss3m] $a seed $s rc=$? $(date -Is)"' \
        "$WORK" "$HERE/b1_held.txt" "$TRAIN" "$U" "$OUT" "$NICE"
python3 "$HERE/ss3m_check.py" --seeds "$SEEDS" "$OUT"
