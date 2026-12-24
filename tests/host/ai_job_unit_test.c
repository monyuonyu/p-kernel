/*
 * ai_job_unit_test.c — deleting an AI job that is still queued, or running
 * (arch/common/ai_job.c is included whole; the tk_* calls below are stand-ins,
 * the worker runs only when the test calls work()).
 * Run: tests/host/run_galaxy_unit.sh
 */
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "../../arch/common/ai_job.c"

AI_STATS ai_stats;
volatile UW kernel_infer_count;
static int cnt[64], nsem;
static jmp_buf idle;
static void (*in_job)(void);            /* what another task does while a job runs */
ID  tk_cre_sem(const T_CSEM *c) { cnt[++nsem] = c->isemcnt; return nsem; }
ER  tk_del_sem(ID s) { cnt[s] = -100; return E_OK; }
ER  tk_sig_sem(ID s, INT n) { if (cnt[s] < 0) return E_NOEXS; cnt[s] += n; return E_OK; }
ER  tk_wai_sem(ID s, INT n, TMO t)
{
    if (cnt[s] < 0) return E_NOEXS;
    if (cnt[s] < n) { if (s == job_queue_sem) longjmp(idle, 1); return t == TMO_FEVR ? E_SYS : E_TMOUT; }
    cnt[s] -= n; return E_OK;
}
static B tdat[4];
void *tk_tensor_ptr(ID t) { (void)t; if (in_job) { void (*f)(void) = in_job; in_job = 0; f(); } return tdat; }
UW  tk_tensor_size(ID t) { (void)t; return 4; }
ER  tk_tensor_write(ID t, UW o, const void *p, UW n) { (void)t; (void)o; (void)p; (void)n; return E_OK; }
float dtr_expf(float x) { return x; }

static void work(void) { if (!setjmp(idle)) ai_worker_task(0, 0); }

static int fails;
static void check(const char *what, int ok) { printf("[ai-job] %s %s\n", ok ? "PASS" : "FAIL", what); fails += !ok; }
static ID run_jid;
static ER del_er, del2_er;
static void del_running(void) { del_er = tk_del_ai_job(run_jid); del2_er = tk_del_ai_job(run_jid); }

int main(void)
{
    AI_JOB_SPEC s = { .op = AI_OP_MLP_FWD, .input_tid = 0, .output_tid = -1 };
    ai_job_init();

    ID j = tk_cre_ai_job(&s);
    work();
    check("a job runs and is waited for", j >= 0 && tk_wai_ai_job(j, TMO_POL) == E_OK && tk_del_ai_job(j) == E_OK);

    /* SYS_AI_WAIT with a short timeout: submit, time out, delete, before the worker ran */
    int made = 0;
    for (int i = 0; i < 3 * AI_JOB_POOL_SIZE; i++) {
        j = tk_cre_ai_job(&s);
        if (j < 0) break;
        made++;
        tk_wai_ai_job(j, TMO_POL);
        tk_del_ai_job(j);
        if (i % 3 == 0) work();
    }
    work();
    check("24 jobs deleted while queued: every submit got a slot", made == 3 * AI_JOB_POOL_SIZE);
    check("the queue is empty", job_q_cnt == 0);

    /* one in the middle of the queue is taken out, the others still run */
    UW done0 = ai_stats.ai_jobs_done;
    ID a = tk_cre_ai_job(&s), b = tk_cre_ai_job(&s), c = tk_cre_ai_job(&s);
    tk_del_ai_job(b);
    work();
    check("a, c run after b was deleted", ai_stats.ai_jobs_done - done0 == 2
          && tk_wai_ai_job(a, TMO_POL) == E_OK && tk_wai_ai_job(c, TMO_POL) == E_OK);
    tk_del_ai_job(a); tk_del_ai_job(c);

    /* deleted while the worker is in it: the worker gives the slot back */
    run_jid = tk_cre_ai_job(&s);
    in_job = del_running;
    work();
    check("deleted while running: E_OK once, then E_NOEXS", del_er == E_OK && del2_er == E_NOEXS);
    int used = 0;
    for (int i = 0; i < AI_JOB_POOL_SIZE; i++) used += job_pool[i].state != 0;
    check("no slot is left taken", used == 0);
    return fails != 0;
}
