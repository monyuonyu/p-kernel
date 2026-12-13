#!/bin/bash
# tests/host/run_ark_reshare.sh - H5 of 30-module/ark-handover.md §5 and the numbers
# of §1/§3 (arch/common/ark_reshare.c on ark_shamir.c and the AEAD of ark_crypto.c),
# built with ASan and UBSan.
#   plain: "[ark-reshare] ALL PASS" (exit 0, 5 PASS lines) or RED (1)
#   nc:    each falsifier reddens exactly its check(s):
#          -DARKR_NC_REUSE_KEY [arkr-h5] [arkr-same], -DARKR_NC_NEED_AT_K [arkr-need],
#          -DARKR_NC_K_HALF [arkr-plan] [arkr-h5] (h5 checks the set's k);
#          "[ark-reshare] NC RED as expected" (0) or NC FAIL (1). ~3 s.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
MODE="${1:-plain}"
W="$(mktemp -d /tmp/arkr.XXXXXX)"
trap 'rm -rf "$W"' EXIT
CC="${CC:-cc}"
CF="-std=c11 -O1 -Wall -Wextra -Werror -D_TK_HOSTED_LIBC_ -I $ROOT/arch/common/include"
SRC="$HERE/ark_reshare_test.c $ROOT/arch/common/ark_reshare.c $ROOT/arch/common/ark_shamir.c $ROOT/arch/common/ark_crypto.c $ROOT/arch/common/ed25519.c"

if [ "$MODE" != nc ]; then
    $CC $CF -fsanitize=address,undefined -fno-sanitize-recover=all $SRC -o "$W/plain" \
        || { echo "[ark-reshare] build FAILED"; exit 1; }
    "$W/plain" | tee "$W/plain.log"
    if grep -q 'SUMMARY: 0 FAIL' "$W/plain.log" && [ "$(grep -c '  PASS  ' "$W/plain.log")" = 5 ]; then
        echo "[ark-reshare] ALL PASS"; exit 0
    fi
    echo "[ark-reshare] RED"; exit 1
fi

bad=0
nc() {  # macro, the FAIL ids expected (sorted, space separated)
    $CC $CF -D"$1" $SRC -o "$W/$1" || { echo "[ark-reshare] nc build $1 FAILED"; bad=1; return; }
    "$W/$1" > "$W/$1.log"
    got="$(grep '  FAIL  ' "$W/$1.log" | sed 's/.*FAIL  \(\[[a-z0-9-]*\]\).*/\1/' | sort -u | tr '\n' ' ')"
    if [ "$got" = "$2" ]; then echo "[ark-reshare] nc $1 red on: $got"; else
        echo "[ark-reshare] nc $1 WRONG: red on '$got', want '$2'"; bad=1; fi
}
nc ARKR_NC_REUSE_KEY "[arkr-h5] [arkr-same] "
nc ARKR_NC_NEED_AT_K "[arkr-need] "
nc ARKR_NC_K_HALF "[arkr-h5] [arkr-plan] "
if [ "$bad" = 0 ]; then echo "[ark-reshare] NC RED as expected"; exit 0; fi
echo "[ark-reshare] NC FAIL"; exit 1
