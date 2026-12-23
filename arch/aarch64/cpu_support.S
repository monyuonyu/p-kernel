/*
 *  cpu_support.S (aarch64)
 *  Task dispatcher, context switch, EL1 exception vectors, timer startup
 *
 *  Dormant task stack frame (192 bytes, see cpu_task.h):
 *    [sp+  0]  x19  (= stacd for new task)
 *    [sp+  8]  x20  (= exinf for new task)
 *    [sp+ 16]  x21
 *    [sp+ 24]  x22
 *    [sp+ 32]  x23
 *    [sp+ 40]  x24
 *    [sp+ 48]  x25
 *    [sp+ 56]  x26
 *    [sp+ 64]  x27
 *    [sp+ 72]  x28
 *    [sp+ 80]  x29 (fp)
 *    [sp+ 88]  x30 (lr)  ← trampoline addr for new, caller addr for running
 *    [sp+ 96]  taskmode
 *    [sp+104]  (padding)
 *    [sp+112]  d8 .. d15  (8 x 8 bytes, up to sp+175; ROADMAP 0-11)
 *    [sp+176]  FPCR       (0 for a new task = round to nearest)
 *    [sp+184]  (padding)
 *
 *  TCB field offsets (AArch64, extracted via offsetof — see offset.h):
 *    TCB_task = 40
 *    TCB_SSP  = 200
 */

#define _in_asm_source_
#include "offset.h"

    .text
    .align 4

/* -----------------------------------------------------------------------
 *  knl_taskmode — current task's mode word (global)
 * --------------------------------------------------------------------- */
    .data
    .global knl_taskmode
knl_taskmode:
    .quad   0

    .text

/* -----------------------------------------------------------------------
 *  ②.2a — per-CPU scheduler-pointer ADDRESS macros.
 *
 *  The production dispatcher below references "this CPU's current task" and
 *  "this CPU's next task".  On a uniprocessor those are the single globals
 *  knl_ctxtsk / knl_schedtsk / knl_dispatch_disabled.  Under SMP each CPU has
 *  its own slot in g_smpcpu[] (arch/aarch64/smp.c; struct smp_cpu off 0 / 8 /
 *  56, mirrored by the SMPCPU_* macros below).  These assembler macros load
 *  the ADDRESS of the appropriate per-CPU field into \reg, computing
 *  &g_smpcpu[mpidr_aff0()] via a scratch register.
 *
 *  WITH SMP OFF (the default build) every macro expands to the ORIGINAL
 *  `ldr \reg, =knl_*` — so the dispatcher below is BYTE-IDENTICAL to the
 *  shipped uniprocessor kernel.  (SMPCPU_* are #defined in the SMP_SELFTEST
 *  block at the bottom of this file; the macros are only USED there too.) */
/* struct smp_cpu field offsets + size — KEEP IN SYNC with arch/aarch64/smp.c
 * (guarded there by _Static_assert) and arch/aarch64/include/smp_percpu.h.
 * Defined here (before the dispatcher uses them) AND mirrored in the
 * SMP_SELFTEST block at the bottom for smp_cur_tcb_load. */
#define SMPCPU_CTXTSK      0
#define SMPCPU_SCHEDTSK    8
#define SMPCPU_STACK_TOP  56       /* ②.1b: per-CPU secondary dispatcher SP  */
#define SMPCPU_DISPDIS    64       /* ②.2a: per-CPU dispatch-disable flag    */
#define SMPCPU_SIZE       72       /* ②.1b/②.2a merge: 56 +8 stack +4 disp+pad */

    .macro LD_PERCPU_BASE reg, scratch
    mrs  \scratch, mpidr_el1
    and  \scratch, \scratch, #0xFF        /* MPIDR Aff0 = this CPU id      */
    ldr  \reg, =g_smpcpu
    /* + id * 72 (SMPCPU_SIZE).  72 is not a power of two, so id*72 =
     * id*64 + id*8 = (id<<6) + (id<<3) — two shift-adds, no mul/extra reg. */
    add  \reg, \reg, \scratch, lsl #6      /* + id*64 */
    add  \reg, \reg, \scratch, lsl #3      /* + id*8  => id*72 */
    .endm

/* -----------------------------------------------------------------------
 *  knl_dispatch_to_schedtsk / knl_force_dispatch
 *    Discard current context and switch to schedtsk.
 * --------------------------------------------------------------------- */
    .global knl_dispatch_to_schedtsk
    .global knl_force_dispatch
knl_dispatch_to_schedtsk:
knl_force_dispatch:
    msr daifset, #0x3           /* disable IRQ+FIQ */
#ifdef SMP_SELFTEST
    LD_PERCPU_BASE x0, x2       /* x0 = &g_smpcpu[me] (ctxtsk @ off 0) */
    str xzr, [x0, #SMPCPU_CTXTSK] /* this CPU's ctxtsk = NULL */
#else
    ldr x0, =knl_ctxtsk
    str xzr, [x0]               /* ctxtsk = NULL */
#endif
    b   .Ldispatch_loop

/* -----------------------------------------------------------------------
 *  knl_dispatch_entry / knl_dispatch
 *    Save current context and switch to schedtsk.
 * --------------------------------------------------------------------- */
    .global knl_dispatch_entry
    .global knl_dispatch
knl_dispatch_entry:
knl_dispatch:
    msr daifset, #0x3           /* disable IRQ+FIQ */

    /* Save 192-byte context frame. d8-d15 (callee-saved in AAPCS64) go after
     * the original 112 bytes so every older offset stays where it was
     * (ROADMAP 0-11, gap-ledger BARE-A64-FP-NOT-SAVED: without them a task
     * lost d8-d15 across tk_slp_tsk / tk_wup_tsk switches). FPCR follows at
     * +176: its rounding mode is preserved across calls in AAPCS64 too, and
     * without it a task got the previous task's mode back (fp_bare_test F6). */
    sub sp, sp, #192
    stp x19, x20, [sp,  #0]
    stp x21, x22, [sp, #16]
    stp x23, x24, [sp, #32]
    stp x25, x26, [sp, #48]
    stp x27, x28, [sp, #64]
    stp x29, x30, [sp, #80]
    ldr x0, =knl_taskmode
    ldr x0, [x0]
    str x0,       [sp, #96]
#ifndef PK_FP_NO_DSAVE
    stp d8,  d9,  [sp, #112]
    stp d10, d11, [sp, #128]
    stp d12, d13, [sp, #144]
    stp d14, d15, [sp, #160]
#endif
#ifndef PK_FP_NO_CRSAVE
    mrs x0, fpcr
    str x0,       [sp, #176]
#endif

    /* Save SP to ctxtsk->tskctxb.ssp (SP cannot be stored directly) */
#ifdef SMP_SELFTEST
    LD_PERCPU_BASE x2, x3       /* x2 = &g_smpcpu[me] */
    ldr x0, [x2, #SMPCPU_CTXTSK] /* x0 = this CPU's ctxtsk */
    cbz x0, .Lno_save
    mov x1, sp
    str x1, [x0, #TCB_SSP]
.Lno_save:
    str xzr, [x2, #SMPCPU_CTXTSK] /* this CPU's ctxtsk = NULL */
#else
    ldr x0, =knl_ctxtsk
    ldr x0, [x0]
    cbz x0, .Lno_save
    mov x1, sp
    str x1, [x0, #TCB_SSP]
.Lno_save:
    ldr x0, =knl_ctxtsk
    str xzr, [x0]
#endif

/* -----------------------------------------------------------------------
 *  Dispatcher loop — pick schedtsk and switch to it
 * --------------------------------------------------------------------- */
.Ldispatch_loop:
#ifdef SMP_SELFTEST
    LD_PERCPU_BASE x2, x3       /* x2 = &g_smpcpu[me] */
    /* WB SMP-fix: production T-Kernel boot (g_smp_prod!=0) syncs this CPU's
     * per-CPU schedtsk DOWN from the GLOBAL knl_schedtsk the μT3.0 core writes.
     * Skipped (branch not taken) during the SMP self-test → the self-test build
     * is byte-for-byte behaviourally unchanged.  See arch/aarch64/smp.c
     * (g_smp_prod) for the full regression note. */
    ldr x4, =g_smp_prod
    ldr w4, [x4]
    cbz w4, .Lno_prod_syncdown
    /* CPU 0 only: the 3.0 core schedules CPU 0 alone. A secondary runs what the
     * smp_*.c drivers put into ITS slot; taking the global here replaced that
     * task with the one CPU 0 is running, and the secondary idled for ever. */
    mrs x5, mpidr_el1
    tst x5, #0xFF
    b.ne .Lno_prod_syncdown
    ldr x5, =knl_schedtsk
    ldr x5, [x5]
    str x5, [x2, #SMPCPU_SCHEDTSK]
.Lno_prod_syncdown:
    ldr x0, [x2, #SMPCPU_SCHEDTSK] /* x0 = this CPU's schedtsk */
    cbz x0, .Lsmp_idle

    /* ②.2b-ii §LENS-C guard: NEVER switch into a TCB that is already ANOTHER
     * CPU's LIVE ctxtsk.  The shipped ② slice shares ONE knl_ready_queue (per-CPU
     * run-queues are ②.3 deferred), so when a secondary's task BLOCKS,
     * knl_make_non_ready's re-selection (knl_ready_queue_top) can hand this CPU a
     * task that is RUNNING on another core — switching into its stale, live SP
     * would wild-jump.  Scan all CPUs: if g_smpcpu[c].ctxtsk == schedtsk for any
     * c != me, this task is live elsewhere → IDLE instead (it stays READY; the
     * owning CPU keeps it; when it later truly frees we re-select).  SMP_SELFTEST
     * -gated, so the production dispatcher is byte-identical. */
    mrs x5, mpidr_el1
    and x5, x5, #0xFF                 /* x5 = me */
    ldr x3, =g_smpcpu                 /* x3 = &g_smpcpu[0] */
    mov x4, #0                        /* x4 = c = 0 */
.Lscan_live:
    cmp x4, #8                        /* SMP_MAX_CPUS */
    b.ge .Lnot_live
    cmp x4, x5
    b.eq .Lscan_next                  /* skip me */
    ldr x6, [x3, #SMPCPU_CTXTSK]      /* g_smpcpu[c].ctxtsk */
    cmp x6, x0
    b.eq .Lsmp_idle                   /* schedtsk is live on CPU c → idle */
.Lscan_next:
    add x3, x3, #SMPCPU_SIZE          /* &g_smpcpu[++c] */
    add x4, x4, #1
    b   .Lscan_live
.Lnot_live:

    str x0, [x2, #SMPCPU_CTXTSK]   /* this CPU's ctxtsk = schedtsk */

    /* WB SMP-fix: mirror the chosen task UP into the GLOBAL knl_ctxtsk so the
     * μT3.0 core's global-based reads (in_indp / END_CRITICAL_SECTION / mutex
     * owner) see the task actually running on CPU 0.  g_smp_prod-gated: no-op
     * during the self-test (byte-for-byte unchanged). */
    ldr x4, =g_smp_prod
    ldr w4, [x4]
    cbz w4, .Lno_prod_mirror
    mrs x4, mpidr_el1               /* CPU 0 only, as for the sync-down above */
    tst x4, #0xFF
    b.ne .Lno_prod_mirror
    ldr x4, =knl_ctxtsk
    str x0, [x4]
.Lno_prod_mirror:

    ldr x1, [x0, #TCB_SSP]
    mov sp, x1

    str xzr, [x2, #SMPCPU_DISPDIS] /* this CPU's dispatch_disabled = 0 */
#else
    ldr x0, =knl_schedtsk
    ldr x0, [x0]
    cbz x0, .Lidle

    ldr x1, =knl_ctxtsk
    str x0, [x1]

    ldr x1, [x0, #TCB_SSP]
    mov sp, x1

    ldr x1, =knl_dispatch_disabled
    str wzr, [x1]                     /* knl_dispatch_disabled は INT(32bit)。
                                       * str xzr だと隣接シンボルまで 0 埋め
                                       * する潜在バグだったため wzr に修正 */
#endif

    /* Restore context */
    ldp x19, x20, [sp,  #0]
    ldp x21, x22, [sp, #16]
    ldp x23, x24, [sp, #32]
    ldp x25, x26, [sp, #48]
    ldp x27, x28, [sp, #64]
    ldp x29, x30, [sp, #80]
    ldr x0,       [sp, #96]
#ifndef PK_FP_NO_DSAVE
    ldp d8,  d9,  [sp, #112]
    ldp d10, d11, [sp, #128]
    ldp d12, d13, [sp, #144]
    ldp d14, d15, [sp, #160]
#endif
#ifndef PK_FP_NO_CRSAVE
    ldr x1,       [sp, #176]
    msr fpcr, x1
#endif
    add sp, sp, #192

    ldr x1, =knl_taskmode
    str x0, [x1]

    msr daifclr, #0x3
    ret                         /* branch to x30 = trampoline or caller */

.Lidle:
    msr daifclr, #0x3
    wfe
    msr daifset, #0x3
    b .Ldispatch_loop

#ifdef SMP_SELFTEST
/* ②.2b-ii SMP idle: a secondary with no runnable task of its OWN must NOT hold
 * the BKL while idling.  A blocking syscall reaches END_CRITICAL_SECTION, which
 * calls knl_dispatch (switching the CPU away) BEFORE BKL_RELEASE — so a task
 * that blocks leaves THIS CPU holding the BKL at depth 1.  If the CPU then
 * idles still holding it, another CPU's bkl_acquire spins FOREVER (the half-(ii)
 * cross-CPU wake deadlock).  So: DROP the BKL (smp_idle_bkl_drop, fully releases
 * iff we own it) before wfe, and RE-ACQUIRE it (smp_idle_bkl_reacquire, to depth
 * 1) before re-checking the dispatch loop — so the task we resume finds the BKL
 * held at the depth its own END_CRITICAL_SECTION's BKL_RELEASE expects.  x19/x20
 * are callee-saved across the C calls; we use the dispatcher stack (SP is the
 * per-CPU dispatcher stack here, valid). */
.Lsmp_idle:
    bl   smp_idle_bkl_drop         /* release the BKL iff this CPU owns it */
    msr  daifclr, #0x3             /* unmask IRQ so the wake (tick/SGI) lands */
    wfe
    msr  daifset, #0x3
    bl   smp_idle_bkl_reacquire    /* re-take the BKL (depth 1) before dispatch */
    b    .Ldispatch_loop
#endif

/* -----------------------------------------------------------------------
 *  knl_task_entry_trampoline
 *    Entry point for newly-dispatched tasks.
 *    Restored x19 = stacd, x20 = exinf (set by knl_setup_stacd).
 * --------------------------------------------------------------------- */
    .global knl_task_entry_trampoline
knl_task_entry_trampoline:
    msr daifclr, #0x3           /* enable IRQ+FIQ in new task */

#ifdef SMP_SELFTEST
    LD_PERCPU_BASE x16, x17     /* x16 = &g_smpcpu[me] */
    ldr x16, [x16, #SMPCPU_CTXTSK] /* x16 = this CPU's ctxtsk (the new task) */
#else
    ldr x16, =knl_ctxtsk
    ldr x16, [x16]
#endif
    ldr x17, [x16, #TCB_task]

    mov x0, x19                 /* 1st arg: stacd */
    mov x1, x20                 /* 2nd arg: exinf */

    ldr x30, =tk_ext_tsk        /* task's return address */

    br  x17                     /* call task(stacd, exinf) */

/* -----------------------------------------------------------------------
 *  knl_timer_handler_startup
 *    Called from the GIC timer-PPI handler in tkdev_init.c.
 * --------------------------------------------------------------------- */
    .global knl_timer_handler_startup
knl_timer_handler_startup:
    /* Save lr — we make a BL below which would otherwise overwrite x30,
     * leaving us no way to return to the IRQ vector. */
    stp x29, x30, [sp, #-16]!
    mov x29, sp

    ldr x0, =knl_taskindp
    ldr w1, [x0]
    add w1, w1, #1
    str w1, [x0]

    bl  knl_timer_handler

    ldr x0, =knl_taskindp
    ldr w1, [x0]
    sub w1, w1, #1
    str w1, [x0]

    ldp x29, x30, [sp], #16
    ret

/* -----------------------------------------------------------------------
 *  EL1 Exception Vectors
 *  Each slot is 128 bytes (.align 7); table aligned to 2KB (.align 11).
 * --------------------------------------------------------------------- */

    .macro save_caller_regs
    sub sp, sp, #160
    stp x0,  x1,  [sp,   #0]
    stp x2,  x3,  [sp,  #16]
    stp x4,  x5,  [sp,  #32]
    stp x6,  x7,  [sp,  #48]
    stp x8,  x9,  [sp,  #64]
    stp x10, x11, [sp,  #80]
    stp x12, x13, [sp,  #96]
    stp x14, x15, [sp, #112]
    stp x16, x17, [sp, #128]
    stp x18, x30, [sp, #144]
    .endm

    .macro restore_caller_regs
    ldp x0,  x1,  [sp,   #0]
    ldp x2,  x3,  [sp,  #16]
    ldp x4,  x5,  [sp,  #32]
    ldp x6,  x7,  [sp,  #48]
    ldp x8,  x9,  [sp,  #64]
    ldp x10, x11, [sp,  #80]
    ldp x12, x13, [sp,  #96]
    ldp x14, x15, [sp, #112]
    ldp x16, x17, [sp, #128]
    ldp x18, x30, [sp, #144]
    add sp, sp, #160
    .endm

    /* The whole FP/SIMD state of the interrupted code: q0-q31 + FPCR/FPSR
     * (528 bytes), pushed below the 160-byte caller frame by the IRQ vector.
     * An IRQ can land at any instruction, so every q register is live; the
     * handler's C code and, with the IRQ-exit switch, another task may use
     * them. On the switch path the frame stays on the interrupted task's
     * stack and .Lirq_resume_tramp pops it (ROADMAP 0-11). Clobbers x0/x1
     * (save: after save_caller_regs; restore: before restore_caller_regs). */
    .macro save_fp
#ifndef PK_FP_NO_QSAVE
    sub sp, sp, #528
    stp q0,  q1,  [sp, #0]
    stp q2,  q3,  [sp, #32]
    stp q4,  q5,  [sp, #64]
    stp q6,  q7,  [sp, #96]
    stp q8,  q9,  [sp, #128]
    stp q10, q11, [sp, #160]
    stp q12, q13, [sp, #192]
    stp q14, q15, [sp, #224]
    stp q16, q17, [sp, #256]
    stp q18, q19, [sp, #288]
    stp q20, q21, [sp, #320]
    stp q22, q23, [sp, #352]
    stp q24, q25, [sp, #384]
    stp q26, q27, [sp, #416]
    stp q28, q29, [sp, #448]
    stp q30, q31, [sp, #480]
    mrs x0, fpcr
    mrs x1, fpsr
    str x0,       [sp, #512]        /* stp's x-register offset stops at 504 */
    str x1,       [sp, #520]
#endif
    .endm

    .macro restore_fp
#ifndef PK_FP_NO_QSAVE
    ldr x0,       [sp, #512]
    ldr x1,       [sp, #520]
    msr fpcr, x0
    msr fpsr, x1
    ldp q0,  q1,  [sp, #0]
    ldp q2,  q3,  [sp, #32]
    ldp q4,  q5,  [sp, #64]
    ldp q6,  q7,  [sp, #96]
    ldp q8,  q9,  [sp, #128]
    ldp q10, q11, [sp, #160]
    ldp q12, q13, [sp, #192]
    ldp q14, q15, [sp, #224]
    ldp q16, q17, [sp, #256]
    ldp q18, q19, [sp, #288]
    ldp q20, q21, [sp, #320]
    ldp q22, q23, [sp, #352]
    ldp q24, q25, [sp, #384]
    ldp q26, q27, [sp, #416]
    ldp q28, q29, [sp, #448]
    ldp q30, q31, [sp, #480]
    add sp, sp, #528
#endif
    .endm

    .macro ventry label
    .align 7
    b \label
    .endm

    .align 11
    .global el1_vectors
el1_vectors:
    /* Current EL with SP0 */
    ventry  _vec_sp0_sync
    ventry  _vec_sp0_irq
    ventry  _vec_sp0_fiq
    ventry  _vec_sp0_serr
    /* Current EL with SPx */
    ventry  _vec_el1_sync
    ventry  _vec_el1_irq
    ventry  _vec_el1_fiq
    ventry  _vec_el1_serr
    /* Lower EL AArch64 */
    ventry  _vec_el0_sync
    ventry  _vec_el0_irq
    ventry  _vec_el0_fiq
    ventry  _vec_el0_serr
    /* Lower EL AArch32 */
    ventry  _vec_el0_sync
    ventry  _vec_el0_irq
    ventry  _vec_el0_fiq
    ventry  _vec_el0_serr

_vec_el1_irq:
    save_caller_regs
    save_fp
    /* Reserve a 16-byte stack slot for the ack-time value we need to
     * remember across the handler call (the GIC IAR on virt, a placeholder
     * 0 on RPi 3). w1-w18 are call-clobbered per the AArch64 ABI, so
     * stashing it in a register would lose it across the BLR. */
    sub sp, sp, #16

#ifdef BOARD_RPI3
    /* BCM2837 ARM Local Interrupt Controller: read CORE0_IRQ_SOURCE
     * (0x40000060). Bit 1 = nCNTPNSIRQ. For now the EL1 phys timer
     * is the only enabled source, so any IRQ here is INTID 30. */
    movz x0, #0x0060
    movk x0, #0x4000, lsl #16
    ldr w1, [x0]
    str w1, [sp]
    tbz w1, #1, .Lirq_no_dispatch    /* timer bit clear → spurious */
    mov w2, #30                       /* INTNO_TIMER_GIC */
#else
    /* GICv2: read IAR, mask off the CPU-ID, drop spurious 1023. */
    ldr x0, =gicc_base_ptr
    ldr x0, [x0]
    ldr w1, [x0, #0x0C]         /* GICC_IAR */
    str w1, [sp]
    and w2, w1, #0x3FF
    mov w3, #512
    cmp w2, w3
    b.ge .Lirq_eoi
#endif

    ldr x3, =knl_intvec
    lsl x4, x2, #3
    add x3, x3, x4
    ldr x3, [x3]
    cbz x3, .Lirq_no_dispatch
    blr x3

.Lirq_no_dispatch:
.Lirq_eoi:
    ldr w1, [sp]                /* restore ack-time value */
    add sp, sp, #16
#ifndef BOARD_RPI3
    /* GICv2 needs EOIR to deactivate. On BCM2837 the timer ack is
     * done by writing CNTP_TVAL_EL0 in timer_irq_handler — no EOI. */
    ldr x0, =gicc_base_ptr
    ldr x0, [x0]
    str w1, [x0, #0x10]         /* GICC_EOIR */
#endif

#if defined(SMP_SELFTEST) || !defined(PK_RNG0_NO_EXIT_DISPATCH)
    /* RNG0 on AArch64 (2026-09-29, gap-ledger RNG0-AARCH64-NO-IRQ-EXIT-
     * DISPATCH): the single-CPU default build now takes the same IRQ-exit
     * switch as the SMP self-test below, asking knl_irq_exit_need_dispatch
     * (sysdepend/aarch64_virt/cpu_cntl.c: outermost, dispatch enabled, a task
     * was interrupted, a switch is due — the x86 knl_irq_exit_dispatch
     * condition) instead of smp_irq_need_resched. Before this, a task that
     * never called the kernel starved every higher-priority task whose delay
     * ended meanwhile. -DPK_RNG0_NO_EXIT_DISPATCH restores the old default
     * vector (negative control of tests/aarch64/run_rng0_regression.sh).
     * The switch path and .Lirq_resume_tramp are the SMP ones, unchanged. */
    /* ═══════════════════════════════════════════════════════════════════
     *  ②.2b-i — TRUE ASYNCHRONOUS register-context preempt (Option A).
     *
     *  The SGI/timer has now been EOIR'd (trap #1: deactivate on the OLD
     *  context's behalf BEFORE we abandon this stack).  SP points at the top
     *  of the interrupted task's 160-byte save_caller_regs frame (the 16-byte
     *  IAR slot was just popped).  If a reschedule is pending on THIS CPU and
     *  it is SAFE to switch (CUR_CTXTSK != CUR_SCHEDTSK, dispatch not disabled,
     *  not task-independent, NOT holding the BKL mid-syscall — §5.4), we
     *  perform a REAL register-context switch FROM interrupt context, reusing
     *  the proven knl_dispatch save/restore, instead of returning to the
     *  interrupted task.
     *
     *  Until 2026-09-29 this whole block was SMP_SELFTEST-gated and the
     *  default vector fell straight through to `restore_caller_regs; eret`
     *  (never switching at the IRQ exit = the RNG0 starvation). Now only the
     *  decision function differs (see the note above).
     *
     *  smp_irq_need_resched() is a C leaf (ABI-clean): it clobbers x0..x18,
     *  but those live in the 160-byte frame on this stack and are restored
     *  either by `restore_caller_regs` (no-switch) or by .Lirq_resume_tramp
     *  (switch path), so the clobber is harmless. */
#ifdef SMP_SELFTEST
    bl   smp_irq_need_resched   /* -> 1 = switch this CPU, 0 = normal return */
#else
    bl   knl_irq_exit_need_dispatch /* -> 1 = switch, 0 = normal return      */
#endif
    cbz  x0, .Lirq_return        /* no switch needed → original epilogue     */

    /* SWITCH PATH (A-ii two-frame nesting).  A mid-loop preempt has NO
     * call-boundary x30 to return to — its true resume PC is ELR_EL1 and its
     * processor state is SPSR_EL1.  Capture both onto the interrupted task's
     * stack (BELOW the 160-byte caller frame), then hand knl_dispatch a
     * synthetic x30 = &.Lirq_resume_tramp so that, when this task is later
     * re-dispatched, .Ldispatch_loop `ret`s into the trampoline which unwinds
     * ELR/SPSR + the 160-byte frame and `eret`s to the exact interrupted PC. */
    mrs  x0, elr_el1
    mrs  x1, spsr_el1
    stp  x0, x1, [sp, #-16]!     /* push ELR_EL1/SPSR_EL1 (16-aligned)        */
    ldr  x30, =.Lirq_resume_tramp /* knl_dispatch saves THIS as the resume PC */
    b    knl_dispatch            /* SAVE interrupted ctx; RESTORE schedtsk     */
    /* knl_dispatch never returns here; it switches stacks into schedtsk. */

.Lirq_return:
#endif /* SMP_SELFTEST || !PK_RNG0_NO_EXIT_DISPATCH */

    restore_fp
    restore_caller_regs
    eret

#if defined(SMP_SELFTEST) || !defined(PK_RNG0_NO_EXIT_DISPATCH)
/* -----------------------------------------------------------------------
 *  .Lirq_resume_tramp — the resume path for an ASYNC-preempted task (②.2b-i).
 *
 *  Reached when an async-preempted task is later re-dispatched: knl_dispatch's
 *  .Ldispatch_loop has restored the task's 192-byte callee-saved frame and
 *  `ret`'d into here (with IRQ/FIQ UNMASKED by .Ldispatch_loop's daifclr).
 *  SP points at the [ELR_EL1|SPSR_EL1] pair we pushed at preempt time, sitting
 *  ON TOP OF the original 160-byte save_caller_regs frame.  We:
 *    1. re-mask IRQ/FIQ (eret will restore the real DAIF from SPSR anyway, but
 *       we must not take a nested IRQ between here and eret),
 *    2. pop + restore ELR_EL1/SPSR_EL1,
 *    3. restore_caller_regs (unwind the 160-byte frame → x0..x18,x30),
 *    4. eret to the exact interrupted PC.
 * --------------------------------------------------------------------- */
    .global _irq_resume_tramp
.Lirq_resume_tramp:
_irq_resume_tramp:
    msr  daifset, #0x3          /* mask I+F until the eret restores SPSR.DAIF */
    ldp  x0, x1, [sp], #16      /* pop ELR_EL1/SPSR_EL1                        */
    msr  elr_el1, x0
    msr  spsr_el1, x1
    restore_fp                  /* unwind the 528-byte FP frame (0-11)        */
    restore_caller_regs         /* unwind the 160-byte caller frame           */
    eret                        /* return to the exact interrupted PC         */
#endif /* SMP_SELFTEST || !PK_RNG0_NO_EXIT_DISPATCH */

_vec_el1_sync:
    /* Dump ESR_EL1 + ELR_EL1 + FAR_EL1 to PL011 for diagnosis.
     * Blind writes — no FR.TXFF busy wait, because some fault paths
     * leave the chip in a state where TXFF stays asserted forever and
     * we'd hang inside the diag itself. The 16-byte FIFO catches
     * enough chars to identify the fault; later ones may drop. */
#ifdef SMP_SELFTEST
    /* WB SMP-fix (fable5 Wave-B) step 3 — a FATAL fault must yield ONE legible
     * dump, then HALT, never an infinite re-fault storm.  A wild jump can leave
     * SP corrupt, so .Lhex64's stp/ldp+ret below can itself re-fault back into
     * this vector — which, unguarded, spams "SYNC E=..." forever and the true
     * ESR/ELR/FAR are lost in the noise.  Two teeth: (1) mask D/A/I/F so no
     * async re-entry; (2) a one-shot guard — the FIRST fault claims it, switches
     * to a PRIVATE diagnostic stack (so the print completes), dumps, and `b .`;
     * ANY re-entry sees the guard set and halts IMMEDIATELY (no second print).
     * SMP_SELFTEST-gated so the crown-frozen default build's vector is
     * byte-for-byte unchanged. */
    msr  daifset, #0xf
    ldr  x0, =_sync_diag_guard
    ldr  w1, [x0]
    cbnz w1, .Lsync_halt          /* already dumped once → halt, do not respam */
    mov  w1, #1
    str  w1, [x0]
    ldr  x0, =_sync_diag_stack_top
    mov  sp, x0                    /* private stack: .Lhex64 stp/ldp/ret is safe */
#endif
#ifdef BOARD_RPI3
    movz x0, #0x1000               /* low 16 of 0x3F201000 */
    movk x0, #0x3F20, lsl #16
#else
    movz x0, #0x0000
    movk x0, #0x0900, lsl #16    /* QEMU virt PL011 = 0x09000000 */
#endif
    mov w1, #'S'; str w1, [x0]
    mov w1, #'Y'; str w1, [x0]
    mov w1, #'N'; str w1, [x0]
    mov w1, #'C'; str w1, [x0]
    mov w1, #' '; str w1, [x0]
    mrs x2, esr_el1
    mov w1, #'E'; str w1, [x0]
    mov w1, #'='; str w1, [x0]
    bl .Lhex64
    mov w1, #' '; str w1, [x0]
    mrs x2, elr_el1
    mov w1, #'P'; str w1, [x0]
    mov w1, #'='; str w1, [x0]
    bl .Lhex64
    mov w1, #' '; str w1, [x0]
    mrs x2, far_el1
    mov w1, #'A'; str w1, [x0]
    mov w1, #'='; str w1, [x0]
    bl .Lhex64
    mov w1, #'\r'; str w1, [x0]
    mov w1, #'\n'; str w1, [x0]
.Lsync_halt:
    b .

/* Hex64 helper: prints x2 as 16 hex digits to UARTDR (x0). */
.Lhex64:
    stp x4, x30, [sp, #-16]!
    mov x4, #16
.Lhex_loop:
    sub x4, x4, #1
    lsl x3, x4, #2
    lsr x3, x2, x3
    and x3, x3, #0xF
    cmp x3, #9
    b.le 1f
    add x3, x3, #('A' - '0' - 10)
1:  add x3, x3, #'0'
    mov w1, w3
    str w1, [x0]
    cbnz x4, .Lhex_loop
    ldp x4, x30, [sp], #16
    ret

_vec_sp0_sync:
_vec_sp0_irq:
_vec_sp0_fiq:
_vec_sp0_serr:
_vec_el1_fiq:
_vec_el1_serr:
_vec_el0_sync:
_vec_el0_irq:
_vec_el0_fiq:
_vec_el0_serr:
    wfe
    b .

    .data
    .global gicc_base_ptr
    .align 3
gicc_base_ptr:
    .quad 0

#ifdef SMP_SELFTEST
/* WB SMP-fix step 3 — the fatal-fault diagnostic's one-shot guard + private
 * stack (see _vec_el1_sync).  SMP_SELFTEST-gated: absent from the crown-frozen
 * default build. */
    .bss
    .align 4
_sync_diag_guard:
    .space 8
_sync_diag_stack:
    .space 4096
_sync_diag_stack_top:
    .data
#endif

/* =======================================================================
 *  ②.0 full-SMP slice — the PER-CPU dispatcher entry/load.
 *
 *  Gated by SMP_SELFTEST: with no flag, NONE of this is assembled and the
 *  production dispatcher above (.Ldispatch_loop / knl_dispatch) is
 *  BYTE-IDENTICAL to the shipped uniprocessor kernel.
 *
 *  This is the asm side of the ② change the plan §3/§5 calls for: each CPU
 *  dispatches its OWN per-CPU current task. Where the production dispatcher
 *  (cpu_support.S:90-96) loads the single GLOBAL knl_schedtsk/knl_ctxtsk,
 *  the SMP path loads g_smpcpu[mpidr_aff0()].{schedtsk,ctxtsk} — the
 *  per-CPU scheduler state (arch/aarch64/smp.c). The offsets SMPCPU_* are
 *  mirrored from smp.c (guarded there by _Static_assert).
 *
 *  smp_dispatch_loop is the landing pad start.S branches a secondary into
 *  after EL1 setup; it just calls the C orchestrator smp_dispatch_run()
 *  (arch/aarch64/smp.c), which runs the per-CPU pull-and-run loop under the
 *  BKL. The orchestration is in C for safety (the full task-stack context
 *  switch is DEFERRED — ②.0's cooperative pull, §4.3); this asm provides
 *  the per-CPU current-task LOAD so the per-CPU mechanism is exercised in
 *  asm exactly where the production dispatcher would be generalized.
 * ===================================================================== */
#ifdef SMP_SELFTEST
    .text
    .align 4

/* struct smp_cpu offsets (SMPCPU_CTXTSK/SCHEDTSK/STACK_TOP/DISPDIS/SIZE) are
 * #defined near the TOP of this file (before the per-CPU dispatcher), KEPT IN
 * SYNC with arch/aarch64/smp.c + smp_percpu.h.  ②.1b/②.2a merge: stack_top@56,
 * dispatch_disabled@64, SMPCPU_SIZE 72.  smp_cur_tcb_load below uses madd so
 * the non-power-of-two SIZE is fine; the start.S landing pad reads stack_top
 * at SMPCPU_STACK_TOP via the context_id. */

/* unsigned long smp_this_cpu(void) — defined in smp.c (MPIDR Aff0). We
 * re-derive it inline here to avoid a call in the leaf load helper. */

/* TCB* smp_cur_tcb_load(void)
 *   Return THIS CPU's per-CPU current task (g_smpcpu[me].ctxtsk).
 *   This is the per-CPU generalization of the production dispatcher's
 *   `ldr =knl_ctxtsk; ldr [x0]` (cpu_support.S:84-85,95-96). Proves the
 *   per-CPU current-task read happens in asm, indexed by MPIDR. */
    .global smp_cur_tcb_load
smp_cur_tcb_load:
    mrs  x1, mpidr_el1
    and  x1, x1, #0xFF              /* x1 = MPIDR Aff0 = this CPU id */
    ldr  x0, =g_smpcpu
    mov  x2, #SMPCPU_SIZE
    madd x0, x1, x2, x0             /* x0 = &g_smpcpu[me] */
    ldr  x0, [x0, #SMPCPU_CTXTSK]   /* x0 = g_smpcpu[me].ctxtsk */
    ret

/* void smp_dispatch_loop(void)
 *   The per-CPU dispatcher landing pad (start.S branches the secondary
 *   here after EL1 setup; the primary calls it too). Runs the C
 *   per-CPU pull-and-run loop. Never returns (parks if it ever does). */
    .global smp_dispatch_loop
smp_dispatch_loop:
    bl   smp_dispatch_run          /* C orchestrator (arch/aarch64/smp.c) */
1:  wfe
    b    1b

#if defined(SMP_2TASKS_PROD) || defined(SMP_ASYNC_PREEMPT) || defined(SMP_DEADLOCK_TEST) || defined(SMP_ONE_MIND) || defined(SMP_SECONDARY_WAIT)
/* void smp_prod_enter_dispatch(void)   [②.2a — [smp-2tasks-prod];
 *                                       ②.2b-i — [smp-async-preempt];
 *                                       ②.2b   — [smp-no-deadlock];
 *                                       ②.2c   — [smp-one-mind];
 *                                       ②.2b-ii — [smp-secondary-wait]]
 *   Enter the PRODUCTION per-CPU dispatcher loop (.Ldispatch_loop above) on
 *   THIS CPU.  The loop reads g_smpcpu[me].schedtsk (a REAL T-Kernel TCB the
 *   driver pre-set), stores it into g_smpcpu[me].ctxtsk, loads the TCB's
 *   saved SP (tskctxb.ssp), restores its 192-byte frame, and `ret`s into the
 *   real task — a genuine register-context switch into a real TCB on the
 *   secondary CPU.  Never returns to the caller (it switches stacks).  IRQ+FIQ
 *   are masked on entry exactly as knl_dispatch does.  This is how the
 *   secondary runs a REAL task pulled from the shared knl_ready_queue, not a
 *   struct smp_task stand-in. */
    .global smp_prod_enter_dispatch
smp_prod_enter_dispatch:
    msr  daifset, #0x3             /* mask IRQ+FIQ (as knl_dispatch) */
    b    .Ldispatch_loop           /* never returns — switches into the TCB */
#endif /* SMP_2TASKS_PROD || SMP_ASYNC_PREEMPT || SMP_DEADLOCK_TEST || SMP_ONE_MIND || SMP_SECONDARY_WAIT */
#endif /* SMP_SELFTEST */
