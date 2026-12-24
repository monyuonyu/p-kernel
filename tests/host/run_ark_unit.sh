#!/bin/bash
# [ark-fault], [cradle-unit], [law-unit]: arkfs.c on a RAM disk that fails,
# the lesson bridge cradle_net.c and the floor's verifier conscience.c, each
# built into a small host test (arkfs_fault_test.c, cradle_net_test.c,
# law_floor_test.c). exit 0 = all PASS.
set -u
export UBSAN_OPTIONS=halt_on_error=1      # else a report leaves the exit status 0
H="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
R="$(cd "$H/../.." && pwd)"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
K="$R/kernel/mtkernel3"
case "$(uname -m)" in aarch64|arm64) A=aarch64; D="-D_APP_AARCH64_ -D_LINUX_AARCH64_";;
                      *) A=x86_64; D="-D_APP_X86_64_ -D_LINUX_X86_64_";; esac
INC="-I$R/arch/linux/$A/include -I$R/arch/linux/include -I$R/arch/common/include/lp64 -I$R/arch/common/include
     -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat -I$K/config -I$R/include -I$R/include/lib"
SAN="-fsanitize=address,undefined -fno-sanitize=alignment"
rc=0
run() {  # <name> <compiler arguments>
    local t=$1; shift
    if gcc -std=gnu11 -g -O1 -o "$W/$t" "$@"; then timeout 60 "$W/$t" || rc=1
    else echo "$t: build FAIL"; rc=1; fi
}
# shellcheck disable=SC2086
{
run arkfs_fault -Wall -Wextra $SAN -DARK_HOST_TEST -I"$R/arch/common/include" -I"$R/relay" \
    "$H/arkfs_fault_test.c" "$R/arch/common/arkfs.c" "$R/relay/sha256.c"
run cradle_net  -w $SAN -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D $INC "$H/cradle_net_test.c"
# no sanitizer: it would grow the stack frames the test measures
run law_floor   -w -D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D $INC "$H/law_floor_test.c"
}
exit $rc
