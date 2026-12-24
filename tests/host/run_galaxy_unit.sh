#!/bin/bash
# [ai-job], [gx-unit] and [ark-unit]: ai_job.c, galaxy.c and ark_rec.c built into small
# host tests with ASan and UBSan (*_unit_test.c). exit 0 = all PASS.
set -u
export UBSAN_OPTIONS=halt_on_error=1      # else a report leaves the exit status 0
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
K="$R/kernel/mtkernel3"; C="$R/arch/common"
case "$(uname -m)" in aarch64|arm64) A=aarch64; D="-D_APP_AARCH64_ -D_LINUX_AARCH64_";;
                      *) A=x86_64; D="-D_APP_X86_64_ -D_LINUX_X86_64_";; esac
echo 'static const unsigned char galaxy_page[] = {0}; static const unsigned galaxy_page_len = 0;' > "$W/galaxy_page.h"
INC="-I$W -I$R/arch/linux/$A/include -I$R/arch/linux/include -I$C/include/lp64 -I$C/include
     -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat -I$K/config -I$R/include -I$R/include/lib"
rc=0
unit() {  # <test> <more sources and flags>...
    local t=$1; shift
    # shellcheck disable=SC2086
    if gcc -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment \
           -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D $INC -o "$W/$t" "$R/tests/host/$t.c" "$@"; then
        ASAN_OPTIONS=detect_leaks=0 timeout 60 "$W/$t" || rc=1
    else echo "$t: build FAIL"; rc=1; fi
}
unit ai_job_unit_test
unit galaxy_unit_test "$C/tool_pick.c" -no-pie -Wl,--unresolved-symbols=ignore-all
for f in ark_crypto ed25519 ark_depo ark_reshare ark_shamir; do      # apart: their headers are the host's
    gcc -std=gnu11 -g -O1 -w -no-pie -D_TK_HOSTED_LIBC_ -I"$C/include" -c -o "$W/$f.o" "$C/$f.c" || rc=1
done
unit ark_rec_unit_test -no-pie -Wl,--unresolved-symbols=ignore-all "$W"/*.o
exit $rc
