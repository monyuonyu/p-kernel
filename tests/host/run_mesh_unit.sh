#!/bin/bash
# [mesh-unit]: routing, membership, replication and small mesh services of
# arch/common, each .c built into a host test (mesh_unit_test.c) with ASan and
# UBSan. exit 0 = all PASS.
set -u
export UBSAN_OPTIONS=halt_on_error=1      # else a report leaves the exit status 0
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
K="$R/kernel/mtkernel3"
case "$(uname -m)" in aarch64|arm64) A=aarch64; D="-D_APP_AARCH64_ -D_LINUX_AARCH64_";;
                      *) A=x86_64; D="-D_APP_X86_64_ -D_LINUX_X86_64_";; esac
INC="-I$R/arch/linux/$A/include -I$R/arch/linux/include -I$R/arch/common/include/lp64 -I$R/arch/common/include
     -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat -I$K/config -I$R/include -I$R/include/lib"
rc=0
unit() {        # section, flags
    local t="$1"; shift
    # what a section does not call stays unresolved (the .c files link to much of the kernel)
    # shellcheck disable=SC2086
    if gcc -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment -no-pie \
           -Wl,--unresolved-symbols=ignore-all -D_APP_LINUX_ -DPK_NOSW_OFF $D "-DT_$t" "$@" $INC \
           -o "$W/$t" "$R/tests/host/mesh_unit_test.c"; then
        timeout 30 "$W/$t" || { echo "[mesh-unit] $t: RED"; rc=1; }
    else echo "[mesh-unit] $t: build FAIL"; rc=1; fi
}
# the bare form of a file is the one without _TK_HOSTED_LIBC_
unit PMESH; unit WORLD -D_TK_HOSTED_LIBC_; unit REPLICA; unit SUPERNODE -D_TK_HOSTED_LIBC_
unit REFLEX; unit RAFT; unit SWIM
unit SWIMGQ -D_TK_HOSTED_LIBC_
[ $rc = 0 ] && echo "[mesh-unit] ALL PASS"
exit $rc
