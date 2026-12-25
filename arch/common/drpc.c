/*
 *  drpc.c (x86)  — Distributed T-Kernel RPC  (production-grade)
 *
 *  Transport : UDP port 7374, QEMU socket networking (virtual Ethernet)
 *
 *  Reliability guarantees
 *  ──────────────────────
 *  • Retransmit : REQ is resent every 500 ms, up to 4 times (2 s total).
 *  • Idempotency: dedup ring buffer (16 entries) prevents double execution
 *                 when a REQ arrives twice (retransmit race).
 *  • Node states: UNKNOWN → ALIVE → SUSPECT → DEAD
 *                 Pending calls to a DEAD node are cancelled immediately.
 *  • Race-free  : pending[].in_use is set *last* so drpc_rx never sees a
 *                 half-initialised slot.
 *  • ARP retry  : initial send retried 3× / 200 ms to survive ARP delay.
 *
 *  Distributed T-Kernel API
 *  ─────────────────────────
 *  dtk_cre_tsk(node, func_id, pri)   create task on any node
 *  dtk_cre_sem(isemcnt)              semaphore on local node, global ID
 *  dtk_sig_sem(global_id, cnt)       signal (routes over net if remote)
 *  dtk_wai_sem(global_id, cnt, tmo)  wait  (semaphore must be local)
 *
 *  Shell demo (two terminals)
 *  ──────────────────────────
 *  make run-node0   Terminal 0 → Node 0  10.1.0.1
 *  make run-node1   Terminal 1 → Node 1  10.1.0.2
 *
 *  [node0] dsem new                → 0x00000003
 *  [node0] dsem wai 0x00000003     → blocks
 *  [node1] dsem sig 0x00000003     → wakes node0 across the network
 *  [node1] dtask 0 hello           → task created on node0; prints there
 */
#define DRPC_TABLE_OWNER 1      /* N3 2a: one of the two owners of dnode_table */
#include "drpc.h"
#include "netstack.h"
#include "kernel.h"
#include "ai_kernel.h"
#include "kdds.h"
#include "heal.h"
#include "dtr.h"        /* ONE BRAIN: distributed infer uses the learned dtr */
#include "galaxy.h"     /* galaxy v1: S5 drpc emit hooks */
#include "pk_node_row.h"  /* N2b: the extra rows of the per-node tables */
#if !defined(_TK_HOSTED_LIBC_)
#include "swim.h"        /* swim_by_helper */
#endif
#include "pk_nosw.h"     /* drpc_claim: one region from the free-slot search to in_use */

/* ------------------------------------------------------------------ */
/* Serial output helpers                                               */
/* ------------------------------------------------------------------ */

IMPORT void sio_send_frame(const UB *buf, INT size);

static void dp_puts(const char *s)
{
    INT n = 0; while (s[n]) n++;
    sio_send_frame((const UB *)s, n);
}
static void dp_putdec(UW v)
{
    char buf[12]; INT i = 11; buf[i] = '\0';
    if (v == 0) { dp_puts("0"); return; }
    while (v > 0 && i > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    dp_puts(&buf[i]);
}
static void dp_puthex(UW v)
{
    char buf[11]; buf[0]='0'; buf[1]='x'; buf[10]='\0';
    for (INT i = 9; i >= 2; i--) {
        INT d = (INT)(v & 0xF);
        buf[i] = (char)(d < 10 ? '0' + d : 'A' + d - 10);
        v >>= 4;
    }
    dp_puts(buf);
}

/* ------------------------------------------------------------------ */
/* Module state                                                        */
/* ------------------------------------------------------------------ */

pk_node_t drpc_my_node = 0xFF;          /* 0xFF = not initialised            */
#if !defined(DNODE_ROWS_IN_SLOTS)
DNODE dnode_table[DNODE_MAX];
#endif                                  /* N3 2b hosted: the rows are in swim.c's slots */

#ifdef _TK_HOSTED_LIBC_
/* N2b (pk_node_row.h): the extra rows of the per-node tables. A row once
 * taken is kept, so a row number never changes meaning under a table. */
/* §16 step 2, a test build only: on the ring -DN3R_ROW_SHIFT=k leaves the
 * first k rows unused (PK_NODE_NONE, never handed over: row_pin is NONE),
 * so the first ids take rows k.. and no narrow id below k is its own row
 * (the CI's SHIFT arms and negatives keep their teeth). Shipped: 0. */
#if !defined(N3R_NARROW_FIXED) && defined(N3R_ROW_SHIFT) && (N3R_ROW_SHIFT % PK_RING_ROWS) > 0
#define ROW_SKIP (N3R_ROW_SHIFT % PK_RING_ROWS)
static pk_node_t row_id[PK_RING_ROWS] = { [0 ... ROW_SKIP - 1] = PK_NODE_NONE };
static UH        row_used = ROW_SKIP;   /* rows 0..row_used-1 are taken    */
#else
static pk_node_t row_id[PK_RING_ROWS];
static UH        row_used;              /* rows 0..row_used-1 are taken    */
#endif
static UW        row_refused;
/* N3 4b fifth slice (research/n3-row-ring.md §3): when the rows are full a
 * new id takes the row idle longest, if it has been idle PK_ROW_IDLE_MS and
 * its id holds no SWIM slot (a live peer keeps its row); the owners' hooks
 * clear it first. Else the new id is refused and counted, as before.
 * row_touch is the rows' clock when the row was last found or taken. A task
 * that holds a row number across a wait longer than PK_ROW_IDLE_MS must
 * _find it again (the row may belong to another id by then). */
static UW        row_touch[PK_RING_ROWS];
static UW        row_given;             /* rows handed to a new id         */
static UW        row_skew;              /* `nodes rowgive` moves the clock */
static pk_node_t row_pin = PK_NODE_NONE;  /* `nodes rowgive`: "holds a slot" */
static BOOL      row_freeze;            /* `nodes rows`: hand nothing over */

static UW row_now(void)
{
    SYSTIM t; tk_get_otm(&t);
    return (UW)t.lo + row_skew;
}

static BOOL row_held(pk_node_t id)
{
    return id == row_pin || id == drpc_my_node || swim_holds_slot(id);
}

static int row_lookup(pk_node_t id, UW now)
{
    for (UH i = 0; i < row_used; i++)
        if (row_id[i] == id) { row_touch[i] = now; return (int)(PK_ROW_BASE + i); }
    return -1;
}

/* the extra row to hand over, or -1: idle longest among the idle enough */
static int row_pick_idle(UW now)
{
    int best = -1; UW best_age = 0;
    if (row_freeze) return -1;
    for (UH i = 0; i < row_used; i++) {
        UW age = (UW)(now - row_touch[i]);
#ifndef N3R_NC_NO_IDLE
        if (age < (UW)PK_ROW_IDLE_MS) continue;
#endif
        if (row_held(row_id[i])) continue;
        if (best < 0 || age > best_age) { best = (int)i; best_age = age; }
    }
    return best;
}

/* N3 4b sixth slice (research/n3-row-ring.md §13), a test build only:
 * -DN3R_ROW_SHIFT=k puts narrow id n in row (n + k) % DNODE_MAX, so a table
 * owner that still indexes a row table by the id (row == id was true for a
 * narrow id until now) reads and writes the wrong row and its live test goes
 * red. §2's "narrow ids take rows too" needs every owner to pass this first.
 * Unset (every shipped build), the narrow row is the id, as before. */
#ifdef N3R_ROW_SHIFT
#define ROW_NARROW(id) ((int)(((unsigned)(id) + (unsigned)(N3R_ROW_SHIFT)) % (unsigned)DNODE_MAX))
#define ID_NARROW(r)   ((pk_node_t)(((unsigned)(r) + (unsigned)DNODE_MAX - \
                        (unsigned)(N3R_ROW_SHIFT) % (unsigned)DNODE_MAX) % (unsigned)DNODE_MAX))
#else
#define ROW_NARROW(id) ((int)(id))
#define ID_NARROW(r)   ((pk_node_t)(r))
#endif

int pk_node_row_find(pk_node_t id)
{
#if defined(N3R_NARROW_FIXED)
    if (id < DNODE_MAX) return ROW_NARROW(id);
#endif
    if (id == PK_NODE_NONE || id == 0xFFFF) return -1;
    UW now = row_now();
    PK_NOSW_ENTER();
    int r = row_lookup(id, now);
    PK_NOSW_LEAVE();
    return r;
}

int pk_node_row(pk_node_t id)
{
#if defined(N3R_NARROW_FIXED)
    if (id < DNODE_MAX) return ROW_NARROW(id);
#endif
    if (id == PK_NODE_NONE || id == 0xFFFF) return -1;
    UW now = row_now();
    PK_NOSW_ENTER();
    int r = row_lookup(id, now);
    if (r < 0) {
        int i = -1;
        if (row_used < PK_RING_ROWS) {
            i = (int)row_used++;
        } else if ((i = row_pick_idle(now)) >= 0) {
            (void)pk_node_row_reuse_clear((int)(PK_ROW_BASE + i));
            row_given++;
        } else {
#ifndef N3R_NC_NO_REFUSE_COUNT   /* falsifier: [n3-rowfull] F2 red on a full ring */
            row_refused++;
#endif
        }
        if (i >= 0) {
            row_id[i] = id;
            row_touch[i] = now;
            r = (int)(PK_ROW_BASE + i);
        }
    }
    PK_NOSW_LEAVE();
    return r;
}

pk_node_t pk_node_of_row(int r)
{
#if defined(N3R_NARROW_FIXED)
    if (r >= 0 && r < DNODE_MAX) return ID_NARROW(r);
#endif
    if (r >= PK_ROW_BASE && r < PK_ROW_BASE + (int)row_used)
        return row_id[r - PK_ROW_BASE];
    return PK_NODE_NONE;
}

unsigned pk_node_row_refused(void) { return (unsigned)row_refused; }
unsigned pk_node_row_given(void)   { return (unsigned)row_given; }
unsigned pk_node_row_used(void)    { return (unsigned)row_used; }

/* N3 4b first slice (pk_node_row.h): the owners' "clear row r". Registered
 * once per owner (the same function twice is one hook). -DN3R_NC_NO_CLEAR
 * calls none (falsifier: `nodes rows` and `nodes rowclr` red). */
static pk_node_row_clear_fn row_hook[PK_NODE_ROW_HOOKS];
static UB row_hooks;

int pk_node_row_on_reuse(pk_node_row_clear_fn fn)
{
    if (!fn) return -1;
    int r = 0;
    PK_NOSW_ENTER();
    UB i;
    for (i = 0; i < row_hooks; i++) if (row_hook[i] == fn) break;
    if (i == row_hooks) {
        if (row_hooks < PK_NODE_ROW_HOOKS) row_hook[row_hooks++] = fn;
        else r = -1;
    }
    PK_NOSW_LEAVE();
    return r;
}

int pk_node_row_reuse_clear(int row)
{
    if (row < 0 || row >= DNODE_ROWS) return 0;
    int n = 0;
#ifndef N3R_NC_NO_CLEAR
    for (UB i = 0; i < row_hooks; i++) { row_hook[i](row); n++; }
#endif
    return n;
}

static int rh_test_row = -1, rh_test_calls;
static void rh_test_hook(int row) { rh_test_row = row; rh_test_calls++; }

/* `nodes rows`: the rules above, on the live table. It takes rows for ids
 * >= 60000 (no node uses them) and puts the table back as it found it; no
 * switch in between, so no real id can take a row meanwhile. */
int pk_node_row_self_test(void (*emit)(const char *))
{
    int bad = 0;
    PK_NOSW_ENTER();
    pk_node_t keep_id[PK_RING_ROWS]; UW keep_touch[PK_RING_ROWS];
    UH keep_used = row_used; UW keep_refused = row_refused;
    for (UH i = 0; i < PK_RING_ROWS; i++) { keep_id[i] = row_id[i]; keep_touch[i] = row_touch[i]; }
    row_freeze = TRUE;   /* a live row idle long enough must not go to a test id */
#define RT(c, what) do { if (!(c)) { emit("[node-row] FAIL: " what "\r\n"); bad++; } } while (0)
#if defined(N3R_NARROW_FIXED)
    RT(pk_node_row(0) == 0 && pk_node_row(DNODE_MAX - 1) == DNODE_MAX - 1,
       "a narrow id below DNODE_MAX is its own row");
#else
    /* §16 step 2: a narrow id takes a row from the ring like any other
     * (the live table is set aside: use row_used 0 so the rows are known) */
    row_used = 0;
    int n0 = pk_node_row(5), n1 = pk_node_row((pk_node_t)(DNODE_MAX - 1));
    RT(n0 == 0 && n1 == 1 && pk_node_row(5) == 0 && pk_node_row_find((pk_node_t)(DNODE_MAX - 1)) == 1,
       "a narrow id takes the next free row of the ring and keeps it");
    RT(pk_node_row_find(6) == -1, "a narrow id never seen has no row (find does not take one)");
    RT(pk_node_of_row(0) == 5 && pk_node_of_row(1) == DNODE_MAX - 1, "the ring row gives the narrow id back");
#endif
    RT(pk_node_row(PK_NODE_NONE) == -1 && pk_node_row(0xFFFF) == -1,
       "\"not a node\" has no row");
    RT(pk_node_row_find(60001) == -1, "find does not take a row");
    int a = pk_node_row(60001), b = pk_node_row(60002);
    if (a < 0 || b < 0) {
        RT(pk_node_row_refused() > 0, "a refused row is counted");
    } else {
        RT(a >= PK_ROW_BASE && a < DNODE_ROWS && b >= PK_ROW_BASE && b < DNODE_ROWS && a != b,
           "two wide ids take two extra rows");
        RT(pk_node_row(60001) == a && pk_node_row_find(60001) == a, "a row is kept");
        RT(pk_node_of_row(a) == 60001 && pk_node_of_row(b) == 60002, "the row gives the id back");
    }
#if defined(N3R_NARROW_FIXED)
    RT(pk_node_of_row(7) == 7, "a narrow row gives its id");
#endif
    RT(pk_node_of_row(DNODE_ROWS) == PK_NODE_NONE && pk_node_of_row(-1) == PK_NODE_NONE,
       "outside the rows is not a node");
    /* fill the rest: the next new id is refused and counted, nothing moves */
    unsigned r0 = pk_node_row_refused();
    for (pk_node_t i = 60003; i < 60003 + PK_RING_ROWS; i++) (void)pk_node_row(i);
    RT(pk_node_row(61000) == -1, "full rows refuse a new id");
    RT(pk_node_row_refused() > r0, "and count it");
    RT(a < 0 || pk_node_row(60001) == a, "a kept row survives the rows filling up");
    /* N3 4b first slice: the reuse hooks, with the live owners set aside (the
     * test's own hook alone, so no owner's table is touched) */
    pk_node_row_clear_fn keep_hook[PK_NODE_ROW_HOOKS]; UB keep_hooks = row_hooks;
    for (UB i = 0; i < PK_NODE_ROW_HOOKS; i++) keep_hook[i] = row_hook[i];
    row_hooks = 0; rh_test_row = -1; rh_test_calls = 0;
    RT(pk_node_row_on_reuse(rh_test_hook) == 0 && pk_node_row_on_reuse(rh_test_hook) == 0 && row_hooks == 1,
       "a hook registered twice is one hook");
    RT(pk_node_row_reuse_clear(DNODE_ROWS - 1) == 1 && rh_test_row == DNODE_ROWS - 1 && rh_test_calls == 1,
       "reuse calls the hook with the row");
    RT(pk_node_row_reuse_clear(DNODE_ROWS) == 0 && pk_node_row_reuse_clear(-1) == 0 && rh_test_calls == 1,
       "a row outside the rows calls nothing");
    RT(pk_node_row_on_reuse(0) == -1, "no hook is not registered");
    for (UB i = 0; i < PK_NODE_ROW_HOOKS; i++) row_hook[i] = keep_hook[i];
    row_hooks = keep_hooks;
#undef RT
    for (UH i = 0; i < PK_RING_ROWS; i++) { row_id[i] = keep_id[i]; row_touch[i] = keep_touch[i]; }
    row_used = keep_used; row_refused = keep_refused; row_freeze = FALSE;
    PK_NOSW_LEAVE();
    emit(bad ? "[node-row] RED\r\n" : "[node-row] PASS\r\n");
    return bad;
}

/* `nodes rowgive` (N3 4b fifth slice, §3): the handover on the live table
 * with the live rows and hooks set aside (the test's own hook alone, so no
 * owner's table is touched), the clock moved by row_skew, and "holds a SWIM
 * slot" given by row_pin. Everything is put back; no switch in between.
 * Limit: the real swim_holds_slot answer is not driven here (row_pin is). */
int pk_node_row_give_self_test(void (*emit)(const char *))
{
    int bad = 0;
    PK_NOSW_ENTER();
    pk_node_t keep_id[PK_RING_ROWS]; UW keep_touch[PK_RING_ROWS];
    UH keep_used = row_used; UW keep_refused = row_refused, keep_given = row_given, keep_skew = row_skew;
    for (UH i = 0; i < PK_RING_ROWS; i++) { keep_id[i] = row_id[i]; keep_touch[i] = row_touch[i]; }
    pk_node_row_clear_fn keep_hook[PK_NODE_ROW_HOOKS]; UB keep_hooks = row_hooks;
    for (UB i = 0; i < PK_NODE_ROW_HOOKS; i++) keep_hook[i] = row_hook[i];
    row_hooks = 0; (void)pk_node_row_on_reuse(rh_test_hook); rh_test_row = -1; rh_test_calls = 0;
    row_used = 0; row_pin = PK_NODE_NONE;
#define GT(c, what) do { if (!(c)) { emit("[row-give] FAIL: " what "\r\n"); bad++; } } while (0)
    /* Each row is filled at its own time, one second apart (so the real clock
     * moving during the fill cannot reorder them), and the order is not the
     * index order: rows 0, 1, 2 oldest (held / touched again below), then
     * row 9, row 4, row 5, row 12, then the rest by index. So the oldest idle
     * free row (9) is neither the first free row (3) nor the newest (31): a
     * pick that takes the first or the newest idle row is red (audit-251: with
     * every row filled in the same millisecond the tie went to the first). */
#define GIVE_T(i) ((i) == 0 ? 0u : (i) == 1 ? 1u : (i) == 2 ? 2u : (i) == 9 ? 3u : \
                   (i) == 4 ? 4u : (i) == 5 ? 5u : (i) == 12 ? 6u : 10u + (UW)(i))
    for (UH i = 0; i < PK_RING_ROWS; i++) {
        row_skew = keep_skew + 1000u * GIVE_T(i);
        (void)pk_node_row((pk_node_t)(62000 + i));
    }
    row_skew = keep_skew + 1000u * (10u + PK_RING_ROWS);  /* no row in the future */
#undef GIVE_T
    GT(row_used == PK_RING_ROWS, "the test fills every extra row");
    UW r0 = row_refused, g0 = row_given;
    GT(pk_node_row(63000) == -1 && row_refused == r0 + 1 && row_given == g0 && rh_test_calls == 0,
       "all rows fresh: a new id is refused and counted, no hook runs");
    row_skew += (UW)PK_ROW_IDLE_MS + 60000u;      /* every row is now idle enough */
    int r1 = pk_node_row_find(62001);              /* ...but 62001 is touched again */
    row_pin = 62000;                               /* and 62000 holds a SWIM slot   */
    int r2 = pk_node_row_find(62002);              /* (touched too: read before)    */
    (void)r2;
    int want = PK_ROW_BASE + 9;                      /* 62009: oldest, not held       */
    int g = pk_node_row(63000);
    GT(g == want && rh_test_calls == 1 && rh_test_row == want,
       "the oldest idle row goes to the new id, the hooks run on that row first");
    GT(pk_node_of_row(want) == 63000 && pk_node_row_find(62009) == -1 && row_given == g0 + 1,
       "the old id has no row any more, the handover is counted");
    GT(pk_node_row_find(62000) == PK_ROW_BASE + 0, "a row whose id holds a SWIM slot is never handed");
    GT(r1 == PK_ROW_BASE + 1 && pk_node_row_find(62001) == PK_ROW_BASE + 1, "a row touched after the clock moved is kept");
    GT(pk_node_row(63001) == PK_ROW_BASE + 4 && rh_test_row == PK_ROW_BASE + 4 && rh_test_calls == 2,
       "the next new id takes the next oldest idle row");
    /* this node's own id keeps its row however idle (row 5 = 62005, the
     * oldest left, stands in; the next oldest is row 12) */
    pk_node_t keep_me = drpc_my_node;
    drpc_my_node = 62005;
    int g3 = pk_node_row(63002);
    drpc_my_node = keep_me;
    GT(g3 == PK_ROW_BASE + 12 && pk_node_row_find(62005) == PK_ROW_BASE + 5,
       "this node's own id never loses its row");
#undef GT
    row_pin = PK_NODE_NONE;
    for (UB i = 0; i < PK_NODE_ROW_HOOKS; i++) row_hook[i] = keep_hook[i];
    row_hooks = keep_hooks;
    for (UH i = 0; i < PK_RING_ROWS; i++) { row_id[i] = keep_id[i]; row_touch[i] = keep_touch[i]; }
    row_used = keep_used; row_refused = keep_refused; row_given = keep_given; row_skew = keep_skew;
    PK_NOSW_LEAVE();
    emit(bad ? "[row-give] RED\r\n" : "[row-give] PASS\r\n");
    return bad;
}

/* `nodes ipw` (N2): pk_node_ip_like, the address snf and ss6 send to.
 *   on 10.1/16, from narrow 3 and from wide 300: node 3 is 10.1.0.4, node 300
 *   is 10.1.1.45 (the same as pk_node_ip); on a LAN 192.168.10.5: node 3 is
 *   192.168.10.4 (as before). Falsifier -DN2_NC_IP_OLD (wide self to narrow). */
static UW ipw_ip(UB a, UB b, UB c, UB d) { return (UW)a | ((UW)b << 8) | ((UW)c << 16) | ((UW)d << 24); }
int pk_node_ip_self_test(void (*emit)(const char *))
{
    int bad = 0;
    const UW me3 = pk_node_ip(3), me300 = pk_node_ip(300), lan = ipw_ip(192, 168, 10, 5);
#define IT(c, what) do { if (!(c)) { emit("[ipw] FAIL " what "\r\n"); bad++; } } while (0)
    IT(me3 == ipw_ip(10, 1, 0, 4) && me300 == ipw_ip(10, 1, 1, 45), "base: pk_node_ip 3 and 300");
    IT(pk_node_ip_like(3, me3) == ipw_ip(10, 1, 0, 4), "narrow self to narrow");
    IT(pk_node_ip_like(300, me3) == me300, "narrow self to wide");
    IT(pk_node_ip_like(3, me300) == ipw_ip(10, 1, 0, 4), "wide self to narrow (10.1.1.4 before)");
    IT(pk_node_ip_like(299, me300) == pk_node_ip(299), "wide self to wide");
    IT(pk_node_ip_like(3, lan) == ipw_ip(192, 168, 10, 4), "a LAN keeps its first three bytes");
#undef IT
    emit(bad ? "[ipw] RED\r\n" : "[ipw] PASS (snf/ss6 addresses: pk_node_ip on 10.1/16, the old form on a LAN)\r\n");
    return bad;
}
#endif

/* IP for node n: 10.1.0.(n+1) = (n+1)<<24 | 0x0000010A */
static UW node_base_ip(pk_node_t n)
{
    return pk_node_ip(n);
}

static const char *node_state_str(UB state)
{
    switch (state) {
    case DNODE_ALIVE:   return "alive  ";
    case DNODE_SUSPECT: return "suspect";
    case DNODE_DEAD:    return "DEAD   ";
    default:            return "unknown";
    }
}

/* ------------------------------------------------------------------ */
/* Deduplication table — prevents double-execution on retransmit      */
/* ------------------------------------------------------------------ */

#define DEDUP_SIZE  16
/* A caller sends the same seq again for about 2 s (drpc_call). Older entries
 * are another call: its seq starts at 1 again after a reboot, and it must be
 * executed, not answered from the call before the reboot. */
#define DEDUP_KEEP_MS  5000

typedef struct {
    pk_node_t src_node;
    UH  seq;
    UH  call_id;
    UW  obj_id;
    UW  at_ms;
    W   result;
    UB  valid;
} DEDUP_ENTRY;

static UW dedup_now(void)
{
    SYSTIM st;
    tk_get_otm(&st);
    return (UW)st.lo;
}

static DEDUP_ENTRY dedup_table[DEDUP_SIZE];
static INT         dedup_next = 0;

static INT dedup_check(const DRPC_PKT *req, W *result_out)
{
    UW now = dedup_now();
    for (INT i = 0; i < DEDUP_SIZE; i++) {
        if (dedup_table[i].valid
            && dedup_table[i].src_node == req->src_node
            && dedup_table[i].seq      == req->seq
            && dedup_table[i].call_id  == req->call_id
            && dedup_table[i].obj_id   == req->obj_id
            && now - dedup_table[i].at_ms < DEDUP_KEEP_MS) {
            *result_out = dedup_table[i].result;
            return 1;
        }
    }
    return 0;
}

static void dedup_record(const DRPC_PKT *req, W result)
{
    dedup_table[dedup_next].src_node = req->src_node;
    dedup_table[dedup_next].seq      = req->seq;
    dedup_table[dedup_next].call_id  = req->call_id;
    dedup_table[dedup_next].obj_id   = req->obj_id;
    dedup_table[dedup_next].at_ms    = dedup_now();
    dedup_table[dedup_next].result   = result;
    dedup_table[dedup_next].valid    = 1;
    dedup_next = (dedup_next + 1) % DEDUP_SIZE;
}

/* ------------------------------------------------------------------ */
/* Pending RPC call table                                              */
/*                                                                     */
/* Race-free rule: set in_use = 1 LAST so drpc_rx never sees a slot   */
/* with in_use=1 but seq/sem not yet written.                          */
/* ------------------------------------------------------------------ */

#define MAX_PENDING  4

typedef struct {
    UH  seq;
    pk_node_t dst_node;   /* used to cancel calls when that node goes DEAD  */
    UB  in_use;     /* MUST be set last on write, read first on check  */
    ID  sem;
    W   result;
} DRPC_PENDING;

static DRPC_PENDING pending[MAX_PENDING];
static UH           drpc_seq_ctr = 1;   /* never wraps to 0             */

/* Claim a pending slot for one call: find a free one, take a seq, fill it,
 * in_use last. Before 2026-10-07 the search and the claim were split by
 * tk_cre_sem (which may dispatch) and, since the exit dispatch, by any
 * instruction: two callers could take the same slot, and one of them would
 * wait on a semaphore nobody signals (or read the other's result). So the
 * whole claim is one no-switch region, with no tk_* call inside (the caller
 * creates the semaphore first). -DDRPC_FAULT_SLOW_CLAIM=<spins> widens the
 * gap between the search and the claim for `tkconf nosw` N26. Returns the
 * slot, or -1 if the table is full. */
static INT drpc_claim(pk_node_t dst_node, ID sem, UH *seq_out)
{
    INT slot = -1;
    PK_NOSW_ENTER();
    for (INT i = 0; i < MAX_PENDING; i++) {
        if (!pending[i].in_use) { slot = i; break; }
    }
#ifdef DRPC_FAULT_SLOW_CLAIM
    for (volatile UW z_ = 0; z_ < (UW)(DRPC_FAULT_SLOW_CLAIM); z_++) { }
#endif
    if (slot >= 0) {
        UH seq = drpc_seq_ctr++;
        if (drpc_seq_ctr == 0) drpc_seq_ctr = 1;   /* never use seq=0 */
        /* Write fields, in_use LAST to keep slot invisible until ready */
        pending[slot].seq      = seq;
        pending[slot].dst_node = dst_node;
        pending[slot].result   = E_TMOUT;
        pending[slot].sem      = sem;
        pending[slot].in_use   = 1;         /* ← visible to drpc_rx from here */
        *seq_out = seq;
    }
    PK_NOSW_LEAVE();
    return slot;
}

/* `tkconf nosw` N26-N27 (hosted x86_64 pool_preempt.c): claim, check that the
 * slot still holds this claim, release. No semaphore, no network. Hosted
 * only, so bare metal carries just the claim. */
#ifdef _TK_HOSTED_LIBC_
INT drpc_probe_claim(UH *seq) { return drpc_claim(0, 0, seq); }
BOOL drpc_probe_mine(INT slot, UH seq)
{
    return slot >= 0 && slot < MAX_PENDING && pending[slot].in_use && pending[slot].seq == seq;
}
void drpc_probe_release(INT slot)
{
    if (slot < 0 || slot >= MAX_PENDING) return;
    pending[slot].seq    = 0;
    pending[slot].in_use = 0;
}
#endif

/* Cancel all pending calls to dst_node (called when node → DEAD) */
static void pending_cancel_node(pk_node_t dst_node)
{
    for (INT i = 0; i < MAX_PENDING; i++) {
        if (pending[i].in_use && pending[i].dst_node == dst_node) {
            pending[i].result = E_NOEXS;
            tk_sig_sem(pending[i].sem, 1);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Remote function table                                               */
/* ------------------------------------------------------------------ */

static void remote_hello(INT stacd, void *exinf)
{
    (void)stacd;
    const char *src = exinf ? (const char *)exinf : "?";
    dp_puts("\r\n[remote] Hello from node "); dp_puts(src); dp_puts("!\r\n");
    dp_puts("p-kernel> ");
    tk_exd_tsk();
}

static void remote_counter(INT stacd, void *exinf)
{
    (void)exinf;
    dp_puts("\r\n[remote] Counter started (called by node ");
    dp_putdec((UW)stacd); dp_puts(")\r\n");
    for (INT i = 1; i <= 5; i++) {
        dp_puts("[remote] count = "); dp_putdec((UW)i); dp_puts("\r\n");
        tk_dly_tsk(1000);
    }
    dp_puts("[remote] Counter done\r\n");
    dp_puts("p-kernel> ");
    tk_exd_tsk();
}

/*
 * sensor_pub タスク (rfunc 0x0003)
 * K-DDS トピック "sensor/watchdog" へ 1 秒ごとに alive メッセージを発行する。
 * heal.c が DEAD ノードの代わりに起動する長期常駐タスク。
 */
static void remote_sensor_pub(INT stacd, void *exinf)
{
    (void)exinf;
    dp_puts("\r\n[sensor_pub] started on node ");
    dp_putdec((UW)drpc_my_node);
    dp_puts(" (took over from node ");
    dp_putdec((UW)stacd); dp_puts(")\r\n");

    W h = kdds_open("sensor/watchdog", KDDS_QOS_LATEST_ONLY);
    if (h < 0) {
        dp_puts("[sensor_pub] kdds_open failed\r\n");
        tk_exd_tsk();
    }

    UW seq = 0;
    for (;;) {
        seq++;
        /* "alive:NNNN" メッセージを発行 */
        char msg[24];
        const char *pfx = "alive:";
        INT mi = 0;
        for (; pfx[mi - (mi > 5 ? 6 : 0)] && mi < 6; mi++) msg[mi] = pfx[mi];
        /* seq を 10 進で追記 */
        char nbuf[12]; INT ni = 11; nbuf[ni] = '\0';
        UW sv = seq;
        if (sv == 0) { nbuf[--ni] = '0'; } else {
            while (sv > 0 && ni > 0) { nbuf[--ni] = (char)('0' + sv % 10); sv /= 10; }
        }
        for (; nbuf[ni]; ni++) msg[mi++] = nbuf[ni];
        msg[mi] = '\0';

        kdds_pub(h, msg, mi + 1);
        dp_puts("[sensor_pub] pub \""); dp_puts(msg); dp_puts("\"\r\n");
        tk_dly_tsk(1000);
    }
}

typedef void (*RTASK_FN)(INT, void *);
typedef struct { UH id; RTASK_FN fn; } RFUNC_ENTRY;

static const RFUNC_ENTRY rfunc_table[] = {
    { 0x0001, remote_hello      },
    { 0x0002, remote_counter    },
    { 0x0003, remote_sensor_pub },
    { 0,      NULL              }
};

/* ------------------------------------------------------------------ */
/* Local task creation for DRPC_CALL_CRE_TSK                          */
/* ------------------------------------------------------------------ */

/* Per-node caller-string storage (safe for the task's lifetime).
 * N3 2b hosted: sized by the 8-bit wire id (256), not by DNODE_MAX, so it
 * does not grow with the fleet; ids >= 100 get their third digit. */
#if defined(DNODE_ROWS_IN_SLOTS)
#define CALLER_STRS_N 256
#else
#define CALLER_STRS_N DNODE_MAX
#endif
static char caller_strs[CALLER_STRS_N][4];

static W drpc_local_cre_tsk(UH func_id, INT pri, pk_node_t caller_node)
{
    RTASK_FN fn = NULL;
    for (INT i = 0; rfunc_table[i].fn; i++) {
        if (rfunc_table[i].id == func_id) { fn = rfunc_table[i].fn; break; }
    }
    if (!fn) {
        dp_puts("[drpc] unknown func_id 0x"); dp_puthex(func_id); dp_puts("\r\n");
        return E_PAR;
    }
    if (caller_node < CALLER_STRS_N) {
        INT ci = 0;
#if defined(DNODE_ROWS_IN_SLOTS)
        if (caller_node >= 100)
            caller_strs[caller_node][ci++] = (char)('0' + caller_node / 100);
        if (caller_node >= 10)
            caller_strs[caller_node][ci++] = (char)('0' + caller_node / 10 % 10);
#else
        if (caller_node >= 10)
            caller_strs[caller_node][ci++] = (char)('0' + caller_node / 10);
#endif
        caller_strs[caller_node][ci++] = (char)('0' + caller_node % 10);
        caller_strs[caller_node][ci]   = '\0';
    }
    T_CTSK ct = {
        .exinf   = (VP)(caller_node < CALLER_STRS_N ? caller_strs[caller_node] : "?"),
        .tskatr  = TA_HLNG | TA_RNG0,
        .task    = (FP)fn,
        .itskpri = (pri >= 1 && pri <= 10) ? pri : 4,
        .stksz   = 4096
    };
    ID tid = tk_cre_tsk(&ct);
    if (tid < E_OK) return (W)tid;
    tk_sta_tsk(tid, (INT)caller_node);
    return (W)tid;
}

/*
 * drpc_local_restart — heal.c から呼ぶ公開ラッパー
 * DEAD ノードの代わりにローカルでタスクを再起動する。
 */
W drpc_local_restart(UH func_id, INT pri, pk_node_t caller_node)
{
    return drpc_local_cre_tsk(func_id, pri, caller_node);
}

/* ------------------------------------------------------------------ */
/* RPC dispatch — called on the receiver side inside drpc_rx          */
/* ------------------------------------------------------------------ */

static W drpc_dispatch(pk_node_t src, UH call_id, UW obj_id, W a0, W a1, W a2)
{
    (void)a1; (void)a2;
    switch (call_id) {
    case DRPC_CALL_PING:
        return (W)drpc_my_node;
    case DRPC_CALL_CRE_TSK:
        return drpc_local_cre_tsk((UH)obj_id, (INT)a0, src);
    case DRPC_CALL_SIG_SEM:
        return (W)tk_sig_sem((ID)GOBJ_LOCAL(obj_id), (INT)a0);
    case DRPC_CALL_INFER: {
        /* a0 = SENSOR_PACK(temp,hum,press,light) */
        B input[4] = {
            SENSOR_UNPACK_T(a0),
            SENSOR_UNPACK_H(a0),
            SENSOR_UNPACK_P(a0),
            SENSOR_UNPACK_L(a0),
        };
        /* ONE BRAIN (wave 18): the remote node answers with the SAME
         * G22-gossiped learned Transformer (dtr), not ai_job.c's hand-
         * written-constant mlp_forward. So a distributed moe_infer's
         * returned class is the learned brain on whichever node ran it. */
        UB cls = dtr_classify(input);
        galaxy_emit(EV_DRPC_IN, src, drpc_my_node, DRPC_CALL_INFER, (UH)cls);  /* S5: an arriving ripple hits my star (galaxy.md) */
        dp_puts("[drpc/infer] from node "); dp_putdec((UW)src);
        dp_puts("  class="); dp_putdec((UW)cls); dp_puts("\r\n");
        return (W)cls;
    }
    default:
        return E_NOSPT;
    }
}

/* ------------------------------------------------------------------ */
/* Helper: send a reply packet                                         */
/* ------------------------------------------------------------------ */

static void send_reply(UW dst_ip, const DRPC_PKT *req, W result)
{
    DRPC_PKT rep = *req;
    rep.type     = DRPC_REPLY;
    rep.src_node = pk_node_v1(drpc_my_node);
    rep.dst_node = req->src_node;
    rep.result   = result;
    /* Best-effort: if ARP not resolved the reply is dropped (caller retransmits) */
    udp_send(dst_ip, DRPC_PORT, DRPC_PORT, (const UB *)&rep, (UH)sizeof(rep));
}

/* ------------------------------------------------------------------ */
/* UDP receive callback (registered on DRPC_PORT by drpc_init)        */
/* ------------------------------------------------------------------ */

void drpc_rx(UW src_ip, UH src_port, const UB *data, UH len)
{
    (void)src_port;
    if (len < (UH)sizeof(DRPC_PKT)) return;

    const DRPC_PKT *pkt = (const DRPC_PKT *)data;
    if (pkt->magic != DRPC_MAGIC || pkt->version != DRPC_VERSION) return;

    switch (pkt->type) {

    /* ---- Heartbeat: update node table ---- */
    case DRPC_HEARTBEAT: {
        pk_node_t nid = pkt->src_node;
        if (nid >= DNODE_MAX || nid == drpc_my_node) break;

        UB old_state = DROW(nid).state;
#if defined(_TK_HOSTED_LIBC_) && !defined(N2C_NC_RX_REVIVE)
        /* N2c stage 2 (research/n2c-identity.md §10 1): a heartbeat carries no
         * incarnation, so it does not bring a DEAD peer back (SWIM does) */
        if (old_state == DNODE_DEAD) break;
#endif
        DROWW(nid).node_id = nid;
        DROWW(nid).ip      = src_ip;
        DROWW(nid).missed  = 0;
        DROWW(nid).state   = DNODE_ALIVE;

        if (old_state != DNODE_ALIVE) {
            dp_puts("[drpc] node "); dp_putdec(nid);
            dp_puts(old_state == DNODE_UNKNOWN ? " discovered" : " recovered");
            dp_puts("  IP="); dp_puts(ip_str(src_ip)); dp_puts("\r\n");
        }
        break;
    }

    /* ---- Incoming RPC request: execute and reply ---- */
    case DRPC_REQ: {
        if (pkt->dst_node != drpc_my_node) break;

        /* Dedup check: retransmitted request → replay cached reply */
        W result;
        if (dedup_check(pkt, &result)) {
            send_reply(src_ip, pkt, result);
            break;
        }

        /* Execute */
        result = drpc_dispatch(pkt->src_node, pkt->call_id, pkt->obj_id,
                               pkt->arg[0], pkt->arg[1], pkt->arg[2]);

        /* Record for idempotency, then reply */
        dedup_record(pkt, result);
        send_reply(src_ip, pkt, result);
        break;
    }

    /* ---- RPC reply: wake the waiting caller ---- */
    case DRPC_REPLY: {
        for (INT i = 0; i < MAX_PENDING; i++) {
            /* Read in_use first (guaranteed to be set last on write) */
            if (!pending[i].in_use) continue;
            if (pending[i].seq != pkt->seq) continue;
            pending[i].result = pkt->result;
            tk_sig_sem(pending[i].sem, 1);
            break;
        }
        break;
    }
    }
}

/* ------------------------------------------------------------------ */
/* Blocking RPC call with retransmit                                   */
/*                                                                     */
/* Sends REQ and waits up to 500 ms for reply.                        */
/* On timeout, retransmits up to 4 times → 2 s total.                */
/* Aborts immediately if the target node transitions to DEAD.         */
/* ------------------------------------------------------------------ */

W drpc_call(pk_node_t dst_node, UH call_id, UW obj_id, W a0, W a1, W a2)
{
    /* SEC-OOB-DRPC (external audit 2026-06-13): dst_node is UB (0..255) but
     * dnode_table has DNODE_MAX(==64) slots. Reject out-of-range ids BEFORE
     * any dnode_table[dst_node] access below (:422,:482) — the same bound the
     * wire-rx path (:359) and dtk_infer (:720) already enforce. id 64..255
     * was an out-of-bounds read AND write. */
    if (dst_node >= DNODE_MAX) {
        dp_puts("[drpc] bad node id "); dp_putdec(dst_node);
        dp_puts(" (>= DNODE_MAX)\r\n");
        return E_PAR;
    }

    /* Early out: dead node */
    if (DROW(dst_node).state == DNODE_DEAD) {
        dp_puts("[drpc] node "); dp_putdec(dst_node); dp_puts(" is DEAD\r\n");
        return E_NOEXS;
    }

    /* S5 (galaxy.md): an outgoing ray leaves my star toward dst_node. */
    galaxy_emit(EV_DRPC_OUT, drpc_my_node, dst_node, call_id, 0);

    /* Create the reply semaphore, then claim a free pending slot */
    T_CSEM cs = { .exinf = NULL, .sematr = TA_TFIFO, .isemcnt = 0, .maxsem = 1 };
    ID sem = tk_cre_sem(&cs);
    if (sem < E_OK) return (W)sem;

    UH seq = 0;
    INT slot = drpc_claim(dst_node, sem, &seq);
    if (slot < 0) {
        tk_del_sem(sem);
        dp_puts("[drpc] pending table full\r\n");
        return E_LIMIT;
    }

    /* Build request packet (const after this point) */
    DRPC_PKT pkt = { 0 };
    pkt.magic    = DRPC_MAGIC;
    pkt.version  = DRPC_VERSION;
    pkt.type     = DRPC_REQ;
    pkt.seq      = seq;
    pkt.src_node = pk_node_v1(drpc_my_node);
    pkt.dst_node = pk_node_v1(dst_node);
    pkt.call_id  = call_id;
    pkt.obj_id   = obj_id;
    pkt.arg[0]   = a0; pkt.arg[1] = a1; pkt.arg[2] = a2;

    UW dst_ip = node_base_ip(dst_node);

    /* ---- Initial send with ARP retry (max 3 × 200 ms = 600 ms) ---- */
    for (INT ar = 0; ar < 3; ar++) {
        if (udp_send(dst_ip, DRPC_PORT, DRPC_PORT,
                     (const UB *)&pkt, (UH)sizeof(pkt)) == 0) break;
        tk_dly_tsk(200);   /* wait for ARP reply */
    }

    /* ---- Retransmit loop: 4 × 500 ms = 2 s ---- */
    W result = E_TMOUT;
    for (INT retry = 0; retry < 4; retry++) {
        ER er = tk_wai_sem(sem, 1, 500);    /* 500 ms window per attempt */
        if (er == E_OK) {
            result = pending[slot].result;
            break;
        }
        /* Abort if node died while we were waiting */
        if (DROW(dst_node).state == DNODE_DEAD) {
            dp_puts("[drpc] node died during call\r\n");
            result = E_NOEXS;
            break;
        }
        /* Retransmit */
        if (retry < 3) {
            dp_puts("[drpc] retransmit #"); dp_putdec((UW)(retry + 1));
            dp_puts(" -> node "); dp_putdec(dst_node); dp_puts("\r\n");
            udp_send(dst_ip, DRPC_PORT, DRPC_PORT,
                     (const UB *)&pkt, (UH)sizeof(pkt));
        }
    }

    /* Clean up pending slot */
    pending[slot].seq    = 0;
    pending[slot].in_use = 0;
    tk_del_sem(sem);

    if (result == E_TMOUT)
        dp_puts("[drpc] RPC timed out (all retransmits exhausted)\r\n");

    return result;
}

/* ------------------------------------------------------------------ */
/* Initialisation                                                      */
/* ------------------------------------------------------------------ */

void drpc_init(pk_node_t my_node_id, UW my_ip)
{
    drpc_my_node = my_node_id;
    net_my_ip    = my_ip;

    /* Make the "not yet heard from" state explicit for every other
     * slot. BSS zero-init gives this for free (DNODE_UNKNOWN == 0),
     * but writing it out documents the dependency and keeps the
     * table correct under future allocation strategies that don't
     * use BSS (e.g. a dynamically allocated table). */
#if defined(DNODE_ROWS_IN_SLOTS)
    dnode_rows_reset();     /* N3 2b: only the rows that exist; no slot is taken */
#else
    for (UB i = 0; i < DNODE_MAX; i++) {
        DROWW(i).state   = DNODE_UNKNOWN;
        DROWW(i).ip      = 0;
        DROWW(i).missed  = 0;
        DROWW(i).node_id = i;
    }
#endif

    /* Register self in the table (N2b: a wide self has no row in dnode_table,
     * which holds the narrow peers; it is alive by being drpc_my_node). */
    if (PK_NODE_IN_TABLE(my_node_id)) {
        DROWW(my_node_id).node_id = my_node_id;
        DROWW(my_node_id).ip      = my_ip;
        DROWW(my_node_id).state   = DNODE_ALIVE;
        DROWW(my_node_id).missed  = 0;
    }

    /* Pre-seed ARP for the whole cluster. The virtual-cluster addressing
     * is fully deterministic — node d has IP 10.1.0.(d+1) and MAC
     * 52:54:00:00:00:0(d+1) — so we never need a runtime ARP round-trip to
     * reach a peer. Without this, a node learned only via SWIM gossip (not
     * a direct packet) has no ARP entry, so ip_send() drops the first
     * datagram to it and returns -1; one-shot senders like kdds_pub never
     * retry, silently losing e.g. DKVA partials back to the requester. */
#ifdef _TK_HOSTED_LIBC_
    /* N2b: a wide self's address has its high byte in the third octet
     * (pk_node_ip); the narrow peers it seeds are on x.y.0.(d+1). */
    UW net = my_ip & (PK_NODE_IS_WIDE(my_node_id) ? 0x0000FFFFUL : 0x00FFFFFFUL);
    for (pk_node_t d = 0; d < DNODE_MAX; d++) {
        UW  ip      = ((UW)(d + 1) << 24) | net;
#else
    for (UB d = 0; d < DNODE_MAX; d++) {
        UW  ip      = ((UW)(d + 1) << 24) | (my_ip & 0x00FFFFFFUL);
#endif
        UB  mac[6]  = { 0x52, 0x54, 0x00, 0x00, 0x00, (UB)(d + 1) };
        arp_seed(ip, mac);
    }

    /* Bind UDP port for incoming packets */
    udp_bind(DRPC_PORT, drpc_rx);

    dp_puts("[drpc] node "); dp_putdec(my_node_id);
    dp_puts("  IP="); dp_puts(ip_str(my_ip));
    dp_puts("  port="); dp_putdec(DRPC_PORT);
    dp_puts("\r\n");
}

/* ------------------------------------------------------------------ */
/* Heartbeat task (priority 5)                                         */
/*                                                                     */
/* Every 500 ms:                                                       */
/*   1. Broadcast HEARTBEAT to all potential peers.                    */
/*   2. Age nodes; transition ALIVE→SUSPECT→DEAD on missed heartbeats.*/
/*   3. Cancel pending calls to newly DEAD nodes.                      */
/* ------------------------------------------------------------------ */

/*
 * Node state machine (missed = consecutive missed heartbeat periods):
 *
 *   UNKNOWN  ──heartbeat rx──►  ALIVE
 *   ALIVE    ──missed >= 6 ──►  SUSPECT    (3 s grace)
 *   SUSPECT  ──missed >= 6 ──►  DEAD       (another 3 s)
 *   DEAD     ──heartbeat rx──►  ALIVE      (recovered)
 *   SUSPECT  ──heartbeat rx──►  ALIVE      (recovered)
 */

#define SUSPECT_THRESH  6    /* missed HBs before ALIVE → SUSPECT  */
#define DEAD_THRESH     6    /* missed HBs before SUSPECT → DEAD   */

void drpc_task(INT stacd, void *exinf)
{
    (void)stacd; (void)exinf;

    DRPC_PKT hb = { 0 };
    hb.magic    = DRPC_MAGIC;
    hb.version  = DRPC_VERSION;
    hb.type     = DRPC_HEARTBEAT;
    hb.src_node = pk_node_v1(drpc_my_node);

    for (;;) {
        tk_dly_tsk(500);

        /* Send heartbeat to all potential peers */
        for (pk_node_t n = 0; n < DNODE_MAX; n++) {
            if (n == drpc_my_node) continue;
            /* Skip heartbeat to confirmed-dead nodes to reduce ARP traffic */
            if (DROW(n).state == DNODE_DEAD) continue;
            udp_send(node_base_ip(n), DRPC_PORT, DRPC_PORT,
                     (const UB *)&hb, (UH)sizeof(hb));
        }

        /* Age nodes */
        for (pk_node_t n = 0; n < DNODE_MAX; n++) {
            if (n == drpc_my_node) continue;
            UB st = DROW(n).state;
            /* heal acts once per death; back alive (also by SWIM gossip), the
             * next death counts again */
            if (st == DNODE_ALIVE) heal_on_node_alive(n);
            if (st == DNODE_UNKNOWN || st == DNODE_DEAD) continue;
#if !defined(_TK_HOSTED_LIBC_)
            if (swim_by_helper(n)) continue;   /* reached through a helper: SWIM decides */
#endif

            DROW(n).missed++;

            if (st == DNODE_ALIVE && DROW(n).missed >= SUSPECT_THRESH) {
                DROWW(n).state  = DNODE_SUSPECT;
                DROWW(n).missed = 0;
                dp_puts("[drpc] node "); dp_putdec(n);
                dp_puts(" suspect (no heartbeat for 3 s)\r\n");
            } else if (st == DNODE_SUSPECT && DROW(n).missed >= DEAD_THRESH) {
                DROWW(n).state  = DNODE_DEAD;
                DROWW(n).missed = 0;
                dp_puts("[drpc] node "); dp_putdec(n);
                dp_puts(" DEAD — cancelling pending calls\r\n");
                pending_cancel_node(n);
                heal_on_node_dead(n);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Node table display                                                  */
/* ------------------------------------------------------------------ */

void drpc_nodes_list(void)
{
    dp_puts("[nodes]  ID  State    IP\r\n");
    for (pk_node_t n = 0; n < DNODE_MAX; n++) {
        UB st = DROW(n).state;
        if (n == drpc_my_node) {
            dp_puts("          "); dp_putdec(n);
            dp_puts("  (self)  "); dp_puts(ip_str(net_my_ip)); dp_puts("\r\n");
        } else if (st != DNODE_UNKNOWN) {
            dp_puts("          "); dp_putdec(n);
            dp_puts("  "); dp_puts(node_state_str(st));
            dp_puts("  "); dp_puts(ip_str(DROW(n).ip));
            dp_puts("  (missed="); dp_putdec(DROW(n).missed); dp_puts(")\r\n");
        }
    }
}

/* ------------------------------------------------------------------ */
/* Distributed T-Kernel API                                            */
/* ------------------------------------------------------------------ */

W dtk_cre_tsk(pk_node_t node_id, UH func_id, INT pri)
{
    if (node_id == drpc_my_node)
        return drpc_local_cre_tsk(func_id, pri, drpc_my_node);

    dp_puts("[dtask] -> node "); dp_putdec(node_id);
    dp_puts("  func="); dp_puthex(func_id); dp_puts("\r\n");
    return drpc_call(node_id, DRPC_CALL_CRE_TSK, (UW)func_id, (W)pri, 0, 0);
}

UW dtk_cre_sem(INT isemcnt)
{
    T_CSEM cs = { .exinf = NULL, .sematr = TA_TFIFO,
                  .isemcnt = isemcnt, .maxsem = 64 };
    /* N2b: a global id carries the node in 8 bits; a wide self (299 -> 43)
     * would name a narrow node's semaphore. */
    if (!PK_NODE_IN_TABLE(drpc_my_node)) return (UW)-1;
    ID sid = tk_cre_sem(&cs);
    if (sid < E_OK) return (UW)-1;
    return GOBJ_MAKE(drpc_my_node, (UW)sid);
}

ER dtk_wai_sem(UW gsemid, INT cnt, TMO tmout)
{
    if (GOBJ_NODE(gsemid) != drpc_my_node) {
        dp_puts("[drpc] dtk_wai_sem: semaphore must reside on local node\r\n");
        dp_puts("[drpc] (create with dtk_cre_sem on the waiting node)\r\n");
        return E_NOSPT;
    }
    return tk_wai_sem((ID)GOBJ_LOCAL(gsemid), cnt, tmout);
}

ER dtk_sig_sem(UW gsemid, INT cnt)
{
    if (GOBJ_NODE(gsemid) == drpc_my_node)
        return tk_sig_sem((ID)GOBJ_LOCAL(gsemid), cnt);

    /* SEC-OOB-DRPC: GOBJ_NODE() returns the full byte (0..255); guard the
     * dnode_table index below before drpc_call's own guard can run. */
    if (GOBJ_NODE(gsemid) >= DNODE_MAX) {
        dp_puts("[dsem] bad node id in gsemid\r\n");
        return E_PAR;
    }

    if (DROW(GOBJ_NODE(gsemid)).state == DNODE_DEAD) {
        dp_puts("[dsem] target node is DEAD\r\n");
        return E_NOEXS;
    }
    dp_puts("[dsem] sig -> node "); dp_putdec(GOBJ_NODE(gsemid)); dp_puts("\r\n");
    W r = drpc_call(GOBJ_NODE(gsemid), DRPC_CALL_SIG_SEM, gsemid, (W)cnt, 0, 0);
    return (r >= 0) ? E_OK : (ER)r;
}

/* ------------------------------------------------------------------ */
/* Distributed Inference                                               */
/* ------------------------------------------------------------------ */

ER dtk_infer(pk_node_t node_id, W sensor_packed, UB *class_out, TMO tmout)
{
    (void)tmout;

    /* Local shortcut: if target is self or not in distributed mode */
    if (node_id == drpc_my_node || drpc_my_node == 0xFF) {
        B input[MLP_IN] = {
            SENSOR_UNPACK_T(sensor_packed),
            SENSOR_UNPACK_H(sensor_packed),
            SENSOR_UNPACK_P(sensor_packed),
            SENSOR_UNPACK_L(sensor_packed),
        };
        /* ONE BRAIN (wave 18): local distributed-infer shortcut runs the
         * learned dtr (same brain moe_infer routes/returns/guards with),
         * not the handwritten mlp_forward. */
        UB cls = dtr_classify(input);
        ai_stats.inferences_local++;
        ai_stats.inferences_total++;
        ai_stats.class_count[cls < 3 ? cls : 0]++;
        if (class_out) *class_out = cls;
        return E_OK;
    }

    if (node_id >= DNODE_MAX) return E_PAR;
    if (DROW(node_id).state == DNODE_DEAD) return E_NOEXS;

    dp_puts("[dtk_infer] -> node "); dp_putdec(node_id); dp_puts("\r\n");
    W r = drpc_call(node_id, DRPC_CALL_INFER, 0, sensor_packed, 0, 0);
    if (r < 0) return (ER)r;

    ai_stats.inferences_remote++;
    ai_stats.inferences_total++;
    UB cls = (UB)(r & 0xFF);
    ai_stats.class_count[cls < 3 ? cls : 0]++;
    if (class_out) *class_out = cls;
    return E_OK;
}

/* ------------------------------------------------------------------ */
/* SEC-OOB-DRPC self-test (external audit 2026-06-13)                  */
/*                                                                     */
/* dnode_table[] has DNODE_MAX slots, but node ids on the wire are UB  */
/* (0..255). Every reach that indexes dnode_table[id] must reject      */
/* id >= DNODE_MAX BEFORE touching the array. This cert drives the     */
/* REAL production entry points with an out-of-range id and confirms   */
/* each one is rejected (E_PAR) — no out-of-bounds read or write — and */
/* that a legitimate in-range id still flows past the bound guard.     */
/* Emits "[drpc-oob] PASS" / "[drpc-oob] FAIL ...". Returns 0 on PASS. */
/* ------------------------------------------------------------------ */

INT drpc_oob_self_test(void (*emit)(const char *))
{
    INT fails = 0;

    /* (1) drpc_call itself rejects id 64 and id 255 (the UB extremes). */
    if (drpc_call((UB)DNODE_MAX, DRPC_CALL_PING, 0, 0, 0, 0) != E_PAR) {
        emit("[drpc-oob] FAIL drpc_call(64) not rejected\r\n"); fails++;
    }
    if (drpc_call(255, DRPC_CALL_PING, 0, 0, 0, 0) != E_PAR) {
        emit("[drpc-oob] FAIL drpc_call(255) not rejected\r\n"); fails++;
    }

    /* (2) dtk_cre_tsk routes a remote id through drpc_call — id 64 rejected. */
    if (dtk_cre_tsk((UB)DNODE_MAX, 0x0001, 4) != E_PAR) {
        emit("[drpc-oob] FAIL dtk_cre_tsk(64) not rejected\r\n"); fails++;
    }

    /* (3) dtk_sig_sem derives the node from GOBJ_NODE (a full byte) and would
     *     index dnode_table[64] BEFORE drpc_call's guard — its own guard must
     *     reject. Build a gsemid whose node field is 64 (!= drpc_my_node). */
    if (dtk_sig_sem(GOBJ_MAKE((UB)DNODE_MAX, 1), 1) != E_PAR) {
        emit("[drpc-oob] FAIL dtk_sig_sem(node=64) not rejected\r\n"); fails++;
    }

    /* NOTE: dtk_infer already guarded id>=DNODE_MAX before this audit (:720)
     * AND it short-circuits to LOCAL inference when drpc_my_node==0xFF (a
     * single hosted node), so it never reaches dnode_table[id] in either
     * case — it is not part of the convicted unguarded set and is not
     * exercised here. */

    /* (4) a LEGITIMATE in-range id still flows PAST the bound guard unchanged.
     *     Pick id 63 (highest valid), force it DEAD, and confirm drpc_call
     *     reaches the existing dead-node check (E_NOEXS) — proving the new
     *     guard did not break valid 0..63 traffic. No network I/O. Restore. */
    {
        UB tid = (UB)(DNODE_MAX - 1);
        if (tid == drpc_my_node) tid = (UB)(DNODE_MAX - 2);  /* avoid self */
        UB saved = DROW(tid).state;
        DROWW(tid).state = DNODE_DEAD;
        W r = drpc_call(tid, DRPC_CALL_PING, 0, 0, 0, 0);
        DROWW(tid).state = saved;
        if (r != E_NOEXS) {
            emit("[drpc-oob] FAIL valid in-range id 63 mis-handled "
                 "(expected E_NOEXS via dead-check)\r\n"); fails++;
        }
    }

    if (fails == 0) emit("[drpc-oob] PASS\r\n");
    else            emit("[drpc-oob] FAIL\r\n");
    return fails;
}
