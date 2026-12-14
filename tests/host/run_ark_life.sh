#!/bin/bash
# tests/host/run_ark_life.sh - 4c-2 of 30-module/ark-handover.md §8:
# arch/common/ark_life.c (the owner's signed sign of life "AKSL" to its
# custodians: checked under the pinned key, newer seq only, fed to ark_heir,
# an AKSS held only if it names the signed heir key), built with ASan and UBSan.
#   plain: "[ark-life] ALL PASS" (exit 0, 7 PASS lines) or RED (1)
#   nc:    each falsifier reddens exactly its check(s):
#          -DARKL_NC_NOSIG [arkl-forger] [arkl-sig], -DARKL_NC_NOSEQ [arkl-replay],
#          -DARKL_NC_HOLD_ANY [arkl-hold];
#          "[ark-life] NC RED as expected" (0) or NC FAIL (1). ~5 s.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
MODE="${1:-plain}"
W="$(mktemp -d /tmp/arkl.XXXXXX)"
trap 'rm -rf "$W"' EXIT
CC="${CC:-cc}"
CF="-std=c11 -O1 -Wall -Wextra -Werror -D_TK_HOSTED_LIBC_ -I $ROOT/arch/common/include"
SRC="$HERE/ark_life_test.c $ROOT/arch/common/ark_life.c $ROOT/arch/common/ark_heir.c $ROOT/arch/common/ark_depo.c $ROOT/arch/common/ark_reshare.c $ROOT/arch/common/ark_shamir.c $ROOT/arch/common/ark_crypto.c $ROOT/arch/common/ed25519.c"

if [ "$MODE" != nc ]; then
    $CC $CF -fsanitize=address,undefined -fno-sanitize-recover=all $SRC -o "$W/plain" \
        || { echo "[ark-life] build FAILED"; exit 1; }
    "$W/plain" | tee "$W/plain.log"
    if grep -q 'SUMMARY: 0 FAIL' "$W/plain.log" && [ "$(grep -c '  PASS  ' "$W/plain.log")" = 8 ]; then
        echo "[ark-life] ALL PASS"; exit 0
    fi
    echo "[ark-life] RED"; exit 1
fi

bad=0
nc() {  # macro, the FAIL ids expected (sorted, space separated)
    $CC $CF -D"$1" $SRC -o "$W/$1" || { echo "[ark-life] nc build $1 FAILED"; bad=1; return; }
    "$W/$1" > "$W/$1.log"
    got="$(grep '  FAIL  ' "$W/$1.log" | sed 's/.*FAIL  \(\[[a-z0-9-]*\]\).*/\1/' | sort -u | tr '\n' ' ')"
    if [ "$got" = "$2" ]; then echo "[ark-life] nc $1 red on: $got"; else
        echo "[ark-life] nc $1 WRONG: red on '$got', want '$2'"; bad=1; fi
}
nc ARKL_NC_NOSIG "[arkl-forger] [arkl-sig] "
nc ARKL_NC_NOSEQ "[arkl-replay] "
nc ARKL_NC_HOLD_ANY "[arkl-hold] "
if [ "$bad" = 0 ]; then echo "[ark-life] NC RED as expected"; exit 0; fi
echo "[ark-life] NC FAIL"; exit 1
