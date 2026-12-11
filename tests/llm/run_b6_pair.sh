#!/bin/bash
# ---------------------------------------------------------------------------
# run_b6_pair.sh — [b6-pair] (ROADMAP B6, step 4): do two M nodes that learn
# different halves of 3 MB and merge every K steps beat one node (alone) and
# two nodes on the same text (same)? Lines, arms and the negative were fixed
# before any run: docs/architecture/30-module/research/b6-step4.md
#
#   ./run_b6_pair.sh <data dir>       exit 0 = ALL PASS (SMOKE PASS with B6_SMOKE)
#   <data dir> holds train.txt (>= 3 MB, run_b6_data.sh's text) and gen_held.txt.
#   Not in CI: the texts are made by the teacher, not kept in git.
#   B6_SMOKE=1     1/512 of the sizes, judged with --smoke (W1, W2, NC not judged)
#   B6_JOBS=4      arms side by side
#   B6_OUT=<dir>   the logs (default <data dir>/logs-pair)
#
#   arms: shard-1, shard-2 (b6_pair_test), same-1, same-2 (the same tool built
#   with -DB5S_NC_ZERO). Before them DET-P: b6_pair_test solo against
#   b6_curve_test M-1 at the B6_SMOKE points, lr 5e-4 both. Judge:
#   b6_pair_check.py with the copy b6_fixtures/step3-m5e-4.
#   Time: an arm is 2 x 49,152 M steps (about 5.3 h alone; 6-7 h four at a time).
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CC="${CC:-cc}"
CFLAGS="-std=c11 -O1 -Wall -Wextra -ffp-contract=off -Werror=vla -DB6_LR=(float)(5e-4)"
DATA="${1:?data dir with train.txt gen_held.txt}"
DATA="$(cd "$DATA" && pwd)"
SMOKE=""
JUDGE_SMOKE=""
if [ -n "${B6_SMOKE:-}" ]; then SMOKE="-DB6_SMOKE"; JUDGE_SMOKE="--smoke"; fi
JOBS="${B6_JOBS:-4}"
OUT="${B6_OUT:-$DATA/logs-pair}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$OUT"
for f in train.txt gen_held.txt; do
    [ -f "$DATA/$f" ] || { echo "[b6-pair] FAIL $DATA/$f is missing"; exit 2; }
done

echo "[build] b6-pair (student.c) ..."
S="$ROOT/arch/common/llm/student.c"
# shellcheck disable=SC2086
$CC $CFLAGS $SMOKE "$HERE/b6_pair_test.c" "$S" -lm -o "$WORK/pair" \
 && $CC $CFLAGS $SMOKE -DB5S_NC_ZERO "$HERE/b6_pair_test.c" "$S" -lm -o "$WORK/same" \
 && $CC $CFLAGS -DB6_SMOKE "$HERE/b6_curve_test.c" "$S" -lm -o "$WORK/curve" \
 || { echo "[build] FAILED"; exit 1; }
ln -s "$HERE/b1_held.txt" "$WORK/held"
ln -s "$DATA/gen_held.txt" "$WORK/gen"
ln -s "$DATA/train.txt" "$WORK/train"

echo "[b6-pair] DET-P: solo and b6_curve_test M-1 at the B6_SMOKE points $(date -Is)"
"$WORK/pair" "$WORK/held" "$WORK/gen" "$WORK/train" 1 solo > "$OUT/detp-pair.log" 2>&1
"$WORK/curve" "$WORK/held" "$WORK/gen" "$WORK/train" 1 1 plain 12288 > "$OUT/detp-curve.log" 2>&1

printf '%s\n' "shard-1 pair 1" "shard-2 pair 2" "same-1 same 1" "same-2 same 2" > "$WORK/arms"
echo "[b6-pair] 4 arms, $JOBS at a time $(date -Is)"
# shellcheck disable=SC2016
# fields: <arm> <binary> <seed> <work> <out>
xargs -P "$JOBS" -L 1 sh -c '"$3/$1" "$3/held" "$3/gen" "$3/train" "$2" shard > "$4/$0.log" 2>&1; echo "[b6-pair] arm $0 rc=$? $(date -Is)"' \
    < <(awk -v w="$WORK" -v o="$OUT" '{print $1, $2, $3, w, o}' "$WORK/arms")

python3 "$HERE/b6_pair_check.py" "$OUT" --copy "$HERE/b6_fixtures/step3-m5e-4" $JUDGE_SMOKE
