/*
 * dproc_net_test.c — arch/common/dproc.c on 2 to 5 nodes in one process ([dproc-net]).
 * Every node has its own rows. A publication writes the data on each node it reaches and does
 * not carry data_seq (kdds_rx); the periodic replica copies a row with a higher data_seq
 * (merge_entry). The heir is the lowest number the node itself calls ALIVE (heal_on_node_dead).
 * The model is audit-324's. "early" = the network is cut before the first replica round.
 * What is left in the random runs is not dproc.c's: a word that arrives directly leaves the
 * reader's number as it was, so two different rows can still have one number (REPLICA-SEQ-TIE),
 * and a node that did reboot knows neither its rows nor a kill (DPROC-REBOOT-DUP). They have limits.
 *   dproc_net_test                       the sequences and 8 x 1500 random runs: exit 0 = all PASS
 *   dproc_net_test rand <seed> <runs>    other seeds
 */
#define main kernel_main
#include "../../arch/common/include/drpc.h"
#undef dnode_state
static UB net_state(INT n);
#define dnode_state(n) net_state((INT)(n))
#include "../../arch/common/dproc.c"
#undef main
#include <stdio.h>
#include <string.h>
int rand(void); void srand(unsigned); int atoi(const char *); char *getenv(const char *); void exit(int);   /* not stdlib.h: its int64_t is not ours */

/* what one node keeps for itself */
#define OWN_BYTES (sizeof own_tid + sizeof own_start)
static void own_get(UB *b) { memcpy(b, own_tid, sizeof own_tid); memcpy(b + sizeof own_tid, own_start, sizeof own_start); }
static void own_put(const UB *b) { memcpy(own_tid, b, sizeof own_tid); memcpy(own_start, b + sizeof own_tid, sizeof own_start); }

#define NN 5
KDDS_TOPIC kdds_topics[KDDS_TOPIC_MAX];
BOOL vfs_ready = TRUE;
pk_node_t drpc_my_node = 0;
void pk_nosw_enter(void) {}
void pk_nosw_leave(void) {}
static struct { KDDS_TOPIC t[DPROC_MAX]; UB own[OWN_BYTES]; UW boot; INT up, next; UB dead[NN]; } nd[NN];
static struct { INT node, tid, prog, on; } task[4000];
static INT nt, N = 5, cur, now, stranger, lossy, link_[NN][NN], early, fails;

static void save(void) { memcpy(nd[cur].t, kdds_topics, sizeof nd[cur].t); own_get(nd[cur].own); }
static void as(INT n) { save(); cur = n; drpc_my_node = (pk_node_t)n; memcpy(kdds_topics, nd[n].t, sizeof nd[n].t); own_put(nd[n].own); }
static UB net_state(INT n) { return nd[cur].dead[n] ? DNODE_DEAD : DNODE_ALIVE; }

W kdds_open(const char *n, W q) { (void)q; return n[5] - '0'; }
W kdds_pub(W h, const void *d, W n)
{
    memcpy(kdds_topics[h].data, d, (size_t)n); kdds_topics[h].data_len = (UH)n; kdds_topics[h].data_seq++;
    for (INT j = 0; j < N; j++) {
        if (j == cur || !nd[j].up || !link_[cur][j] || (lossy && rand() % 100 < lossy)) continue;
        memcpy(nd[j].t[h].data, d, (size_t)n); nd[j].t[h].data_len = (UH)n;
    }
    return 0;
}
ER tk_get_otm(SYSTIM *t) { memset(t, 0, sizeof *t); t->lo = (UW)now - nd[cur].boot; return E_OK; }
static INT find(ID t) { for (INT i = 0; i < nt; i++) if (task[i].on && task[i].node == cur && task[i].tid == t) return i; return -1; }
ER tk_ref_tsk(ID t, T_RTSK *r) { memset(r, 0, sizeof *r); r->tskstat = TTS_WAI; return find(t) < 0 ? E_NOEXS : E_OK; }
ER tk_ter_tsk(ID t) { INT i = find(t); if (i < 0) stranger++; else task[i].on = 0; return E_OK; }
ER tk_del_tsk(ID t) { (void)t; return E_OK; }
void user_proc_teardown(ID t) { (void)t; }
INT tm_putstring(const UB *s) { if (getenv("V")) fputs((const char *)s, stdout); return 0; }
static ID start(INT prog)
{
    if (nt == 4000) { printf("task table full\n"); exit(2); }
    task[nt].node = cur; task[nt].tid = nd[cur].next++; task[nt].prog = prog; task[nt].on = 1;
    return task[nt++].tid;
}
ID elf_exec(const char *p, const char *c) { (void)c; return start(p[2] - '0'); }
static INT copies(INT prog) { INT k = 0; for (INT i = 0; i < nt; i++) k += task[i].on && task[i].prog == prog; return k; }
static INT on_node(INT n, INT prog) { INT k = 0; for (INT i = 0; i < nt; i++) k += task[i].on && task[i].node == n && task[i].prog == prog; return k; }
static void owner_ends(INT n, INT prog) { for (INT i = 0; i < nt; i++) if (task[i].node == n && task[i].prog == prog) task[i].on = 0; }

static void boot(INT n)
{
    as(n);
    memset(kdds_topics, 0, sizeof kdds_topics);
    static const UB none[OWN_BYTES];
    own_put(none);
    for (INT s = 0; s < DPROC_MAX; s++) { slot_topic_name(s, kdds_topics[s].name); kdds_topics[s].open = 1; }
    nd[n].up = 1; nd[n].boot = (UW)now; nd[n].next = 23; memset(nd[n].dead, 0, sizeof nd[n].dead);
    dproc_init(); save();
}
static void links(INT all) { for (INT i = 0; i < NN; i++) for (INT j = 0; j < NN; j++) link_[i][j] = all || i == j; }
static void reset(INT n) { memset(nd, 0, sizeof nd); N = n; nt = 0; stranger = 0; now = 1000; lossy = 0; links(1); for (INT i = 0; i < n; i++) boot(i); }
static void off(INT n) { nd[n].up = 0; for (INT i = 0; i < nt; i++) if (task[i].node == n) task[i].on = 0; }
static INT sees(INT a, INT b) { return nd[b].up && link_[a][b] && link_[b][a]; }
static void dead(INT a, INT b)       /* node a calls b DEAD; if a is the heir it starts b's programs */
{
    if (nd[a].dead[b]) return;
    nd[a].dead[b] = 1; as(a);
    for (INT k = 0; k < N; k++) if (k != b && (k == a || !nd[a].dead[k])) { if (k == a) dproc_on_node_dead((pk_node_t)b); break; }
    save();
}
static void merge(INT from, INT to)  /* one replica round */
{
    save();
    for (INT s = 0; s < DPROC_MAX; s++) {
        KDDS_TOPIC *f = &nd[from].t[s], *t = &nd[to].t[s];
        UH d = (UH)(f->data_seq - t->data_seq);
        if (!f->data_len || (t->data_len && (d == 0 || d >= 0x8000U))) continue;
        memcpy(t->data, f->data, f->data_len); t->data_len = f->data_len; t->data_seq = f->data_seq;
    }
    memcpy(kdds_topics, nd[cur].t, sizeof nd[cur].t);
}
static void meet(INT a, INT b) { nd[a].dead[b] = nd[b].dead[a] = 0; merge(a, b); merge(b, a); }
static void reap(INT n) { if (nd[n].up) { as(n); dproc_reap_killed(); save(); } }
static void quiet(void)              /* the network is whole: eight looks of heal_elf_task */
{
    lossy = 0; links(1);
    for (INT k = 0; k < 8; k++) {
        now += 3000;
        for (INT a = 0; a < N; a++) for (INT b = 0; b < a; b++) if (nd[a].up && nd[b].up) meet(a, b);
        for (INT a = 0; a < N; a++) for (INT b = 0; b < N; b++) if (a != b && nd[a].up && !nd[b].up) dead(a, b);
        for (INT a = 0; a < N; a++) reap(a);
    }
}
static void spawn(INT n, INT prog)
{
    char p[8] = "/p0.elf"; p[2] = (char)('0' + prog);
    as(n); dproc_register(p, start(prog)); save();
    if (!early) quiet();
}
static void kill_on(INT n, INT prog) { char p[8] = "/p0.elf"; p[2] = (char)('0' + prog); as(n); dproc_kill_by_name(p); save(); }
/* node n's table: how many RUNNING rows of prog name the task that runs; -1 = another one is named */
static INT named(INT n, INT prog)
{
    INT k = 0; save();
    for (INT s = 0; s < DPROC_MAX; s++) {
        DPROC_ENTRY e; memcpy(&e, nd[n].t[s].data, sizeof e);
        if (!nd[n].t[s].data_len || e.state != DPROC_RUNNING || e.path[2] - '0' != prog) continue;
        INT hit = 0; for (INT i = 0; i < nt; i++) hit |= task[i].on && task[i].prog == prog && task[i].node == e.node_id && (UW)task[i].tid == e.tid;
        if (!hit) return -1;
        k++;
    }
    return k;
}
static INT tables(INT prog, INT want) { for (INT n = 0; n < N; n++) if (nd[n].up && named(n, prog) != want) return 0; return 1; }
static void check(const char *what, INT ok) { printf("[dproc-net] %s %s%s\n", ok ? "PASS" : "FAIL", what, early ? " (early)" : ""); fails += !ok; }
static void one_left(const char *what) { char b[160]; snprintf(b, sizeof b, "%s: %d runs", what, copies(1)); check(b, copies(1) == 1 && tables(1, 1) && !stranger); }
static void none_left(const char *what) { char b[160]; snprintf(b, sizeof b, "%s: %d runs", what, copies(1)); check(b, copies(1) == 0 && tables(1, 0) && !stranger); }
/* n nodes, the last one runs p1, then the switch is off */
static void apart(INT n) { reset(n); spawn(n - 1, 1); links(0); now += 9000; }

static void sequences(void)
{
    char b[80];
    for (INT n = 2; n <= 5; n++) for (INT last = 0; last < 2; last++) {
        apart(n);
        for (INT a = 0; a < n; a++) for (INT k = 0; k < n; k++) { INT d = last ? k : n - 1 - k; if (a != d) dead(a, d); }
        quiet(); sprintf(b, "n1 %d nodes each alone, the owner called DEAD %s", n, last ? "last" : "first"); one_left(b);
        kill_on(0, 1); quiet(); none_left("n2   then kill");
    }
    reset(4); spawn(3, 1); links(0); now += 9000; dead(0, 3); link_[0][1] = link_[1][0] = 1; merge(0, 1); links(0); now += 9000; dead(1, 0);
    quiet(); one_left("n3 taken over twice in a row, nobody was dead");
    apart(3); dead(0, 2); link_[0][2] = link_[2][0] = 1; meet(0, 2); owner_ends(2, 1); as(2); dproc_exit_by_tid(23); save();
    quiet(); one_left("n4 the first one ends just after the cut healed, the copy goes on");
    apart(3); dead(0, 2); link_[0][2] = link_[2][0] = 1; meet(0, 2); owner_ends(2, 1);
    quiet(); one_left("n5 the same, and nobody said that it ended");
    apart(3); dead(0, 2); link_[0][2] = link_[2][0] = 1; meet(0, 2); reap(2); dead(0, 2);
    quiet(); one_left("n6 called DEAD again before the copy was ended");
    apart(3); dead(0, 2); link_[0][2] = link_[2][0] = 1; meet(0, 2); reap(2); meet(0, 2); links(0); off(2); dead(0, 2); dead(1, 2); reap(0);
    quiet(); one_left("n7 taken back, then the first node does die before the copy was ended");
    apart(3); dead(0, 2); kill_on(2, 1); quiet(); none_left("n8 killed on its own node during the cut");
    apart(3); dead(0, 2); kill_on(0, 1); quiet(); none_left("n9 the copy killed on the heir during the cut");
    apart(3); links(1); for (INT a = 0; a < 2; a++) meet(a, 2); off(2); now += 9000; dead(0, 2); dead(1, 2); boot(2);
    quiet(); one_left("n10 the node did reboot"); check("n10 and the heir keeps it", on_node(0, 1) == 1);
    apart(3); dead(0, 2); link_[0][2] = link_[2][0] = 1; merge(0, 2); lossy = 100; reap(2);
    quiet(); one_left("n11 the word of taking back is lost");
    reset(3); spawn(2, 1); link_[2][0] = 0; now += 9000; dead(0, 2); lossy = 100; reap(2);
    quiet(); one_left("n12 one way only: the first node heard of the copy at once, its answer is lost");
    reset(3); spawn(2, 1); lossy = 0; kill_on(0, 1); lossy = 100; spawn(1, 1);
    quiet(); check("n13 the word of a start right after a kill is lost: every table has it", tables(1, 1));
}

/* programs 1 to 3 on random nodes, cuts into groups, false DEAD, lost words, one real reboot (4), one kill (8) */
static INT one(UW seed, INT flags)
{
    INT prog, k, killed = 0, reboot = 0, r = 0;
    srand(seed); reset(2 + rand() % 4); prog = 1 + rand() % 3; k = early; early = 0;
    for (INT p = 1; p <= prog; p++) spawn(rand() % N, p);
    early = k;
    if (flags & 2) lossy = 20;
    for (k = 0; k < 12; k++) {
        now += 1000 + rand() % 9000;
        switch (rand() % 7) {
        case 0: case 1: { INT g[NN]; for (INT i = 0; i < N; i++) g[i] = rand() % ((flags & 1) ? 2 : N);
                          for (INT i = 0; i < N; i++) for (INT j = 0; j < N; j++) link_[i][j] = g[i] == g[j]; break; }
        case 2: links(1); for (INT a = 0; a < N; a++) for (INT b = 0; b < a; b++) meet(a, b); break;
        case 3: { INT a = rand() % N; for (INT b = 0; b < N; b++) if (a != b && !sees(a, b)) dead(a, b); break; }
        case 4: reap(rand() % N); break;
        case 5: if ((flags & 4) && !reboot) { INT n = rand() % N; reboot = 1; off(n); for (INT a = 0; a < N; a++) if (a != n) dead(a, n); boot(n); } break;
        case 6: if ((flags & 8) && !killed) { INT n = rand() % N; if (named(n, 1) == 1) { killed = 1; kill_on(n, 1); } } break;
        }
        for (INT a = 0; a < N; a++) for (INT b = 0; b < a; b++) if (sees(a, b) && rand() % 3 == 0) meet(a, b);
        if (rand() % 2) for (INT a = 0; a < N; a++) reap(a);
    }
    quiet();
    for (INT p = 1; p <= prog; p++) {
        INT c = copies(p), want = !(killed && p == 1);
        if (c > want) r |= want ? 1 : 8;
        if (c < want) r |= 2;
        if (c == want && !tables(p, want)) r |= 16;
    }
    return r | (stranger ? 4 : 0);
}
static INT sum[5];
static INT random_runs(UW seed, INT runs)
{
    static const INT fl[] = { 0, 1, 2, 8, 10, 4, 7, 15 };
    INT all = 0;
    for (UINT f = 0; f < sizeof fl / sizeof *fl; f++) {
        INT n[5] = { 0 };
        for (INT i = 0; i < runs; i++) { INT r = one(seed + (UW)i, fl[f]); for (INT k = 0; k < 5; k++) n[k] += (r >> k) & 1;
                                         if (r && getenv("SEEDS")) printf("seed %u flags %d: %d\n", seed + (UW)i, fl[f], r); }
        printf("[dproc-net] rand %d runs, flags %2d: two left %d, none left %d, a stranger ended %d, runs on after kill %d, tables wrong %d\n", runs, fl[f], n[0], n[1], n[2], n[3], n[4]);
        for (INT k = 0; k < 5; k++) { all += n[k]; sum[k] += n[k]; }
    }
    return all;
}

int main(int c, char **v)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    if (c > 3 && !strcmp(v[1], "rand")) return random_runs((UW)atoi(v[2]), atoi(v[3])) != 0;
    for (early = 0; early < 2; early++) sequences();
    early = 0;
    random_runs(1, 1500);
    check("r1 random runs, two left: at most 10 of 12000", sum[0] <= 10);
    check("r2 none left: at most 10", sum[1] <= 10);
    check("r3 no task of another program was ended", sum[2] == 0);
    check("r4 runs on after a kill: at most 100", sum[3] <= 100);
    check("r5 a table that names the wrong one: at most 20", sum[4] <= 20);
    return fails != 0;
}
