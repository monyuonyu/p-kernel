#!/bin/bash
# tests/host/run_ark_move.sh - K2 of 30-module/research/ark-keys-recovery.md:
# arch/common/ark_move.c (the owner back on another device proves it holds ark.key)
# and arkl_move / arkl_alive (what the custodian does then), with ASan and UBSan.
#   plain: "[ark-move] ALL PASS" (exit 0, 10 PASS lines) or RED (1)
#   nc:    each falsifier reddens exactly its check(s), listed in ark_move_test.c;
#          "[ark-move] NC RED as expected" (0) or NC FAIL (1). ~8 s.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
MODE="${1:-plain}"
W="$(mktemp -d /tmp/arkm.XXXXXX)"
trap 'rm -rf "$W"' EXIT
CC="${CC:-cc}"
CF="-std=c11 -O1 -Wall -Wextra -Werror -D_TK_HOSTED_LIBC_ -I $ROOT/arch/common/include"
S="$ROOT/arch/common"
SRC="$HERE/ark_move_test.c $S/ark_move.c $S/ark_life.c $S/ark_heir.c $S/ark_depo.c $S/ark_reshare.c $S/ark_shamir.c $S/ark_crypto.c $S/ed25519.c"

if [ "$MODE" != nc ]; then
    $CC $CF -fsanitize=address,undefined -fno-sanitize-recover=all $SRC -o "$W/plain" \
        || { echo "[ark-move] build FAILED"; exit 1; }
    "$W/plain" | tee "$W/plain.log"
    if grep -q 'SUMMARY: 0 FAIL' "$W/plain.log" && [ "$(grep -c '  PASS  ' "$W/plain.log")" = 10 ]; then
        echo "[ark-move] ALL PASS"; exit 0
    fi
    echo "[ark-move] RED"; exit 1
fi

bad=0
nc() {  # macro, the FAIL ids expected (sorted, space separated)
    $CC $CF -D"$1" $SRC -o "$W/$1" || { echo "[ark-move] nc build $1 FAILED"; bad=1; return; }
    "$W/$1" > "$W/$1.log"
    got="$(grep '  FAIL  ' "$W/$1.log" | sed 's/.*FAIL  \(\[[a-z0-9-]*\]\).*/\1/' | sort -u | tr '\n' ' ')"
    if [ "$got" = "$2" ]; then echo "[ark-move] nc $1 red on: $got"; else
        echo "[ark-move] nc $1 WRONG: red on '$got', want '$2'"; bad=1; fi
}
nc ARKM_NC_NOMAC "[arkm-bind] [arkm-other] "
nc ARKM_NC_REUSE "[arkm-replay] "
nc ARKM_NC_NOCTX "[arkm-bind] "
nc ARKL_NC_MOVE_NUMS "[arkm-back] [arkm-oldnote] "
nc ARKH_NC_ALIVE_KEEPS "[arkm-back] [arkm-late] "
if [ "$bad" = 0 ]; then echo "[ark-move] NC RED as expected"; exit 0; fi
echo "[ark-move] NC FAIL"; exit 1
