#!/bin/bash
# ---------------------------------------------------------------------------
# run_tk_conform.sh — the contract suite v1 on the hosted Linux x86_64 build
#   (inbox #5; arch/common/tk_conform.c, shell verb `tkconf`).
#
# The suite checks the μT-Kernel 3.0 tk_* promises user space relies on
# (tasks, semaphores, time: normal paths, error codes, boundaries). It must
# print exactly EXPECT "[tkc] PASS" lines and 0 FAIL — a check that silently
# stopped running would lower the count and turn this red.
#
# Negative controls: the SAME suite on a kernel that breaks a promise must go
# RED. Each one patches ONE line of the vendored kernel in a scratch copy:
#   NC-SEMPOLL   semaphore.c: a semaphore wait succeeds with one unit too few
#   NC-WAIPAR    semaphore.c: tk_wai_sem no longer refuses cnt <= 0 (E_PAR)
#   NC-HALFDELAY task_sync.c: tk_dly_tsk sleeps half the requested time
#   NC-BITCLR    eventflag.c: TWF_BITCLR clears every bit, not just the waited ones
#   NC-NOINHERIT mutex.c: TA_INHERIT no longer raises the holder's priority
#   NC-MBFMAX    messagebuf.c: tk_snd_mbf no longer refuses msgsz > maxmsz
#   NC-MBXFIFO   mailbox.c: a TA_MPRI mailbox queues messages FIFO
#   NC-MPFNOWAKE mempfix.c: tk_rel_mpf gives the block to the pool, not the waiter
#   NC-CYCSLOW   time_calls.h: a cyclic handler re-arms at twice its period
#   NC-CYCPHS    time_calls.c: tk_cre_cyc ignores the start phase (cycphs)
#   NC-NODDS     cpuctl.c: tk_dis_dsp returns E_OK but does not disable
#   NC-ALMEARLY  time_calls.h: an alarm goes off after a quarter of almtim
#   NC-ALMSTPNOP time_calls.c: tk_stp_alm returns E_OK but does not stop it
#   NC-MPLJUMP   mempool.c: freed memory goes to the tail of the queue first
# Each must go RED on its own checks (listed in the output), not on a crash.
# (A "tk_dly_tsk returns at once" control was tried first and dropped: other
# system tasks pace themselves with tk_dly_tsk, so it starved the whole
# system and the suite printed nothing — red, but for no useful reason.)
# A negative control that stays green fails this script.
#
#   tests/host/run_tk_conform.sh            (x86_64 host)
# ---------------------------------------------------------------------------
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
EXPECT=137
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
rc_all=0

drive() {  # $1 = tree root -> suite output on stdout
    printf 'tkconf\nexit\n' | PKERNEL_GALAXY=0 timeout 120 "$1/boot/linux_x86_64/p-kernel" 2>&1 \
        | tr -d '\r' | grep -a '^\[tkc\]'
}

verdict() {  # $1 = log -> "PASS" if EXPECT passes and 0 fails
    local p f
    p=$(grep -c '^\[tkc\] PASS ' "$1")
    f=$(grep -c '^\[tkc\] FAIL ' "$1")
    echo "  pass=$p fail=$f (expect $EXPECT/0)"
    [ "$p" -eq "$EXPECT" ] && [ "$f" -eq 0 ]
}

echo "[build] plain"
if ! make -C "$ROOT/boot/linux_x86_64" -j4 > "$WORK/build-plain.log" 2>&1; then
    tail -20 "$WORK/build-plain.log"; echo "[tk-conform] FAIL (build)"; exit 1
fi
drive "$ROOT" > "$WORK/plain.log"
cat "$WORK/plain.log"
if verdict "$WORK/plain.log"; then echo "[result] plain GREEN (expected)"
else echo "[result] plain RED (UNEXPECTED)"; rc_all=1; fi
echo ""

nc() {  # $1 = name, $2 = file under kernel/mtkernel3/kernel/tkernel, $3 = old, $4 = new
    local d="$WORK/nc-$1"
    mkdir -p "$d"
    tar -C "$ROOT" --exclude=./.git -cf - . | tar -C "$d" -xf -   # whole tree (~17 MB)
    make -C "$d/boot/linux_x86_64" clean > /dev/null 2>&1
    python3 - "$d/kernel/mtkernel3/kernel/tkernel/$2" "$3" "$4" <<'EOF'
import sys
p, old, new = sys.argv[1:4]
s = open(p).read()
assert s.count(old) == 1, ('anchor not found once', old)
open(p, 'w').write(s.replace(old, new))
EOF
    [ $? -eq 0 ] || { echo "[result] NC $1: anchor missing (FAIL)"; rc_all=1; return; }
    echo "[build] NC $1"
    if ! make -C "$d/boot/linux_x86_64" -j4 > "$WORK/build-$1.log" 2>&1; then
        tail -20 "$WORK/build-$1.log"; echo "[result] NC $1 build FAILED"; rc_all=1; return
    fi
    drive "$d" > "$WORK/$1.log"
    grep '^\[tkc\] FAIL\|PASS /' "$WORK/$1.log"
    if verdict "$WORK/$1.log"; then echo "[result] NC $1 GREEN (UNEXPECTED: the suite missed a broken promise)"; rc_all=1
    elif ! grep -aq '^\[tkc\] FAIL [^s]' "$WORK/$1.log" || ! grep -aqE '^\[tkc\] [0-9]+ PASS / [0-9]+ FAIL' "$WORK/$1.log"; then
        # no boot, a crash or a cut run has no FAIL line of a check, or no end line
        echo "[result] NC $1 did not judge (UNEXPECTED: no failed check, or the suite did not reach its end)"; rc_all=1
    else echo "[result] NC $1 RED (expected)"; fi
    echo ""
}
nc SEMPOLL semaphore.c '&& semcb->semcnt >= cnt ) {' '&& semcb->semcnt + 1 >= cnt ) {'
nc WAIPAR semaphore.c $'\tCHECK_PAR(cnt > 0);\n\tCHECK_TMOUT(tmout);' $'\tCHECK_TMOUT(tmout);'
nc HALFDELAY task_sync.c 'knl_make_wait_reltim(dlytim, TA_NULL);' 'knl_make_wait_reltim(dlytim / 2, TA_NULL);'
nc BITCLR eventflag.c $'\t\tif ( (wfmode & TWF_BITCLR) != 0 ) {\n\t\t\tflgcb->flgptn &= ~waiptn;' $'\t\tif ( (wfmode & TWF_BITCLR) != 0 ) {\n\t\t\tflgcb->flgptn = 0;'
nc NOINHERIT mutex.c 'knl_change_task_priority(mtxtsk, knl_ctxtsk->priority);' '(void)0;'
nc MBFMAX messagebuf.c 'if ( msgsz > mbfcb->maxmsz ) {' 'if ( 0 ) {'
nc MBXFIFO mailbox.c $'\t\tif ( (mbxcb->mbxatr & TA_MPRI) != 0 ) {\n\t\t\t/* 優先度順にキューへ接続 */' $'\t\tif ( 0 ) {\n\t\t\t/* 優先度順にキューへ接続 */'
nc MPFNOWAKE mempfix.c 'if ( !isQueEmpty(&mpfcb->wait_queue) ) {' 'if ( 0 ) {'
nc CYCSLOW time_calls.h 'tm = cyccb->cyctmeb.time + cyccb->cyctim;' 'tm = cyccb->cyctmeb.time + 2 * cyccb->cyctim;'
nc CYCPHS time_calls.c 'tm = lltoul(knl_current_time) + pk_ccyc->cycphs + TIMER_PERIOD;' 'tm = lltoul(knl_current_time) + TIMER_PERIOD;'
nc NODDS cpuctl.c 'knl_dispatch_disabled = DDS_DISABLE;' '(void)0;'
nc ALMEARLY time_calls.h 'tm = lltoul(knl_current_time) + reltim + TIMER_PERIOD;' 'tm = lltoul(knl_current_time) + reltim / 4 + TIMER_PERIOD;'
nc MPLJUMP mempool.c 'top = (TCB*)mplcb->wait_queue.next;' 'top = (TCB*)mplcb->wait_queue.prev;'
nc ALMSTPNOP time_calls.c $'\t\t\tknl_timer_delete(&almcb->almtmeb);\n\t\t\talmcb->almstat &= ~TALM_STA;' $'\t\t\t(void)0;'

if [ "$rc_all" -eq 0 ]; then echo "[tk-conform] PASS"; else echo "[tk-conform] FAIL"; fi
exit "$rc_all"
