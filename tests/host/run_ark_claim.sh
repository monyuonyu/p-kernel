#!/bin/bash
# tests/host/run_ark_claim.sh - 4c first slice of 30-module/ark-handover.md §8:
# arch/common/ark_claim.c (the custodian's share given to the heir, and the
# heir's recover that compares the combined key with the claimed heir public
# key), built with ASan and UBSan.
#   plain: "[ark-claim] ALL PASS" (exit 0, 8 PASS lines) or RED (1)
#   nc:    each falsifier reddens exactly its check(s):
#          -DARKC_NC_NOCHECK [arkc-bad] [arkc-forged] [arkc-mix],
#          -DARKC_NC_FIRSTK [arkc-bad] [arkc-mix],
#          -DARKC_NC_ANY_PUB [arkc-epoch];
#          "[ark-claim] NC RED as expected" (0) or NC FAIL (1). ~5 s.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
MODE="${1:-plain}"
W="$(mktemp -d /tmp/arkc.XXXXXX)"
trap 'rm -rf "$W"' EXIT
CC="${CC:-cc}"
CF="-std=c11 -O1 -Wall -Wextra -Werror -D_TK_HOSTED_LIBC_ -I $ROOT/arch/common/include"
SRC="$HERE/ark_claim_test.c $ROOT/arch/common/ark_claim.c $ROOT/arch/common/ark_depo.c $ROOT/arch/common/ark_reshare.c $ROOT/arch/common/ark_shamir.c $ROOT/arch/common/ark_crypto.c $ROOT/arch/common/ed25519.c"

if [ "$MODE" != nc ]; then
    $CC $CF -fsanitize=address,undefined -fno-sanitize-recover=all $SRC -o "$W/plain" \
        || { echo "[ark-claim] build FAILED"; exit 1; }
    "$W/plain" | tee "$W/plain.log"
    if grep -q 'SUMMARY: 0 FAIL' "$W/plain.log" && [ "$(grep -c '  PASS  ' "$W/plain.log")" = 8 ]; then
        echo "[ark-claim] ALL PASS"; exit 0
    fi
    echo "[ark-claim] RED"; exit 1
fi

bad=0
nc() {  # macro, the FAIL ids expected (sorted, space separated)
    $CC $CF -D"$1" $SRC -o "$W/$1" || { echo "[ark-claim] nc build $1 FAILED"; bad=1; return; }
    "$W/$1" > "$W/$1.log"
    got="$(grep '  FAIL  ' "$W/$1.log" | sed 's/.*FAIL  \(\[[a-z0-9-]*\]\).*/\1/' | sort -u | tr '\n' ' ')"
    if [ "$got" = "$2" ]; then echo "[ark-claim] nc $1 red on: $got"; else
        echo "[ark-claim] nc $1 WRONG: red on '$got', want '$2'"; bad=1; fi
}
nc ARKC_NC_NOCHECK "[arkc-bad] [arkc-forged] [arkc-mix] "
nc ARKC_NC_FIRSTK "[arkc-bad] [arkc-mix] "
nc ARKC_NC_ANY_PUB "[arkc-epoch] "
if [ "$bad" = 0 ]; then echo "[ark-claim] NC RED as expected"; exit 0; fi
echo "[ark-claim] NC FAIL"; exit 1
