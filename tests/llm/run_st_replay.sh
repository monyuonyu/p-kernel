#!/bin/bash
# ---------------------------------------------------------------------------
# run_st_replay.sh - [st-replay] (research/b-replay.md): a replay store of past
# lessons (reservoir sampling) beside the one-lesson ring. student_replay_test.c
# (unit = Z1-Z9, arms per seed), judge st_replay_check.py (R1-R4, NC).
# Written before the store: on a tree without st_replay_* the build stops at
# the test's #error = RED. Not in CI (minutes a seed, and the B3 text is not in
# the repository); the unit (seconds) goes to CI with the store.
#
#   ./run_st_replay.sh <train.txt>    exit 0 = unit green, R1-R4 green, NC red
#       <train.txt> = the B3 text (b3_prep.py; the 10-28 one is 1,745,213 B)
#   STRP_MODE=self                    the unit and the NC unit only (seconds)
#   STRP_SEEDS="431 ... 438"          the judgement seeds (fixed in the design)
#   STRP_OUT=<dir>  STRP_JOBS=2
# Builds: plain; nc (-DSTRP_NC_NONE, the store never gives a window) must turn
# the unit red and R1 red. Three arms of 8 x 1536 steps a seed and build: run
# it detached on the 15 W laptop.
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CC="${CC:-cc}"
CFLAGS="-std=c11 -O1 -Wall -Wextra -ffp-contract=off -Werror=vla"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
OUT="${STRP_OUT:-$WORK/out}"
SEEDS="${STRP_SEEDS:-431 432 433 434 435 436 437 438}"
JOBS="${STRP_JOBS:-2}"
mkdir -p "$OUT"
python3 "$HERE/st_replay_check.py" --self-test > "$OUT/self.log" 2>&1 \
    || { cat "$OUT/self.log"; echo "[result] FAIL  st-replay judge self-test"; exit 1; }
echo "[st-replay] judge self-test ok ($(grep -c ' ok ' "$OUT/self.log") cases)"
L="$ROOT/arch/common/llm"
SRC="$HERE/student_replay_test.c $L/held_indep.c $L/cradle.c $L/student.c"
build() {  # build <name> <flags...>
    local n="$1"; shift
    # shellcheck disable=SC2086
    if ! $CC $CFLAGS "$@" $SRC -lm -o "$WORK/$n" > "$OUT/cc-$n.log" 2>&1; then
        grep -m1 -E 'error' "$OUT/cc-$n.log"
        echo "[result] FAIL  st-replay build $n (st_replay_* missing?)"; exit 1
    fi
}
echo "[build] st-replay: plain, nc (-DSTRP_NC_NONE)"
build plain
build nc -DSTRP_NC_NONE
"$WORK/plain" unit > "$OUT/unit.log" 2>&1 \
    || { cat "$OUT/unit.log"; echo "[result] FAIL  st-replay unit (Z1-Z9)"; exit 1; }
echo "[st-replay] unit ok ($(grep -c '  PASS  ' "$OUT/unit.log") checks)"
if "$WORK/nc" unit > "$OUT/unit-nc.log" 2>&1; then
    echo "[result] FAIL  st-replay the nc build passes the unit"; exit 1
fi
echo "[st-replay] the nc build is red in the unit ($(grep -c '  FAIL  ' "$OUT/unit-nc.log") checks)"
if [ "${STRP_MODE:-}" = self ]; then echo "[result] PASS  st-replay self-tests"; exit 0; fi
TRAIN="${1:?usage: run_st_replay.sh <train.txt> (the B3 text)}"
[ -r "$TRAIN" ] || { echo "[result] FAIL  st-replay no train text $TRAIN"; exit 1; }
{ for s in $SEEDS; do echo "plain $s"; echo "nc $s"; done; } \
    | xargs -P "$JOBS" -L 1 sh -c 'w="$0"; h="$1"; t="$2"; o="$3"; b="$4"; s="$5"; "$w/$b" "$h" "$t" "$s" > "$o/$b-$s.log" 2>&1; echo "[st-replay] $b seed $s rc=$?"' \
        "$WORK" "$HERE/b1_held.txt" "$TRAIN" "$OUT"
python3 "$HERE/st_replay_check.py" --seeds "$SEEDS" "$OUT"
