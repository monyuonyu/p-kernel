#!/bin/sh
# check_local_patches.sh — ベンダツリー kernel/mtkernel3/ に載っている
# 「静かに消える」ローカルパッチが、まだそこに在ることを確認する。
#
# 使い方:  sh check_local_patches.sh <repo-root>
#
# 由来: gap-ledger 行 VENDOR-PATCH-LOSS。
#   2026-07-02 の `f50c30a0`（μT-Kernel 2.0→3.0）が L1–L7 のハードニングを削除し、
#   ビルドは通り続けたため 41 日間、台帳が CURED と嘘をつき続けた。
#   ビルドが落ちる種類の消失（新規 sysdepend ディレクトリ等）は既存ジョブが捕まえるので
#   ここでは扱わない。**扱うのは「ビルドは通るのに挙動だけ壊れる」クラスだけ。**
#
# 判定は「アンカー文字列の出現回数 >= 最低数」。等号ではないのは、
# 将来の増加（同種のガードの追加）で赤くしないため。

set -u

ROOT="${1:-.}"
K="$ROOT/kernel/mtkernel3/kernel/tkernel"

fail=0
pass=0

# check <id> <file> <min> <anchor...>
check() {
    id="$1"; shift
    f="$1"; shift
    min="$1"; shift
    anchor="$1"

    path="$K/$f"
    if [ ! -f "$path" ]; then
        printf '%-10s %-14s MISSING-FILE          need>=%s  anchor=[%s]\n' "$id" "$f" "$min" "$anchor"
        fail=$((fail + 1))
        return
    fi
    n=$(grep -c -F -- "$anchor" "$path")
    if [ "$n" -ge "$min" ]; then
        printf '%-10s %-14s OK    found=%-3s need>=%s  anchor=[%s]\n' "$id" "$f" "$n" "$min" "$anchor"
        pass=$((pass + 1))
    else
        printf '%-10s %-14s LOST  found=%-3s need>=%s  anchor=[%s]\n' "$id" "$f" "$n" "$min" "$anchor"
        fail=$((fail + 1))
    fi
}

echo "== local-patch inventory check =="
echo "root: $ROOT"
echo

# --- L1: wait-timer が「もう時限待ちでない TCB」に発火したときのガード（元 2dbacd66）
#     count は 2。L2 の KCC_DIAG 側が同じ条件を鏡写しにしているため。
#     したがって判定は「1 なら赤」ではなく「2 未満なら赤」。
check L1        wait.c        2 'TS_WAIT) == 0'
# --- L2: KCC_DIAG 計装（元 d63ff19c）
check L2        wait.c        2 'KCC_DIAG'
# --- L3: QueRemove の後に QueInit してぶら下がりを断つ（元 f109a3c4）
check L3a       wait.c        1 'QueInit(&tcb->tskque)'
check L3b       wait.h        1 'QueInit(&tcb->tskque)'
check L3c       timer.c       2 'QueInit(&event->queue)'
check L3d       timer.h       1 'QueInit(&event->queue)'
# --- L4: キュー走査のループ上限（元 f109a3c4）
#     注意: 部分一致に注意。'cnt > 1000' と書くと 'cnt > 10000' にも当たる。
#     必ず下の形（桁まで含めた固定文字列）で区別すること。
check L4a       timer.c       1 'cnt > 10000'
check L4b       timer.c       1 'timer_loop_cnt > 1000'
# --- L5: TCB の wtmeb 衛生（元 8924e8d3）
check L5a       task.c        1 'QueInit(&tcb->wtmeb.queue)'
check L5b       task.c        1 'knl_timer_delete(&tcb->wtmeb)'
# --- L6: knl_del_tsk でのタイマ解除（元 8924e8d3）
check L6        task_manage.c 1 'knl_timer_delete(&tcb->wtmeb)'
# --- L7: tk_del_tsk の ctxtsk/schedtsk ガード（元 e4e5d9d6）
check L7        task_manage.c 1 'tcb == knl_ctxtsk || tcb == knl_schedtsk'
# --- MEM-UPTR: LLP64 でのポインタ幅マスク。訂正(vendor-patch-inventory.md §3):
#     f50c30a0 の memory.h に KNL_UPTR は 0 個で、正しくは ff163ac1（層A）が導入した。
#     memory.c / mempool.c にも同じ保護があるが、従来 memory.h しか見ていなかった
#     （どちらか片方だけ差し戻されても見逃す穴だった。下の2行で埋める）。
check MEM-UPTR     memory.h     10 'KNL_UPTR'
check MEM-UPTR-C   memory.c      7 'KNL_UPTR'
check MEM-UPTR-MP  mempool.c     1 'KNL_UPTR'
# --- MPL-LP64（2026-10-07）: MPLCB の並び（mplatr を exinf の前へ）と、
#     (IMACB*)&mplsz のキャストが成り立つかのコンパイル時検査。両方消えると
#     ビルドは通り、64 ビットの tk_cre_mpl だけが SIGSEGV する（tkconf L1〜L11）。
check MPL-LP64     mempool.c     1 'knl_mplcb_imacb_layout'
# --- B-SCHED（層B、2026-09-06 発見）: 同一優先度内ラウンドロビン(SCHED_RR)。
#     kernel.h のコメントに「micro T-Kernel 2.0 ポートから移植」とあり、2.0→3.0 移行
#     (f50c30a0) 自身に焼き込まれた真の層Bパッチ。上流 435096c9 には該当アンカーが
#     いずれも0個であることを実測済み（vendor-patch-inventory.md §7）。
check B-SCHED-KH   ../knlinc/kernel.h    1 'DEFAULT_TIME_SLICE'
check B-SCHED-TM   task_manage.c         2 'DEFAULT_TIME_SLICE'
check B-SCHED-TC   timer.c               1 'knl_ctxtsk->sched_policy == SCHED_RR'
# --- B-STR（層B、2026-09-06 発見）: tstdlib/string.c の語コピーを sizeof(unsigned long) 基準に
#     統一した LP64 修正。上流は 4 バイト固定のまま（実測で確認）。コード側4箇所を
#     それぞれの形で数える（語だけを数えるとコメントの1行も当たり、コードが1つ消えても緑だった）。
check B-STR-a      ../tstdlib/string.c   1 '% (long)sizeof(unsigned long)'
check B-STR-b      ../tstdlib/string.c   1 'if ( sizeof(unsigned long) > 4 )'
check B-STR-c      ../tstdlib/string.c   1 'n >= (SZ)sizeof(unsigned long)'
check B-STR-d      ../tstdlib/string.c   1 'n -= (SZ)sizeof(unsigned long)'
# --- B-INITSTK（層B、2026-09-06 発見・ビルド検証済み）: include/sys/inittask.h の
#     #ifndef ガードが無いと、sysdepend/*/sysdef.h が定義する INITTASK_STKSZ（256KB等）を
#     inittask.h の既定値(1KB)が黙って後勝ちで上書きする（コンパイルは警告止まりで通る —
#     実際にmakeして確認済み。vendor-patch-inventory.md §7.6-b）。上流にはガードが無い。
check B-INITSTK    ../../include/sys/inittask.h  1 '#ifndef INITTASK_STKSZ'
# --- SMP-*: aarch64 の SMP 自己試験のビルドだけ（vendor-patch-inventory.md §7.29）。
check SMP-WAKE   task.c        1 'knl_smp_wake(tcb)'
check SMP-PERCPU ../sysdepend/aarch64_virt/cpu_status.h 1 '#define knl_ctxtsk'
# --- B-INITTASK-EXIT（層B、2026-09-10 発見）: 初期タスクの usermain() 復帰後の挙動。
#     上流は usermain() の復帰値に関わらず shutdown_system(fin) を呼びシステムを停止する。
#     p-kernel は usermain() が正常復帰した場合は shutdown_system() を呼ばず、
#     tk_ext_tsk() で初期タスクだけを終える（usermain がシェル等を起動して戻る設計のため、
#     システムは動き続ける）。start_system() 失敗時のみ従来通り shutdown_system() を呼ぶ。
#     コンパイルは通ったまま挙動だけ変わる「静かに消える」クラス。上流 435096c9 には
#     tk_ext_tsk の呼び出しが0個であることを実測済み（vendor-patch-inventory.md §7.16）。
check B-INITTASK-EXIT  ../inittask/inittask.c  1 'tk_ext_tsk();'
# --- D5-K（2026-09-25 / 09-27）: tk_exd_tsk のあと、解放済みのスタックの上で idle
#     （と割込み）を走らせない。idle の前に専用スタックへ乗り換える。上流の
#     armv7m などは knl_tmp_stack に乗り換えている。ベンダ差し替えで消えても
#     ビルドは通り、普段は何も起きない（潜在バグ）ので、ここで数える。
check D5K-LX64     ../sysdepend/linux_x86_64/dispatch.S  1 'leaq    knl_tmp_stack+KNL_TMP_STACK_SZ(%rip), %rsp'
check D5K-X86PC    ../sysdepend/x86_pc/dispatch.S        1 'movl    $knl_idle_stack_top, %esp'
check D5K-LA64     ../sysdepend/linux_aarch64/dispatch.S 1 'add  x0, x0, #KNL_TMP_STACK_SZ'
#     audit-33: the line above alone stays OK when only the `mov  sp, x0` that
#     actually switches the stack is lost (the BLOCKING cert catches it, this
#     inventory did not). The only `mov  sp, x0` in this file is that one.
check D5K-LA64-SP  ../sysdepend/linux_aarch64/dispatch.S 1 'mov  sp, x0'
# --- FP-CTL（2026-11-08）: 自発的な切り替えが ABI の呼び出し先保存の浮動小数点の
#     状態も保存する（x86_64 は MXCSR の制御ビットと x87 の制御語、aarch64 は
#     d8〜d15 と FPCR）。消えてもビルドは通り、丸めモードや d8 の値が別の
#     タスクのものになるだけ。`tkconf fp` F6 が赤になる。保存と復元の両方を数える。
check FPCTL-LX64-S ../sysdepend/linux_x86_64/dispatch.S  1 'stmxcsr 48(%rsp)'
check FPCTL-LX64-R ../sysdepend/linux_x86_64/dispatch.S  1 'ldmxcsr 48(%rsp)'
check FPCTL-LX64-I ../sysdepend/linux_x86_64/cpu_task.h  1 'ssp[6] = 0x1f80ULL'
check FPCTL-LA64-S ../sysdepend/linux_aarch64/dispatch.S 1 'stp d8,  d9,  [sp, #112]'
check FPCTL-LA64-R ../sysdepend/linux_aarch64/dispatch.S 1 'ldp d8,  d9,  [sp, #112]'
check FPCTL-LA64-F ../sysdepend/linux_aarch64/cpu_task.h 1 '#define DORMANT_STACK_SIZE	176'
# --- RNG0（2026-09-28）: 割込みの出口での遅延ディスパッチ。消えるとビルドは
#     （idt.c の呼び出しが残っていればリンクで）落ちるが、関数の中身だけ消えても
#     通る。カーネルを呼ばないタスクが、時限待ちの高い優先度のタスクを飢えさせる
#     状態に黙って戻る。tests/x86/run_rng0_regression.sh の positive の腕が赤になる。
check RNG0-X86PC   ../sysdepend/x86_pc/cpu_cntl.c        1 'knl_ctxtsk != NULL && knl_ctxtsk != knl_schedtsk'
# --- RNG0 の AArch64 版（2026-09-29）: 判定の関数が消えると cpu_support.S の bl で
#     リンクが落ちるが、中身だけ消えても通る。tests/aarch64/run_rng0_regression.sh
#     の positive の腕が赤になる。
check RNG0-A64     ../sysdepend/aarch64_virt/cpu_cntl.c  1 'knl_ctxtsk != NULL && knl_ctxtsk != knl_schedtsk'
# --- BARE-A64-FP（2026-10-12、0-11）: 初めて動くタスクの切替えのフレームの大きさ。
#     knl_dispatch のフレームは d8〜d15 と FPCR で 112→192 バイトになった。ベアの
#     AArch64 で使われる cpu_task.h はこのベンダ側（boot/aarch64/Makefile の -I で
#     MTK3_SYSDEP が先）で、arch/aarch64/include/cpu_task.h ではない。112 に戻っても
#     ビルドは通り、起動で落ちる（tests/aarch64/run_fp_bare.sh が赤、監査-41 の M3）。
#     アンカーの空白はタブ（ベンダの書き方のまま）。
check FP-A64-DORMANT ../sysdepend/aarch64_virt/cpu_task.h  1 '#define DORMANT_STACK_SIZE	192'
# --- 2026-12-23（持ち物リスト §7.28）: 上流にもある不具合の直し。どれも消えて
#     ビルドは通る。TMO-WRAP は tkconf D5 と tests/host/run_timer_unit.sh の U1、
#     RR-ROT は同 U3、BOUNDS は tkconf B13・P10 が赤になる。残り2つに試験は無い。
check TMO-WRAP     timer.h       1 '(0x7FFFFFFF - TIMER_PERIOD)'
check RR-ROT       timer.c       1 'knl_rotate_ready_queue(knl_ctxtsk->priority)'
check BOUNDS-MBF   messagebuf.c  1 'CHECK_PAR(bufsz >= 0)'
check BOUNDS-MPF   mempfix.c     1 'pk_cmpf->mpfcnt <= 0x7fffffff / blfsz'
check BOUNDS-IMAL  memory.c      1 'size > (SZ)MAX_ALLOCATE'
check MBF-DELATR   messagebuf.c  1 'memattr = mbfcb->mbfatr'
# --- RPI3（2026-12-23）: aarch64_virt は RPi 3 の像とも共用。分岐が消えても
#     リンクは通り、起動前に止まる（tests/aarch64/run_rpi3_boot.sh が赤）。
check RPI3-RAM     ../../include/sys/sysdepend/aarch64_virt/sysdef.h 1 '#ifdef BOARD_RPI3'
check RPI3-IRQ     ../sysdepend/aarch64_virt/interrupt.c 1 '#ifdef BOARD_RPI3'

echo
echo "pass=$pass lost=$fail"
if [ "$fail" -ne 0 ]; then
    echo "RESULT: RED — ベンダツリー上のローカルパッチが失われている"
    exit 1
fi
echo "RESULT: GREEN"
exit 0
