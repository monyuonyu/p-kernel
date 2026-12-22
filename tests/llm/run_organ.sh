#!/bin/bash
# tests/llm/run_organ.sh - a public model as an organ over three nodes, G0..G3
# (organ-petals.md §4; organ_live.py says what it asks of the kernel,
# organ_check.py judges). Hosted x86_64. Not in CI: it needs the 145 MB model.
#   run_organ.sh <smollm2-135m.Q8_0.gguf>
# Env: ORGAN_KERNEL (skip the build), ORGAN_CFLAGS (e.g. -DORGAN_NC_NO_REPLAY),
#      ORGAN_OUT (keep the record), ORGAN_LOGDIR (keep logs), ORGAN_PORT (7871).
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; ROOT="$(cd "$HERE/../.." && pwd)"
GGUF="${1:?usage: run_organ.sh <smollm2-135m.Q8_0.gguf>}"
SHA=b761d9ccdfce67726e41ca2ef30e9dfbcf6a32ca2aaef47df5c049ec362d04cd
[ "$(sha256sum < "$GGUF" | cut -d' ' -f1)" = "$SHA" ] || { echo "[organ] FATAL: $GGUF is not the pinned model"; exit 2; }
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
L="$ROOT/arch/common/llm"
cc -std=c11 -O1 -ffp-contract=off "$HERE/forward_test.c" "$L/forward.c" "$L/quant.c" "$L/pk_parallel.c" "$L/gguf.c" \
    -lpthread -lm -o "$W/fwd" || { echo "[organ] FATAL: forward_test build"; exit 2; }
KERNEL="${ORGAN_KERNEL:-}"
if [ -z "$KERNEL" ]; then
    B="$ROOT/boot/linux_x86_64"
    make -C "$B" clean > /dev/null 2>&1
    make -C "$B" -j2 EXTRA_CFLAGS="${ORGAN_CFLAGS:-}" > "$W/build.log" 2>&1 || { tail -20 "$W/build.log"; echo "[organ] FATAL: kernel build"; exit 2; }
    cp "$B/p-kernel" "$W/p-kernel"; KERNEL="$W/p-kernel"
fi
[ -x "$ROOT/relay/relay" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
OUT="${ORGAN_OUT:-$W/rec.txt}"
python3 "$HERE/organ_live.py" --kernel "$KERNEL" --relay "$ROOT/relay/relay" --gguf "$(realpath "$GGUF")" --fwd "$W/fwd" \
    --out "$OUT" --port "${ORGAN_PORT:-7871}" ${ORGAN_LOGDIR:+--logdir "$ORGAN_LOGDIR"} || exit 2
python3 "$HERE/organ_check.py" "$OUT"
