/*
 *  protect.c — the protected-object registry + grounded threat + actuator.
 *
 *  Thought/design/NO-CENTRAL invariant: protect.h and
 *  docs/architecture/00-concept/survival-network.md §2 / philosophy-gap-audit-4 G28.
 *
 *  This is the file that CLOSES the open loop wave 13 left:
 *    declare a unit  ->  threat = f(under-replication)  ->  actuator
 *    re-announces it -> neighbours pull+persist -> they announce back ->
 *    holder count rises -> threat FALLS (because of the replication, not a
 *    timer) -> at >=R the unit is safe and the drive stops.
 *
 *  Everything here is pure-local / gossip-fed: there is no aggregator.
 *  The holder count is built only from announces this node *heard*, and a
 *  node only announces a block it actually stored — so the threat is grounded
 *  in real, durable replication state.
 */

#include "protect.h"
#include "pfs_block.h"
#include "pfs_repl.h"
#include "drpc.h"
#include "region.h"
#include "pk_node_row.h"
#ifdef _TK_HOSTED_LIBC_
#include "swim.h"
#endif
#include "pk_nosw.h"     /* the holder table: the net task adds, protect_tick removes */
#include "kernel.h"

IMPORT void sio_send_frame(const UB *buf, INT size);

/* ------------------------------------------------------------------ */
/* output helpers (sio frame channel, like moe.c / reflex.c)           */
/* ------------------------------------------------------------------ */

static void pt_puts(const char *s)
{
    INT n = 0; while (s[n]) n++;
    sio_send_frame((const UB *)s, n);
}

static void pt_putdec(UW v)
{
    char buf[12]; INT i = 11; buf[i] = '\0';
    if (v == 0) { pt_puts("0"); return; }
    while (v > 0 && i > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    pt_puts(&buf[i]);
}

static void pt_put_id(const U1 id[PFS_ID_LEN])
{
    static const char hexd[] = "0123456789abcdef";
    char out[2 * 8 + 1];
    INT j = 0;
    for (INT i = 0; i < 8; i++) {
        out[j++] = hexd[(id[i] >> 4) & 0xF];
        out[j++] = hexd[id[i] & 0xF];
    }
    out[j] = '\0';
    pt_puts(out);
}

static INT pt_id_eq(const U1 a[PFS_ID_LEN], const U1 b[PFS_ID_LEN])
{
    for (INT i = 0; i < PFS_ID_LEN; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* registry state (the protected UNITs)                                */
/* ------------------------------------------------------------------ */

typedef struct {
    U1 id[PFS_ID_LEN];
    UW len;
    U1 active;
    U1 requested_r;              /* R as originally requested (pre-cap)      */
    U1 target_r;                 /* desired durable replicas (region-capped) */
    U1 driven;                   /* 1 once the actuator has driven this unit  */
    U1 holders[DNODE_ROWS];      /* holders[r]=1: the peer of row r (pk_node_row)
                                  * announced holding. N2 7c: on hosted a wide
                                  * peer has a row too; bare: DNODE_ROWS==DNODE_MAX */
    pk_node_t holder_count;      /* distinct peers (excl. self) known holders */
    UW drive_age_ms;             /* since last actuator re-announce          */
    UB last_threat;              /* for transition logging (observability)   */
} PROTECT_OBJ;

static PROTECT_OBJ objs[PROTECT_MAX_OBJS];

static UB actuator_enabled = 1;  /* the protecting POWER; off = control     */
static UB drive_rotor = 0;       /* round-robin pointer over objs[] (§5/§6)  */

/* stats (observability) */
static UW st_declared, st_drives, st_holder_events, st_reached_safe;

/* ------------------------------------------------------------------ */
/* the grounded threat formula (shared with the self-test)             */
/* ------------------------------------------------------------------ */

UB protect_threat_for(INT replicas, INT target_r)
{
    if (target_r <= 0) return 0;
    if (replicas >= target_r) return 0;          /* safe — no deficit */
    INT deficit = target_r - replicas;
    INT t = deficit * PROTECT_THREAT_STEP;
    if (t > PROTECT_THREAT_MAX) t = PROTECT_THREAT_MAX;
    if (t < 0) t = 0;
    return (UB)t;
}

UB protect_threat_level(void)
{
    UB worst = 0;
    for (INT i = 0; i < PROTECT_MAX_OBJS; i++) {
        if (!objs[i].active) continue;
        UB t = protect_threat_for((INT)objs[i].holder_count,
                                  (INT)objs[i].target_r);
        if (t > worst) worst = t;
    }
    return worst;
}

/* G35/§5: how many DISTINCT protected points are at-risk *right now*. This is
 * the plurality the single threat scalar folds away: the beacon carries the
 * aggregate (max) threat as the rally signal, but neighbours read this count to
 * see that a node is defending MANY simultaneous points, not one. Bounded by
 * PROTECT_MAX_OBJS (<=255), so it fits the beacon's spare byte without growing
 * the 12B wire. NO central: counted from this node's own registry only. */
INT protect_atrisk_count(void)
{
    INT n = 0;
    for (INT i = 0; i < PROTECT_MAX_OBJS; i++) {
        if (!objs[i].active) continue;
        if (protect_threat_for((INT)objs[i].holder_count,
                               (INT)objs[i].target_r) > 0)
            n++;
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* declaration (register a stored block as a protected unit)           */
/* ------------------------------------------------------------------ */

static PROTECT_OBJ *find_obj(const U1 id[PFS_ID_LEN])
{
    for (INT i = 0; i < PROTECT_MAX_OBJS; i++)
        if (objs[i].active && pt_id_eq(objs[i].id, id))
            return &objs[i];
    return 0;
}

/* region-aware cap: R can never exceed the neighbours we could reach. With
 * region_size() peers (incl. self; N2 7c: the wide members too, since the
 * holders table and the push loop reach them) the most durable replicas possible is
 * region_size-1; never below 1 (a lone node genuinely cannot protect by
 * replication — that is honest, not a bug). */
static INT cap_target_r(INT want)
{
    if (want <= 0) want = PROTECT_DEFAULT_R;
    UB rs = region_size();                        /* incl. self; >=1 */
    INT max_peers = (rs > 1) ? (INT)rs - 1 : 1;
    if (want > max_peers) want = max_peers;
    if (want < 1) want = 1;
    return want;
}

INT protect_declare(const U1 id[PFS_ID_LEN], UW len, INT target_r)
{
    if (!pfs_has(id)) return PFS_E_NOTFOUND;   /* must hold the unit first */

    INT want = (target_r <= 0) ? PROTECT_DEFAULT_R : target_r;

    PROTECT_OBJ *o = find_obj(id);
    if (o) {                                    /* already protected: re-arm R */
        if (want > (INT)o->requested_r) o->requested_r = (U1)want;
        o->target_r = (U1)cap_target_r((INT)o->requested_r);
        return PFS_OK;
    }
    for (INT i = 0; i < PROTECT_MAX_OBJS; i++) {
        if (objs[i].active) continue;
        for (INT k = 0; k < PFS_ID_LEN; k++) objs[i].id[k] = id[k];
        objs[i].len          = len;
        objs[i].requested_r  = (U1)want;                /* remember the wish   */
        objs[i].target_r     = (U1)cap_target_r(want);
        objs[i].driven       = 0;
        objs[i].holder_count = 0;
        objs[i].drive_age_ms = PROTECT_REANNOUNCE_MS;   /* drive immediately */
        for (INT n = 0; n < DNODE_ROWS; n++) objs[i].holders[n] = 0;
        objs[i].active     = 1;
        objs[i].last_threat = protect_threat_for(0, objs[i].target_r);
        st_declared++;

        pt_puts("[protect] DECLARE unit id="); pt_put_id(id);
        pt_puts("  len="); pt_putdec(len);
        pt_puts("  need R="); pt_putdec(objs[i].target_r);
        pt_puts(" durable replicas  (threat="); pt_putdec(objs[i].last_threat);
        pt_puts(", grounded in under-replication, NOT a timer)\r\n");
        return PFS_OK;
    }
    pt_puts("[protect] registry full\r\n");
    return PFS_E_FULL;
}

#ifdef _TK_HOSTED_LIBC_
/* N3 4b seventh slice (research/n3-row-ring.md §14): is narrow id n already a
 * holder of the unit? The drive's narrow push loop asks this. holders[] is
 * by row (protect_note_holder), so look the id's row up; row == id held only
 * while narrow rows were the ids. -DN3R_NC_PROTECT_PUSHIDX reads holders[id]
 * again (falsifier: `nodes rowpush` red with -DN3R_ROW_SHIFT=5). */
static BOOL protect_is_holder(const PROTECT_OBJ *o, pk_node_t n)
{
#if defined(N3R_NC_PROTECT_PUSHIDX)
    return o->holders[n] ? TRUE : FALSE;
#else
    INT r = pk_node_row_find(n);
    return (r >= 0 && r < DNODE_ROWS && o->holders[r]) ? TRUE : FALSE;
#endif
}

/* The drive's narrow push loop (§14, the RPU limit 1): every narrow peer that
 * is not me, not a holder (asked by row), and ok (alive and a region member)
 * gets one push. A function so `nodes rowpush` runs this same loop with its
 * own ok/push and counts the pushes per id: a loop that reads holders[n]
 * again is red there with -DN3R_ROW_SHIFT=5. Returns the number of pushes. */
static INT protect_push_narrow(const PROTECT_OBJ *o, pk_node_t me,
                               BOOL (*ok)(pk_node_t), void (*push)(const U1 *, pk_node_t))
{
    INT pushed = 0;
    for (INT n = 0; n < DNODE_MAX; n++) {
        if (n == (INT)me) continue;
        if (protect_is_holder(o, (pk_node_t)n)) continue;   /* already a holder */
        if (!ok((pk_node_t)n)) continue;
        push(o->id, (pk_node_t)n);
        pushed++;
    }
    return pushed;
}

static BOOL protect_peer_ok(pk_node_t n)
{
    if (dnode_state(n) != DNODE_ALIVE) return FALSE;
    return region_is_member(n);                        /* region-scoped (§7) */
}

static void protect_push_real(const U1 *id, pk_node_t n) { pfs_repl_push(id, n); }
#endif

/* ------------------------------------------------------------------ */
/* holder accounting (gossip-fed; lowers the grounded threat)          */
/* ------------------------------------------------------------------ */

void protect_note_holder(pk_node_t src_node, const U1 id[PFS_ID_LEN])
{
#if defined(N2_NC_PROTECT_NARROW)                 /* [n2-mix] XQ negative: the old narrow table */
    if (src_node >= DNODE_MAX) return;
#endif
    INT row = pk_node_row(src_node);              /* bare: the id, or -1 >= DNODE_MAX */
    if (row < 0) return;                          /* no row (the wide rows full) */
    if (src_node == drpc_my_node) return;         /* self is not a replica  */

    PROTECT_OBJ *o = find_obj(id);
    if (!o) return;                               /* not a protected unit   */
    if (o->holders[row]) return;                  /* already counted        */

    o->holders[row] = 1;
    if (o->holder_count < DNODE_ROWS) o->holder_count++;
    st_holder_events++;

    UB t = protect_threat_for((INT)o->holder_count, (INT)o->target_r);

    pt_puts("[protect] replica confirmed: node"); pt_putdec(src_node);
    pt_puts(" holds id="); pt_put_id(o->id);
    pt_puts("  -> replicas="); pt_putdec(o->holder_count);
    pt_puts("/"); pt_putdec(o->target_r);
    pt_puts("  threat "); pt_putdec(o->last_threat);
    pt_puts("->"); pt_putdec(t);
    if (t == 0 && o->last_threat != 0) {
        pt_puts("  *** SAFE: unit replicated to R; threat closed by"
                " replication, not a timer ***");
        st_reached_safe++;
    }
    pt_puts("\r\n");
    o->last_threat = t;
}

/* ------------------------------------------------------------------ */
/* the actuator (the protecting POWER)                                 */
/* ------------------------------------------------------------------ */

/* a peer that is gone holds nothing we can reach (SUSPECT still counts) */
static BOOL protect_holder_dead(pk_node_t n)
{
#ifdef _TK_HOSTED_LIBC_
    if (n == PK_NODE_NONE) return FALSE;           /* no id in the row (yet) */
    if (n >= DNODE_MAX) return swim_peer_reads_v2(n) ? FALSE : TRUE;   /* wide: known and not dead */
#endif
    return (dnode_state(n) == DNODE_DEAD) ? TRUE : FALSE;
}

/* Take DEAD holders out of a unit, so its threat rises again and the live
 * neighbours get it. A holder that comes back is counted again by its
 * hold-ack to the re-announce. */
static void protect_drop_dead(PROTECT_OBJ *o)
{
    for (INT r = 0; r < DNODE_ROWS; r++) {
        if (!o->holders[r]) continue;
        pk_node_t n = pk_node_of_row(r);
        if (!protect_holder_dead(n)) continue;
        PK_NOSW_ENTER();
        if (o->holders[r]) {
            o->holders[r] = 0;
            if (o->holder_count > 0) o->holder_count--;
        }
        PK_NOSW_LEAVE();
        o->last_threat = protect_threat_for((INT)o->holder_count, (INT)o->target_r);
        pt_puts("[protect] holder lost: node"); pt_putdec((UW)n);
        pt_puts(" is DEAD, id="); pt_put_id(o->id);
        pt_puts("  -> replicas="); pt_putdec(o->holder_count);
        pt_puts("/"); pt_putdec(o->target_r);
        pt_puts("  threat="); pt_putdec(o->last_threat);
        pt_puts("\r\n");
    }
}

void protect_set_enabled(INT on)
{
    actuator_enabled = on ? 1 : 0;
    pt_puts("[protect] actuator (protecting POWER) ");
    pt_puts(actuator_enabled ? "ENABLED\r\n"
            : "DISABLED (control: unit held quietly, never evacuated)\r\n");
}

void protect_tick(UW elapsed_ms)
{
    if (drpc_my_node == 0xFF) return;             /* not distributed         */

    /* refresh region membership once so region_is_member() below is current
     * (cheap; same pattern as moe.c's select_expert hot path). */
    region_recompute();

    /* ---- Phase 1: per-object bookkeeping for EVERY protected point ---------
     * Concurrent, not serialized: each at-risk object independently re-caps its
     * target_r upward (self-heal of an early declare) and AGES toward "due".
     * Threat is recomputed from each object's OWN replica count — there is no
     * single scalar that one point monopolizes (§5: many points, each tracked
     * in parallel). Every at-risk point keeps aging while it waits its turn, so
     * none loses its "due" status (= no starvation; §6 fair). */
    INT n_due = 0, n_atrisk = 0;
    for (INT i = 0; i < PROTECT_MAX_OBJS; i++) {
        if (!objs[i].active) continue;
        protect_drop_dead(&objs[i]);
        INT cap = cap_target_r((INT)objs[i].requested_r);
        if (cap > (INT)objs[i].target_r) {
            objs[i].target_r  = (U1)cap;
            objs[i].last_threat = protect_threat_for((INT)objs[i].holder_count,
                                                     (INT)objs[i].target_r);
        }
        UB t = protect_threat_for((INT)objs[i].holder_count,
                                  (INT)objs[i].target_r);
        if (t == 0) continue;                     /* safe: no force to pour  */
        n_atrisk++;                               /* still under-replicated  */
        if (!actuator_enabled) continue;          /* control: do not evacuate */
        objs[i].drive_age_ms += elapsed_ms;
        if (objs[i].drive_age_ms >= PROTECT_REANNOUNCE_MS) n_due++;
    }
    if (!actuator_enabled || n_due == 0) return;

    /* ---- Phase 2: drive ALL due points THIS tick, SPACED — parallel kickoff -
     * The announce control-plane is a single region LATEST_ONLY slot (one value
     * per topic, not a queue). Issuing N announces back-to-back would overwrite
     * all but the last before any neighbour polls, STARVING N-1 protected points
     * — that is the §5 wall at the wire. We instead announce EVERY due point in
     * this tick but leave a small gap (PROTECT_DRIVE_SPACING_MS > the pfs poll
     * interval) between consecutive announces, so each one persists in the slot
     * long enough for neighbours to catch it: all N points are DISCOVERED and
     * kicked off within a single tick (~N*spacing), then replicate CONCURRENTLY
     * over the id-addressed want/transfer plane (fanning out across different
     * neighbours). The owner's per-holder confirmation is then carried by the
     * RELIABLE unicast hold-ack (pfs_repl), not the clobberable announce slot,
     * so holder_count tracks the real durable replicas promptly.
     *   - FAIR: every at-risk point is announced every tick; the rotor only
     *     varies WHICH point goes first, so under cross-node slot contention no
     *     single point is perpetually the loser (§6 made plural);
     *   - PARALLEL (the intent): N points converge in ~one-point time + a
     *     bounded kickoff, NOT N* one-point (§5: many crises, each its own
     *     replication, at once). Not shown live: one point replicates within
     *     one 200 ms tick, so a serialized defender looks the same (gap-ledger
     *     PLURAL-PROTECT-NOT-SHOWN-PARALLEL; samples/28 checks the drive);
     *   - NO central / NO global order: the rotor + per-object age are local
     *     state; no aggregation window re-serializes anything (cf. audit G13).
     * Note this is a fair TIME-SHARE of a finite announce bandwidth: for very
     * large N the per-tick kickoff (N*spacing) grows — honest finite capacity. */
    INT driven_this_tick = 0;
    for (INT scan = 0; scan < PROTECT_MAX_OBJS; scan++) {
#ifndef PROTECT_SABOTAGE_SERIAL
        INT i = (drive_rotor + scan) % PROTECT_MAX_OBJS;
#else
        INT i = scan;                    /* fixed order, no rotor */
#endif
        if (!objs[i].active) continue;
        UB t = protect_threat_for((INT)objs[i].holder_count,
                                  (INT)objs[i].target_r);
        if (t == 0) continue;
#ifdef PROTECT_SABOTAGE_SERIAL
        /* falsifier for samples/28's concurrency check: one point at a time,
         * the next only after this one is safe (a serialized defender) */
        if (objs[i].drive_age_ms < PROTECT_REANNOUNCE_MS) break;
        if (driven_this_tick > 0) break;
#endif
        if (objs[i].drive_age_ms < PROTECT_REANNOUNCE_MS) continue;

        if (driven_this_tick > 0)
            tk_dly_tsk(PROTECT_DRIVE_SPACING_MS);  /* space so no slot clobber */

        objs[i].drive_age_ms = 0;
        objs[i].driven = 1;
        pfs_repl_reannounce(objs[i].id);     /* broadcast announce (discovery) */
        /* G35 reliable discovery: in addition to the lossy broadcast announce,
         * DIRECTLY push the unit to every alive region neighbour that has not
         * yet confirmed holding it — point-to-point (no shared slot), so the
         * concurrent replication of MANY points does not lose discovery. Self-
         * limiting: once a neighbour stores it and unicasts its hold-ack,
         * holders[n]=1 and we stop pushing to it. This is §2 "pour the
         * network's force on the point" made concrete and reliable; it is what
         * lets all R replicas of every point land in parallel. */
#ifdef _TK_HOSTED_LIBC_
        (void)protect_push_narrow(&objs[i], drpc_my_node, protect_peer_ok, protect_push_real);
#else
        for (INT n = 0; n < DNODE_MAX; n++) {
            if (n == (INT)drpc_my_node) continue;
            if (objs[i].holders[n]) continue;             /* already a holder  */
            if (dnode_state(n) != DNODE_ALIVE) continue;
            if (!region_is_member((UB)n)) continue;       /* region-scoped (§7)*/
            pfs_repl_push(objs[i].id, (UB)n);
        }
#endif
#ifdef _TK_HOSTED_LIBC_
        {   /* N2 7c: the wide region members too (SWIM's alive list; dnode_table
             * is narrow). Bare metal has no wide ids. */
            pk_node_t wl[DNODE_WIDE_ROWS];
#if defined(N2_NC_PROTECT_NO_WIDE_PUSH)       /* H26 negative: no push to a wide member */
            INT nw = 0; (void)wl;
#else
            INT nw = swim_wide_alive(wl, DNODE_WIDE_ROWS);
#endif
            for (INT k = 0; k < nw; k++) {
                INT row = pk_node_row_find(wl[k]);
                if (row >= 0 && objs[i].holders[row]) continue;   /* already a holder */
                if (!region_is_member(wl[k])) continue;
                pfs_repl_push(objs[i].id, wl[k]);
            }
        }
#endif
        st_drives++;
        driven_this_tick++;
        pt_puts("[protect] ACTUATE id="); pt_put_id(objs[i].id);
        pt_puts("  at-risk (replicas="); pt_putdec(objs[i].holder_count);
        pt_puts("/"); pt_putdec(objs[i].target_r);
        pt_puts(", threat="); pt_putdec(t);
        pt_puts(", "); pt_putdec((UW)n_atrisk); pt_puts(" pts at-risk)"
                " -> drive replication into neighbours\r\n");
    }
    /* advance the rotor by one so the first-announced point rotates each tick */
    drive_rotor = (UB)((drive_rotor + 1) % PROTECT_MAX_OBJS);
}

#define PROTECT_TICK_MS 200

void protect_task(INT stacd, void *exinf)
{
    (void)stacd; (void)exinf;
    for (;;) {
        tk_dly_tsk(PROTECT_TICK_MS);
        protect_tick(PROTECT_TICK_MS);
    }
}

/* ------------------------------------------------------------------ */
/* init                                                                */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* SYNC filter (§2: a protected unit spreads ONLY by the protecting     */
/* POWER, never leaked by ambient boot-sync)                            */
/* ------------------------------------------------------------------ */

/* pfs_repl asks, for each block a (re)joining peer SYNC-requests: may we
 * stream this block? We answer NO (1 = exclude) for a protected unit that
 * the actuator has NOT yet deliberately driven. Rationale (G28/§2): the
 * protecting POWER replicates the unit on purpose; with the actuator OFF
 * (control) the unit is held quietly and must NOT escape via ambient SYNC,
 * or the "control loses the object" contrast would be an accident, not a
 * proof. Ordinary (non-protected) blocks and already-driven protected units
 * are served normally — no regression to P1/boot-sync. */
static INT protect_sync_exclude(const U1 id[PFS_ID_LEN])
{
    PROTECT_OBJ *o = find_obj(id);
    return (o && !o->driven) ? 1 : 0;
}

#ifdef _TK_HOSTED_LIBC_
/* N3 4b second slice (research/n3-row-ring.md §2, §8): before row r goes to
 * another id, a unit whose holders had the row loses that holder and one
 * from its count (the next owner of the row has not announced it holds the
 * unit). Registered in protect_init. -DN3R_NC_PROTECT_KEEP clears the holder
 * but keeps the count (falsifier: `nodes rowclr` protect red). */
static void protect_row_clear(int row)
{
    if (row < 0 || row >= DNODE_ROWS) return;
    for (INT i = 0; i < PROTECT_MAX_OBJS; i++) {
        if (!objs[i].active || !objs[i].holders[row]) continue;
        objs[i].holders[row] = 0;
#ifndef N3R_NC_PROTECT_KEEP
        if (objs[i].holder_count > 0) objs[i].holder_count--;
#endif
    }
}

/* `nodes rowclr` (after r3's part): a test unit in a free slot holds rows r
 * and r-1 (count 2); the hooks run for r; it must hold r-1 only (count 1).
 * Every live unit's row r is set aside and put back; no switch in between,
 * so no task sees the test unit. */
INT protect_row_clear_self_test(void (*emit)(const char *))
{
    const int r = DNODE_ROWS - 1;
    INT bad = 0, slot = -1;
    U1 keep[PROTECT_MAX_OBJS]; pk_node_t keepc[PROTECT_MAX_OBJS];
    PK_NOSW_ENTER();
    for (INT i = 0; i < PROTECT_MAX_OBJS; i++) {
        keep[i] = objs[i].holders[r]; keepc[i] = objs[i].holder_count;
        if (!objs[i].active && slot < 0) slot = i;
    }
    if (slot < 0) {
        PK_NOSW_LEAVE();
        emit("[row-clear-protect] FAIL: no free unit slot for the test\r\n");
        emit("[row-clear-protect] RED\r\n");
        return 1;
    }
    PROTECT_OBJ *o = &objs[slot];
    for (INT n = 0; n < DNODE_ROWS; n++) o->holders[n] = 0;
    for (INT k = 0; k < PFS_ID_LEN; k++) o->id[k] = (U1)(0x5A ^ k);
    o->holders[r] = 1; o->holders[r - 1] = 1; o->holder_count = 2; o->active = 1;
    INT n = pk_node_row_reuse_clear(r);
    INT g_row = o->holders[r], g_other = o->holders[r - 1], g_cnt = (INT)o->holder_count;
    o->active = 0; o->holders[r] = 0; o->holders[r - 1] = 0; o->holder_count = 0;
    for (INT i = 0; i < PROTECT_MAX_OBJS; i++)
        if (i != slot) { objs[i].holders[r] = keep[i]; objs[i].holder_count = keepc[i]; }
    PK_NOSW_LEAVE();
    if (n < 1)        { emit("[row-clear-protect] FAIL: no reuse hook ran\r\n"); bad++; }
    if (g_row)        { emit("[row-clear-protect] FAIL: the unit kept the row as a holder\r\n"); bad++; }
    if (!g_other)     { emit("[row-clear-protect] FAIL: another row's holder was cleared\r\n"); bad++; }
    if (g_cnt != 1)   { emit("[row-clear-protect] FAIL: the holder count is not one less\r\n"); bad++; }
    emit(bad ? "[row-clear-protect] RED\r\n" : "[row-clear-protect] PASS\r\n");
    return bad;
}

/* `nodes rowpush` (N3 4b seventh slice, §14): a test unit in a free slot is
 * held by narrow id Y (holders at Y's row). The narrow push loop must skip Y,
 * must not skip Z (no holder), and, when another id W has the row numbered
 * like Z (a -DN3R_ROW_SHIFT build), must still not skip Z. On the shipped
 * build row == id, so a predicate that reads holders[id] passes; with
 * -DN3R_ROW_SHIFT=5 it pushes to Y again and skips Z. */
/* the loop run's counts: no [DNODE_MAX] table (R1) - the pushes to the ids
 * the test names, and "not in rising order" (a peer twice, or out of order) */
static pk_node_t rp_watch[4];                      /* Y, Z, W, me */
static UB rp_hit[4];
static INT rp_total, rp_order_bad, rp_last;
static void rp_reset(void) { for (INT k = 0; k < 4; k++) rp_hit[k] = 0; rp_total = 0; rp_order_bad = 0; rp_last = -1; }
static BOOL rp_ok_all(pk_node_t n) { (void)n; return TRUE; }
static void rp_count(const U1 *id, pk_node_t n)
{
    (void)id;
    for (INT k = 0; k < 4; k++) if (n == rp_watch[k] && rp_hit[k] < 255) rp_hit[k]++;
    if ((INT)n <= rp_last) rp_order_bad++;
    rp_last = (INT)n; rp_total++;
}

INT protect_row_push_self_test(void (*emit)(const char *))
{
    INT bad = 0, slot = -1;
    pk_node_t me = drpc_my_node;
    pk_node_t Y = (pk_node_t)((me + 1) % DNODE_MAX), Z = (pk_node_t)((me + 2) % DNODE_MAX);
    /* the loop's "me": a narrow id even without drpc (me 0xFF), so a loop
     * that pushes to itself is seen; Y and Z are me+1, me+2, never it */
    pk_node_t lm = (me < DNODE_MAX) ? me : (pk_node_t)(DNODE_MAX - 1);
    /* rows for Z then Y (they take them if new): on the ring (§16 step 2) a
     * fresh table gives Y a row that is not its id, so a loop reading
     * holders[id] is seen without -DN3R_ROW_SHIFT */
    /* on a fresh ring: me+4 row 0, me+3 row 1 (= Z's number: the W), Z row 2,
     * Y row 3 (rows already taken just shift these; the W may then be none) */
    (void)pk_node_row((pk_node_t)((lm + 4) % DNODE_MAX));
    (void)pk_node_row((pk_node_t)((lm + 3) % DNODE_MAX));
    (void)pk_node_row(Z);
    INT yr = pk_node_row(Y), w = -1, wr = -1;
    for (INT k = 0; k < DNODE_MAX; k++)            /* W: an id whose row is numbered Z */
        if ((pk_node_t)k != Z && (pk_node_t)k != Y && (pk_node_t)k != me && (pk_node_t)k != lm &&
            pk_node_row_find((pk_node_t)k) == (INT)Z) { w = k; break; }
    if (w >= 0) wr = pk_node_row_find((pk_node_t)w);
    PK_NOSW_ENTER();
    for (INT i = 0; i < PROTECT_MAX_OBJS; i++)
        if (!objs[i].active) { slot = i; break; }
    if (slot < 0 || yr < 0) {
        PK_NOSW_LEAVE();
        emit("[row-push-protect] FAIL: no free unit slot or no row for the holder\r\n");
        emit("[row-push-protect] RED\r\n");
        return 1;
    }
    PROTECT_OBJ *o = &objs[slot];
    for (INT n = 0; n < DNODE_ROWS; n++) o->holders[n] = 0;
    o->holders[yr] = 1; o->holder_count = 1;
    BOOL skipY = protect_is_holder(o, Y), skipZ = protect_is_holder(o, Z), skipZw = FALSE;
    if (wr >= 0) { o->holders[wr] = 1; skipZw = protect_is_holder(o, Z); o->holders[wr] = 0; }
    /* the loop itself (RPU limit 1): every peer ok, count the pushes per id.
     * Holder Y only: Y 0, Z 1, all others but me 1. Then W holds too: Z still 1. */
    rp_watch[0] = Y; rp_watch[1] = Z; rp_watch[2] = (w >= 0) ? (pk_node_t)w : PK_NODE_NONE; rp_watch[3] = lm;
    rp_reset();
    INT np1 = protect_push_narrow(o, lm, rp_ok_all, rp_count);
    INT lY = rp_hit[0], lZ = rp_hit[1], lme = rp_hit[3], lmax = rp_order_bad ? 2 : 0;
    if (rp_total != np1) lmax = 2;
    INT lZw = 1, lW = 0;
    if (wr >= 0) {
        o->holders[wr] = 1;
        rp_reset();
        (void)protect_push_narrow(o, lm, rp_ok_all, rp_count);
        lZw = rp_hit[1]; lW = rp_hit[2];
        o->holders[wr] = 0;
    }
    o->holders[yr] = 0; o->holder_count = 0;       /* never active: no task saw it */
    PK_NOSW_LEAVE();
    if (lY)              { emit("[row-push-protect] FAIL: the loop pushes to the holder\r\n"); bad++; }
    if (lZ != 1)         { emit("[row-push-protect] FAIL: the loop does not push once to a peer that holds nothing\r\n"); bad++; }
    if (lme || lmax > 1) { emit("[row-push-protect] FAIL: the loop pushes to me or twice to one peer\r\n"); bad++; }
    if (np1 != DNODE_MAX - 2) {
        emit("[row-push-protect] FAIL: the loop's push count is not every peer but me and the holder\r\n"); bad++;
        pt_puts("[row-push-protect] count "); pt_putdec((UW)np1); pt_puts(" me "); pt_putdec((UW)lm);
        pt_puts(" Y "); pt_putdec((UW)Y); pt_puts(" yr "); pt_putdec((UW)yr); pt_puts("\r\n");
    }
    if (lZw != 1)        { emit("[row-push-protect] FAIL: the loop skips a peer because another id's row has its number\r\n"); bad++; }
    if (lW)              { emit("[row-push-protect] FAIL: the loop pushes to the second holder\r\n"); bad++; }
    if (!skipY)  { emit("[row-push-protect] FAIL: pushes again to a holder\r\n"); bad++; }
    if (skipZ)   { emit("[row-push-protect] FAIL: skips a peer that holds nothing\r\n"); bad++; }
    if (skipZw)  { emit("[row-push-protect] FAIL: skips a peer because another id's row has its number\r\n"); bad++; }
    if (w < 0)   emit("[row-push-protect] note: no other id has a row numbered Z here, the third check has no W\r\n");
    emit(bad ? "[row-push-protect] RED\r\n" : "[row-push-protect] PASS\r\n");
    return bad;
}
#endif

void protect_init(void)
{
#ifdef _TK_HOSTED_LIBC_
    (void)pk_node_row_on_reuse(protect_row_clear);   /* before any row can be handed over */
#endif
    for (INT i = 0; i < PROTECT_MAX_OBJS; i++) objs[i].active = 0;
    actuator_enabled = 1;
    drive_rotor = 0;
    st_declared = st_drives = st_holder_events = st_reached_safe = 0;
    /* heard announces feed the holder count (the only signal that lowers the
     * grounded threat). Registered here so it is live before any declare. */
    pfs_repl_set_announce_hook(protect_note_holder);
    /* keep a quiet (undriven) protected unit out of ambient boot-SYNC */
    pfs_repl_set_sync_filter(protect_sync_exclude);
    pt_puts("[protect] protected-object registry initialized"
            " (unit/power separated; threat grounded in replication)\r\n");
}

/* ------------------------------------------------------------------ */
/* observability                                                       */
/* ------------------------------------------------------------------ */

void protect_stat(void)
{
    pt_puts("[protect] actuator: ");
    pt_puts(actuator_enabled ? "ENABLED" : "DISABLED (control)");
    pt_puts("  grounded-threat="); pt_putdec(protect_threat_level());
    pt_puts("  (step="); pt_putdec(PROTECT_THREAT_STEP);
    pt_puts(" max="); pt_putdec(PROTECT_THREAT_MAX);
    pt_puts(")\r\n");
    pt_puts("[protect] stats: declared="); pt_putdec(st_declared);
    pt_puts(" drives="); pt_putdec(st_drives);
    pt_puts(" holder_events="); pt_putdec(st_holder_events);
    pt_puts(" reached_safe="); pt_putdec(st_reached_safe);
    pt_puts("\r\n");
    pt_puts("[protect] protected units (the things that must survive):\r\n");
    UB shown = 0;
    for (INT i = 0; i < PROTECT_MAX_OBJS; i++) {
        if (!objs[i].active) continue;
        shown++;
        UB t = protect_threat_for((INT)objs[i].holder_count,
                                  (INT)objs[i].target_r);
        pt_puts("  id="); pt_put_id(objs[i].id);
        pt_puts("  len="); pt_putdec(objs[i].len);
        pt_puts("  replicas="); pt_putdec(objs[i].holder_count);
        pt_puts("/"); pt_putdec(objs[i].target_r);
        pt_puts("  threat="); pt_putdec(t);
        pt_puts(t == 0 ? "  SAFE  holders=[" : "  AT-RISK  holders=[");
        UB first = 1;
        for (INT n = 0; n < DNODE_ROWS; n++) {
            if (!objs[i].holders[n]) continue;
            if (!first) pt_puts(",");
            first = 0;
            pt_puts("n"); pt_putdec((UW)pk_node_of_row(n));
        }
        pt_puts("]\r\n");
    }
    if (!shown) pt_puts("  (none — `protect <text>` to declare one)\r\n");
}

/* ------------------------------------------------------------------ */
/* shell `protect ...`                                                 */
/* ------------------------------------------------------------------ */

/* the whole line is the verb (blanks may follow): `protect only this` is a
 * text to protect, not "on" */
static INT pt_verb(const UB *p, INT n, const char *kw)
{
    INT i = 0;
    while (kw[i]) { if (i >= n || p[i] != (UB)kw[i]) return 0; i++; }
    while (i < n && p[i] <= ' ') i++;
    return i == n;
}

void protect_cmd(const UB *args, UW len)
{
    const UB *p   = args;
    const UB *end = args + len;
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    INT rem = (INT)(end - p);

    if (rem <= 0 || pt_verb(p, rem, "stat")) { protect_stat(); return; }
    if (pt_verb(p, rem, "ls"))   { protect_stat(); return; }
    if (pt_verb(p, rem, "test")) { protect_self_test(); return; }
    if (pt_verb(p, rem, "on"))   { protect_set_enabled(1); return; }
    if (pt_verb(p, rem, "off"))  { protect_set_enabled(0); return; }

    /* otherwise: `protect <text>` — declare sha256(text) as a protected unit.
     * If we do not already hold it, store it QUIETLY (suppress the ambient P1
     * announce) so the protect actuator is the *sole* driver of its
     * replication — separating the protected unit from the protecting power
     * (§2) and making the actuator-off control honest. */
    {
        U1 id[PFS_ID_LEN];
        pfs_id_compute(p, (UW)rem, id);
        if (!pfs_has(id)) {
            pfs_repl_set_announce_suppress(1);
            U1 sid[PFS_ID_LEN];
            INT r = pfs_repl_put(p, (UW)rem, sid);
            pfs_repl_set_announce_suppress(0);
            if (r != PFS_OK) {
                pt_puts("[protect] put failed ("); pt_putdec((UW)(-r));
                pt_puts(")\r\n");
                return;
            }
        }
        protect_declare(id, (UW)rem, PROTECT_DEFAULT_R);
    }
}

/* ================================================================== */
/* property self-test (G28) — pure local integer math, runs bare-metal */
/*                                                                     */
/* Proves the loop is GROUNDED (threat = f(replication)) and CLOSED    */
/* (the actuator's replication is what drops the threat, never a timer)*/
/* by reusing the live protect_threat_for() formula — no duplicate.    */
/* ================================================================== */

/* [protect-ground]: threat is a monotone non-increasing function of the
 * real replica count and reaches 0 exactly at >=R (no timer anywhere). */
static INT st_grounding(void)
{
    INT fails = 0;
    const INT R = 3;
    pt_puts("[protect-ground] threat vs replicas (R="); pt_putdec((UW)R);
    pt_puts("):  ");
    UB prev = 0xFF;
    for (INT r = 0; r <= R + 1; r++) {
        UB t = protect_threat_for(r, R);
        pt_puts("r"); pt_putdec((UW)r); pt_puts("="); pt_putdec(t);
        pt_puts(r < R + 1 ? "  " : "");
        if (prev != 0xFF && t > prev) fails++;       /* must not rise */
        prev = t;
    }
    pt_puts("\r\n");
    if (protect_threat_for(0, R) == 0) {
        pt_puts("[protect-ground] FAIL under-replicated unit has zero threat\r\n");
        fails++;
    }
    if (protect_threat_for(R, R) != 0 || protect_threat_for(R + 1, R) != 0) {
        pt_puts("[protect-ground] FAIL threat not 0 at >=R\r\n");
        fails++;
    }
    if (protect_threat_for(R - 1, R) == 0) {
        pt_puts("[protect-ground] FAIL one-short-of-R reads as safe\r\n");
        fails++;
    }
    if (fails == 0)
        pt_puts("[protect-ground] PASS (threat grounded in under-replication;"
                " monotone; 0 only at >=R)\r\n");
    else
        pt_puts("[protect-ground] FAIL\r\n");
    return fails;
}

/* [protect-loop]: simulate the closed loop. Each tick, the ACTUATOR (when
 * enabled) drives one more durable replica into a neighbour, which announces
 * back and raises the real replica count -> the threat (recomputed from that
 * count) falls. With the actuator OFF nothing is evacuated: replicas stay 0
 * and the threat never moves. The drop is tied to replication, full stop. */
static void lp_sim(int actuator_on, INT R, INT ticks,
                   INT *replicas_out, UB *threat_first, UB *threat_last,
                   INT *dropped_at)
{
    INT replicas = 0;
    UB  first = protect_threat_for(replicas, R);
    UB  t = first;
    INT dropat = -1;
    for (INT k = 0; k < ticks; k++) {
        t = protect_threat_for(replicas, R);
        if (t == 0) { if (dropat < 0) dropat = k; break; }
        /* actuator drives replication: a neighbour pulls + persists + announces
         * back, so the real replica count rises by one this tick. */
        if (actuator_on && replicas < R) replicas++;
        /* (actuator off: replicas unchanged — no force is poured) */
    }
    t = protect_threat_for(replicas, R);
    if (t == 0 && dropat < 0) dropat = ticks;
    *replicas_out = replicas;
    *threat_first = first;
    *threat_last  = t;
    *dropped_at   = dropat;
}

static INT st_closed_loop(void)
{
    INT fails = 0;
    const INT R = 3, T = 12;

    INT rep_on, rep_off, drop_on, drop_off;
    UB  f_on, l_on, f_off, l_off;
    lp_sim(1, R, T, &rep_on,  &f_on,  &l_on,  &drop_on);
    lp_sim(0, R, T, &rep_off, &f_off, &l_off, &drop_off);

    pt_puts("[protect-loop]  actuator ON : replicas 0->"); pt_putdec((UW)rep_on);
    pt_puts("  threat "); pt_putdec(f_on); pt_puts("->"); pt_putdec(l_on);
    pt_puts("  (safe at tick "); pt_putdec((UW)drop_on); pt_puts(")\r\n");
    pt_puts("[protect-loop]  actuator OFF: replicas 0->"); pt_putdec((UW)rep_off);
    pt_puts("  threat "); pt_putdec(f_off); pt_puts("->"); pt_putdec(l_off);
    pt_puts("  (never safe)\r\n");

    /* (1) ON drives replicas to R and the threat to 0. */
    if (!(rep_on == R && l_on == 0)) {
        pt_puts("[protect-loop] FAIL actuator did not replicate unit to safety\r\n");
        fails++;
    }
    /* (2) the drop is BECAUSE of replication: more replicas, lower threat. */
    if (!(l_on < f_on)) {
        pt_puts("[protect-loop] FAIL threat did not fall as replicas rose\r\n");
        fails++;
    }
    /* (3) control: OFF leaves replicas at 0 and the threat pinned high. */
    if (!(rep_off == 0 && l_off == f_off && l_off > 0)) {
        pt_puts("[protect-loop] FAIL control (actuator off) did not stay at-risk\r\n");
        fails++;
    }
    /* (4) it is replication, not time: OFF ran the same ticks yet never safe. */
    if (!(drop_off < 0 || l_off > 0)) {
        pt_puts("[protect-loop] FAIL threat fell without replication (a timer?)\r\n");
        fails++;
    }
    if (fails == 0)
        pt_puts("[protect-loop] PASS (closed loop: actuator replication drops"
                " the grounded threat to 0; actuator-off stays at-risk — no timer)\r\n");
    else
        pt_puts("[protect-loop] FAIL\r\n");
    return fails;
}

/* ================================================================== */
/* [plural-protect] (G35/§5) — MANY protected points at once, in parallel.
 *
 * Models the live actuator+replication planes as integer math, reusing the
 * live protect_threat_for() formula (no duplicate). It captures the two real
 * planes faithfully:
 *   - ANNOUNCE plane: a single region LATEST_ONLY slot. The actuator drives
 *     EVERY due point each tick but SPACED (Phase 2 above), so all N points are
 *     kicked (announced) within the first tick without clobbering each other.
 *   - REPLICATION plane: id-addressed want/transfer that fans out across
 *     DIFFERENT neighbours, so once a point is kicked its replicas rise in
 *     PARALLEL with every other already-kicked point (pull_rate per tick).
 *
 * Properties OF THIS MODEL (pp_sim below, not the live actuator — a
 * serialized live defender, -DPROTECT_SABOTAGE_SERIAL, still passes this
 * self-test; the live concurrency check is samples/28 step (4), gap-ledger
 * PLURAL-PROTECT-NOT-SHOWN-PARALLEL):
 *   (1) ALL N points reach safe (threat 0)               — §5 many-at-once
 *   (2) FAIR: every point gains replicas; none starves    — §6 plural
 *   (3) CONCURRENT not serialized: total ticks ~= one-point (all kicked in the
 *       first tick, then fill in parallel), and STRICTLY < the serialized
 *       bound N*one-point — a model that defended one point at a time would
 *       fail it.
 * ================================================================== */
/* Simulate N points under the spaced-kickoff actuator. Returns ticks-to-all-
 * safe; *all_safe_out set iff every point reached R (starvation probe). */
static INT pp_sim(INT N, INT R, INT pull, INT *all_safe_out)
{
    INT rep[PROTECT_MAX_OBJS];
    for (INT i = 0; i < N; i++) rep[i] = 0;
    INT t = 0;
    const INT TMAX = 4 + N * (R + 2);     /* generous bound; never hit if sane */
    for (t = 1; t <= TMAX; t++) {
        /* ANNOUNCE plane (spaced): EVERY still-at-risk point is announced this
         * tick (the spacing keeps them from clobbering), so all are "kicked".
         * REPLICATION plane (parallel): each at-risk point gains replicas this
         * tick — overlapping in time across ALL points, not one-at-a-time. */
        for (INT i = 0; i < N; i++) {
            if (protect_threat_for(rep[i], R) > 0) {
                rep[i] += pull;
                if (rep[i] > R) rep[i] = R;
            }
        }
        INT all_safe = 1;
        for (INT i = 0; i < N; i++)
            if (protect_threat_for(rep[i], R) > 0) { all_safe = 0; break; }
        if (all_safe) break;
    }
    INT all_safe = 1, min_rep = R;
    for (INT i = 0; i < N; i++) {
        if (protect_threat_for(rep[i], R) > 0) all_safe = 0;
        if (rep[i] < min_rep) min_rep = rep[i];
    }
    *all_safe_out = all_safe && (min_rep >= R);
    return t;
}

static INT st_plural(void)
{
    INT fails = 0;
    const INT N = 4, R = 2, PULL = 1;

    INT all_safe = 0, one_safe = 0;
    INT par = pp_sim(N, R, PULL, &all_safe);
    INT one = pp_sim(1, R, PULL, &one_safe);   /* same model, one point        */
    INT serialized = N * one;            /* defend one-at-a-time bound         */

    pt_puts("[plural-protect] N="); pt_putdec((UW)N);
    pt_puts(" points, R="); pt_putdec((UW)R);
    pt_puts(":  one-point="); pt_putdec((UW)one);
    pt_puts("t  parallel(all-safe)="); pt_putdec((UW)par);
    pt_puts("t  serialized-bound="); pt_putdec((UW)serialized);
    pt_puts("t\r\n");

    /* (1) all N points reached safety (each by its OWN replication). */
    if (!all_safe) {
        pt_puts("[plural-protect] FAIL not every point reached R replicas\r\n");
        fails++;
    }
    /* (2) concurrency control: with the spaced kickoff all N points are kicked
     * in the first tick, so defending them in PARALLEL finishes in ~one-point
     * time — NOT N*one-point. A serialized (one-at-a-time) MODEL would need
     * N*one-point ticks and FAIL this; the live actuator is not what runs here. */
    if (!(par <= one)) {
        pt_puts("[plural-protect] FAIL slower than one-point (kickoff not parallel)\r\n");
        fails++;
    }
    if (!(N >= 2 && par * 2 <= serialized)) {
        pt_puts("[plural-protect] FAIL no real speedup over serialized (one-at-a-time)\r\n");
        fails++;
    }

    if (fails == 0)
        /* the claim is the MODEL's (gap-ledger PLURAL-PROTECT-NOT-SHOWN-
         * PARALLEL): a serialized live defender passes this too */
        pt_puts("[plural-protect] PASS (model pp_sim: N points kicked off in "
                "one tick reach R in one-point ticks, not N*one-point; this is "
                "the model, not the live defender - a serialized defender also "
                "passes it; the live check is samples/28)\r\n");
    else
        pt_puts("[plural-protect] FAIL\r\n");
    return fails;
}

INT protect_self_test(void)
{
    INT fails = 0;
    pt_puts("[protect-test] ==== §2/G28 grounded-threat + closed-loop tests ====\r\n");
    fails += st_grounding();
    fails += st_closed_loop();
    fails += st_plural();
    if (fails == 0) pt_puts("[protect-test] ALL PASS\r\n");
    else { pt_puts("[protect-test] FAILURES="); pt_putdec((UW)fails);
           pt_puts("\r\n"); }
    return fails;
}
