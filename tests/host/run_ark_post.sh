#!/bin/bash
# tests/host/run_ark_post.sh - K1 of 30-module/research/ark-keys-recovery.md with a liar in the
# fleet (audit-337): the real arch/common/ark_post.c and ark_cust.c on stubs (ark_post_test.c on
# the bench of ark_back_test.c), with ASan and UBSan.
#   plain: "[ark-post-unit] ALL PASS" (exit 0, 5 PASS lines) or RED (1)
#   nc:    each falsifier reddens exactly its check:
#            -DARK_POST_NC_ACK_BARE  "I keep it" believed without a proof         [ack] [took]
#            -DARK_POST_NC_ACK_OLD   the proof does not name the signpost         [ack]
#            -DARK_POST_NC_EAGER     sent again at every look                     [resend]
#            -DARK_POST_NC_CLOCK     the next time to send is believed as it is   [clock]
#            -DARK_POST_NC_ALL_VERS  every version of a device has a row          [devs]
#          "[ark-post-unit] NC RED as expected" (0) or NC FAIL (1). ~10 s.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
MODE="${1:-plain}"
W="$(mktemp -d /tmp/arkpob.XXXXXX)"
trap 'rm -rf "$W"' EXIT
CC="${CC:-gcc}"
C="$ROOT/arch/common"; K="$ROOT/kernel/mtkernel3"
CF="-w -g -O1 -std=gnu11 -no-pie -D_APP_X86_64_ -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ -D_LINUX_X86_64_
 -I$ROOT/arch/linux/x86_64/include -I$ROOT/arch/linux/include -I$C/include/lp64 -I$C/include -I$C -I$ROOT/relay
 -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat -I$K/config"
SRC="$HERE/ark_post_test.c $C/ark_peer.c $C/ark_move.c $C/ark_post.c $C/ark_life.c $C/ark_heir.c $C/ark_depo.c $C/ark_claim.c
 $C/ark_shamir.c $C/ark_reshare.c $C/ark_crypto.c $C/ark_pub.c $C/ed25519.c"

if [ "$MODE" != nc ]; then
    $CC $CF -fsanitize=address,undefined -fno-sanitize-recover=all $SRC -o "$W/plain" \
        || { echo "[ark-post-unit] build FAILED"; exit 1; }
    ASAN_OPTIONS=detect_leaks=0 "$W/plain" | tee "$W/plain.log"
    if grep -q 'SUMMARY: 0 FAIL' "$W/plain.log" && [ "$(grep -c '  PASS  ' "$W/plain.log")" = 5 ]; then
        echo "[ark-post-unit] ALL PASS"; exit 0
    fi
    echo "[ark-post-unit] RED"; exit 1
fi

nc() {  # macro, the FAIL ids expected (sorted, space separated)
    $CC $CF -D"$1" $SRC -o "$W/$1" || { echo "[ark-post-unit] nc build $1 FAILED"; return; }
    "$W/$1" > "$W/$1.log"
    got="$(grep '  FAIL  ' "$W/$1.log" | sed 's/.*FAIL  \(\[[a-z0-9-]*\]\).*/\1/' | sort -u | tr '\n' ' ')"
    if [ "$got" = "$2" ]; then echo "[ark-post-unit] nc $1 red on: $got"; else
        echo "[ark-post-unit] nc $1 WRONG: red on '$got', want '$2'"; fi
}
{   # side by side; the last word is a count of the good ones
    nc ARK_POST_NC_ACK_BARE "[ack] [took] " &
    nc ARK_POST_NC_ACK_OLD "[ack] " &
    nc ARK_POST_NC_EAGER "[resend] " &
    nc ARK_POST_NC_CLOCK "[clock] " &
    nc ARK_POST_NC_ALL_VERS "[devs] " &
    wait
} | tee "$W/nc.log"
if [ "$(grep -c ' red on: ' "$W/nc.log")" = 5 ]; then echo "[ark-post-unit] NC RED as expected"; exit 0; fi
echo "[ark-post-unit] NC FAIL"; exit 1
