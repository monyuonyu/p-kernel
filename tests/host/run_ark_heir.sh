#!/bin/bash
# tests/host/run_ark_heir.sh - H2, H3, H4 of 30-module/ark-handover.md §5 for one
# custodian (arch/common/ark_heir.c), built with ASan and UBSan.
#   plain: "[ark-heir] ALL PASS" (exit 0, 11 PASS lines) or RED (1)
#   nc:    §5's six builds and two for the re-offer, each red on its checks only;
#          "[ark-heir] NC RED as expected" (0) or NC FAIL (1). ~3 s.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
MODE="${1:-plain}"
W="$(mktemp -d /tmp/arkh.XXXXXX)"
trap 'rm -rf "$W"' EXIT
CC="${CC:-cc}"
CF="-std=c11 -O1 -Wall -Wextra -Werror -I $ROOT/arch/common/include"
SRC="$HERE/ark_heir_test.c $ROOT/arch/common/ark_heir.c"

if [ "$MODE" != nc ]; then
    $CC $CF -fsanitize=address,undefined -fno-sanitize-recover=all $SRC -o "$W/plain" \
        || { echo "[ark-heir] build FAILED"; exit 1; }
    "$W/plain" | tee "$W/plain.log"
    if grep -q 'SUMMARY: 0 FAIL' "$W/plain.log" && [ "$(grep -c '  PASS  ' "$W/plain.log")" = 11 ]; then
        echo "[ark-heir] ALL PASS"; exit 0
    fi
    echo "[ark-heir] RED"; exit 1
fi

bad=0
nc() {  # macro, the FAIL ids expected (sorted, space separated)
    $CC $CF -D"$1" $SRC -o "$W/$1" || { echo "[ark-heir] nc build $1 FAILED"; bad=1; return; }
    "$W/$1" > "$W/$1.log"
    got="$(grep '  FAIL  ' "$W/$1.log" | sed 's/.*FAIL  \(\[[a-z0-9-]*\]\).*/\1/' | sort -u | tr '\n' ' ')"
    if [ "$got" = "$2" ]; then echo "[ark-heir] nc $1 red on: $got"; else
        echo "[ark-heir] nc $1 WRONG: red on '$got', want '$2'"; bad=1; fi
}
nc ARKH_NC_NO_WAIT "[arkh-h2] [arkh-h3-reoffer] "
nc ARKH_NC_NO_NEWER "[arkh-h3-heir] [arkh-h3-rec] [arkh-h3-reoffer] [arkh-h4-none] [arkh-h4-removed] "
nc ARKH_NC_NO_KEY "[arkh-h4-key] [arkh-h4-none] "
nc ARKH_NC_BY_TIME "[arkh-h3-resend] "
nc ARKH_NC_OFFER_VER "[arkh-h4-key] [arkh-h4-none] "
nc ARKH_NC_HEIR_NOT_NEWER "[arkh-h3-heir] [arkh-h4-none] [arkh-h4-removed] "
nc ARKH_NC_REOFFER_LOCK "[arkh-h3-reoffer] "
nc ARKH_NC_RESEND_RESETS "[arkh-h3-reoffer] "
if [ "$bad" = 0 ]; then echo "[ark-heir] NC RED as expected"; exit 0; fi
echo "[ark-heir] NC FAIL"; exit 1
