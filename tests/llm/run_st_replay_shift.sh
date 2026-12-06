#!/bin/bash
# ---------------------------------------------------------------------------
# run_st_replay_shift.sh - [st-replay-shift] (research/b-replay.md §6): the
# replay store on lessons that change topic (4 lessons of the B3 text, then 4
# of C source). Arms ring / rp / foreign (student_replay_shift.c), judge
# st_replay_shift_check.py (S1-S4, NC). Not in CI (minutes a seed, the texts
# are not in the repository). Nothing in the product changes: this is a
# judgement of the store already on master, with the -DSTRP_NC_NONE build as
# the negative control.
#
#   ./run_st_replay_shift.sh <textA> <textB>     exit 0 = S1-S4 green, NC red
#       textA = the B3 text (1,745,213 B, sha256 cd547442...)
#       textB = C source (336,133 B, sha256 f58055ab..., pk-scratch/b5r/textb.txt)
#   STRS_SEEDS="461 ... 468"  the judgement seeds (fixed before the run)
#   STRS_OUT=<dir>  STRS_JOBS=4
# plain runs three arms a seed, nc runs the rp arm only (= ring if the
# control works). About 5 minutes an arm on the 15 W laptop: run it detached.
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CC="${CC:-cc}"
CFLAGS="-std=c11 -O1 -Wall -Wextra -ffp-contract=off -Werror=vla"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
OUT="${STRS_OUT:-$WORK/out}"
SEEDS="${STRS_SEEDS:-461 462 463 464 465 466 467 468}"
JOBS="${STRS_JOBS:-4}"
TA="${1:?usage: run_st_replay_shift.sh <textA> <textB>}"
TB="${2:?usage: run_st_replay_shift.sh <textA> <textB>}"
mkdir -p "$OUT"
python3 "$HERE/st_replay_shift_check.py" --self-test > "$OUT/self.log" 2>&1 \
    || { cat "$OUT/self.log"; echo "[result] FAIL  st-replay-shift judge self-test"; exit 1; }
echo "[st-replay-shift] judge self-test ok"
sha256sum "$TA" "$TB" "$HERE/b1_held.txt" | tee "$OUT/texts.sha256"
L="$ROOT/arch/common/llm"
SRC="$HERE/student_replay_shift.c $L/held_indep.c $L/cradle.c $L/student.c"
for b in plain nc; do
    f=""; [ "$b" = nc ] && f="-DSTRP_NC_NONE"
    # shellcheck disable=SC2086
    $CC $CFLAGS $f $SRC -lm -o "$WORK/$b" > "$OUT/cc-$b.log" 2>&1 \
        || { cat "$OUT/cc-$b.log"; echo "[result] FAIL  st-replay-shift build $b"; exit 1; }
done
{ for s in $SEEDS; do echo "plain $s ring"; echo "plain $s rp"; echo "plain $s foreign"; echo "nc $s rp"; done; } \
    | xargs -P "$JOBS" -L 1 sh -c 'w="$0"; h="$1"; a="$2"; b="$3"; o="$4"; x="$5"; s="$6"; m="$7"; "$w/$x" "$h" "$a" "$b" "$s" "$m" > "$o/$x-$s-$m.part" 2>&1; echo "[st-replay-shift] $x seed $s $m rc=$?"' \
        "$WORK" "$HERE/b1_held.txt" "$TA" "$TB" "$OUT"
for s in $SEEDS; do
    cat "$OUT/plain-$s-ring.part" "$OUT/plain-$s-rp.part" "$OUT/plain-$s-foreign.part" > "$OUT/plain-$s.log"
    cat "$OUT/nc-$s-rp.part" > "$OUT/nc-$s.log"
done
python3 "$HERE/st_replay_shift_check.py" --seeds "$SEEDS" "$OUT"
