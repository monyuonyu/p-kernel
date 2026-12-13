#!/bin/bash
# tests/host/run_ark_depo.sh - 4b-2 first slice of 30-module/ark-handover.md §8:
# arch/common/ark_depo.c (the heir key split with ark_shamir and each share
# wrapped to a pinned peer's ark key), built with ASan and UBSan.
#   plain: "[ark-depo] ALL PASS" (exit 0, 8 PASS lines) or RED (1)
#   nc:    each falsifier reddens exactly its check(s):
#          -DARKD_NC_TWO [arkd-few] [arkd-args] (args: coef_len 0 for two peers), -DARKD_NC_CLEAR [arkd-own] [arkd-plain],
#          -DARKD_NC_ONECOEF [arkd-coef], -DARKD_NC_STALE_NEVER [arkd-stale];
#          "[ark-depo] NC RED as expected" (0) or NC FAIL (1). ~5 s.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
MODE="${1:-plain}"
W="$(mktemp -d /tmp/arkd.XXXXXX)"
trap 'rm -rf "$W"' EXIT
CC="${CC:-cc}"
CF="-std=c11 -O1 -Wall -Wextra -Werror -D_TK_HOSTED_LIBC_ -I $ROOT/arch/common/include"
SRC="$HERE/ark_depo_test.c $ROOT/arch/common/ark_depo.c $ROOT/arch/common/ark_reshare.c $ROOT/arch/common/ark_shamir.c $ROOT/arch/common/ark_crypto.c $ROOT/arch/common/ed25519.c"

if [ "$MODE" != nc ]; then
    $CC $CF -fsanitize=address,undefined -fno-sanitize-recover=all $SRC -o "$W/plain" \
        || { echo "[ark-depo] build FAILED"; exit 1; }
    "$W/plain" | tee "$W/plain.log"
    if grep -q 'SUMMARY: 0 FAIL' "$W/plain.log" && [ "$(grep -c '  PASS  ' "$W/plain.log")" = 8 ]; then
        echo "[ark-depo] ALL PASS"; exit 0
    fi
    echo "[ark-depo] RED"; exit 1
fi

bad=0
nc() {  # macro, the FAIL ids expected (sorted, space separated)
    $CC $CF -D"$1" $SRC -o "$W/$1" || { echo "[ark-depo] nc build $1 FAILED"; bad=1; return; }
    "$W/$1" > "$W/$1.log"
    got="$(grep '  FAIL  ' "$W/$1.log" | sed 's/.*FAIL  \(\[[a-z0-9-]*\]\).*/\1/' | sort -u | tr '\n' ' ')"
    if [ "$got" = "$2" ]; then echo "[ark-depo] nc $1 red on: $got"; else
        echo "[ark-depo] nc $1 WRONG: red on '$got', want '$2'"; bad=1; fi
}
nc ARKD_NC_TWO "[arkd-args] [arkd-few] "
nc ARKD_NC_CLEAR "[arkd-own] [arkd-plain] "
nc ARKD_NC_ONECOEF "[arkd-coef] "
nc ARKD_NC_STALE_NEVER "[arkd-stale] "
if [ "$bad" = 0 ]; then echo "[ark-depo] NC RED as expected"; exit 0; fi
echo "[ark-depo] NC FAIL"; exit 1
