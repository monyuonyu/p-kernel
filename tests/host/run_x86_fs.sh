#!/bin/bash
# [x86-fs]: the bare x86 file system (fat32, vfs, fs_ssy, persist), the IDE
# driver and the stack use of sfs.c, built into host tests with ASan and UBSan
# (x86_fs_test.c, x86_ide_test.c). exit 0 = all PASS.
set -u
R="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
W="$(mktemp -d)"; trap 'rm -rf "$W"' EXIT
K="$R/kernel/mtkernel3"
case "$(uname -m)" in aarch64|arm64) A=aarch64; D="-D_APP_AARCH64_ -D_LINUX_AARCH64_";;
                      *) A=x86_64; D="-D_APP_X86_64_ -D_LINUX_X86_64_";; esac
INC="-I$R/arch/linux/$A/include -I$R/arch/linux/include -I$R/arch/common/include/lp64 -I$R/arch/common/include
     -I$K/kernel/knlinc -I$K/kernel/tkernel -I$K/include -I$K/include/tm -I$K/include/compat -I$K/config
     -I$R/arch/x86/include -idirafter $R/include"
DEF="-D_APP_LINUX_ -D_TK_HOSTED_LIBC_ $D"
rc=0
# ide.c without its four port access functions: the test has its own
sed -E '/^static inline .* (inb|outb|inw|outw)\(/,/asm volatile/d' "$R/arch/x86/ide.c" > "$W/ide_copy.c"
grep -q 'asm volatile' "$W/ide_copy.c" && { echo "[x86-ide] FAIL port access left in the copy"; rc=1; }
for t in x86_fs_test x86_ide_test; do
    # shellcheck disable=SC2086
    if gcc -std=gnu11 -g -O1 -w -fsanitize=address,undefined -fno-sanitize=alignment -fno-sanitize-recover=undefined \
           -no-pie -Wl,--unresolved-symbols=ignore-all -DREPLICA_DISK $DEF -DIDE_COPY="\"$W/ide_copy.c\"" $INC \
           -o "$W/$t" "$R/tests/host/$t.c" $([ $t = x86_fs_test ] && echo "$R/arch/common/replica.c"); then
        ASAN_OPTIONS=detect_leaks=0 timeout 60 "$W/$t" 2>"$W/err" || { rc=1; grep -E 'ERROR|runtime error' "$W/err" | head -20; }
    else echo "$t: build FAIL"; rc=1; fi
done
# sfs_rx runs on net_task's 5 KB stack, sfs_list on the shell's 9 KB
# shellcheck disable=SC2086
gcc -std=gnu11 -O1 -w -fstack-usage $DEF $INC -c -o "$W/sfs.o" "$R/arch/common/sfs.c" || rc=1
if awk -F'\t' '$2 > 1024 { print "[x86-fs] FAIL stack frame " $1 " " $2; b = 1 } END { exit b }' "$W"/sfs.su; then
    echo "[x86-fs] PASS sfs.c: no stack frame above 1 KB"
else rc=1; fi
# the verdict is the last line: a red test above must not end in a PASS of its last part
if [ "$rc" = 0 ]; then echo "[x86-fs] every part: ALL PASS"; else echo "[x86-fs] every part: RED"; fi
exit $rc
