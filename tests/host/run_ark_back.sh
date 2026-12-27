#!/bin/bash
# tests/host/run_ark_back.sh - K2 of 30-module/research/ark-keys-recovery.md with a liar
# in the fleet and with the power going (audit-334): the real arch/common/ark_cust.c and
# ark_peer.c on stubs (ark_back_test.c), with ASan and UBSan.
#   plain: "[ark-back-unit] ALL PASS" (exit 0, 14 PASS lines) or RED (1)
#   nc:    each falsifier reddens exactly its check(s):
#            -DARK_BACK_NC_BELIEVE    an answer without a proof is final      [bound] [lie]
#            -DARK_BACK_NC_ONE_CH     only the first challenge is answered    [first]
#            -DARK_BACK_NC_NO_TURN    the task asks on while a person waits   [turn]
#            -DARK_CUST_NC_MOVED_ALL  one ark.moved for all, the oldest goes  [pushout]
#            -DARK_CUST_NC_PIN_FIRST  the old key written after the new pin   [cut]
#            -DARKL_NC_OLD_HEIRS      the old number keeps its heirs          [heirs]
#            -DARK_CUST_NC_NOTE_ALIVE any note under the new number counts    [heirs]
#            -DARKL_NC_OLD_WAIT       the old number keeps its shorter wait   [wait]
#            -DARK_CUST_NC_MAC_ST     what is answered is not in the proof    [mac]
#            -DARK_CUST_NC_WAS_ANY    an old key counts for whoever has the number [was]
#            -DARK_CUST_NC_TOK_ANY    a token whose signature is not looked at [token]
#          "[ark-back-unit] NC RED as expected" (0) or NC FAIL (1). ~10 s.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
MODE="${1:-plain}"
W="$(mktemp -d /tmp/arkbkb.XXXXXX)"
trap 'rm -rf "$W"' EXIT
CC="${CC:-gcc}"
C="$ROOT/arch/common"; K="$ROOT/kernel/mtkernel3"
CF="-w -g -O1 -std=gnu11 -no-pie -D_APP_X86_64_ -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ -D_LINUX_X86_64_
 -I$ROOT/arch/linux/x86_64/include -I$ROOT/arch/linux/include -I$C/include/lp64 -I$C/include -I$C -I$ROOT/relay
 -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat -I$K/config"
SRC="$HERE/ark_back_test.c $C/ark_peer.c $C/ark_move.c $C/ark_post.c $C/ark_life.c $C/ark_heir.c $C/ark_depo.c $C/ark_claim.c
 $C/ark_shamir.c $C/ark_reshare.c $C/ark_crypto.c $C/ark_pub.c $C/ed25519.c"

if [ "$MODE" != nc ]; then
    $CC $CF -fsanitize=address,undefined -fno-sanitize-recover=all $SRC -o "$W/plain" \
        || { echo "[ark-back-unit] build FAILED"; exit 1; }
    ASAN_OPTIONS=detect_leaks=0 "$W/plain" | tee "$W/plain.log"
    if grep -q 'SUMMARY: 0 FAIL' "$W/plain.log" && [ "$(grep -c '  PASS  ' "$W/plain.log")" = 14 ]; then
        echo "[ark-back-unit] ALL PASS"; exit 0
    fi
    echo "[ark-back-unit] RED"; exit 1
fi

nc() {  # macro, the FAIL ids expected (sorted, space separated)
    $CC $CF -D"$1" $SRC -o "$W/$1" || { echo "[ark-back-unit] nc build $1 FAILED"; return; }
    "$W/$1" > "$W/$1.log"
    got="$(grep '  FAIL  ' "$W/$1.log" | sed 's/.*FAIL  \(\[[a-z0-9-]*\]\).*/\1/' | sort -u | tr '\n' ' ')"
    if [ "$got" = "$2" ]; then echo "[ark-back-unit] nc $1 red on: $got"; else
        echo "[ark-back-unit] nc $1 WRONG: red on '$got', want '$2'"; fi
}
{   # side by side; the last word is a count of the good ones
    nc ARK_BACK_NC_BELIEVE "[bound] [lie] " &
    nc ARK_BACK_NC_ONE_CH "[first] " &
    nc ARK_CUST_NC_MOVED_ALL "[pushout] " &
    nc ARK_CUST_NC_PIN_FIRST "[cut] " &
    wait
    nc ARKL_NC_OLD_HEIRS "[heirs] " &
    nc ARK_CUST_NC_NOTE_ALIVE "[heirs] " &
    nc ARK_CUST_NC_TOK_ANY "[token] " &
    nc ARK_BACK_NC_NO_TURN "[turn] " &
    wait
    nc ARKL_NC_OLD_WAIT "[wait] " &
    nc ARK_CUST_NC_MAC_ST "[mac] " &
    nc ARK_CUST_NC_WAS_ANY "[was] " &
    wait
} | tee "$W/nc.log"
if [ "$(grep -c ' red on: ' "$W/nc.log")" = 11 ]; then echo "[ark-back-unit] NC RED as expected"; exit 0; fi
echo "[ark-back-unit] NC FAIL"; exit 1
