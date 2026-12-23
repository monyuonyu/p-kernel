#!/bin/bash
# tests/host/run_ark_pub.sh - 4a of 30-module/ark-handover.md §8 (arch/common/ark_pub.c
# on ed25519.c), built with ASan and UBSan.
#   plain: "[ark-pub] ALL PASS" (exit 0, 9 PASS lines) or RED (1)
#   nc:    each falsifier reddens exactly its check(s):
#          -DARKP_NC_NOSIG [arkp-sig], -DARKP_NC_NOPIN [arkp-tofu],
#          -DARKP_NC_NONODE [arkp-node], -DARKP_NC_NAME_RAW [arkp-name];
#          "[ark-pub] NC RED as expected" (0) or NC FAIL (1). ~5 s.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
MODE="${1:-plain}"
W="$(mktemp -d /tmp/arkp.XXXXXX)"
trap 'rm -rf "$W"' EXIT
CC="${CC:-cc}"
CF="-std=c11 -O1 -Wall -Wextra -Werror -D_TK_HOSTED_LIBC_ -I $ROOT/arch/common/include"
SRC="$HERE/ark_pub_test.c $ROOT/arch/common/ark_pub.c $ROOT/arch/common/ed25519.c"

if [ "$MODE" != nc ]; then
    $CC $CF -fsanitize=address,undefined -fno-sanitize-recover=all $SRC -o "$W/plain" \
        || { echo "[ark-pub] build FAILED"; exit 1; }
    "$W/plain" | tee "$W/plain.log"
    if grep -q 'SUMMARY: 0 FAIL' "$W/plain.log" && [ "$(grep -c '  PASS  ' "$W/plain.log")" = 9 ]; then
        echo "[ark-pub] ALL PASS"; exit 0
    fi
    echo "[ark-pub] RED"; exit 1
fi

bad=0
nc() {  # macro, the FAIL ids expected (sorted, space separated)
    $CC $CF -D"$1" $SRC -o "$W/$1" || { echo "[ark-pub] nc build $1 FAILED"; bad=1; return; }
    "$W/$1" > "$W/$1.log"
    got="$(grep '  FAIL  ' "$W/$1.log" | sed 's/.*FAIL  \(\[[a-z0-9-]*\]\).*/\1/' | sort -u | tr '\n' ' ')"
    if [ "$got" = "$2" ]; then echo "[ark-pub] nc $1 red on: $got"; else
        echo "[ark-pub] nc $1 WRONG: red on '$got', want '$2'"; bad=1; fi
}
nc ARKP_NC_NOSIG "[arkp-sig] "
nc ARKP_NC_NOPIN "[arkp-tofu] "
nc ARKP_NC_NONODE "[arkp-node] "
nc ARKP_NC_NAME_RAW "[arkp-name] "
if [ "$bad" = 0 ]; then echo "[ark-pub] NC RED as expected"; exit 0; fi
echo "[ark-pub] NC FAIL"; exit 1
