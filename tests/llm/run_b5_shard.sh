#!/bin/bash
# ---------------------------------------------------------------------------
# run_b5_shard.sh - B5 step 12 (research/b5-shard.md): the members of a round
# learn different windows (st_shard_start). student_shard_test.c (unit = Z0,
# arms per seed), judge b5_shard_check.py (S1, S2, NC). Written before the
# function: on a tree without st_shard_start the build stops at the test's
# #error = RED. Not in CI (minutes a seed, and the B3 text is not in the
# repository); the unit (seconds) goes to CI with the function.
#
#   ./run_b5_shard.sh <train.txt>     exit 0 = unit green, S1 S2 green, NC red
#       <train.txt> = the B3 text (b3_prep.py; the 10-28 one is 1,745,213 B)
#   B5S_MODE=self                     the unit and the NC unit only (seconds)
#   B5S_SEEDS="411 ... 418"           the judgement seeds (fixed in the design)
#   B5S_U=98304                       the corpus bytes (fixed in the design)
#   B5S_OUT=<dir>  B5S_JOBS=2
# Builds: plain; nczero (-DB5S_NC_ZERO, every rank starts at window 0) must
# turn the unit red and S2 red. About 9 minutes a seed and build on the 15 W
# laptop with 2 jobs: run it detached.
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CC="${CC:-cc}"
CFLAGS="-std=c11 -O1 -Wall -Wextra -ffp-contract=off -Werror=vla"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
OUT="${B5S_OUT:-$WORK/out}"
SEEDS="${B5S_SEEDS:-411 412 413 414 415 416 417 418}"
U="${B5S_U:-98304}"
JOBS="${B5S_JOBS:-2}"
mkdir -p "$OUT"
python3 "$HERE/b5_shard_check.py" --self-test > "$OUT/self.log" 2>&1 \
    || { cat "$OUT/self.log"; echo "[result] FAIL  b5-shard judge self-test"; exit 1; }
echo "[b5-shard] judge self-test ok ($(grep -c ' ok ' "$OUT/self.log") cases)"
L="$ROOT/arch/common/llm"
SRC="$HERE/student_shard_test.c $L/held_indep.c $L/cradle.c $L/student.c"
build() {  # build <name> <flags...>
    local n="$1"; shift
    # shellcheck disable=SC2086
    if ! $CC $CFLAGS "$@" $SRC -lm -o "$WORK/$n" > "$OUT/cc-$n.log" 2>&1; then
        grep -m1 -E 'error' "$OUT/cc-$n.log"
        echo "[result] FAIL  b5-shard build $n (st_shard_start missing?)"; exit 1
    fi
}
echo "[build] b5-shard: plain, nczero (-DB5S_NC_ZERO)"
build plain
build nczero -DB5S_NC_ZERO
"$WORK/plain" unit > "$OUT/unit.log" 2>&1 \
    || { cat "$OUT/unit.log"; echo "[result] FAIL  b5-shard st_shard_start unit (Z0)"; exit 1; }
echo "[b5-shard] unit ok ($(grep -c '  PASS  ' "$OUT/unit.log") checks)"
if "$WORK/nczero" unit > "$OUT/unit-nczero.log" 2>&1; then
    echo "[result] FAIL  b5-shard the nczero build passes the unit"; exit 1
fi
echo "[b5-shard] the nczero build is red in the unit ($(grep -c '  FAIL  ' "$OUT/unit-nczero.log") checks)"
if [ "${B5S_MODE:-}" = self ]; then echo "[result] PASS  b5-shard self-tests"; exit 0; fi
TRAIN="${1:?usage: run_b5_shard.sh <train.txt> (the B3 text)}"
[ -r "$TRAIN" ] || { echo "[result] FAIL  b5-shard no train text $TRAIN"; exit 1; }
{ for s in $SEEDS; do echo "plain $s"; echo "nczero $s"; done; } \
    | xargs -P "$JOBS" -L 1 sh -c 'w="$0"; h="$1"; t="$2"; u="$3"; o="$4"; b="$5"; s="$6"; "$w/$b" "$h" "$t" "$s" "$u" > "$o/$b-$s.log" 2>&1; echo "[b5-shard] $b seed $s rc=$?"' \
        "$WORK" "$HERE/b1_held.txt" "$TRAIN" "$U" "$OUT"
python3 "$HERE/b5_shard_check.py" --seeds "$SEEDS" "$OUT"
