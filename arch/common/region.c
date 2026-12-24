/*
 *  region.c
 *  Regions — 遅延クラスタによる脳の領域分割 (R0)
 *
 *  設計: docs/architecture/20-architecture/regions.md
 *  詳細は region.h を参照。
 */

#include "region.h"
#include "swim.h"     /* swim_rtt_ms() */
#include "pk_node_row.h"  /* N2b: tables by row */
#include "kernel.h"
#include "pk_nosw.h"      /* region_recompute, and the rowclr self-test */

IMPORT void sio_send_frame(const UB *buf, INT size);

/* ------------------------------------------------------------------ */
/* 出力ヘルパー                                                        */
/* ------------------------------------------------------------------ */

static void rg_puts(const char *s)
{
    INT n = 0; while (s[n]) n++;
    sio_send_frame((const UB *)s, n);
}

static void rg_putdec(UW v)
{
    char buf[12]; INT i = 11; buf[i] = '\0';
    if (v == 0) { rg_puts("0"); return; }
    while (v > 0 && i > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    rg_puts(&buf[i]);
}

/* ------------------------------------------------------------------ */
/* 状態 (最後に再計算した自 region の局所ビュー)                       */
/* ------------------------------------------------------------------ */

static UB member[DNODE_ROWS];   /* N2b: by row (pk_node_row.h)  */
/* (was [DNODE_MAX]; on bare metal DNODE_ROWS is DNODE_MAX) */   /* 1 = 自 region のメンバ        */
static UB member_cnt = 0;      /* メンバ数 (自分を含む)         */
static pk_node_t coord      = 0xFF;   /* coordinator = メンバ内最小 ID */

#ifdef _TK_HOSTED_LIBC_
static UW region_tau = REGION_TAU_MS;  /* test-only override, see region.h */

void region_set_tau_ms(UW tau_ms)
{
#ifndef REGION_TAU_ENV_IGNORE           /* falsifier of run_region_tau_env.sh */
    region_tau = tau_ms ? tau_ms : REGION_TAU_MS;
#else
    (void)tau_ms;
#endif
}

UW region_tau_ms(void) { return region_tau; }
#define REGION_TAU region_tau
/* N5-REGION-VIEW: membership reads the floor of the last SWIM_RTT_WIN samples
 * (swim.h), not the EWMA. Bare metal keeps swim_rtt_ms (crown). */
#define RG_RTT(n) swim_rtt_floor_ms(n)
#else
#define REGION_TAU REGION_TAU_MS
#define RG_RTT(n) swim_rtt_ms(n)
#endif

/* ------------------------------------------------------------------ */
/* Supernode capability (N-2, p2p-overlay.md "Supernodes (N-2)")       */
/*                                                                     */
/* A node is "supernode-capable" iff it is reachable (not             */
/* symmetric-NAT'd) AND volunteered. In THIS slice capability is a     */
/* purely LOCAL, settable per-node property — it is NOT yet gossiped   */
/* over SWIM (that is a deferred slice). The self-test sets this table */
/* directly to simulate an already-converged membership+capability     */
/* view; production code sets only the self entry via PKERNEL_SUPERNODE.*/
static UB super_capable[DNODE_ROWS]; /* 1 = node volunteered & reachable */
static BOOL super_init_done = FALSE;

/* ------------------------------------------------------------------ */
/* Teacher capability (T-fix-a, thread-t-impl-plan.md §2.3)            */
/*                                                                     */
/* EXACT mirror of super_capable[]: 1 = node holds a successfully       */
/* lm_load'ed teacher GGUF (a verifiable runtime property, set from     */
/* SWIM gossip bit 1 verbatim by swim.c's gossip_apply, under the same  */
/* anti-stale (incarnation,state) LWW gate as the supernode bit). This  */
/* table is the SELECTION input only; teacher truth originates in       */
/* swim.c::teacher_self() (gated on a real GGUF, never a bare env). */
static UB teacher_capable[DNODE_ROWS]; /* 1 = node self-declares teacher-capable */

#ifdef _TK_HOSTED_LIBC_
/* N3 4b fourth slice (research/n3-row-ring.md §2, §11): before row r goes to
 * another id, member / super_capable / teacher_capable of the row start from
 * zero, so the next owner does not inherit the old id's "supernode-capable"
 * or "teacher-capable" (SWIM gossip sets them again for the new id). A member
 * row also leaves member_cnt; coord and the rest are rebuilt by the next
 * region_recompute. -DN3R_NC_REGION_KEEP leaves teacher_capable (falsifier:
 * `nodes rowclr` region red). */
static void region_row_clear(int row)
{
    if (row < 0 || row >= DNODE_ROWS) return;
    if (member[row] && member_cnt > 1) member_cnt--;
    member[row] = 0;
    super_capable[row] = 0;
#ifndef N3R_NC_REGION_KEEP
    teacher_capable[row] = 0;
#endif
}
void region_rows_init(void) { (void)pk_node_row_on_reuse(region_row_clear); }

/* `nodes rowclr` (after pfs_repl's part): mark the last row in all three
 * (a member, member_cnt 2), run the hooks, see all three at zero and
 * member_cnt 1, put the marks back. No switch in between (swim writes the
 * tables). */
INT region_row_clear_self_test(void (*emit)(const char *))
{
    const int r = DNODE_ROWS - 1;
    INT bad = 0;
    PK_NOSW_ENTER();
    UB k0 = member[r], k1 = super_capable[r], k2 = teacher_capable[r], kc = member_cnt;
    member[r] = 1; super_capable[r] = 1; teacher_capable[r] = 1;
    member_cnt = 2;                          /* a member row: one less after */
    int n = pk_node_row_reuse_clear(r);
    UB g0 = member[r], g1 = super_capable[r], g2 = teacher_capable[r], gc = member_cnt;
    member[r] = k0; super_capable[r] = k1; teacher_capable[r] = k2; member_cnt = kc;
    PK_NOSW_LEAVE();
    if (n < 1)   { emit("[row-clear-region] FAIL: no reuse hook ran (region_rows_init not called?)\r\n"); bad++; }
    if (g0)      { emit("[row-clear-region] FAIL: member kept the row\r\n"); bad++; }
    if (gc != 1) { emit("[row-clear-region] FAIL: member_cnt is not one less\r\n"); bad++; }
    if (g1)      { emit("[row-clear-region] FAIL: super_capable kept the row\r\n"); bad++; }
    if (g2)      { emit("[row-clear-region] FAIL: teacher_capable kept the row\r\n"); bad++; }
    emit(bad ? "[row-clear-region] RED\r\n" : "[row-clear-region] PASS\r\n");
    return bad;
}
#endif

/* ------------------------------------------------------------------ */
/* 再計算                                                              */
/* ------------------------------------------------------------------ */

#ifdef _TK_HOSTED_LIBC_
/* the lowest live id within tau that has NO row (a full ring) and is capable,
 * by the bits in its SWIM slot (swim_cap_of); 0xFF = none. rows_select only
 * sees ids with a row, so without these each node elected the lowest capable
 * id it happened to hold a row for ([n3-rowfull] F6: 3 supernodes on ring 4).
 * -DN3R_NC_SUPER_ROWLESS: not looked at (the negative control of F6). */
static pk_node_t rl_super = 0xFF, rl_teacher = 0xFF;

static UB rl_pick(UB s, pk_node_t rl)
{
    if (rl == 0xFF) return s;
    if (s == 0xFF || rl < (pk_node_t)s) return pk_node_v1(rl);
    return s;
}
#endif

/* member[] / member_cnt / coord are rebuilt in place by whichever task asks
 * (region_size, region_supernode, kdds_pub): one no-switch region, else a
 * second task counts on top of a half-built table */
static void region_rebuild(void);
void region_recompute(void)
{
    PK_NOSW_ENTER();
    region_rebuild();
    PK_NOSW_LEAVE();
}

static void region_rebuild(void)
{
    for (pk_node_t n = 0; n < DNODE_ROWS; n++) member[n] = 0;
    member_cnt = 0;
    coord      = 0xFF;
#ifdef _TK_HOSTED_LIBC_
    rl_super = rl_teacher = 0xFF;
#endif

    pk_node_t me = drpc_my_node;
    if (me == 0xFF) return;   /* 分散モード未確立 — region 無し */

    /* 自分は常にメンバ (N2b: a wide self by its row; with no row it is still
     * coord and counted, it just cannot be looked up) */
#ifdef _TK_HOSTED_LIBC_
    { INT r = pk_node_row(me); if (r >= 0) member[r] = 1; }
#else
    member[me] = 1;
#endif
    member_cnt = 1;
    coord      = me;

    /* ALIVE かつ RTT≤τ のノードを取り込む */
    for (pk_node_t n = 0; n < DNODE_MAX; n++) {
        if (n == me) continue;
        if (dnode_state(n) != DNODE_ALIVE) continue;
        UW rtt = RG_RTT(n);
        if (rtt == 0xFFFFFFFFUL) continue;   /* 未実測は判定保留 */
        if (rtt <= REGION_TAU) {
#if defined(_TK_HOSTED_LIBC_) && !defined(N3R_NC_REGION_IDX)
            /* N3 4b sixth slice: a narrow id by its row too (row == id is
             * not promised, §2; -DN3R_NC_REGION_IDX is the negative control) */
            INT r = pk_node_row(n);
            if (r < 0) {
                /* the ring is full (pk_node_row.h, research/n3-row-ring.md §18):
                 * no row, so not in the tables nor region_size (protect's
                 * cap_target_r reaches members by row), but the coordinator is
                 * the lowest live id within tau, row or not, so a full ring does
                 * not split it ([n3-rowfull] F5). -DN3R_NC_REGION_ROWLESS: drop */
#ifndef N3R_NC_REGION_ROWLESS
                if (n < coord) coord = n;
#endif
#ifndef N3R_NC_SUPER_ROWLESS
                {   /* a narrow id only: a wide one was never elected */
                    UB c = swim_cap_of(n);
                    if ((c & 1) && n < rl_super)   rl_super = n;
                    if ((c & 2) && n < rl_teacher) rl_teacher = n;
                }
#endif
                continue;
            }
            member[r] = 1;
#else
            member[n] = 1;
#endif
            member_cnt++;
            if (n < coord) coord = n;
        }
    }

#if defined(_TK_HOSTED_LIBC_) && !defined(N2_NC_REGION_NARROW)
    /* N2b step (b): a wide peer SWIM holds ALIVE, timed by the v2 PING within tau,
     * is a member by its row like a narrow one. No row (the extra rows full) =
     * not a member, as an id out of range before. -DN2_NC_REGION_NARROW is the
     * negative control of [n2-mix] XG (the narrow loop above only). */
    {
        pk_node_t w[DREGION_MAX];
        INT nw = swim_wide_alive(w, DREGION_MAX);
        for (INT i = 0; i < nw; i++) {
            if (w[i] == me) continue;
            UW rtt = RG_RTT(w[i]);
            if (rtt == 0xFFFFFFFFUL || rtt > REGION_TAU) continue;
            INT r = pk_node_row(w[i]);
#ifndef N3R_NC_REGION_ROWLESS
            if (r < 0 && w[i] < coord) coord = w[i];   /* as the narrow loop */
#endif
            if (r < 0 || member[r]) continue;
            member[r] = 1;
            member_cnt++;
            if (w[i] < coord) coord = w[i];
        }
    }
#endif
}

/* ------------------------------------------------------------------ */
/* Supernode selection (N-2 first slice — selection function only)     */
/*                                                                     */
/* p2p-overlay.md "Supernodes (N-2)": the per-region supernode is the  */
/* LOWEST-id node that is BOTH a current region member AND             */
/* supernode-capable, recomputed locally by every node → convergence   */
/* with NO vote/election, survives death by recomputation (the same    */
/* deterministic pure-function pattern as region_coordinator()). If NO  */
/* capable member exists, return 0xFF == "fall back to the central     */
/* relay" — the correct Skype-style graceful degrade.                  */
/*                                                                     */
/* DEFERRED (not in this slice): SWIM capability gossip, supernode      */
/* packet forwarding (relay REL_DATA/REL_BROADCAST relocation), and     */
/* NAT hole-punch. capability here is a LOCAL table only.              */
/* ------------------------------------------------------------------ */

void region_set_super_capable(pk_node_t node, BOOL yes)
{
#ifdef _TK_HOSTED_LIBC_
    INT r = pk_node_row(node);
    if (r >= 0) super_capable[r] = yes ? 1 : 0;
    swim_cap_note(node, 1, yes);   /* also for an id with no row (rl_super) */
#else
    if (node < DNODE_MAX) super_capable[node] = yes ? 1 : 0;
#endif
}

BOOL region_is_super_capable(pk_node_t node)
{
#ifdef _TK_HOSTED_LIBC_
    INT r = pk_node_row_find(node);
    return (r >= 0 && super_capable[r]) ? TRUE : FALSE;
#else
    return (node < DNODE_MAX && super_capable[node]) ? TRUE : FALSE;
#endif
}

/* Read the self's capability opt-in once. Default: NOT capable
 * (conservative — a node volunteers explicitly). On hosted nodes the
 * opt-in is the env PKERNEL_SUPERNODE=1; bare-metal has no env so the
 * self stays non-capable until set programmatically. */
void region_super_init(void)
{
    if (super_init_done) return;
    super_init_done = TRUE;
#ifdef _TK_HOSTED_LIBC_
    {
        extern char *getenv(const char *);
        const char *e = getenv("PKERNEL_SUPERNODE");
        if (e && e[0] == '1' && drpc_my_node != 0xFF)
        {
            INT r = pk_node_row(drpc_my_node);   /* N2b: a wide self too */
            if (r >= 0) super_capable[r] = 1;
        }
    }
#endif
}

/* Pure core: lowest id that is BOTH a member (mbr[id]) AND capable
 * (cap[id]); 0xFF if none. Deterministic, allocation-free, O(N),
 * integer-only (reads no float). Same result on every arch / node. */
#ifdef _TK_HOSTED_LIBC_
/* N3 4b sixth slice: hosted tables are by row (pk_node_row.h), so the scan is
 * over the rows and the lowest ID wins, not the lowest row. As before, only a
 * narrow id (< DNODE_MAX) is elected; a wide member never was. */
static UB rows_select(const UB *mbr, const UB *cap)
{
    BOOL found = FALSE; pk_node_t best = 0;
    for (INT r = 0; r < DNODE_ROWS; r++) {
        if (!mbr[r] || !cap[r]) continue;
        pk_node_t id = pk_node_of_row(r);
        if (id >= DNODE_MAX) continue;    /* PK_NODE_NONE (0xFF) or a wide id */
        if (!found || id < best) { best = id; found = TRUE; }
    }
    return found ? pk_node_v1(best) : 0xFF;
}
#endif

static UB supernode_select(const UB *mbr, const UB *cap)
{
#if defined(_TK_HOSTED_LIBC_) && !defined(N3R_NC_REGION_SELIDX)
    /* -DN3R_NC_REGION_SELIDX: the old scan by id (negative control) */
    return rows_select(mbr, cap);
#else
    for (pk_node_t n = 0; n < DNODE_MAX; n++) {
        if (mbr[n] && cap[n]) return pk_node_v1(n); /* lowest id wins; a wide id is 0xFF, not an alias */
    }
    return 0xFF;                          /* no capable member → relay */
#endif
}

/* The per-region supernode for the self's current local view. Recomputes
 * membership (same source of truth as region_coordinator()), then picks
 * the lowest capable member. 0xFF = no capable member → central relay. */
UB region_supernode(void)
{
    region_super_init();
    region_recompute();
#ifdef _TK_HOSTED_LIBC_
    return rl_pick(supernode_select(member, super_capable), rl_super);
#else
    return supernode_select(member, super_capable);
#endif
}

/* ------------------------------------------------------------------ */
/* Teacher selection (T-fix-a — thread-t-impl-plan.md §2.3)            */
/*                                                                     */
/* EXACT mirror of supernode_select()/region_supernode(): the per-region */
/* teacher is the LOWEST-id node that is BOTH a current region member    */
/* AND teacher-capable. Recomputed locally by every node → convergence   */
/* with NO vote/election (NOCENTRAL), survives the teacher's death by     */
/* recomputation (kill the teacher → member[]=0 → next teacher-capable    */
/* id wins). 0xFF = no teacher-capable member → degrade (the child keeps   */
/* its lesson ring / falls back to the committed TEACHER_FIXTURE).        */
/* ------------------------------------------------------------------ */

void region_set_teacher_capable(pk_node_t node, BOOL yes)
{
#ifdef _TK_HOSTED_LIBC_
    INT r = pk_node_row(node);
    if (r >= 0) teacher_capable[r] = yes ? 1 : 0;
    swim_cap_note(node, 2, yes);   /* also for an id with no row (rl_teacher) */
#else
    if (node < DNODE_MAX) teacher_capable[node] = yes ? 1 : 0;
#endif
}

BOOL region_is_teacher_capable(pk_node_t node)
{
#ifdef _TK_HOSTED_LIBC_
    INT r = pk_node_row_find(node);
    return (r >= 0 && teacher_capable[r]) ? TRUE : FALSE;
#else
    return (node < DNODE_MAX && teacher_capable[node]) ? TRUE : FALSE;
#endif
}

/* Pure core: lowest id that is BOTH a member (mbr[id]) AND teacher-capable
 * (tch[id]); 0xFF if none. Deterministic, allocation-free, O(N), integer-only
 * (reads no float). Same result on every arch / node — the byte-identical
 * twin of supernode_select(). */
static UB teacher_select(const UB *mbr, const UB *tch)
{
#ifdef _TK_HOSTED_LIBC_
    return rows_select(mbr, tch);   /* the same row scan as supernode_select */
#else
    for (pk_node_t n = 0; n < DNODE_MAX; n++) {
        if (mbr[n] && tch[n]) return pk_node_v1(n); /* lowest id wins; a wide id is 0xFF, not an alias */
    }
    return 0xFF;                          /* no teacher member → degrade */
#endif
}

/* The per-region teacher for the self's current local view. Recomputes
 * membership (same source of truth as region_coordinator()/region_supernode()),
 * then picks the lowest teacher-capable member. 0xFF = none → degrade. */
UB region_teacher(void)
{
    region_recompute();
#ifdef _TK_HOSTED_LIBC_
    return rl_pick(teacher_select(member, teacher_capable), rl_teacher);
#else
    return teacher_select(member, teacher_capable);
#endif
}

/* ------------------------------------------------------------------ */
/* 問い合わせ API                                                      */
/* ------------------------------------------------------------------ */

pk_node_t region_id(void)
{
    region_recompute();
    return coord;
}

pk_node_t region_coordinator(void)
{
    region_recompute();
    return coord;
}

/* 最後の region_recompute() の結果を読む (再計算しない; ホットパス用)。
 * kdds_pub のような per-packet ループは region_recompute() を一度呼んでから
 * これでメンバ判定すると O(N²) を避けられる。 */
BOOL region_is_member(pk_node_t node)
{
#ifdef _TK_HOSTED_LIBC_
    INT r = pk_node_row_find(node);
    return (r >= 0 && member[r]) ? TRUE : FALSE;
#else
    return (node < DNODE_MAX && member[node]) ? TRUE : FALSE;
#endif
}

BOOL region_contains(pk_node_t node)
{
    region_recompute();
    return region_is_member(node);
}

#ifdef _TK_HOSTED_LIBC_
/* B5 D6a (research/b5-m-round.md §10), a measurement: the known narrow peers the
 * region leaves out right now, with their SWIM state (1 alive, 2 suspect, 3 dead)
 * and RTT (0xFFFFFFFF = not measured). Hosted only (bare metal unchanged). */
INT region_left_out(pk_node_t *ids, UB *states, UW *rtts, INT max)
{
    INT k = 0;
    pk_node_t me = drpc_my_node;
    region_recompute();
    for (pk_node_t n = 0; n < DNODE_MAX && k < max; n++) {
        if (n == me || dnode_state(n) == 0) continue;
        if (region_is_member(n)) continue;
        ids[k] = n; states[k] = dnode_state(n); rtts[k] = RG_RTT(n); k++;
    }
    return k;
}
#endif

UB region_size(void)
{
    region_recompute();
    return member_cnt;
}

#ifdef _TK_HOSTED_LIBC_
/* N2 (iii)(i): self plus the members whose id fits the narrow tables
 * (< DNODE_MAX). `others` = the members other than self. */
static UB narrow_count_ids(const pk_node_t *others, INT n, pk_node_t me)
{
#ifdef N2_NC_NARROW_SIZE_WIDE           /* negative control: count like region_size */
    (void)others; (void)me;
    return (UB)(1 + n);
#else
    UB c = 1;                           /* self, narrow or wide, as region_size */
    for (INT i = 0; i < n; i++)
        if (others[i] != me && others[i] < DNODE_MAX) c++;
    return c;
#endif
}

UB region_size_narrow(void)
{
    region_recompute();
    if (drpc_my_node == 0xFF) return member_cnt;   /* no region, as region_size */
    pk_node_t others[DNODE_ROWS];
    INT n = 0;
    for (INT r = 0; r < DNODE_ROWS; r++) {
        if (!member[r]) continue;
        pk_node_t id = pk_node_of_row(r);
        if (id == PK_NODE_NONE || id == drpc_my_node) continue;
        others[n++] = id;
    }
    return narrow_count_ids(others, n, drpc_my_node);
}

/* [region-narrow] (run by `region test`): the count on synthetic member lists. */
static void region_narrow_size_test(void)
{
    static const struct { pk_node_t me; INT n; pk_node_t o[4]; UB want; const char *name; } C[] = {
        {   4, 4, {  0,   1, 259, 299 }, 3, "narrow self, 2 narrow + 2 wide peers -> 3" },
        { 259, 3, {  3,  43, 299,   0 }, 3, "wide self, 2 narrow + 1 wide peer -> 3" },
        {   4, 1, { 259,  0,   0,   0 }, 1, "narrow self, only a wide peer -> 1 (a region of one)" },
        {   4, 0, {  0,   0,   0,   0 }, 1, "alone -> 1" },
        {   4, 3, {  0,   1,   2,   0 }, 4, "narrow only -> same as region_size (4)" },
        {   4, 2, { DNODE_MAX - 1, DNODE_MAX, 0, 0 }, 2, "boundary: DNODE_MAX-1 counts, DNODE_MAX does not -> 2" },
    };
    INT nc = (INT)(sizeof C / sizeof C[0]), fail = 0;
    for (INT i = 0; i < nc; i++) {
        UB got = narrow_count_ids(C[i].o, C[i].n, C[i].me);
        BOOL ok = (got == C[i].want);
        if (!ok) fail++;
        rg_puts(ok ? "[region-narrow]   PASS " : "[region-narrow]   FAIL ");
        rg_puts(C[i].name);
        if (!ok) { rg_puts(" (got "); rg_putdec(got); rg_puts(")"); }
        rg_puts("\r\n");
    }
    rg_puts("[region-narrow] "); rg_putdec((UW)(nc - fail));
    rg_puts(" PASS, "); rg_putdec((UW)fail); rg_puts(" FAIL\r\n");
}
#endif

/* ------------------------------------------------------------------ */
/* 表示                                                                */
/* ------------------------------------------------------------------ */

void region_print(void)
{
    region_recompute();

    if (drpc_my_node == 0xFF) {
        rg_puts("[region] single-node (no cluster)\r\n");
        return;
    }

    rg_puts("[region] id="); rg_putdec(coord);
    rg_puts("  coordinator=node"); rg_putdec(coord);
    if (coord == drpc_my_node) rg_puts(" (self)");
    rg_puts("  size="); rg_putdec(member_cnt);
    rg_puts("  tau="); rg_putdec(REGION_TAU); rg_puts("ms\r\n");

    rg_puts("[region] members:");
#ifdef _TK_HOSTED_LIBC_
    for (INT r = 0; r < DNODE_ROWS; r++) {   /* N2b: wide members by row */
        if (!member[r]) continue;
        pk_node_t n = pk_node_of_row(r);
        if (n == PK_NODE_NONE) continue;
#else
    for (UB n = 0; n < DNODE_MAX; n++) {
        if (!member[n]) continue;
#endif
        rg_puts(" node"); rg_putdec(n);
        if (n == drpc_my_node) {
            rg_puts("(self)");
        } else {
            UW rtt = RG_RTT(n);
            rg_puts("(rtt="); rg_putdec(rtt); rg_puts("ms)");
        }
    }
    rg_puts("\r\n");
#ifdef _TK_HOSTED_LIBC_
    /* N3 4b sixth slice: the selection over the same tables, so a live test
     * (run_n3_rowshift.sh) sees it; 0xFF = none (degrade to the relay) */
    {
        UB sn = region_supernode();
        rg_puts("[region] supernode=");
        if (sn == 0xFF) rg_puts("none"); else { rg_puts("node"); rg_putdec(sn); }
        rg_puts("\r\n");
    }
#endif
}

/* ------------------------------------------------------------------ */
/* Supernode self-test (host cert, N-2 first slice)                    */
/*                                                                     */
/* Proves the selection function against a SYNTHETIC converged view    */
/* (member[] + super_capable[]), independent of live RTT — so it is    */
/* deterministic and arch-uniform. NO vote/election is called          */
/* anywhere; selection is pure recomputation.                          */
/* ------------------------------------------------------------------ */

static INT super_fail;

/* The setters' "out of range" id. On hosted, DNODE_MAX + 5 (69) is a wide id
 * that takes a row since N2b (e3ea8135), so that check went red and left node
 * 69 marked capable; 0xFFFF (the v2 wire's "not a node") never gets a row. */
#ifdef _TK_HOSTED_LIBC_
#define RG_OUT_OF_RANGE 0xFFFF
#else
#define RG_OUT_OF_RANGE (DNODE_MAX + 5)
#endif

static void super_check(BOOL cond, const char *name)
{
    if (cond) { rg_puts("[region-super]   PASS "); }
    else      { rg_puts("[region-super]   FAIL "); super_fail++; }
    rg_puts(name); rg_puts("\r\n");
}

/* N3 4b sixth slice: the synthetic views are tables like member[] - by row on
 * hosted (pk_node_row.h), by id on bare metal (the same code as before, crown) */
#ifdef _TK_HOSTED_LIBC_
#define RG_T_N       DNODE_ROWS
#define RG_T_IX(id)  pk_node_row(id)
#else
#define RG_T_N       DNODE_MAX
#define RG_T_IX(id)  (id)
#endif

void region_supernode_test(void)
{
    super_fail = 0;
    rg_puts("[region-super] supernode selection cert (N-2 slice 1)\r\n");

#ifdef _TK_HOSTED_LIBC_
    {   /* a full row ring gives no row (-1): nothing to put the views in */
        static const pk_node_t id[] = { 1, 2, 3, 5, 7 };
        for (INT i = 0; i < 5; i++)
            if (RG_T_IX(id[i]) < 0) {
                rg_puts("[region-super] FAIL: no row left for the test ids (row ring full)\r\n");
                return;
            }
    }
#endif

    /* Synthetic converged view A:
     *   members  = {1,2,5,7}        (node 1 present)
     *   capable  = {2,5,7}          (node 1 present but NOT capable)
     * Expected supernode = 2 (lowest CAPABLE member, not lowest member). */
    UB mbr[RG_T_N]; UB cap[RG_T_N];
    for (pk_node_t i = 0; i < RG_T_N; i++) { mbr[i] = 0; cap[i] = 0; }
    mbr[RG_T_IX(1)] = 1; mbr[RG_T_IX(2)] = 1; mbr[RG_T_IX(5)] = 1; mbr[RG_T_IX(7)] = 1;
    cap[RG_T_IX(2)] = 1; cap[RG_T_IX(5)] = 1; cap[RG_T_IX(7)] = 1;

    /* (1) lowest-CAPABLE wins — node 1 is a member but incapable → 2. */
    UB sn = supernode_select(mbr, cap);
    super_check(sn == 2, "lowest-capable wins (member 1 incapable -> 2)");

    /* (2) convergence / determinism: the selector is a PURE function of
     * (mbr,cap) — it does not read the self id. Computing it "as" several
     * different self-ids over the SAME view yields the IDENTICAL answer.
     * (We assert purity by invoking it repeatedly; same inputs, same out.) */
    UB c0 = supernode_select(mbr, cap);
    UB c1 = supernode_select(mbr, cap);
    UB c3 = supernode_select(mbr, cap);
    UB c9 = supernode_select(mbr, cap);
    super_check(c0 == sn && c1 == sn && c3 == sn && c9 == sn,
                "convergence: every node computes the same id, no vote");

    /* (3) survives death: mark the current supernode (node 2) DEAD in the
     * membership view, recompute → next-lowest CAPABLE member (5) is
     * selected, with NO election call. */
    mbr[RG_T_IX(2)] = 0;   /* node 2 left/died — drops out of membership */
    UB sn2 = supernode_select(mbr, cap);
    super_check(sn2 == 5, "survives death: supernode 2 dead -> 5 by recompute");
    mbr[RG_T_IX(2)] = 1;   /* restore */

    /* (4) survives a chain of deaths: kill 2 and 5 → 7. */
    mbr[RG_T_IX(2)] = 0; mbr[RG_T_IX(5)] = 0;
    super_check(supernode_select(mbr, cap) == 7,
                "survives chained death: 2,5 dead -> 7");
    mbr[RG_T_IX(2)] = 1; mbr[RG_T_IX(5)] = 1;

    /* (5) relay fallback: ZERO capable members → 0xFF (degrade to relay). */
    for (pk_node_t i = 0; i < RG_T_N; i++) cap[i] = 0;   /* nobody volunteered */
    super_check(supernode_select(mbr, cap) == 0xFF,
                "relay fallback: no capable member -> 0xFF");

    /* (6) capable-but-not-member is ignored: capable {3}, member {5,7}.
     * Supernode must be a MEMBER of the region, so 5 (not 3). */
    for (pk_node_t i = 0; i < RG_T_N; i++) { mbr[i] = 0; cap[i] = 0; }
    mbr[RG_T_IX(5)] = 1; mbr[RG_T_IX(7)] = 1; cap[RG_T_IX(3)] = 1; cap[RG_T_IX(5)] = 1; cap[RG_T_IX(7)] = 1;
    super_check(supernode_select(mbr, cap) == 5,
                "non-member capable ignored: capable 3 not in region -> 5");

    /* (7) the public setter feeds the real table consistently. */
    region_set_super_capable(11, TRUE);
    region_set_super_capable(11, FALSE);
    super_check(region_is_super_capable(11) == FALSE,
                "setter toggles capability table");
    region_set_super_capable(RG_OUT_OF_RANGE, TRUE);  /* out of range = no-op */
    super_check(region_is_super_capable(RG_OUT_OF_RANGE) == FALSE,
                "setter bounds-checks out-of-range node");

    rg_puts("[region-super] ");
    rg_putdec((UW)(8 - super_fail));
    rg_puts(" PASS, ");
    rg_putdec((UW)super_fail);
    rg_puts(" FAIL\r\n");

    /* ---------------------------------------------------------------- *
     * T-fix-a: teacher_select() is the byte-identical twin of           *
     * supernode_select(); a focused mirror cert so `region test` also   *
     * gates the teacher selector (deterministic / lowest-id-member /    *
     * survives-death / degrade). Kept on a SEPARATE counter+line so the *
     * supernode "[region-super] 8/8" headline does not regress.         *
     * ---------------------------------------------------------------- */
    {
        INT tch_fail = 0;
        UB  m2[RG_T_N], t2[RG_T_N];
        for (pk_node_t i = 0; i < RG_T_N; i++) { m2[i] = 0; t2[i] = 0; }
        /* members {1,2,5,7}; teacher-capable {2,5,7} (1 is a member but not a
         * teacher). Expected teacher = 2 (lowest CAPABLE member, not member 1). */
        m2[RG_T_IX(1)] = 1; m2[RG_T_IX(2)] = 1; m2[RG_T_IX(5)] = 1; m2[RG_T_IX(7)] = 1;
        t2[RG_T_IX(2)] = 1; t2[RG_T_IX(5)] = 1; t2[RG_T_IX(7)] = 1;

        UB tn = teacher_select(m2, t2);
        if (tn != 2) tch_fail++;
        rg_puts(tn == 2 ? "[region-teacher]   PASS " : "[region-teacher]   FAIL ");
        rg_puts("lowest-capable wins (member 1 not a teacher -> 2)\r\n");

        /* determinism: pure fn of (mbr,tch); repeated calls give the SAME id. */
        UB d0 = teacher_select(m2, t2), d1 = teacher_select(m2, t2),
           d2 = teacher_select(m2, t2);
        if (!(d0 == tn && d1 == tn && d2 == tn)) tch_fail++;
        rg_puts((d0 == tn && d1 == tn && d2 == tn)
                ? "[region-teacher]   PASS " : "[region-teacher]   FAIL ");
        rg_puts("determinism: every node computes the same teacher, no vote\r\n");

        /* survives death: teacher (2) leaves membership -> next teacher (5). */
        m2[RG_T_IX(2)] = 0;
        UB tn2 = teacher_select(m2, t2);
        if (tn2 != 5) tch_fail++;
        rg_puts(tn2 == 5 ? "[region-teacher]   PASS " : "[region-teacher]   FAIL ");
        rg_puts("survives death: teacher 2 dead -> 5 by recompute\r\n");
        m2[RG_T_IX(2)] = 1;

        /* degrade: ZERO teacher-capable members -> 0xFF (no teacher region). */
        for (pk_node_t i = 0; i < RG_T_N; i++) t2[i] = 0;
        UB tnf = teacher_select(m2, t2);
        if (tnf != 0xFF) tch_fail++;
        rg_puts(tnf == 0xFF ? "[region-teacher]   PASS " : "[region-teacher]   FAIL ");
        rg_puts("degrade: no teacher-capable member -> 0xFF\r\n");

        /* the public setter feeds the real table; bounds-checked. */
        region_set_teacher_capable(11, TRUE);
        region_set_teacher_capable(11, FALSE);
        if (region_is_teacher_capable(11) != FALSE) tch_fail++;
        rg_puts(region_is_teacher_capable(11) == FALSE
                ? "[region-teacher]   PASS " : "[region-teacher]   FAIL ");
        rg_puts("setter toggles teacher table\r\n");
        region_set_teacher_capable(RG_OUT_OF_RANGE, TRUE);  /* out of range no-op */
        if (region_is_teacher_capable(RG_OUT_OF_RANGE) != FALSE) tch_fail++;
        rg_puts(region_is_teacher_capable(RG_OUT_OF_RANGE) == FALSE
                ? "[region-teacher]   PASS " : "[region-teacher]   FAIL ");
        rg_puts("setter bounds-checks out-of-range node\r\n");

        rg_puts("[region-teacher] ");
        rg_putdec((UW)(6 - tch_fail));
        rg_puts(" PASS, ");
        rg_putdec((UW)tch_fail);
        rg_puts(" FAIL\r\n");
    }
#ifdef _TK_HOSTED_LIBC_
    region_narrow_size_test();
    swim_rtt_floor_self_test(rg_puts);   /* [region-floor] N5-REGION-VIEW */
#endif
}
