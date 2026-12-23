/*
 * timer_unit_test.c — the timer event queue and the round-robin slice of the
 * μT-Kernel core, driven tick by tick on the host (run_timer_unit.sh links
 * the real timer.c, task.c and wait.c with this file).
 *   U1 a sleeper wakes on time although another task then sleeps for the
 *      longest legal time (0x7fffffff ms used to go to the HEAD of the queue
 *      and stop every event behind it for 24.8 days)
 *   U2 the longest time itself is not reached early
 *   U3 two SCHED_RR tasks of one priority share the CPU although a task of a
 *      higher priority wakes on the very tick a slice ends (the slice end used
 *      to rotate that task's queue instead of theirs, and one of the two never
 *      ran)
 */
#include "kernel.h"
#include "wait.h"
#include "timer.h"
#include "task.h"
extern int printf(const char *, ...);

/* the parts of the port the three files refer to */
EXPORT W knl_taskindp = 0;
volatile int arch_irq_disabled_flag;
void arch_irq_enable_with_drain(void) { arch_irq_disabled_flag = 0; }
void arch_signals_init(void) {}
void arch_timer_start(long usec) { (void)usec; }
void arch_preempt_forget(int tid) { (void)tid; }
void knl_task_entry_trampoline(void) {}
void knl_dispatch_entry(void) {}
void knl_dispatch_to_schedtsk(void) {}

static char stk[3][4096] __attribute__((aligned(16)));
static const WSPEC ws = { 0, NULL, NULL };
static ER wer[3];
static int fails;

static void check(int ok, const char *what, long got)
{
    printf("[timer-unit] %s %s (got %ld)\n", ok ? "PASS" : "FAIL", what, got);
    fails += !ok;
}

static TCB *mk(int i, int pri, int policy, int slice)
{
    TCB *t = &knl_tcb_table[i];
    QueRemove(&t->tskque);
    t->ipriority = pri - 1;
    t->isstack   = stk[i] + sizeof stk[i];
    t->isysmode  = 1;
    knl_make_dormant(t);
    t->sched_policy = policy;
    t->time_slice   = t->remaining_slice = slice;
    knl_make_ready(t);
    return t;
}

static void sleep_ms(TCB *t, RELTIM ms)
{
    knl_ctxtsk = t;
    t->wspec = &ws;
    t->wercd = &wer[t - knl_tcb_table];
    knl_make_wait_reltim(ms, 0);
    QueInit(&t->tskque);
    knl_ctxtsk = knl_schedtsk;
}

static void tick(void)
{
    knl_taskindp++; knl_timer_handler(); knl_taskindp--;
}

static void longest(RELTIM ms)
{
    int k;
    knl_task_initialize();
    knl_timer_startup();
    knl_current_time = 0xfffff000LL;        /* the 32-bit wrap falls inside the test */
    TCB *v = mk(0, 10, SCHED_FIFO, 10), *l = mk(1, 20, SCHED_FIFO, 10);
    sleep_ms(v, 100);
    sleep_ms(l, ms);
    for (k = 1; k <= 1000 && (v->state & TS_WAIT); k++) tick();
    printf("[timer-unit]   the other task sleeps 0x%x ms\n", ms);
    check(k <= 12, "U1 a 100 ms sleeper wakes after 110 ms", (long)(k - 1) * 10);
    for (; k <= 100000; k++) tick();
    check((l->state & TS_WAIT) != 0, "U2 the long sleeper still sleeps after 1000 s", l->state);
}

static void share(int slice, RELTIM c_sleep)
{
    long a_ran = 0, b_ran = 0;
    knl_task_initialize();
    knl_timer_startup();
    TCB *a = mk(0, 10, SCHED_RR, slice), *b = mk(1, 10, SCHED_RR, slice);
    TCB *c = mk(2, 5, SCHED_FIFO, 10);
    for (int k = 0; k < 6000; k++) {
        knl_ctxtsk = knl_schedtsk;
        while (knl_ctxtsk == c) sleep_ms(c, c_sleep);
        if (knl_ctxtsk == a) a_ran++;
        else if (knl_ctxtsk == b) b_ran++;
        tick();
    }
    printf("[timer-unit]   slice %d ticks, the higher task sleeps %u ms: %ld and %ld ticks\n",
           slice, c_sleep, a_ran, b_ran);
    check(a_ran >= 2900 && b_ran >= 2900, "U3 both SCHED_RR tasks get about half", b_ran);
}

int main(void)
{
    longest(0x7ffffff6u);
    longest(0x7ffffff7u);
    longest(0x7fffffffu);
    share(5, 5000000);
    share(5, 40);
    share(10, 90);
    share(10, 10);
    printf("[timer-unit] %s\n", fails ? "FAIL" : "ALL PASS");
    return fails != 0;
}
