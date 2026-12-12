#!/bin/bash
# ---------------------------------------------------------------------------
# run_b6_quad.sh — [b6-quad] (ROADMAP B6, step 5): do four M nodes that learn
# their own quarter of 6 MB and merge every K steps beat two (step 4's shard,
# V1) and four on the same text (same4, V2)? Lines, arms and the negative
# were fixed before any run: docs/architecture/30-module/research/b6-step5.md
#
#   ./run_b6_quad.sh <data dir>       exit 0 = ALL PASS (SMOKE PASS with B6_SMOKE)
#   <data dir> holds train.txt (>= 6 MB, run_b6_data.sh's text) and gen_held.txt.
#   Not in CI: the texts are made by the teacher, not kept in git.
#   B6_SMOKE=1     1/512 of the sizes, judged with --smoke (V1, V2, NC not judged)
#   B6_SAME4=1     also run the same4 arms (else V2 reads the step 4 copy's
#                  same, allowed by DET-4's same4 = same; half the cost)
#   B6_JOBS=2      arms side by side
#   B6_OUT=<dir>   the logs (default <data dir>/logs-quad)
#
#   First DET-4 (seconds): the tool built with -DB6_SMOKE, seeds 1 and 2,
#   modes shard and shard2 (plain) and shard and shard4 (-DB5S_NC_ZERO).
#   Then the arms shard4-1, shard4-2 [same4-1, same4-2]. Judge:
#   b6_quad_check.py with the copies b6_fixtures/step4-pair and step3-m5e-4.
#   Time: an arm is 4 x 49,152 M steps (about 2 x step 4's arm).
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
JOBS="${B6_JOBS:-2}"
OUT="${B6_OUT:-$DATA/logs-quad}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$OUT"
for f in train.txt gen_held.txt; do
    [ -f "$DATA/$f" ] || { echo "[b6-quad] FAIL $DATA/$f is missing"; exit 2; }
done

echo "[build] b6-quad (student.c) ..."
S="$ROOT/arch/common/llm/student.c"
# shellcheck disable=SC2086
$CC $CFLAGS $SMOKE "$HERE/b6_pair_test.c" "$S" -lm -o "$WORK/pair" \
 && $CC $CFLAGS $SMOKE -DB5S_NC_ZERO "$HERE/b6_pair_test.c" "$S" -lm -o "$WORK/same" \
 && $CC $CFLAGS -DB6_SMOKE "$HERE/b6_pair_test.c" "$S" -lm -o "$WORK/dpair" \
 && $CC $CFLAGS -DB6_SMOKE -DB5S_NC_ZERO "$HERE/b6_pair_test.c" "$S" -lm -o "$WORK/dsame" \
 || { echo "[build] FAILED"; exit 1; }
ln -s "$HERE/b1_held.txt" "$WORK/held"
ln -s "$DATA/gen_held.txt" "$WORK/gen"
ln -s "$DATA/train.txt" "$WORK/train"

echo "[b6-quad] DET-4: shard2 = shard and same4 = same at the B6_SMOKE points $(date -Is)"
for sd in 1 2; do
    "$WORK/dpair" "$WORK/held" "$WORK/gen" "$WORK/train" "$sd" shard > "$OUT/det-shard-$sd.log" 2>&1
    "$WORK/dpair" "$WORK/held" "$WORK/gen" "$WORK/train" "$sd" shard2 > "$OUT/det-shard2-$sd.log" 2>&1
    "$WORK/dsame" "$WORK/held" "$WORK/gen" "$WORK/train" "$sd" shard > "$OUT/det-same-$sd.log" 2>&1
    "$WORK/dsame" "$WORK/held" "$WORK/gen" "$WORK/train" "$sd" shard4 > "$OUT/det-same4-$sd.log" 2>&1
done

printf '%s\n' "shard4-1 pair 1" "shard4-2 pair 2" > "$WORK/arms"
rm -f "$OUT/same4-1.log" "$OUT/same4-2.log"
if [ -n "${B6_SAME4:-}" ]; then printf '%s\n' "same4-1 same 1" "same4-2 same 2" >> "$WORK/arms"; fi
echo "[b6-quad] $(wc -l < "$WORK/arms") arms, $JOBS at a time $(date -Is)"
# shellcheck disable=SC2016
# fields: <arm> <binary> <seed> <work> <out>
xargs -P "$JOBS" -L 1 sh -c '"$3/$1" "$3/held" "$3/gen" "$3/train" "$2" shard4 > "$4/$0.log" 2>&1; echo "[b6-quad] arm $0 rc=$? $(date -Is)"' \
    < <(awk -v w="$WORK" -v o="$OUT" '{print $1, $2, $3, w, o}' "$WORK/arms")

python3 "$HERE/b6_quad_check.py" "$OUT" --copy4 "$HERE/b6_fixtures/step4-pair" \
    --copy3 "$HERE/b6_fixtures/step3-m5e-4" $JUDGE_SMOKE
