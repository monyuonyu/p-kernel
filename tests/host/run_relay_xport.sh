#!/bin/bash
# run_relay_xport.sh — [relay-xport]: the relay-UDP / relay-TCP pair behind
# net_dispatch.c against an in-process relay with a wrapped clock
# (relay_xport_test.c); [lan-mesh]: arch/linux/*/net_lan.c (test_net_lan.c);
# [sio]: the hosted console on a slow terminal (sio_test.c). Each from
# arch/linux/x86_64 and arch/linux/aarch64 (plain C, runs on either host).
# Seconds; no kernel, no relay process.   exit 0 = all PASS
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
CC=${CC:-gcc}
CF="-std=gnu11 -O1 -g -Wall -Wno-unused-result -Wno-comment -I$ROOT/arch/common/include -I$ROOT/relay"
WR="-Wl,--wrap=clock_gettime,--wrap=time,--wrap=nanosleep"
rc=0
run() {  # <name> <command...>
    local n="$1"; shift
    timeout 60 "$@" 2>"$OUT/err" || { tail -5 "$OUT/err"; echo "[relay-xport] RED ($n)"; rc=1; }
}
for a in x86_64 aarch64; do
    echo "== arch/linux/$a"
    d="$ROOT/arch/linux/$a"
    # shellcheck disable=SC2086
    if "$CC" $CF "$HERE/relay_xport_test.c" "$d/net_dispatch.c" "$d/net_relay.c" "$d/net_relay_tcp.c" \
           "$ROOT/relay/sha256.c" $WR -lpthread -o "$OUT/xport" &&
       "$CC" $CF -I"$d" "$ROOT/arch/linux/x86_64/test_net_lan.c" "$ROOT/relay/sha256.c" -o "$OUT/lan" &&
       "$CC" $CF -DSIO_C="\"$d/sio.c\"" "$HERE/sio_test.c" -lutil -o "$OUT/sio"; then
        run "xport $a" "$OUT/xport"
        run "lan $a" "$OUT/lan"
        run "sio $a" "$OUT/sio"
    else
        echo "[relay-xport] FAIL build ($a)"; rc=1
    fi
done
[ "$rc" = 0 ] && echo "[relay-xport] CERT ALL PASS (2 arch copies)"
exit "$rc"
