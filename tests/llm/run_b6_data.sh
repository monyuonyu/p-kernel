#!/bin/bash
# ---------------------------------------------------------------------------
# run_b6_data.sh — [b6-data] (ROADMAP B6, first step): does M still get better
# with 4 times the unique text (1.5 -> 6 MB), and does the M-S gap open?
# Points, pass lines and the negatives were fixed before any run:
# docs/architecture/30-module/research/b6-entry.md
#
#   ./run_b6_data.sh <data dir>       exit 0 = ALL PASS
#   <data dir> holds train.txt (>= 6 MB of filtered unique teacher text,
#   b3_prep.py; its first 1,745,213 bytes are B3's train.txt) and gen_held.txt.
#   Not in CI: the texts are made by the teacher (b3_gen.py), not kept in git.
#   B6_ARMS="M-1 ..."   arms to run (default all 6)
#   B6_JOBS=4           arms run side by side
#   B6_OUT=<dir>        keep the per-arm logs there (default: <data dir>/logs6)
#
#   arms: M and S x seed 1/2 up to U=6 MB (points 1.5, 3, 6 MB), M-rep4 (the
#   first 1.5 MB four times; a reading), M-freeze (no steps after 1.5 MB; the
#   negative control NC1). Judge: b6_curve_check.py.
#   Time (B3's speeds): M about 11 h per 6 MB arm, S about 3.5 h.
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CC="${CC:-cc}"
CFLAGS="-std=c11 -O1 -Wall -Wextra -ffp-contract=off -Werror=vla"
DATA="${1:?data dir with train.txt gen_held.txt}"
DATA="$(cd "$DATA" && pwd)"
ARMS="${B6_ARMS:-M-1 M-2 S-1 S-2 M-rep4 M-freeze}"
JOBS="${B6_JOBS:-4}"
OUT="${B6_OUT:-$DATA/logs6}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$OUT"
for f in train.txt gen_held.txt; do
    [ -f "$DATA/$f" ] || { echo "[b6-data] FAIL $DATA/$f is missing"; exit 2; }
done

echo "[build] b6-data (student.c) ..."
# shellcheck disable=SC2086
$CC $CFLAGS "$HERE/b6_curve_test.c" "$ROOT/arch/common/llm/student.c" -lm -o "$WORK/b6" \
    || { echo "[build] FAILED"; exit 1; }

# one line per arm: <name> <tier> <seed> <mode> <Umax>
: > "$WORK/arms"
for a in $ARMS; do
    case "$a" in
    S-1|S-2) echo "$a 0 ${a#S-} plain 6291456" ;;
    M-1|M-2) echo "$a 1 ${a#M-} plain 6291456" ;;
    M-rep4) echo "$a 1 1 rep4 6291456" ;;
    M-freeze) echo "$a 1 1 freeze 6291456" ;;
    *) echo "[b6-data] unknown arm $a"; exit 2 ;;
    esac >> "$WORK/arms"
done
echo "[b6-data] $(wc -l < "$WORK/arms") arms, $JOBS at a time: $ARMS"
ln -s "$HERE/b1_held.txt" "$WORK/held"
ln -s "$DATA/gen_held.txt" "$WORK/gen"
ln -s "$DATA/train.txt" "$WORK/train"

# shellcheck disable=SC2016
xargs -P "$JOBS" -L 1 sh -c '"$0" "$1/held" "$1/gen" "$1/train" "$3" "$4" "$5" "$6" > "$7/$2.log" 2>&1; echo "[b6-data] arm $2 rc=$? $(date -Is)"' \
    < <(awk -v b="$WORK/b6" -v w="$WORK" -v o="$OUT" '{print b, w, $1, $2, $3, $4, $5, o}' "$WORK/arms")

python3 "$HERE/b6_curve_check.py" "$OUT"
