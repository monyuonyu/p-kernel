#!/bin/bash
# tests/llm/run_organ_tiny.sh — [organ-tiny]: the organ (arch/common/organ.c) live over three nodes with a
# small random model made here (organ_tiny.py), for CI. run_organ.sh does the same with the real one (145 MB)
# and all four gates; here: G1 (the tokens of one node, exactly) and G0 (both backs killed: no finish).
#   plain                  3 generations of 128 = forward_test's, each token by way of a back; then both backs are killed
#   DROP                   every 5th packet that arrives is lost (-DORGAN_DROP=5): the tokens are still the same
#   DROP_NC_NO_RESEND      and nothing is asked again: no generation finishes (falsifier of DROP)
# The three run at the same time, each on its own relay (OT_PORT, +10, +20).
# Output: "[organ-tiny] <arm> PASS|FAIL ..", then ALL PASS (exit 0) or RED (exit 1). ~3.5 min.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; ROOT="$(cd "$HERE/../.." && pwd)"
PORT="${OT_PORT:-7861}"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
L="$ROOT/arch/common/llm"; B="$ROOT/boot/linux_x86_64"
python3 "$HERE/organ_tiny.py" "$W/m.gguf" || exit 1
"${CC:-cc}" -std=c11 -O1 -ffp-contract=off "$HERE/forward_test.c" "$L/forward.c" "$L/quant.c" "$L/pk_parallel.c" "$L/gguf.c" \
    -lpthread -lm -o "$W/fwd" || { echo "[organ-tiny] forward_test build FAIL"; exit 1; }
[ -x "$ROOT/relay/relay" ] || make -s -C "$ROOT/relay" > /dev/null 2>&1
make -C "$B" clean > /dev/null 2>&1
for a in plain DROP DROP_NC_NO_RESEND; do       # only organ.c reads these flags: the rest is built once
    case "$a" in plain) f="" ;; DROP) f="-DORGAN_DROP=5" ;; *) f="-DORGAN_DROP=5 -DORGAN_NC_NO_RESEND" ;; esac
    rm -f "$B/organ.o" "$B/p-kernel"
    make -C "$B" -j2 EXTRA_CFLAGS="$f" > "$W/$a.build" 2>&1 || { tail -20 "$W/$a.build"; echo "[organ-tiny] $a build FAIL"; exit 1; }
    cp "$B/p-kernel" "$W/k-$a"
done
make -C "$B" clean > /dev/null 2>&1
run() {     # <arm> <port> <reps> <reps0> <arms>
    python3 "$HERE/organ_live.py" --kernel "$W/k-$1" --relay "$ROOT/relay/relay" --gguf "$W/m.gguf" --fwd "$W/fwd" --out "$W/$1.rec" \
        --port "$2" --reps "$3" --reps0 "$4" --arms "$5" --stall 20 --logdir "$W/$1.logs" > "$W/$1.txt" 2>&1 || echo "[organ-tiny] $1: the harness stopped" >> "$W/$1.txt"
}
export PKERNEL_MATMUL_THREADS=1                 # forward_test: nine kernels share this machine
run plain "$PORT" 3 1 g1,g0 &
run DROP $((PORT + 10)) 1 0 g1 &
run DROP_NC_NO_RESEND $((PORT + 20)) 1 0 g1 &
wait
python3 - "$W" <<'P'
import sys
red = 0
for arm, n1, n0 in (('plain', 3, 1), ('DROP', 1, 0), ('DROP_NC_NO_RESEND', 1, 0)):
    ref, g1, g0 = {}, [], []
    for ln in open('%s/%s.rec' % (sys.argv[1], arm)):
        k = dict(x.split('=', 1) for x in ln.split()[1:])
        ids = [x for x in k['ids'].split(',') if x]
        if ln.startswith('ref'):
            ref[k['p']] = ids
            continue
        good = k['start'] == '1' and ids == ref[k['p']][:len(ids)] and set(k['via'].split(',')) <= {'2', '3', ''}
        (g1 if k['arm'] == 'g1' else g0).append((good, len(ids)))
    if arm == 'DROP_NC_NO_RESEND':              # what did come out must still be right
        ok = len(g1) == n1 and all(g and n < 128 for g, n in g1)
    else:
        ok = len(g1) == n1 and all(g and n == 128 for g, n in g1) and len(g0) == n0 and all(g and 64 <= n < 128 for g, n in g0)
    kinds = min(len(set(v)) for v in ref.values()) if ref else 0
    if kinds < 16:                              # a sequence that repeats soon would hide a wrong state
        ok = False
    red |= not ok
    print('[organ-tiny] %s %s: g1 %s, g0 %s (the same as one node, tokens), >= %d different ids in a reference' %
          (arm, 'PASS' if ok else 'FAIL', g1, g0, kinds))
    if not ok:
        print(open('%s/%s.txt' % (sys.argv[1], arm)).read()[-600:])
print('[organ-tiny] ' + ('RED' if red else 'ALL PASS'))
sys.exit(red)
P
rc=$?
[ "$rc" != 0 ] && [ -n "${OT_LOGDIR:-}" ] && mkdir -p "$OT_LOGDIR" && cp -r "$W"/*.logs "$W"/*.rec "$OT_LOGDIR"/
exit "$rc"
