#!/bin/bash
# tests/host/run_dns_e1.sh — DNS-E1: the teeth of the DMN breath's detection
# (st_cache_epoch / st_breathe_gen, 30-module/dmn-netstall.md). Builds
# tests/host/dns_e1_test.c with student.c (-DPK_NOSW_HOSTED, the test stands
# in for preempt.c and intrudes at a chosen breath) under ASan and runs the
# cases: clean, fwd-epoch, fwd-gen, bwd-epoch, bwd-gen, adam-clean, adam-epoch,
# adam-gen.
#   ./run_dns_e1.sh        "[dns-e1] ALL PASS" (exit 0) or RED (1)
#   ./run_dns_e1.sh nc     the same with -DDNS_NC_NO_DETECT (the breath does not
#                          look): the epoch cases must die with heap-use-after-free,
#                          the gen cases must FAIL, clean and adam-clean must PASS.
#                          "[dns-e1] NC RED as expected" (exit 0) or NC FAIL (1)
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
CC="${CC:-cc}"
MODE="${1:-plain}"
W="$(mktemp -d /tmp/dnse1.XXXXXX)"
trap 'rm -rf "$W"' EXIT
NC=""
[ "$MODE" = nc ] && NC="-DDNS_NC_NO_DETECT"
# shellcheck disable=SC2086
if ! $CC -std=c11 -O1 -g -Wall -Wextra -ffp-contract=off -fsanitize=address -fno-omit-frame-pointer \
        -DPK_NOSW_HOSTED $NC -I"$ROOT/arch/common/llm" \
        "$HERE/dns_e1_test.c" "$ROOT/arch/common/llm/student.c" -lm -o "$W/t" > "$W/build.log" 2>&1; then
    cat "$W/build.log"; echo "[dns-e1] RED (build)"; exit 1
fi
red=0
for c in clean fwd-epoch fwd-gen bwd-epoch bwd-gen adam-clean adam-epoch adam-gen; do
    ASAN_OPTIONS=detect_leaks=0 "$W/t" "$c" > "$W/$c.txt" 2>&1
    rc=$?
    grep -a '^\[dns-e1\]' "$W/$c.txt"
    uaf=0; grep -q 'heap-use-after-free' "$W/$c.txt" && uaf=1
    pass=0; grep -q "^\[dns-e1\] PASS $c\$" "$W/$c.txt" && pass=1
    if [ "$MODE" = nc ]; then
        case "$c" in
            clean|adam-clean|adam-epoch) want="pass" ;;
            fwd-epoch|bwd-epoch) want="uaf" ;;
            *) want="fail" ;;
        esac
        got="fail"; [ "$pass" = 1 ] && [ "$rc" = 0 ] && got="pass"; [ "$uaf" = 1 ] && got="uaf"
        echo "[dns-e1] nc $c: rc $rc, $got (want $want)"
        [ "$got" = "$want" ] || red=1
    else
        echo "[dns-e1] $c: rc $rc, asan-uaf $uaf"
        { [ "$rc" = 0 ] && [ "$pass" = 1 ] && [ "$uaf" = 0 ]; } || red=1
    fi
done
if [ "$MODE" = nc ]; then
    if [ "$red" = 0 ]; then echo "[dns-e1] NC RED as expected"; exit 0; fi
    echo "[dns-e1] NC FAIL"; exit 1
fi
if [ "$red" = 0 ]; then echo "[dns-e1] ALL PASS"; exit 0; fi
echo "[dns-e1] RED"; exit 1
