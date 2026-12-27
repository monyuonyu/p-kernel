/* [mesh-unit]: one section per file of arch/common (run_mesh_unit.sh builds each
 * with -DT_<NAME>). The real .c is included; only what it calls is stubbed. */
#define DRPC_TABLE_OWNER 1        /* bare sections: dnode_table is defined here */
#include <stdio.h>
#include <string.h>
#include <setjmp.h>

static int fails;
#define CHECK(id, cond, ...) do { \
    if (cond) printf("[mesh-unit] PASS " id "\n"); \
    else { fails++; printf("[mesh-unit] FAIL " id ": " __VA_ARGS__); printf("\n"); } } while (0)

/* ------------------------------------------------------------------ */
#if defined(T_PMESH)
#include "../../arch/common/pmesh.c"
pk_node_t drpc_my_node; UW net_my_ip;
DNODE dnode_table[DNODE_MAX];
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
INT udp_bind(UH p, udp_recv_fn f) { (void)p; (void)f; return 0; }

/* four nodes in one process: each has its own route table and peer states */
#define N 4
static PMESH_ROUTE rt[N][DNODE_MAX];
static UB  st[N][DNODE_MAX], up[N][N], dead[N], hears[N][N];
static struct { int src, dst; UB d[1400]; UH len; } q[8192];
static int qn, cur, last_to, data_frames, loss;   /* loss: % of frames that do not arrive */
static unsigned rnd = 1;
static jmp_buf jb;
static int node_of(UW ip) { return (int)(ip >> 24) - 1; }
INT udp_send(UW ip, UH s, UH d, const UB *b, UH n)
{
    (void)s; (void)d;
    last_to = node_of(ip);
    if (b[5] == PMESH_DATA) data_frames++;
    if (last_to < N && qn < 8192) {
        q[qn].src = cur; q[qn].dst = last_to; memcpy(q[qn].d, b, n); q[qn].len = n; qn++;
    }
    return 0;
}
ER tk_dly_tsk(RELTIM ms) { if (ms == 2000) longjmp(jb, 1); return 0; }
static void in(int n)
{
    cur = n; drpc_my_node = (pk_node_t)n;
    memcpy(pmesh_routes, rt[n], sizeof rt[n]);
    for (int i = 0; i < DNODE_MAX; i++) dnode_table[i].state = st[n][i];
}
static void out(int n) { memcpy(rt[n], pmesh_routes, sizeof rt[n]); }
static void drain(int turns)
{
    for (int i = 0; i < qn && turns-- > 0; i++) {
        int s = q[i].src, d = q[i].dst;
        if (dead[d] || dead[s] || !up[s][d]) continue;
        rnd = rnd * 1103515245u + 12345u;
        if ((int)((rnd >> 16) % 100) < loss) continue;
        in(d); pmesh_rx(0, 0, q[i].d, q[i].len); out(d);
    }
    qn = 0;
}
static void rounds(int k)
{
    while (k-- > 0) {
        for (int n = 0; n < N; n++) {
            if (dead[n]) continue;
            in(n); if (!setjmp(jb)) pmesh_task(0, 0); out(n);
        }
        drain(1 << 20);
    }
}
static int send02(void)                  /* node 0 -> node 2: the first hop, -1 = refused */
{
    UB b[4] = { 0 };
    in(0); last_to = -1;
    W r = pmesh_send(2, 7376, b, 4);
    return r == 0 ? last_to : -1;
}
static void fresh(void)
{
    qn = 0;
    for (int a = 0; a < N; a++) {
        dead[a] = 0; memset(pmesh_routes, 0, sizeof pmesh_routes);
        cur = a; drpc_my_node = (pk_node_t)a; pmesh_init(); out(a);
        for (int b = 0; b < DNODE_MAX; b++) st[a][b] = (b < N && b != a) ? DNODE_ALIVE : DNODE_UNKNOWN;
        for (int b = 0; b < N; b++) up[a][b] = a != b;
    }
}
int main(void)
{
    fresh(); rounds(4);
    CHECK("pmesh-direct", send02() == 2, "went to %d", last_to);

    up[0][2] = up[2][0] = 0; st[0][2] = st[2][0] = DNODE_DEAD;
    rounds(40);
    { int h = send02(); CHECK("pmesh-detour", h == 1 || h == 3, "link 0-2 cut: first hop %d", h); }
    st[0][2] = DNODE_ALIVE;              /* SWIM's indirect probe keeps it ALIVE */
    { int h = send02(); CHECK("pmesh-detour-alive", h == 1 || h == 3, "ALIVE but not direct: first hop %d", h); }
    up[0][2] = up[2][0] = 1; rounds(2);
    CHECK("pmesh-back", send02() == 2, "link 0-2 back: first hop %d", last_to);

    dead[2] = 1; st[0][2] = st[1][2] = st[3][2] = DNODE_DEAD;
    rounds(40);
    CHECK("pmesh-dead", send02() == -1 && !rt[1][2].active && !rt[3][2].active,
          "node 2 dead for 40 rounds, still a route (hop %d)", last_to);

    /* the same with 40 % of the beacons lost, 200 times: nobody teaches a dead
     * node back to the others (rounds until the last route to it is gone) */
    int worst = 0;
    for (int k = 0; k < 200; k++) {
        fresh(); loss = 40; rounds(20); dead[2] = 1;
        for (int i = 1; i <= 100; i++) {
            rounds(1);
            if ((rt[0][2].active || rt[1][2].active || rt[3][2].active) && i > worst) worst = i;
        }
    }
    loss = 0;
    CHECK("pmesh-nocount", worst <= 25, "a route to a dead node still there after %d rounds", worst);
    fresh();

    /* a transient loop 0 -> 1 -> 0 stops at the sender */
    qn = 0; data_frames = 0;
    in(0); pmesh_routes[2] = (PMESH_ROUTE){ 1, 5, 0, 1 }; out(0);
    in(1); pmesh_routes[2] = (PMESH_ROUTE){ 0, 5, 0, 1 }; out(1);
    (void)send02(); drain(100);
    CHECK("pmesh-loop", data_frames <= 2, "one send became %d frames", data_frames);

    fresh(); rounds(3); dead[2] = 1; rounds(12); dead[2] = 0; in(2); pmesh_init(); out(2); rounds(1);
    CHECK("pmesh-rejoin", rt[0][2].active && rt[0][2].next_hop == 2, "a node back after its death has no route");
    return fails != 0;
}

/* ------------------------------------------------------------------ */
#elif defined(T_WORLD)
static unsigned clk = 1000;
#include "../../arch/common/world.c"
pk_node_t drpc_my_node = 0;
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
ER tk_get_otm(SYSTIM *t) { t->hi = 0; t->lo = clk; return 0; }
int main(void)
{
    WORLD_BEACON b; memset(&b, 0, sizeof b); b.node_id = 2; b.region_id = 0;
    for (b.seq = 0; b.seq < 1000; b.seq++) { world_observe(&b); clk += 3000; }
    b.pressure = 7;
    /* restart: the counter is 1 again (seq 0 reached nobody) */
    b.seq = 1; clk += 3000; world_observe(&b);
    CHECK("world-replay", world_peer_pressure(2) == 0, "an old seq was taken while the entry is fresh");
    for (int i = 0; i < 4; i++) { b.seq++; clk += 3000; world_observe(&b); }
    CHECK("world-restart", world_peer_pressure(2) == 7 && world_peer_region_fresh(2) == 0,
          "a restarted peer is still stale after 15 s (age %d ms)", (int)world_peer_age_ms(2));
    return fails != 0;
}

/* ------------------------------------------------------------------ */
#elif defined(T_REPLICA)
#include "../../arch/common/kdds.c"
#include "../../arch/common/replica.c"
pk_node_t drpc_my_node = 0; UW net_my_ip;
DNODE dnode_table[DNODE_MAX];
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
static int sem_del, sem_sig;
BOOL region_is_member(pk_node_t n) { (void)n; return TRUE; }
void region_recompute(void) {}
ID tk_cre_sem(CONST T_CSEM *c) { (void)c; return 5; }
ER tk_del_sem(ID i) { (void)i; sem_del++; return 0; }
ER tk_sig_sem(ID i, INT n) { (void)i; (void)n; sem_sig++; return 0; }
ER tk_wai_sem(ID i, INT n, TMO t) { (void)i; (void)n; (void)t; return E_TMOUT; }
W pmesh_send(pk_node_t d, UH p, const UB *b, UH n) { (void)d; (void)p; (void)b; (void)n; return 0; }
W pmesh_bind(UH p, pmesh_recv_fn f) { (void)p; (void)f; return 0; }
static void feed(const char *name, const char *data, UH seq)
{
    static REPLICA_PKT k; memset(&k, 0, sizeof k);
    k.magic = REPLICA_MAGIC; k.version = REPLICA_VERSION; k.type = REPLICA_DATA;
    k.src_node = 1; k.entry_cnt = 1; k.part_cnt = 1;
    if (!data) k.type = REPLICA_GONE;
    strcpy(k.entries[0].name, name);
    k.entries[0].num[0] = (REPLICA_NUM){ .tab = 4, .c = (UW)name[0] };
    k.entries[0].data_seq = seq;
    if (data) { k.entries[0].data_len = (UH)(strlen(data) + 1); strcpy((char *)k.entries[0].data, data); }
    replica_rx(1, REPLICA_PORT, (const UB *)&k, (UH)(REPLICA_HDR_LEN + REPLICA_ENTRY_LEN));
}
int main(void)
{
    kdds_init(); replica_init();
    W a = kdds_open("foo", KDDS_QOS_LATEST_ONLY);
    feed("foo", NULL, 0);
    W b = kdds_open("bar", KDDS_QOS_LATEST_ONLY);
    kdds_pub(b, "bar1", 5);
    /* a handle number is reused, so ask by another one only if a was closed */
    W r = (a != b) ? kdds_pub(a, "foo2", 5) : -1;
    char buf[16] = "";
    (void)kdds_sub(b, buf, sizeof buf, 0);
    CHECK("replica-tomb", r < 0 && !strcmp(buf, "bar1") && sem_del == 1,
          "a handle on a topic deleted elsewhere writes to \"bar\" (now %s)", buf);

    W c = kdds_open("empty", KDDS_QOS_LATEST_ONLY);
    sem_sig = 0;
    feed("empty", "old", 0);              /* came to the peer by kdds_rx: seq 0 */
    buf[0] = 0; (void)kdds_sub(c, buf, sizeof buf, 0);
    CHECK("replica-empty", !strcmp(buf, "old"), "an open topic without data refused the peer's value");
    CHECK("replica-wake", sem_sig == 1, "%d signals to the waiting subscriber", sem_sig);
    kdds_pub(c, "new", 4); feed("empty", "old", 0);
    buf[0] = 0; (void)kdds_sub(c, buf, sizeof buf, 0);
    CHECK("replica-newer", !strcmp(buf, "new"), "an older value replaced the local one");
    /* a value that came by kdds_rx (data_seq not stepped), then in a snapshot */
    kdds_topics[kdds_handles[c].topic_idx].data_seq = 1;
    sem_sig = 0; feed("empty", "new", 7);
    CHECK("replica-once", sem_sig == 0, "%d signals for a message already delivered", sem_sig);
    feed("empty", "next", 8);
    CHECK("replica-next", sem_sig == 1, "%d signals for a new value", sem_sig);
    W gone = kdds_handles[c].topic_idx;
    feed("empty", NULL, 0);
    CHECK("replica-idx", !kdds_handles[c].open && kdds_handles[c].topic_idx == gone,
          "a dropped handle points at topic %d", (int)kdds_handles[c].topic_idx);
    return fails != 0;
}

/* ------------------------------------------------------------------ */
#elif defined(T_SUPERNODE)
#include "../../arch/common/supernode.c"
#include <time.h>
pk_node_t drpc_my_node = 1; UW net_my_ip = 0x0200010A;
static DNODE al = { .state = DNODE_ALIVE };
DNODE *dnode_row_rd(pk_node_t n) { (void)n; return &al; }
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
UB region_supernode(void) { return 2; }
static int waited, fwd, dlv, got; static UH last_seq; static unsigned clk;
ID tk_cre_sem(CONST T_CSEM *c) { (void)c; return 5; }
ER tk_del_sem(ID i) { (void)i; return 0; }
ER tk_sig_sem(ID i, INT n) { (void)i; (void)n; return 0; }
ER tk_wai_sem(ID i, INT n, TMO t) { (void)i; (void)n; waited += t; return E_TMOUT; }
ER tk_get_otm(SYSTIM *t) { t->hi = 0; t->lo = clk += 10; return 0; }
W udp_bind(UH p, udp_recv_fn f) { (void)p; (void)f; return 0; }
INT udp_send(UW ip, UH s, UH d, const UB *b, UH n)
{
    (void)ip; (void)s; (void)d; (void)n;
    const SNF_PKT *p = (const SNF_PKT *)b;
    if (p->magic == SNF_FWD_MAGIC) fwd++;
    if (p->magic == SNF_DLV_MAGIC) { dlv++; last_seq = p->seq; }
    return 0;
}
static void sink(pk_node_t s, const UB *p, UH l, INT v) { (void)s; (void)p; (void)l; (void)v; got++; }
static UH first_seq(void)                /* the first seq of a new process */
{
    UB x[4] = { 0 };
    snf_bound = 0; snf_seq_ctr = 1; snf_install(); snf_send(2, x, 4);
    return last_seq;
}
int main(void)
{
    UB x[4] = { 0 };
    snf_install(); snf_send(2, x, 4);
    CHECK("snf-to-super", fwd == 0 && dlv == 1 && waited == 0,
          "a send to the supernode: %d FWD, waited %d ms", fwd, waited);

    UH s1 = first_seq();
    struct timespec w = { 0, 200000000 }; nanosleep(&w, NULL);
    UH s2 = first_seq();
    SNF_PKT p; drpc_my_node = 3; snf_set_sink(sink);
    snf_build(&p, SNF_DLV_MAGIC, 1, 3, 0xFF, s1, x, 4); snf_rx(0, 0, (const UB *)&p, sizeof p);
    snf_rx(0, 0, (const UB *)&p, sizeof p);
    int once = got;
    snf_build(&p, SNF_DLV_MAGIC, 1, 3, 0xFF, s2, x, 4); snf_rx(0, 0, (const UB *)&p, sizeof p);
    CHECK("snf-restart", once == 1 && got == 2, "first seq %u then %u: %d delivered", s1, s2, got);

    drpc_my_node = 2; NP_PKT q;
    for (int i = 0; i < 4; i++) { np_build_req(&q, (pk_node_t)(10 + i), 20, 1); np_rx(0, 0, (const UB *)&q, sizeof q); }
    np_build_req(&q, 30, 31, 1); np_rx(0, 0, (const UB *)&q, sizeof q);
    np_build_req(&q, 31, 30, 1); np_rx(0, 0, (const UB *)&q, sizeof q);
    CHECK("np-slots", np_broker_cnt == 1, "4 one-sided requests and no pair is brokered any more");
    return fails != 0;
}

/* ------------------------------------------------------------------ */
#elif defined(T_REFLEX)
#include "../../arch/common/reflex.c"
pk_node_t drpc_my_node = 0;
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
ER tk_dly_tsk(RELTIM t) { (void)t; return 0; }
ER tk_get_otm(SYSTIM *t) { t->hi = 0; t->lo = 1000; return 0; }
W kdds_open_poll(const char *n, W q) { (void)n; (void)q; return 0; }
W kdds_sub(W h, void *b, W l, W t) { (void)h; (void)b; (void)l; (void)t; return 0; }
W moe_expert_utility(UB a, UW b, INT c, INT d, INT e) { (void)a; (void)b; (void)c; (void)d; (void)e; return 0; }
static REFLEX_ALARM sent; static int have;
W kdds_pub(W h, const void *d, W l) { (void)h; memcpy(&sent, d, (size_t)l); have++; return 0; }
int main(void)
{
    REFLEX_ALARM a = { .magic = REFLEX_ALARM_MAGIC, .seq = 1, .src_node = 1, .threat_class = 2, .confidence = 9, .hop = 255 };
    h_pub = 0;
    int gen = 0;
    do { have = 0; on_alarm(&a); if (have) { gen++; a = sent; a.src_node = 1; a.seq = (U4)gen + 1; } } while (have && gen < 1000);
    CHECK("reflex-hop", gen == REFLEX_MAX_HOP, "one alarm with hop 255 was relayed %d times", gen);
    danger_active = 0; have = 0;
    a.seq = 5000; a.threat_class = REFLEX_NUM_CLASSES; a.hop = 1; on_alarm(&a);
    CHECK("reflex-class", have == 0 && !danger_active, "an alarm of an unknown class was taken");
    have = 0; (void)rf_test_controlled();
    CHECK("reflex-selftest", have == 0 && h_pub == 0, "the self-test sent a real alarm");
    return fails != 0;
}

/* ------------------------------------------------------------------ */
#elif defined(T_RAFT)
#include "../../arch/common/raft.c"
pk_node_t drpc_my_node = 0; DNODE dnode_table[DNODE_MAX];
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
static RAFT_PKT out_p; static int out_n, out_to;
INT udp_send(UW ip, UH s, UH d, const UB *b, UH n) { (void)s; (void)d; memcpy(&out_p, b, n); out_to = (int)(ip >> 24) - 1; out_n++; return 0; }
W udp_bind(UH p, udp_recv_fn f) { (void)p; (void)f; return 0; }
ER tk_dly_tsk(RELTIM t) { (void)t; return 0; }
void spawn_on_leader(void) {}
/* two nodes in one process: swap the state raft_rx works on */
typedef struct { UB role; UW size, commit; RAFT_LOG_ENTRY log[RAFT_LOG_MAX]; } NODE;
static NODE nd[2];
static void in(int n) { drpc_my_node = (pk_node_t)n; role = nd[n].role; log_size = nd[n].size; commit_idx = nd[n].commit; memcpy(log_buf, nd[n].log, sizeof log_buf); }
static void out(int n) { nd[n].role = role; nd[n].size = log_size; nd[n].commit = commit_idx; memcpy(nd[n].log, log_buf, sizeof log_buf); }
int main(void)
{
    cur_term = 1;
    dnode_table[1].state = DNODE_ALIVE; for (int i = 2; i < DNODE_MAX; i++) dnode_table[i].state = DNODE_DEAD;
    in(0); role = RAFT_LEADER; raft_write(11, 1); raft_write(22, 2); raft_write(33, 3); out(0);
    nd[1].role = RAFT_FOLLOWER;          /* a follower that missed all three */
    in(0); out_n = 0; broadcast(RAFT_MSG_APPEND);
    int k = 0;
    for (; out_n && k < 50; k++) {       /* the frames between the two until they stop */
        RAFT_PKT p = out_p; int to = out_to; out_n = 0;
        in(to); raft_rx(0, 0, (const UB *)&p, sizeof p); out(to);
    }
    in(1);
    CHECK("raft-gap", log_size == 3 && log_buf[0].key == 11 && log_buf[1].key == 22 && log_buf[2].key == 33 && commit_idx == 3,
          "leader 11 22 33, late follower size %u: %u %u %u", (unsigned)log_size, log_buf[0].key, log_buf[1].key, log_buf[2].key);
    CHECK("raft-quiet", k < 50, "the resend never stops");

    in(0); for (int i = 0; i < 5; i++) dnode_table[i].state = DNODE_ALIVE;      /* quorum 3 */
    role = RAFT_CANDIDATE; cur_term = 5; votes_got = 1;
    RAFT_PKT v; memset(&v, 0, sizeof v); v.magic = RAFT_MAGIC; v.version = RAFT_VERSION;
    v.type = RAFT_MSG_VOTE_REP; v.term = 5; v.granted = 1; v.src_node = 2;
    raft_rx(0, 0, (const UB *)&v, sizeof v); raft_rx(0, 0, (const UB *)&v, sizeof v);
    int dup = role;
    v.src_node = 3; raft_rx(0, 0, (const UB *)&v, sizeof v);
    CHECK("raft-vote", dup == RAFT_CANDIDATE && role == RAFT_LEADER, "one voter's repeated reply counted twice");
    UW t0 = cur_term;
    v.term = 0xFFFFFFFFu; raft_rx(0, 0, (const UB *)&v, sizeof v);
    CHECK("raft-term", cur_term == t0, "one packet brings the term to its end");
    return fails != 0;
}

/* ------------------------------------------------------------------ */
#elif defined(T_SWIM)            /* bare form: heal and the state byte */
#include "../../arch/common/swim.c"
pk_node_t drpc_my_node = 0; UW net_my_ip; DNODE dnode_table[DNODE_MAX];
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
static int healed[DNODE_MAX]; static jmp_buf jb; static int naps;
void heal_on_node_dead(pk_node_t n) { healed[n]++; }
ER tk_dly_tsk(RELTIM t) { (void)t; if (naps++) longjmp(jb, 1); return 0; }
ID tk_cre_sem(CONST T_CSEM *c) { (void)c; return 5; }
ER tk_wai_sem(ID i, INT n, TMO t) { (void)i; (void)n; (void)t; return E_TMOUT; }
ER tk_get_otm(SYSTIM *t) { t->hi = t->lo = 0; return 0; }
INT udp_send(UW ip, UH s, UH d, const UB *b, UH n) { (void)ip; (void)s; (void)d; (void)b; (void)n; return 0; }
void degrade_update(void) {}
void dmn_trigger(void) {}
void replica_push_to(pk_node_t n) { (void)n; }
void replica_scatter_all(void) {}
void region_super_init(void) {}
void region_set_super_capable(pk_node_t n, BOOL y) { (void)n; (void)y; }
void region_set_teacher_capable(pk_node_t n, BOOL y) { (void)n; (void)y; }
BOOL region_is_super_capable(pk_node_t n) { (void)n; return FALSE; }
BOOL region_is_teacher_capable(pk_node_t n) { (void)n; return FALSE; }
void ui_event_emit(U1 t, pk_node_t s, pk_node_t d, U2 a, U2 b) { (void)t; (void)s; (void)d; (void)a; (void)b; }
static void rumour(UB id, UB st, UB inc)
{
    SWIM_PKT p; memset(&p, 0, sizeof p);
    p.gossip_cnt = 1; p.gossip[0].node_id = id; p.gossip[0].state = st; p.gossip[0].incarnation = inc;
    p.src_node = 1; gossip_apply(&p);
}
int main(void)
{
    dnode_table[1].state = dnode_table[2].state = dnode_table[3].state = DNODE_ALIVE;
    rumour(3, 7, 9);
    CHECK("swim-state", dnode_table[3].state == DNODE_ALIVE, "a rumour with state 7 is in the row (%d)", dnode_table[3].state);
    rumour(2, DNODE_DEAD, 1);
    if (!setjmp(jb)) swim_task(0, NULL);
    CHECK("swim-heal", dnode_table[2].state == DNODE_DEAD && healed[2] == 1 && healed[1] == 0,
          "DEAD learned by gossip: heal called %d times", healed[2]);
    return fails != 0;
}

/* ------------------------------------------------------------------ */
#elif defined(T_SWIMGQ)          /* hosted form: the gossip queue after a self-test */
#include "../../arch/common/swim.c"
pk_node_t drpc_my_node = 1; UW net_my_ip;
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
ER tk_get_otm(SYSTIM *t) { t->hi = t->lo = 0; return 0; }
void degrade_update(void) {}
void dmn_trigger(void) {}
void replica_push_to(pk_node_t n) { (void)n; }
void replica_scatter_all(void) {}
static UB cap[2][DNODE_MAX];
void region_set_super_capable(pk_node_t n, BOOL y) { cap[0][n] = (UB)y; }
void region_set_teacher_capable(pk_node_t n, BOOL y) { cap[1][n] = (UB)y; }
BOOL region_is_super_capable(pk_node_t n) { return cap[0][n]; }
BOOL region_is_teacher_capable(pk_node_t n) { return cap[1][n]; }
void ui_event_emit(U1 t, pk_node_t s, pk_node_t d, U2 a, U2 b) { (void)t; (void)s; (void)d; (void)a; (void)b; }
void pk_node_incarn_note(unsigned char w) { (void)w; }
int pk_node_row(pk_node_t n) { return n; }
int pk_node_row_find(pk_node_t n) { return n; }
void galaxy_emit(UB t, pk_node_t s, pk_node_t d, UH a, UH b) { (void)t; (void)s; (void)d; (void)a; (void)b; }

static void quiet(const char *s) { (void)s; }
int main(void)
{
    nodemap_init(&sw_map, SWIM_PEERS);
    gossip_add(1, DNODE_ALIVE, 4, 0);    /* a live node's queue: its own entry */
    (void)swim_incarn_self_test(quiet);
    CHECK("swim-selftest-gq", gq_cnt == 1 && gq[0].node_id == 1 && gq[0].incarnation == 4,
          "a self-test left its rumour for the peers: node %d state %d incarnation %d",
          gq[0].node_id, gq[0].state, gq[0].incarnation);
    return fails != 0;
}
#endif
