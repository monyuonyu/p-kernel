#!/bin/bash
# tests/host/run_ark_shamir.sh - H1 of 30-module/ark-handover.md §5 (Shamir over
# GF(2^8), arch/common/ark_shamir.c), built with ASan and UBSan.
#   plain: "[ark-shamir] ALL PASS" (exit 0, 5 PASS lines) or RED (1)
#   nc:    each falsifier reddens exactly its check(s):
#          -DARKS_NC_LOW_DEGREE [arks-h1-km1], -DARKS_NC_X_BY_INDEX [arks-h1-k] [arks-len1],
#          -DARKS_NC_GF_NO_REDUCE [arks-gf] (and the rest it breaks, listed below);
#          "[ark-shamir] NC RED as expected" (0) or NC FAIL (1). ~2 s.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
MODE="${1:-plain}"
W="$(mktemp -d /tmp/arks.XXXXXX)"
trap 'rm -rf "$W"' EXIT
CC="${CC:-cc}"
CF="-std=c11 -O1 -Wall -Wextra -Werror -I $ROOT/arch/common/include"
SRC="$HERE/ark_shamir_test.c $ROOT/arch/common/ark_shamir.c"

if [ "$MODE" != nc ]; then
    $CC $CF -fsanitize=address,undefined -fno-sanitize-recover=all $SRC -o "$W/plain" \
        || { echo "[ark-shamir] build FAILED"; exit 1; }
    "$W/plain" | tee "$W/plain.log"
    if grep -q 'SUMMARY: 0 FAIL' "$W/plain.log" && [ "$(grep -c '  PASS  ' "$W/plain.log")" = 5 ]; then
        echo "[ark-shamir] ALL PASS"; exit 0
    fi
    echo "[ark-shamir] RED"; exit 1
fi

bad=0
nc() {  # macro, the FAIL ids expected (sorted, space separated)
    $CC $CF -D"$1" $SRC -o "$W/$1" || { echo "[ark-shamir] nc build $1 FAILED"; bad=1; return; }
    "$W/$1" > "$W/$1.log"
    got="$(grep '  FAIL  ' "$W/$1.log" | sed 's/.*FAIL  \(\[[a-z0-9-]*\]\).*/\1/' | sort -u | tr '\n' ' ')"
    if [ "$got" = "$2" ]; then echo "[ark-shamir] nc $1 red on: $got"; else
        echo "[ark-shamir] nc $1 WRONG: red on '$got', want '$2'"; bad=1; fi
}
nc ARKS_NC_LOW_DEGREE "[arks-h1-km1] "
nc ARKS_NC_X_BY_INDEX "[arks-h1-k] [arks-len1] "
nc ARKS_NC_GF_NO_REDUCE "[arks-gf] [arks-h1-k] [arks-len1] "
if [ "$bad" = 0 ]; then echo "[ark-shamir] NC RED as expected"; exit 0; fi
echo "[ark-shamir] NC FAIL"; exit 1
