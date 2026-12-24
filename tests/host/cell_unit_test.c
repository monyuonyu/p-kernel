/*
 * cell_unit_test.c — small host tests of arch/common files; one part per build
 * (-DT_HEAL, -DT_INTERO, ...), each part includes the real .c whole and stands
 * in for the tk_* calls and the drivers it uses.
 * Run: tests/host/run_cell_unit.sh
 */
#include <stdio.h>
#include <string.h>
#include <setjmp.h>

static int fails;
static void check(const char *what, int ok)
{
    printf("[cell-unit] %s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    if (!ok) fails++;
}

#if defined(HOOKS)
/* the strong versions of interocept.c's weak hooks: a file of their own */
unsigned refusals, faults;
unsigned intero_conscience_count_hook(void) { return refusals; }
unsigned intero_fault_count_hook(void) { return faults; }

#elif defined(T_HEAL)
#define DRPC_TABLE_OWNER 1
#include "../../arch/common/heal.c"
pk_node_t drpc_my_node;
BOOL vfs_ready = 1;
DNODE dnode_table[DNODE_MAX];
const DNODE *dnode_rd(pk_node_t n) { return &dnode_table[n]; }
DNODE *dnode_wr(pk_node_t n) { return &dnode_table[n]; }
void heal_on_node_alive(pk_node_t n) __attribute__((weak));
static int restarts, failovers, execs, exited, regs;
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
W    drpc_local_restart(UH f, INT p, pk_node_t c) { (void)f; (void)p; (void)c; restarts++; return 5; }
void dproc_on_node_dead(pk_node_t d) { (void)d; failovers++; }
void dproc_reap_killed(void) {}
void dproc_exit_by_tid(ID t) { if (t == 40) exited++; }
void dproc_register(const char *p, ID t) { (void)p; (void)t; regs++; }
ID   elf_exec(const char *a, const char *b) { (void)a; (void)b; execs++; return 41; }
ER   tk_ref_tsk(ID t, T_RTSK *r) { memset(r, 0, sizeof *r); return t == 40 ? E_NOEXS : E_OK; }
void pk_nosw_enter(void) { }
void pk_nosw_leave(void) { }
static jmp_buf out;
static int rounds, pause_in_wait;
ER   tk_dly_tsk(RELTIM t)
{
    if (t == 500 && pause_in_wait) heal_elf_pause(TRUE);
    if (t == HEAL_WATCH_INTERVAL && ++rounds >= 2) longjmp(out, 1);
    return E_OK;
}
static void watch(void) { rounds = execs = exited = regs = 0; if (!setjmp(out)) heal_elf_task(0, 0); }
int main(void)
{
    drpc_my_node = 1; heal_init(); heal_register("g", 3, 0, 5);
    dnode_table[2].state = DNODE_ALIVE;
    heal_on_node_dead(0); heal_on_node_dead(0);
    check("a node's death is acted on once", failovers == 1 && restarts == 1);
    if (heal_on_node_alive) heal_on_node_alive(0);
    heal_on_node_dead(0);
    check("a node that came back and dies again is failed over again", failovers == 2);

    drpc_my_node = 2; restarts = 0; heal_init(); heal_register("g", 3, 0, 5);
    dnode_table[1].state = DNODE_ALIVE;
    heal_on_node_dead(0);                       /* heir 1 */
    dnode_table[1].state = DNODE_DEAD;
    heal_on_node_dead(1);                       /* heir 2 = me */
    check("the heir's death passes its guard on (cascade)", restarts == 1);

    heal_elf_init(); heal_elf_register("/d.elf", 5); heal_elf_update_tid("/d.elf", 40);
    watch();
    check("a dead daemon is restarted and its old row closed", execs == 1 && regs == 1 && exited == 1);
    heal_elf_init(); heal_elf_register("/d.elf", 5); heal_elf_update_tid("/d.elf", 40);
    pause_in_wait = 1; watch();
    check("a pause during the cool-down stops the restart", execs == 0);
    return fails != 0;
}

#elif defined(T_INTERO)
#include "../../arch/common/interocept.c"
pk_node_t drpc_my_node = 0;
static UW now_ms, exper;
extern unsigned refusals, faults;
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
UW   reflex_threat_experience(UB c) { return c == 0 ? exper : 0; }
UW   swim_rtt_ms(pk_node_t n) { (void)n; return 0xFFFFFFFFUL; }
UB   degrade_level(void) { return 0; }
void mind_last_answer(UB *k, UB *v, UW *s) { *k = *v = 0; *s = 0; }
ER   tk_get_otm(SYSTIM *t) { t->hi = 0; t->lo = now_ms; return E_OK; }
static UB settle(void) { UB s = 0; for (int i = 0; i < 40; i++) s = intero_scalar(); return s; }
int main(void)
{
    static UW *const src[] = { &refusals, &faults, &exper };
    static const char *const nm[] = { "refusals", "reaped faults", "reflex firings" };
    for (int k = 0; k < 3; k++) {
        char w[80];
        intero_init();
        *src[k] += 8;
        UB hi = settle();
        for (int i = 0; i < 10; i++) { now_ms += 60000; intero_sample(); }
        UB lo = settle();
        snprintf(w, sizeof w, "8 %s raise S_n (%u) and it relaxes in 10 min (%u)", nm[k], hi, lo);
        check(w, hi >= 200 && lo < 20);
    }
    return fails != 0;
}

#elif defined(T_TENSOR)
#include "../../arch/common/tensor.c"
ID tk_cre_sem(const T_CSEM *c) { (void)c; return 1; }
ER tk_sig_sem(ID s, INT n) { (void)s; (void)n; return E_OK; }
ER tk_wai_sem(ID s, INT n, TMO t) { (void)s; (void)n; (void)t; return E_OK; }
int main(void)
{
    UW si[1] = { 4 }, so[1] = { 3 };
    ID in, res = 0; int n = 0;
    tensor_init();
    for (; n < 5000; n++) {                     /* the order of SYS_AI_WAIT */
        in = tk_cre_tensor(1, si, TENSOR_DTYPE_I8, 0); res = tk_cre_tensor(1, so, TENSOR_DTYPE_I8, 0);
        if (in < 0 || res < 0) break;
        tk_del_tensor(in); tk_del_tensor(res);
    }
    check("5000 submit/wait pairs do not use the pool up", n == 5000);
    tensor_init();
    ID a = tk_cre_tensor(1, si, TENSOR_DTYPE_I8, 0), b = tk_cre_tensor(1, si, TENSOR_DTYPE_I8, 0);
    tk_del_tensor(a);
    ID c = tk_cre_tensor(1, si, TENSOR_DTYPE_I8, 0);
    check("a new tensor never lies on a live one", tk_tensor_ptr(c) != tk_tensor_ptr(b));
    return fails != 0;
}

#elif defined(T_KDDS)
#include "../../arch/common/kdds.c"
pk_node_t drpc_my_node = 0xFF;
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
void pk_nosw_enter(void) { }
void pk_nosw_leave(void) { }
void replica_tombstone(const char *n) { (void)n; }
void region_recompute(void) { }
BOOL region_is_member(pk_node_t n) { (void)n; return TRUE; }
INT  pmesh_send(pk_node_t d, UH p, const UB *b, UH n) { (void)d; (void)p; (void)b; (void)n; return 0; }
W    pmesh_bind(UH p, pmesh_recv_fn f) { (void)p; (void)f; return 0; }
static W second = -1; static int nested;
ID   tk_cre_sem(const T_CSEM *c)                /* a task switch here: another task opens too */
{
    (void)c;
    if (nested == 2) { nested = 0; kdds_delete_cluster("t/del"); return 1; }    /* the net task: a tombstone */
    if (nested) { nested = 0; second = kdds_open_poll("t/b", KDDS_QOS_LATEST_ONLY); }
    return 1;
}
ER   tk_del_sem(ID s) { (void)s; return E_OK; }
ER   tk_sig_sem(ID s, INT n) { (void)s; (void)n; return E_OK; }
ER   tk_wai_sem(ID s, INT n, TMO t) { (void)s; (void)n; (void)t; return E_TMOUT; }
static void frame(const char *name, int len, const char *data)
{
    KDDS_PKT p; memset(&p, 0, sizeof p);
    p.magic = KDDS_MAGIC; p.version = KDDS_VERSION; p.type = KDDS_DATA_PKT;
    memcpy(p.name, name, (size_t)len); p.name_len = (UH)len;
    p.data_len = (UH)(strlen(data) + 1); strcpy((char *)p.data, data);
    kdds_rx(1, KDDS_PORT, (const UB *)&p, sizeof p);
}
static int open_topics(void) { int n = 0; for (int i = 0; i < KDDS_TOPIC_MAX; i++) n += kdds_topics[i].open; return n; }
int main(void)
{
    char nm[KDDS_NAME_MAX], buf[KDDS_DATA_MAX];
    kdds_init();
    nested = 1;
    W a = kdds_open("t/a", KDDS_QOS_LATEST_ONLY);
    check("two opens at once get two handles", a >= 0 && second >= 0 && a != second);

    nested = 2;
    W d = kdds_open("t/del", KDDS_QOS_LATEST_ONLY);
    check("a tombstone in the middle of an open leaves no closed handle with a semaphore",
          d >= 0 && kdds_handles[d].open && kdds_handles[d].sub_sem == 1);
    kdds_close(d);
    if (d >= 0) kdds_handles[d].sub_sem = -1;

    int before = open_topics();
    memset(nm, 'x', sizeof nm);
    for (int i = 0; i < 1000; i++) frame(nm, sizeof nm, "d");
    check("a name without its NUL takes no topic", open_topics() == before);

    frame("q/be", 5, "one");                       /* a peer's topic, nobody has it open */
    W q = kdds_open("q/be", KDDS_QOS_BEST_EFFORT);
    check("the first opener's QoS counts for a topic that came from the net", q >= 0 && kdds_topics[kdds_handles[q].topic_idx].qos == KDDS_QOS_BEST_EFFORT);
    W q2 = kdds_open("q/be", KDDS_QOS_LATEST_ONLY);
    check("and a second opener does not change it", q2 >= 0 && kdds_topics[kdds_handles[q].topic_idx].qos == KDDS_QOS_BEST_EFFORT);
    kdds_close(q2); kdds_close(q);

    kdds_pub(a, "mine", 5);
    for (int i = 0; i < 2 * KDDS_TOPIC_MAX; i++) frame(nm, snprintf(nm, sizeof nm, "z/%d", i) + 1, "d");
    W c = kdds_open("late", KDDS_QOS_LATEST_ONLY);
    check("a table full of names from the net still opens a local topic", c >= 0);
    check("an open topic keeps its data", kdds_sub(a, buf, sizeof buf, 0) == 5 && !strcmp(buf, "mine"));
    frame("late", 5, "hi");
    check("the new topic receives", c >= 0 && kdds_sub(c, buf, sizeof buf, 0) == 3 && !strcmp(buf, "hi"));
    return fails != 0;
}

#elif defined(T_CHAT)
#include "../../arch/common/mem_store.c"
#include "../../arch/common/chat.c"
BOOL vfs_ready = 0;
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
INT  sio_read_line(UB *b, INT n) { (void)b; (void)n; return 0; }
/* two files: /mem/memory.bin and /user/response.txt */
static UB mem[65536]; static UW memlen, pos; static int have_mem, resp;
INT  vfs_open(const char *p)
{
    pos = 0;
    if (!strcmp(p, "/mem/memory.bin")) return have_mem ? 1 : -1;
    if (!strcmp(p, CHAT_RESPONSE_PATH)) return resp ? 2 : -1;
    return -1;
}
INT  vfs_create(const char *p) { pos = 0; if (!strcmp(p, "/mem/memory.bin")) { have_mem = 1; memlen = 0; return 1; } return 3; }
INT  vfs_read(INT fd, void *b, UW n)
{
    if (fd == 2) { const char *t = resp == 1 ? "old answer" : "new answer"; memcpy(b, t, 10); return 10; }
    if ((INT)n < 0) { check("no read with a negative length", 0); return -1; }
    if (n > memlen - pos) n = memlen - pos;
    memcpy(b, mem + pos, n); pos += n; return (INT)n;
}
INT  vfs_write(INT fd, const void *b, UW n) { if (fd == 1) { memcpy(mem + pos, b, n); pos += n; memlen = pos; } return (INT)n; }
void vfs_close(INT fd) { (void)fd; }
INT  vfs_mkdir(const char *p) { (void)p; return 0; }
INT  vfs_unlink(const char *p) { if (!strcmp(p, CHAT_RESPONSE_PATH)) resp = 0; return 0; }
static int dly;
ER   tk_dly_tsk(RELTIM t) { (void)t; if (++dly == 3) resp = 2; return E_OK; }
int main(void)
{
    static const char *const q[] = { "what is your name?", "x", "now?" };
    CHAT_SESSION s = { 1, 0, 0 };
    char r[512]; int echo = 0;
    mem_store_init(); chat_init();
    for (int i = 0; i < 3; i++) { chat_turn(&s, q[i], r, sizeof r); if (strstr(r, q[i])) echo++; }
    check("a first question is not answered with itself", echo == 0);
    chat_turn(&s, q[0], r, sizeof r);
    check("a question asked before is remembered", strstr(r, q[0]) != 0);

    vfs_ready = 1; resp = 1; s.api_available = 1; dly = 0;
    chat_turn(&s, "again?", r, sizeof r);
    check("a late answer to the last prompt is not taken for this one", !strcmp(r, "new answer"));

    mem_store_init(); mem_store_add(1, MEM_TYPE_TEXT, "keep me"); mem_persist();
    mem_store_init();
    MEM_ENTRY e[4];
    check("memory.bin is read back", mem_recent(1, 4, e) >= 1 && !strcmp(e[0].text, "keep me"));
    static const UW bad[][2] = { { 1, 5000 }, { 1, 0x80000000u }, { 0xFFFFFFFFu, 0 }, { 65, 0 }, { 64, 64 } };
    int ok = 1;
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        memcpy(mem, bad[i], 8);
        mem_store_init();
        if (ring_count != 1 || ring_head != 1) ok = 0;      /* only "p-kernel started" */
    }
    check("a memory.bin with a bad count or head is not used", ok);
    return fails != 0;
}

#elif defined(T_GA)
#include "../../arch/common/ga.c"
volatile UB dtr_ga_busy;
void ga_cancel(void) __attribute__((weak));
static float live[DTR_WEIGHT_FLOATS], conf;
static int evals, train_at;
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
void pk_nosw_enter(void) { }
void pk_nosw_leave(void) { }
void dtr_weights_get(float *b) { memcpy(b, live, sizeof live); }
void dtr_weights_set(const float *b) { memcpy(live, b, sizeof live); }
UW   dtr_log_avail(void) { return DTR_LOG_SIZE; }
INT  dtr_infer(const B in[DTR_SEQ_LEN]) { (void)in; return 0; }
float dtr_eval_confidence(void)
{
    if (++evals == train_at) {                  /* the shell runs `dtr train` here */
        if (ga_cancel) ga_cancel();
        check("training starts from the real weights, not from a mutant", live[0] == 1.0f);
        dtr_ga_busy = 1;
        for (int i = 0; i < DTR_WEIGHT_FLOATS; i++) live[i] = 7.0f;
        dtr_ga_busy = 0;
    }
    return conf += 0.0f;
}
int main(void)
{
    for (int i = 0; i < DTR_WEIGHT_FLOATS; i++) live[i] = 1.0f;
    train_at = 3;
    ga_step();
    int kept = 1; for (int i = 0; i < DTR_WEIGHT_FLOATS; i++) if (live[i] != 7.0f) kept = 0;
    check("a GA step does not write its weights over the trained ones", kept && !dtr_ga_busy);
    dtr_ga_busy = 1; evals = 0; train_at = 0;
    ga_step();
    check("no GA step while someone trains", evals == 0 && dtr_ga_busy);
    return fails != 0;
}

#elif defined(T_ED)
#include "../../arch/common/ed25519.c"
#include <signal.h>
#include <sys/time.h>
/* a task the timer switches in = a signal handler that signs and verifies on its own data */
static u8 pk1[32], sk1[64], pk2[32], sk2[64], s1[64], s2[64], m1[300], m2[40];
static volatile int fired;
static void other(int x)
{
    u8 o[64]; (void)x; fired++;
    ed25519_sign(o, m2, 40, sk2); ed25519_verify(s2, m2, 40, pk2);
}
int main(void)
{
    u8 a[32] = { 1 }, b[32] = { 2 }, o[64];
    memset(m1, 0x11, sizeof m1); memset(m2, 0x22, sizeof m2);
    ed25519_keypair_from_seed(a, pk1, sk1); ed25519_keypair_from_seed(b, pk2, sk2);
    ed25519_sign(s1, m1, 300, sk1); ed25519_sign(s2, m2, 40, sk2);
    check("the RFC 8032 vectors", ed25519_self_test() == 0);
    int len_ok = 1;                             /* every padding case of the two-part hash */
    for (size_t n = 0; n <= 300; n += 7) {
        ed25519_sign(o, m1, n, sk1);
        if (ed25519_verify(o, m1, n, pk1) != 1) len_ok = 0;
        if (n) { m1[n - 1] ^= 1; if (ed25519_verify(o, m1, n, pk1) != 0) len_ok = 0; m1[n - 1] ^= 1; }
    }
    check("messages of 0..300 bytes, and a changed last byte refused", len_ok);
    signal(SIGALRM, other);
    int badv = 0, bads = 0;
    for (int i = 0; i < 60; i++) {              /* one switch somewhere in each round */
        struct itimerval t = { { 0, 0 }, { 0, 200 + (i * 700) % 4000 } };
        if (i & 1) setitimer(ITIMER_REAL, &t, 0);
        if (ed25519_verify(s1, m1, 300, pk1) != 1) badv++;
        if (!(i & 1)) setitimer(ITIMER_REAL, &t, 0);
        ed25519_sign(o, m1, 300, sk1);
        if (memcmp(o, s1, 64)) bads++;
        while (fired <= i) ;
    }
    char w[120];
    snprintf(w, sizeof w, "%d switches in the middle: %d valid signatures refused, %d wrong ones made", fired, badv, bads);
    check(w, fired > 10 && !badv && !bads);
    return fails != 0;
}
#endif
