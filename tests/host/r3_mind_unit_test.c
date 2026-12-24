/*
 * r3_mind_unit_test.c — the mind's teach receive, its files and the peer's
 * weight chunks (arch/common/r3_incontext.c is included whole; the network,
 * the store and the tk_* calls below are stand-ins).
 * A stand-in that is missing is left unresolved by the link: only what these
 * tests reach is here. Run: tests/host/run_r3_mind_unit.sh
 */
#include "../../arch/common/r3_incontext.c"
#include <stdio.h>
#include <string.h>
#include <setjmp.h>
#include "../../relay/sha256.h"

pk_node_t drpc_my_node = 2;

/* ---- the kernel ---- */
static int gate_held;
static jmp_buf net_out; static int net_run;    /* mind_net_task leaves at its first idle tick */
static void (*on_delay)(void);
void pk_nosw_enter(void) { }
void pk_nosw_leave(void) { }
ID   tk_cre_sem(const T_CSEM *c) { (void)c; return 1; }
ER   tk_wai_sem(ID s, INT n, TMO t) { (void)s; (void)n; (void)t; gate_held++; return E_OK; }
ER   tk_sig_sem(ID s, INT n) { (void)s; (void)n; gate_held--; return E_OK; }
ER   tk_dly_tsk(RELTIM t)
{
    (void)t;
    if (net_run && !mt_inj_have && --net_run == 0) longjmp(net_out, 1);
    if (on_delay) on_delay();
    return E_OK;
}
ER   tk_get_otm(SYSTIM *t) { memset(t, 0, sizeof *t); return E_OK; }
ER   tk_ref_tsk(ID t, T_RTSK *r) { (void)t; (void)r; return E_ID; }
ER   tk_chg_pri(ID t, PRI p) { (void)t; (void)p; return E_OK; }
ER   tk_rot_rdq(PRI p) { (void)p; return E_OK; }
static char out[1 << 16]; static size_t outn;
INT  tm_putstring(const UB *s)
{
    size_t n = strlen((const char *)s);
    if (outn + n + 1 < sizeof out) { memcpy(out + outn, s, n + 1); outn += n; }
    return 0;
}

/* ---- the store ---- */
static struct { const char *n; unsigned char b[1 << 17]; int len, writes; } files[4];
static int fidx(const char *f)
{
    int i = 0;
    while (files[i].n && strcmp(files[i].n, f)) i++;
    files[i].n = f; return i;
}
int pfs_dur_active(void) { return 1; }
int pfs_dur_write(const char *f, const void *d, unsigned n)
{ int i = fidx(f); memcpy(files[i].b, d, n); files[i].len = (int)n; files[i].writes++; return 0; }
int pfs_dur_read(const char *f, void *b, unsigned max)
{
    int i = fidx(f);
    if (!files[i].len) return -1;
    int n = files[i].len < (int)max ? files[i].len : (int)max;
    memcpy(b, files[i].b, (size_t)n); return n;
}
void pfs_id_compute(const void *b, UW n, U1 id[PFS_ID_LEN]) { sha256(b, n, id); }
/* a peer's blocks: chunk c has id {c, ..}; peer_n[c] is the n it claims */
static UW peer_n[N_WCHUNK];
INT  pfs_has(const U1 id[PFS_ID_LEN]) { (void)id; return 1; }
void pfs_repl_want(const U1 id[PFS_ID_LEN]) { (void)id; }
INT  pfs_get(const U1 id[PFS_ID_LEN], void *b, UW max)
{
    static union { MW_MANIFEST m; MW_CHUNK c; } u;
    memset(&u, 0, sizeof u);
    if (id[0] == 0xAA) {
        u.m.magic = MW_MAGIC; u.m.epoch = 7; u.m.n_floats = R_NP; u.m.n_chunks = N_WCHUNK; u.m.origin = 1;
        for (int c = 0; c < N_WCHUNK; c++) u.m.chunk[c][0] = (U1)c;
        memcpy(b, &u, sizeof u.m); return (INT)sizeof u.m;
    }
    u.c.magic = MW_MAGIC; u.c.idx = id[0]; u.c.n = (UH)peer_n[id[0]];
    for (UW i = 0; i < W_FLOATS_PER_CHUNK; i++) u.c.w[i] = 1.0f;
    memcpy(b, &u, max < sizeof u.c ? max : sizeof u.c); return (INT)sizeof u.c;
}

/* ---- the rest of the node ---- */
static int refuse_revise;
INT  conscience_check(UB site, const CONS_QUERY *q)
{ (void)q; return refuse_revise && site == CONS_SITE_REVISE ? CONS_REFUSE : CONS_ALLOW; }
const char *conscience_on_refuse(UB s, INT v) { (void)s; (void)v; return ""; }
UW   conscience_refuses(UB s) { (void)s; return 0; }
W    kdds_open_poll(const char *n, W q) { (void)n; (void)q; return 1; }
W    kdds_open_poll_scoped(const char *n, W q, W s) { (void)n; (void)q; (void)s; return 1; }
W    kdds_pub(W h, const void *d, W n) { (void)h; (void)d; return n; }
UW   kdds_pub_fanout(void) { return 1; }
W    kdds_sub(W h, void *b, W n, TMO t) { (void)h; (void)b; (void)n; (void)t; return 0; }
W    kdds_sub_next(W h, void *b, W n) { (void)h; (void)b; (void)n; return 0; }
void kdds_n4_tick(void) { }
pk_node_t region_id(void) { return 0; }
void swarm_stop_net_tick(void (*o)(const char *)) { (void)o; }
INT  swarm_stop_is_stopped(void) { return 0; }
UB   world_self_state(void) { return 0; }
void dmn_trigger(void) { }
UW   dmn_r3_rounds(void) { return 0; }
void galaxy_emit(UB t, pk_node_t s, pk_node_t d, UH a, UH b) { (void)t; (void)s; (void)d; (void)a; (void)b; }
void ark_prov_record(U4 s, U1 k, U1 v, U1 src) { (void)s; (void)k; (void)v; (void)src; }
void ark_prov_head_id(U1 id[PFS_ID_LEN]) { memset(id, 1, PFS_ID_LEN); }
void ark_teach_src_set(U1 s) { (void)s; }
U1   ark_teach_src_get(void) { return 0; }
int  pk_node_row(pk_node_t id) { return id < DNODE_MAX ? (int)id : -1; }
int  pk_node_row_find(pk_node_t id) { return pk_node_row(id); }
pk_node_t pk_node_of_row(int r) { return (pk_node_t)r; }
int  pk_node_row_on_reuse(pk_node_row_clear_fn f) { (void)f; return 0; }
/* the network's arithmetic does not matter here: all outputs stay as they are */
float dt_relu(float x) { return x; }
float dt_sqrt(float x) { return x; }
float dtr_logf(float x) { return x; }
void dt_linear(const float *W, const float *b, const float *x, float *y, INT i, INT o)
{ (void)W; (void)b; (void)x; (void)i; for (INT k = 0; k < o; k++) y[k] = 0.0f; }
void dt_softmax(float *x, INT n) { (void)x; (void)n; }
void dtr_ln_fwd_cache(const float *x, const float *g, const float *b, float *y, float *xh, float *istd, INT n)
{ (void)x; (void)g; (void)b; for (INT i = 0; i < n; i++) y[i] = xh[i] = 0.0f; *istd = 1.0f; }
void dtr_ln_bwd(const float *dy, const float *xh, float istd, const float *g, float *gg, float *gb, float *dx, INT n)
{ (void)dy; (void)xh; (void)istd; (void)g; (void)gg; (void)gb; for (INT i = 0; i < n; i++) dx[i] = 0.0f; }

static int fails;
static void check(const char *what, int ok)
{
    printf("[mind-unit] %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) fails++;
}

/* one mind/teach packet as if node org had sent it, through mind_net_task */
static void teach_from(pk_node_t org, UW stamp, int k, int v)
{
    memset(&mt_inj_pkt, 0, sizeof mt_inj_pkt);
    mt_inj_pkt.magic = MT_MAGIC; mt_inj_pkt.fact_seq = stamp; mt_inj_pkt.origin_node = (U1)org;
    mt_inj_pkt.key = (U1)k; mt_inj_pkt.val = (U1)v; mt_inj_pkt.wire_ver = MT_WIRE_VER_VOCAB;
    mt_vocab_fp_fill(mt_inj_pkt.vocab_fp);
    mt_inj_have = 1; net_run = 1;
    if (!setjmp(net_out)) mind_net_task(0, 0);
    net_run = 0; gate_held = 0;
}
static int held(int k)
{
    INT b, fi = m_find_key(k, &b);
    return fi < 0 ? -1 : r3_fq[fi].val[b];
}
static void fresh(void)
{
    memset(r3_fq, 0, sizeof r3_fq); s_fq_reset(); memset(mc_rstamp, 0, sizeof mc_rstamp);
    memset(mt_last_seq, 0, sizeof mt_last_seq); memset(mc_hist, 0, sizeof mc_hist); mc_next = mc_dropped = 0;
    memset(files, 0, sizeof files); r3_fq_have_last = 0; r3_wp_have_last = 0;
    m_ready = 1; refuse_revise = 0; on_delay = 0; gate_held = 0; outn = 0; out[0] = 0;
}
static int recs(int heard)
{
    int n = 0;
    for (int i = 0; i < MC_MAX; i++) n += mc_hist[i].used && (mc_hist[i].heard_from != 0xFF) == heard;
    return n;
}

static void t_chunk(void)
{
    mw_ann_have[1] = 1; memset(mw_ann_man[1], 0xAA, PFS_ID_LEN);
    for (int c = 0; c < N_WCHUNK; c++) peer_n[c] = W_FLOATS_PER_CHUNK;
    peer_n[N_WCHUNK - 1] = R_NP - (N_WCHUNK - 1) * W_FLOATS_PER_CHUNK;
    check("a peer's whole set of weight chunks is taken", mw_fetch_peer(1) == 7 && mw_peer[R_NP - 1] == 1.0f);
    peer_n[0]--; peer_n[N_WCHUNK - 1]++;
    check("a chunk of another length is refused", mw_fetch_peer(1) == -1);
    peer_n[0] = 65535;                  /* read past mw_chunk.w, write past mw_peer */
    check("a chunk that claims 65535 floats is refused", mw_fetch_peer(1) == -1);
}

static void t_boot(void)
{
    fresh();
    teach_from(1, 5, 0, 3); teach_from(1, 6, 1, 4);
    r3_fq[0].state = R3F_RETAINED; r3_fq[0].rounds_done = R3_SLEEPS_PER_FACT; r3_fq[1].rounds_done = 7;
    (void)r3_fq_persist();
    memset(r3_fq, 0, sizeof r3_fq); r3_fq_n = 0; m_ready = 0;
    (void)r3_weights_restore_or_pretrain();
    check("facts restored without weights sleep from the start",
          r3_fq_n == 2 && r3_fq[0].state == R3F_PENDING && r3_fq[0].rounds_done == 0 && r3_fq[1].rounds_done == 0);
    (void)r3_consolidate_idle_round();
    check("the first idle round builds the substrate, not a round on zero weights",
          m_ready && r3_fq[0].rounds_done == 0);
    (void)r3_consolidate_idle_round();
    check("the next idle round trains", r3_fq[0].rounds_done == 1);
    check("the gate is left free", gate_held == 0);
    check("rounds count again after a restore with weights",
          r3_weights_persist() == 1 && r3_fq_persist() >= 0 && r3_weights_restore_or_pretrain() == 1
          && r3_fq[0].rounds_done == 0);
}

static void t_stamp(void)
{
    pk_node_t o;
    fresh();
    teach_from(1, 5, 0, 3);
    check("a remote teach is held", held(0) == 3 && mc_stamp_of(r3_fq[0].seq, &o) == 5);
    memset(r3_fq, 0, sizeof r3_fq); r3_fq_n = 0; r3_fq_seq = 0;
    memset(mc_rstamp, 0, sizeof mc_rstamp); m_prov_tables_clear(); memset(mt_last_seq, 0, sizeof mt_last_seq);
    check("the record is restored", r3_fq_restore() == 1 && held(0) == 3);
    check("the teacher's stamp is restored with it", mc_stamp_of(r3_fq[0].seq, &o) == 5 && o == 1);
    teach_from(1, 6, 0, 4);
    check("the teacher's next correction wins after a restart", held(0) == 4);
#ifdef R3_FQ_VER_V1
    /* a file of version 1: the same without the stamps at the end */
    int f = fidx(R3_FQ_FILE); R3_FQ_HDR *h = (R3_FQ_HDR *)files[f].b;
    files[f].len = (int)(sizeof *h + R3_FQ_BODY_V1); h->version = 1;
    sha256(h + 1, R3_FQ_BODY_V1, h->payload_id);
    r3_fq_n = 0;
    check("a mind.fq of version 1 is still read", r3_fq_restore() == 1 && held(0) == 4);
    files[f].len--; r3_fq_n = 0;
    check("a cut one is refused", r3_fq_restore() == 0 && r3_fq_n == 0);
#endif
}

static void t_full(void)
{
    fresh();
    for (int i = 0; i < 5; i++) teach_from(1, (UW)(10 + i), i, 3);
    check("a fifth fact finds no room", r3_fq_n == 4 && held(4) == -1);
    teach_from(1, 14, 4, 3);
    for (int i = 0; i < 4; i++) r3_fq[i].state = R3F_RETAINED;
    teach_from(1, 14, 4, 3);
    check("the same packet is taken once there is room", held(4) == 3);
    teach_from(1, 14, 4, 5);
    check("an acted seq is still acted on once", held(4) == 3);
}

static void t_refused(void)
{
    fresh();
    teach_from(1, 5, 0, 3); teach_from(1, 6, 0, 4);
    check("a revision is in the history", recs(0) == 1 && mc_hist[0].v_lost == 3 && mc_hist[0].v_now == 4
          && mc_hist[0].lost_stamp == 5 && mc_hist[0].now_stamp == 6 && mc_hist[0].lost_by == 1);
    refuse_revise = 1;
    teach_from(1, 7, 0, 5);
    m_teach_why((const UB *)"0 6", (const UB *)"0 6" + 3, MC_WHY_TEACH);
    check("a revision the conscience refused is not", recs(0) == 1 && held(0) == 4);
}

static void t_clock(void)
{
    fresh();
    teach_from(1, 0xFFFFFFFFu, 0, 3);
    check("a stamp at the end of the clock is refused", r3_fq_seq < 100 && held(0) == -1);
    teach_from(1, 1000, 0, 3);
    check("an ordinary jump is taken", held(0) == 3 && r3_fq_seq > 1000);
    fresh();
    for (UW i = 1; i <= 4; i++) teach_from(1, i * 0x3FFFFFFFu, (int)i & 1, 3);
    check("four packets do not climb to the end of the clock", r3_fq_seq < 0x01000000u);
}

static void t_token(void)
{
    const char *t[] = { "4294967296", "18446744073709551616", "999999999999999999999999999999999999999" };
    INT id = -1, bad = 0;
    for (int i = 0; i < 3; i++) {
        const UB *p = (const UB *)t[i];
        if (m_resolve_token(&p, p + strlen(t[i]), 1, &id) != -1) bad++;
    }
    const UB *p = (const UB *)"15";
    check("a long number is no key id", !bad);
    check("15 is", m_resolve_token(&p, p + 2, 1, &id) == 1 && id == 15);
}

static void t_heard(void)
{
    fresh();
    for (UB i = 0; i < 5; i++) mc_add(i, 1, MC_SRC_LOCAL, 2, 1, R3F_RETAINED, 10, i + 1u, 0, 2, MC_SRC_LOCAL, 2, 10u + i, 0xFF);
    int w = 0;
    for (int lap = 0; lap < 6; lap++) {
        if (lap == 5) w = files[fidx(MC_FILE)].writes;
        for (UB i = 0; i < 6; i++)
            mc_add((UB)(8 + i), 1, MC_SRC_REMOTE, 1, 1, R3F_RETAINED, 10, 1, 0, 2, MC_SRC_REMOTE, 1, 20u + i, 1);
    }
    check("records heard from a peer do not push out this node's own", recs(0) == 5 && recs(1) == 3);
    check("the same ones again write nothing", files[fidx(MC_FILE)].writes == w);
    int order = 1; UW last = 0;
    for (UW j = 0; j < MC_MAX; j++) {
        MC_REC *r = &mc_hist[(mc_next + j) % MC_MAX];
        if (r->now_stamp < last) order = 0;
        last = r->now_stamp;
    }
    check("the ring stays oldest first, the newest heard ones kept", order && last == 25);
}

static int first_wait_held;
static void slept(void)                 /* during the first delay of the verb */
{
    if (first_wait_held < 0) first_wait_held = gate_held;
    for (int i = 0; i < r3_fq_n; i++) r3_fq[i].state = R3F_RETAINED;
}
static void t_wait(void)
{
    fresh();
    teach_from(1, 5, 0, 3);
    first_wait_held = -1; on_delay = slept;
    mind_cmd((const UB *)"wait 4", 6);
    check("mind wait drains", strstr(out, "wait: drained") != 0);
    check("mind wait does not hold the gate while it waits", first_wait_held == 0 && gate_held == 0);
}

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    t_boot(); t_stamp(); t_full(); t_refused(); t_clock(); t_token(); t_heard(); t_wait(); t_chunk();
    printf(fails ? "[mind-unit] FAIL (%d)\n" : "[mind-unit] ALL PASS\n", fails);
    return fails != 0;
}
