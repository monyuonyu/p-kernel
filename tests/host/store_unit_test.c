/*
 * store_unit_test.c — one section per -DT_<X>; each includes the real
 * arch/common file whole. The calls it makes are stand-ins below; a call no
 * test reaches stays unresolved (run_store_unit.sh links that way).
 * "A switch" is simulated at the places where the timer can make one: inside
 * a call into another file, or when the outermost no-switch region ends.
 */
#if defined(T_DAG)
#include "../../arch/common/pfs_dag.c"
#elif defined(T_REPL) || defined(T_BOOTLIST)
#include "../../arch/common/pfs_repl.c"
#elif defined(T_PROTECT)
#include "../../arch/common/protect.c"
#elif defined(T_MOE)
#include "../../arch/common/moe.c"
#elif defined(T_LINEAGE)
#include "../../arch/common/lm_self.c"
#elif defined(T_DTR)
#include "../../arch/common/dtr.c"
#elif defined(T_DRPC)
#include "../../arch/common/drpc.c"
#elif defined(T_DPROC)
#include "../../arch/common/dproc.c"
#elif defined(T_KLOADER)
#include "../../arch/common/kloader_task.c"
#elif defined(T_DMN)
#include "../../arch/common/dmn.c"
#endif
#include <stdio.h>
#include <string.h>
#include <setjmp.h>

static int fails;
static void check(const char *what, int ok)
{
    printf("[store-unit] %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) fails++;
}

/* everything printed, for the lines a test looks for */
static char out[65536]; static int outn;
void sio_send_frame(const UB *b, INT n)
{
    if (outn + n >= (int)sizeof out) outn = 0;
    memcpy(out + outn, b, (size_t)n); outn += n; out[outn] = 0;
}
INT tm_putstring(const UB *s) { sio_send_frame(s, (INT)strlen((const char *)s)); return 0; }
static int nosw_depth;
static void (*on_switch)(void);          /* another task, let in once */
static void maybe_switch(void) { if (on_switch && !nosw_depth) { void (*f)(void) = on_switch; on_switch = 0; f(); } }
void pk_nosw_enter(void) { nosw_depth++; }
void pk_nosw_leave(void) { if (--nosw_depth == 0) maybe_switch(); }
#if !defined(T_DRPC)
pk_node_t drpc_my_node = 1;
#endif

/* ---- a block store: id = 8 bytes of FNV, the rest zero ---- */
#if defined(T_DAG) || defined(T_REPL) || defined(T_LINEAGE) || defined(T_BOOTLIST)
static struct { U1 id[PFS_ID_LEN]; U1 d[PFS_BLOCK_MAX]; UW n; } blk[256]; static int nblk;
void pfs_id_compute(const void *b, UW n, U1 id[PFS_ID_LEN])
{
    unsigned long long h = 14695981039346656037ULL;
    for (UW i = 0; i < n; i++) h = (h ^ ((const U1 *)b)[i]) * 1099511628211ULL;
    memset(id, 0, PFS_ID_LEN); memcpy(id, &h, 8); id[31] = 1;
}
static int blk_find(const U1 *id) { for (int i = 0; i < nblk; i++) if (!memcmp(blk[i].id, id, PFS_ID_LEN)) return i; return -1; }
static void blk_add(const void *b, UW n, U1 *id)
{
    pfs_id_compute(b, n, id);
    if (blk_find(id) >= 0) return;
    memcpy(blk[nblk].id, id, PFS_ID_LEN); memcpy(blk[nblk].d, b, n); blk[nblk++].n = n;
}
INT pfs_has(const U1 id[PFS_ID_LEN]) { return blk_find(id) >= 0; }
INT pfs_get(const U1 id[PFS_ID_LEN], void *b, UW max)
{
    int i = blk_find(id);
    if (i < 0) return PFS_E_NOTFOUND;
    memcpy(b, blk[i].d, blk[i].n < max ? blk[i].n : max);
    INT n = (INT)blk[i].n;
    maybe_switch();
    return n;
}
#endif

#if defined(T_DAG)
INT pfs_repl_put(const void *b, UW n, U1 *id) { blk_add(b, n, id); maybe_switch(); return PFS_OK; }
void pfs_repl_want(const U1 id[PFS_ID_LEN]) { (void)id; }
W kdds_pub(W h, const void *d, W n) { (void)h; (void)d; (void)n; return 0; }
static int dur_on, dur_rc, ark_on;
int pfs_dur_active(void) { return dur_on; }
int pfs_dur_write(const char *f, const void *d, unsigned n) { (void)f; (void)d; (void)n; return dur_rc; }
int pfs_dur_read(const char *f, void *b, unsigned n) { (void)f; (void)b; (void)n; return -1; }
int pfs_ark_active(void) { return ark_on; }
static U1 note[4096]; static int note_n = -1, note_rc;
int pfs_ark_note_put(const void *d, unsigned n) { if (!note_rc) memcpy(note, d, note_n = (int)n); return note_rc; }
int pfs_ark_note_get(void *b, unsigned n) { if (b && note_n > 0) memcpy(b, note, (unsigned)note_n < n ? (unsigned)note_n : n); return note_n; }
#define N(s) ((const UB *)(s)), (sizeof(s) - 1)
static char other[8]; static INT other_rc;
static void read_b(void) { other_rc = pfs_dag_read(N("b/y"), other, sizeof other); }
static int sw_skip;                          /* switch at the n-th place from here */
static void sw_later(void) { if (sw_skip-- > 0) { on_switch = sw_later; return; } read_b(); }
static int twin_skip, twin_done;
static void twin_later(void)
{
    if (twin_skip-- > 0) { on_switch = twin_later; return; }
    twin_done = 1; pfs_dag_save(N("s/n"), "twin", 4);
}
static void run(void)
{
    char t[8] = { 0 };
    for (int i = 0; i < 5; i++) pfs_dag_save(N("b/y"), "B", 1);
    pfs_dag_save(N("a/x"), "A1", 2); pfs_dag_save(N("a/x"), "A2", 2);

    PFSD_REF *r = ref_find("a/x", 3);
    on_switch = read_b;                           /* a reader of b/y inside a save of a/x */
    pfs_dag_save(N("a/x"), "A3", 2);
    check("dag: a read by another task inside a save (content put)", r->e.seq == 3 && other_rc == 1 && other[0] == 'B');
    /* the same with the switch at each later call of the save */
    int bad = 0;
    for (int at = 1; at < 4; at++) {
        sw_skip = at;
        char c[3] = { 'C', (char)('0' + at), 0 };
        on_switch = sw_later;
        UW want = r->e.seq + 1;
        pfs_dag_save(N("a/x"), c, 2);
        if (r->e.seq != want) bad++;
        on_switch = 0;
    }
    check("dag: the ref takes the seq of its own manifest", !bad);
    bad = 0;
    for (int at = 0; at < 3; at++) {
        sw_skip = at;
        on_switch = sw_later;
        memset(t, 0, sizeof t);
        INT n = pfs_dag_read(N("a/x"), t, sizeof t);
        if (n != 2 || t[0] != 'C') bad++;
        on_switch = 0;
    }
    check("dag: a read gives its own object's content", !bad);

    /* another task saves the same name at each switch place of a save: both stay in the chain */
    bad = 0;
    for (int at = 0; at < 4; at++) {
        pfs_dag_save(N("s/n"), "old", 3);
        PFSD_REF *q = ref_find("s/n", 3);
        UW was = q->e.seq;
        twin_skip = at; on_switch = twin_later;
        INT rc = pfs_dag_save(N("s/n"), "mine", 4);
        on_switch = 0;
        char c1[8] = { 0 }, c2[8] = { 0 };
        INT n1 = pfs_dag_read_at(N("s/n"), was + 1, c1, sizeof c1), n2 = pfs_dag_read_at(N("s/n"), was + 2, c2, sizeof c2);
        int twin = twin_done;
        twin_done = 0;
        if (twin && (rc != PFS_OK || q->e.seq != was + 2 || n1 < 0 || n2 < 0 || (c1[0] == 't') + (c2[0] == 't') != 1)) bad++;
        if (at == 0 && !twin) bad++;
    }
    check("dag: two saves of one name at once are two versions", !bad);

    /* a peer's ref at the end of the count: the next own save still gets through */
    PFSD_REF_ENT far = ref_find("s/n", 3)->e;
    UW top = far.seq;
    far.seq = 0xFFFFFFFFu; far.head[0] ^= 1;
    merge_entry(&far);
    pfs_dag_save(N("s/n"), "own", 3);
    check("dag: a peer cannot bring a name to the end of its count", ref_find("s/n", 3)->e.seq == top + 1);

    /* a version further back than the walk */
    for (int i = 0; i < 40; i++) { char c[4]; sprintf(c, "v%d", i); pfs_dag_save(N("long"), c, (UW)strlen(c)); }
    for (int i = 40; i < 70; i++) { char c[4]; sprintf(c, "v%d", i % 40); pfs_dag_save(N("long"), c, (UW)strlen(c)); }
    outn = 0;
    pfs_dag_cmd(N("cat long @1"));
    check("dag: cat @seq beyond PFSD_LOG_MAX says so, prints no other version", !strstr(out, "cat 'long'") && strstr(out, "PFSD_LOG_MAX"));
    outn = 0;
    pfs_dag_cmd(N("cat long @69"));
    check("dag: cat @seq in reach still works", strstr(out, "cat 'long' seq=69: v28") != 0);
    /* the durable name table */
    dur_on = 1; dur_rc = -1;
    check("dag: a ref table that did not reach the disk is reported", pfs_dag_save(N("a/x"), "D", 1) == PFS_E_DURABLE);
    dur_rc = 0;
    check("dag: and a good write is PFS_OK", pfs_dag_save(N("a/x"), "E", 1) == PFS_OK);

    /* a peer's beacon: its names are adopted, but not its rules (law/floor) */
    PFSD_REF_ENT p = refs[0].e;
    p.seq = 9; p.name_len = 6;  memcpy(p.name, "peer/x", 6);    merge_entry(&p);
    check("dag: a peer's name is adopted", ref_find("peer/x", 6) != 0);
    p.name_len = 9;             memcpy(p.name, "law/floor", 9); merge_entry(&p);
    check("dag: a peer's law/floor is not", ref_find("law/floor", 9) == 0);
    /* the ark image alone keeps the names too */
    dur_on = 0; ark_on = 1;
    char c[8] = { 0 };
    int saved = pfs_dag_save(N("a/x"), "ARK", 3) == PFS_OK;
    memset(refs, 0, sizeof refs);                 /* a restart */
    pfs_dag_restore();
    check("dag: the ark image alone: a name survives a restart",
          saved && pfs_dag_read(N("a/x"), c, sizeof c) == 3 && !memcmp(c, "ARK", 3) && ref_find("peer/x", 6));
    note_rc = -1;
    check("dag: a table that did not reach the image is reported", pfs_dag_save(N("a/x"), "F", 1) == PFS_E_DURABLE);
    note_rc = 0;
    /* beside a directory: the higher seq of the two tables; an image without one */
    r = ref_find("a/x", 3); UW hi = r ? r->e.seq : 0;
    dur_on = 1; if (r) r->e.seq = hi + 5;
    outn = 0; pfs_dag_restore();
    check("dag: an image table that is behind does not put a name back", r && r->e.seq == hi + 5);
    if (r) r->e.seq = 1;
    pfs_dag_restore();
    check("dag: one that is ahead does", r && r->e.seq == hi - 1);
    note_n = -1; pfs_dag_restore();
    check("dag: an image without a table changes nothing", r && r->e.seq == hi - 1);
    pfs_dag_save(N("a/x"), "G", 1);
    check("dag: and gets none beside a directory", note_n == -1);
    if (r) r->e.seq = hi - 1;
    dur_on = 0; note_n = 20; memset(note, 0x55, 20); pfs_dag_restore();
    check("dag: a table that is not one is refused", r && r->e.seq == hi - 1 && strstr(out, "bad magic"));
}

#elif defined(T_REPL)
static U1 a[PFS_BLOCK_MAX], b[PFS_BLOCK_MAX], ida[PFS_ID_LEN], idb[PFS_ID_LEN];
static int mixed, sent_a, sent_b;
INT pfs_slot_info(UW i, U1 *id, UW *n, pk_node_t *o) { (void)i; (void)id; (void)n; (void)o; return 0; }
int pfs_dur_origin_of(const U1 *id) { (void)id; return -1; }
W pmesh_send(pk_node_t d, UH port, const UB *p, UH n)
{
    const PFSR_BLK_PKT *k = (const PFSR_BLK_PKT *)p; (void)port; (void)n;
    int isa = !memcmp(k->id, ida, PFS_ID_LEN);
    if (k->data[0] != (isa ? 0xAA : 0xBB) || (d == 2) != isa) mixed++;
    if (isa) sent_a++; else sent_b++;
    pk_nosw_enter(); pk_nosw_leave();              /* as pmesh.c: a switch may come here */
    return 0;
}
static void send_b(void) { send_block_to(3, idb); }
static void after_first(void) { if (!sent_a) { on_switch = after_first; return; } send_b(); }
static void run(void)
{
    memset(a, 0xAA, sizeof a); memset(b, 0xBB, sizeof b);
    blk_add(a, sizeof a, ida); blk_add(b, sizeof b, idb);
    on_switch = after_first;                       /* after the first chunk is out */
    send_block_to(2, ida);
    check("repl: two senders do not mix their chunks", !mixed && sent_a == sent_b && sent_a > 1);
}

#elif defined(T_BOOTLIST)
DNODE_TABLE_DEFINE
/* the boot list (pfs_repl.c; research/ark-keys-recovery.md section 2). This node is 1; the
 * holder is played from outside, or is this node itself. Peers 2 and 3 are in the region. */
extern void qsort(void *, size_t, size_t, int (*)(const void *, const void *));   /* stdlib.h does not go with kernel.h */
static U1 files[600][PFS_ID_LEN]; static int nfiles, tabn, held_kept;
static int asks, wants[8]; static pk_node_t ask_to; static U1 ask_after[PFS_ID_LEN], want_id[64][PFS_ID_LEN]; static int nwant;
static PFSR_LIST_PKT ans; static UH ans_len; static int nans; static UW ask_nonce;
static void mkid(U1 *id, int k) { memset(id, 0, PFS_ID_LEN); id[0] = (U1)(k >> 8); id[1] = (U1)k; id[31] = 1; }
INT pfs_slot_info(UW i, U1 *id, UW *n, pk_node_t *o) { (void)n; (void)o; if (i >= (UW)tabn) return 0; memcpy(id, blk[i].id, PFS_ID_LEN); return 1; }
static int cmpid(const void *x, const void *y) { return memcmp(x, y, PFS_ID_LEN); }
int pfs_dur_list(const unsigned char *after, const char *h, int (*skip)(const unsigned char *), unsigned char (*o)[32], int n, int max, int *more)
{   /* what tests/host/pfs_durlist_test.c checks of the real one, small */
    static U1 v[700][PFS_ID_LEN]; (void)h;
    memcpy(v, o, (size_t)n * 32);
    for (int i = 0; i < nfiles; i++) if (memcmp(files[i], after, 32) > 0 && !skip(files[i])) memcpy(v[n++], files[i], 32);
    qsort(v, (size_t)n, PFS_ID_LEN, cmpid);
    *more = n > max; if (n > max) n = max;
    memcpy(o, v, (size_t)n * 32);
    return n;
}
static U1 kept[PFS_ID_LEN];
INT gl_gc_holds(const U1 *id) { return held_kept && !memcmp(id, kept, PFS_ID_LEN); }
void region_recompute(void) { }
BOOL region_is_member(pk_node_t n) { return n == 2 || n == 3; }
int pk_node_row(pk_node_t id) { return id < DNODE_ROWS ? (int)id : -1; }
int pk_node_row_find(pk_node_t id) { return pk_node_row(id); }
pk_node_t pk_node_of_row(int r) { return r < 8 ? (pk_node_t)r : PK_NODE_NONE; }
W pmesh_send(pk_node_t d, UH port, const UB *p, UH n)
{
    const PFSR_HOLD_PKT *h = (const PFSR_HOLD_PKT *)p; (void)port;
    if (h->magic == PFSR_LASK_MAGIC) { asks++; ask_to = d; memcpy(ask_after, h->id, PFS_ID_LEN); ask_nonce = ((const PFSR_LASK_PKT *)p)->nonce; }
    if (h->magic == PFSR_UWANT_MAGIC) { wants[d & 7]++; memcpy(want_id[nwant++ & 63], h->id, PFS_ID_LEN); }
    if (h->magic == PFSR_LIST_MAGIC) { memset(&ans, 0, sizeof ans); memcpy(&ans, p, n); ans_len = n; nans++; }
    return 0;
}
static void ticks(int n) { while (n--) bl_tick(PFSR_POLL_MS); }
static UW drawn;                           /* the last number sign_entropy gave */
int sign_entropy(unsigned char *o, int n) { static UW c = 77; c = c * 1103515245u + 12345u; memcpy(o, &c, (size_t)n); drawn = c; return 1; }
static PFSR_SYNC_PKT synced; static int syncs;
W kdds_pub(W h, const void *d, W n) { (void)h; (void)n; memcpy(&synced, d, sizeof synced); syncs++; return 0; }
UW kdds_pub_fanout(void) { return 1; }
static U1 hidden[PFS_ID_LEN];
static BOOL hide(const U1 *id) { return !memcmp(id, hidden, PFS_ID_LEN); }
static void question(pk_node_t from, const U1 *after, UW nonce)
{
    PFSR_LASK_PKT q; memset(&q, 0, sizeof q); q.h.magic = PFSR_LASK_MAGIC; q.nonce = nonce; memcpy(q.h.id, after, PFS_ID_LEN);
    pfs_repl_rx(from, PFSR_PORT, (const UB *)&q, sizeof q);
}
static UW forged; static int cut;           /* give: another number than the question's / bytes missing at the end */
static void give(pk_node_t from, const U1 *after, int first, int n, int step, int last)
{
    PFSR_LIST_PKT p; memset(&p, 0, sizeof p);
    p.magic = PFSR_LIST_MAGIC; p.n = (U1)n; p.last = (U1)last; p.nonce = ask_nonce ^ forged; memcpy(p.after, after, PFS_ID_LEN);
    for (int i = 0; i < n; i++) mkid(p.ids[i], first + i * step);
    pfs_repl_rx(from, PFSR_PORT, (const UB *)&p, (UH)(44 + n * PFS_ID_LEN - cut));
}
static int until(int state, int peer, int max) { while (max-- && !(bl.state == state && bl.peer == peer)) ticks(1); return bl.state == state && bl.peer == peer; }
static void hold(int k) { mkid(blk[nblk].id, k); blk[nblk++].n = 4; }
static void again(void) { memset(&bl, 0, sizeof bl); memset(bl_row, 0, sizeof bl_row); memset(bl_at, 0, sizeof bl_at);
    bl_in_full = bl_answered = bl_over = bl_seen = sync_plain = 0; bl_quiet = 0; bl_last = -1; memset(bl_keep, 0, sizeof bl_keep); sync_heard = 9; asks = nwant = 0; memset(wants, 0, sizeof wants); }
static void run(void)
{
    U1 zero[PFS_ID_LEN] = { 0 }, at[PFS_ID_LEN], id[PFS_ID_LEN];
    /* the holder: 40 blocks in the table (one an AKR record), 300 in files */
    for (int i = 0; i < 40; i++) { char t[16]; UW n = (UW)sprintf(t, i == 7 ? "AKRx%d" : "blk %d", i); blk_add(t, n, id); if (i == 7) memcpy(at, id, 32); }
    U1 akr[PFS_ID_LEN]; memcpy(akr, at, 32);
    tabn = 40;
    for (int i = 0; i < 300; i++) mkid(files[nfiles++], 3 * i + 5);
    memcpy(kept, files[100], PFS_ID_LEN); held_kept = 1;
    int seen = 0, up = 1, bad = 0, pages = 0, hit = 0; memset(at, 0, sizeof at);
    do {
        nans = 0; question(2, at, 7); ls_serve();
        if (nans != 1 || memcmp(ans.after, at, PFS_ID_LEN) || ans_len != 44 + ans.n * 32 || ans.nonce != 7) { bad++; break; }
        for (int i = 0; i < ans.n; i++) {
            if (memcmp(ans.ids[i], at, PFS_ID_LEN) <= 0) up = 0;
            memcpy(at, ans.ids[i], PFS_ID_LEN); seen++;
            if (!memcmp(at, kept, 32) || !memcmp(at, akr, 32)) hit++;
        }
    } while (!ans.last && ++pages < 100);
    check("boot list: the holder names every block once, in order, over many pages and snapshots", !bad && up && seen == 39 + 299);
    check("boot list: not a student generation it keeps, not an unsealed record", !hit);
    /* a quietly held unit is not told of; a block that came 2 s ago is, to the next one who starts */
    memcpy(hidden, files[1], PFS_ID_LEN); pfs_repl_set_sync_filter(hide);
    for (int i = 0; i < 41; i++) ls_serve();
    question(2, zero, 7); ls_serve();
    check("boot list: not a quietly held unit", ans.n == 16 && !memcmp(ans.ids[0], files[0], 32) && !memcmp(ans.ids[1], files[2], 32));
    pfs_repl_set_sync_filter(0); mkid(files[nfiles++], 1);
    for (int i = 0; i < 41; i++) ls_serve();
    question(2, zero, 7); ls_serve();
    check("boot list: a block that came since is in the next one's list", !memcmp(ans.ids[0], files[nfiles - 1], 32));
    nans = 0; { PFSR_HOLD_PKT q; memset(&q, 0, sizeof q); q.magic = PFSR_LASK_MAGIC; pfs_repl_rx(2, PFSR_PORT, (const UB *)&q, sizeof q); ls_serve(); }
    check("boot list: a question without a number is not answered", nans == 0);

    /* the SYNC of a node that reads lists is not answered with a stream, an older one's is */
    PFSR_SYNC_PKT_W s; memset(&s, 0, sizeof s); s.p.magic = PFSR_SYNC_MAGIC; s.p.seq = 1; s.p.src_node = 3; s.p._pad[0] = 1;
    UW t0 = stat_blocks_tx; pfsr_sync_take(&s.p, sizeof s.p); int quiet = stat_blocks_tx == t0;
    s.p.seq = 2; s.p._pad[0] = 0; pfsr_sync_take(&s.p, sizeof s.p);
    check("boot list: a SYNC that says so gets no stream, an older node's gets the table", quiet && stat_blocks_tx - t0 == 39);
    /* a liar in 3's name: "I read lists" with the number 3's next SYNC will have (audit-344) */
    s.p.seq = 3; s.p._pad[0] = 1; t0 = stat_blocks_tx; pfsr_sync_take(&s.p, sizeof s.p); quiet = stat_blocks_tx == t0;
    s.p._pad[0] = 0; pfsr_sync_take(&s.p, sizeof s.p);
    check("boot list: a SYNC that says so does not use up its number, the plain one of that number gets the table", quiet && stat_blocks_tx - t0 == 39);
    t0 = stat_blocks_tx; pfsr_sync_take(&s.p, sizeof s.p);
    check("boot list: the same plain SYNC again gets nothing", stat_blocks_tx == t0);

    /* the starting node */
    again(); hold(1001);
    ticks(10); check("boot list: the first peer is asked", asks == 1 && ask_to == 2 && !memcmp(ask_after, zero, 32));
    give(3, zero, 1000, 3, 1, 1); ticks(1);
    mkid(id, 9); give(2, id, 1000, 3, 1, 1); ticks(1);
    check("boot list: another node's list, or one to another question, is not read", bl.state == 1 && nwant == 0);
    forged = 1; give(2, zero, 0, 0, 1, 1); forged = ask_nonce; give(2, zero, 0, 0, 1, 1); forged = 0; ticks(1);
    check("boot list: an answer without the question's number, in the asked one's name, is not read", bl.state == 1 && bl.peer == 2);
    cut = 1; give(2, zero, 1000, 16, 1, 0); cut = 0; ticks(1);
    check("boot list: a list shorter than it says is not read", bl.state == 1 && nwant == 0);
    { UW n0 = ask_nonce; ticks(12); check("boot list: asked again with the same number, a late answer counts", asks == 2 && ask_nonce == n0); asks = 1; }
    UW page1 = ask_nonce;
    give(2, zero, 1000, 16, 1, 0); ticks(1);
    check("boot list: only what is not here is wanted, from that peer, four at a time", nwant == 4 && wants[2] == 4 && want_id[1][1] == (1002 & 255));
    int w = nwant; ticks(12); check("boot list: a want not answered is sent again", nwant == w + 4);
    for (int i = 0; i < 16; i++) if (i != 1) hold(1000 + i);
    ticks(3); mkid(id, 1015);
    check("boot list: the next page is asked after the last id", bl.state == 1 && asks == 2 && !memcmp(ask_after, id, 32));
    check("boot list: each page has its own number", ask_nonce == bl.nonce && ask_nonce != page1);
    check("boot list: a question's number is drawn at random, not counted", ask_nonce == drawn);
    ticks(12); check("boot list: a question not answered is asked again", asks == 3 && !memcmp(ask_after, id, 32));
    give(2, id, 0, 0, 1, 1); ticks(1);
    check("boot list: the list is read to its end", bl.state == 0 && bl_row[2] == 0xFF && bl.got == 15 && bl.lost == 0);
    ticks(10); check("boot list: then the next peer", ask_to == 3);
    ticks(12 * 5 + 1); int a3 = asks; ticks(100);
    check("boot list: a silent peer is left after 5 questions", bl_row[3] == 1 && asks == a3 && a3 == 3 + 5);
    ticks(120); check("boot list: and asked again 10 s later", asks > a3 && ask_to == 3);
    check("boot list: no plain SYNC while a peer may still answer", !sync_plain && sync_heard == 9);
    ticks(20 * 60); check("boot list: three rounds, then no more", bl_row[3] == 3 && bl.state == 0);
    h_sync_pub = 1; publish_sync();
    check("boot list: a peer that never answered: the boot SYNC again, for the table, twice", sync_plain && sync_heard == 1 && syncs == 1 && synced._pad[0] == 0);
    ticks(20 * 60); check("boot list: over when nobody new came for 60 s", bl_over == 1);

    /* liars */
    again(); ticks(10); give(2, zero, 2000, 4, 0, 0); ticks(1);
    check("boot list: a list that does not go up ends that peer", bl.state == 0 && bl_row[2] == 0xFF);
    again(); publish_sync(); int marked = synced._pad[0] == 1;
    bl_row[3] = 0xFF; memset(at, 0, sizeof at);
    int k = 0; for (; k < 50 && bl_row[2] != 0xFF; k++) {      /* each page is a turn */
        if (!until(1, 2, 2000)) break;
        give(2, at, 3000 + 16 * k, 16, 1, 0); mkid(at, 3000 + 16 * k + 15);
        ticks(1); for (int j = 0; j < 2000 && bl.state == 2; j++) ticks(1);
    }
    check("boot list: a peer that lists what it does not give is left, over its turns too", bl_row[2] == 0xFF && k <= 3);
    check("boot list: and then the plain SYNC", marked && sync_plain);

    /* a list without an end, every block of it real: 2.4 s for each */
    again(); memset(at, 0, sizeof at); until(1, 2, 20);
    int k3 = 6000, t = 0, n2 = nblk;
    for (; t < 2400 && ask_to == 2; t++) {
        ticks(1);
        if (bl.state == 1 && bl.peer == 2 && t % 48 == 47) { mkid(id, k3); give(2, at, k3, 1, 1, 0); memcpy(at, id, 32); nblk = n2; hold(k3++); }
    }
    printf("[store-unit] boot list: the next peer is asked after %d s\n", t / 20);
    check("boot list: a peer without an end has a turn of 10 s, then the next is asked", ask_to == 3 && t <= 20 * 15);
    give(3, zero, 0, 0, 1, 1); ticks(1);
    check("boot list: the next one's list is read meanwhile", bl_row[3] == 0xFF);
    until(1, 2, 40);
    check("boot list: then the first goes on where it stopped, its counts kept", ask_to == 2 && !memcmp(ask_after, at, 32) && bl.seen == (UW)(k3 - 6000) && bl.seen > 2);
    bl_row[3] = 0;                                    /* a turn of 2 ends once more, then its row goes to another */
    for (t = 0; t < 2400 && ask_to == 2; t++) {
        ticks(1);
        if (bl.state == 1 && bl.peer == 2 && t % 48 == 47) { mkid(id, k3); give(2, at, k3, 1, 1, 0); memcpy(at, id, 32); nblk = n2; hold(k3++); }
    }
    int kept2 = bl_keep[2].seen > 0; pfs_repl_row_clear(2);
    give(3, zero, 0, 0, 1, 1); until(1, 2, 60);
    check("boot list: the next owner of a row is asked, from the start", kept2 && ask_to == 2 && bl.state == 1 && !memcmp(ask_after, zero, 32) && bl.seen == 0);
    give(2, zero, 0, 0, 1, 1); ticks(1); int read2 = bl_row[2] == 0xFF; pfs_repl_row_clear(2);
    check("boot list: also when the last owner's list was read", read2 && until(1, 2, 40));

    again(); until(1, 2, 20); give(2, zero, 0, 0, 1, 1); ticks(1);
    for (t = 0; t < 400 && bl_row[3] == 0; t++) ticks(1);
    ticks(40);
    check("boot list: not while a silent peer has its next round before it", bl_row[2] == 0xFF && bl_row[3] == 1 && bl.state == 0 && !sync_plain);

    /* nobody told of anything */
    again(); until(1, 2, 20); give(2, zero, 0, 0, 1, 1); ticks(1); int early = sync_plain;
    until(1, 3, 40); give(3, zero, 0, 0, 1, 1); ticks(20);
    check("boot list: every list empty: the plain SYNC", !early && sync_plain && sync_heard == 0);
    sync_heard = 2; ticks(200);
    check("boot list: once in a life, the lists still empty 10 s later", sync_plain && sync_heard == 2 && !bl_over);
    again(); until(1, 2, 20); hold(1000); give(2, zero, 1000, 1, 1, 1); ticks(2);
    until(1, 3, 40); give(3, zero, 1000, 1, 1, 1); ticks(40);
    check("boot list: everything told is here: no plain SYNC", bl_row[2] == 0xFF && bl_row[3] == 0xFF && !sync_plain);

    /* the holder dies while its page is being fetched */
    again(); dnode_set_state(2, DNODE_ALIVE); dnode_set_state(3, DNODE_ALIVE); ticks(10);
    give(2, zero, 5000, 16, 1, 0); ticks(20); int before = bl.state == 2 && bl.peer == 2;
    dnode_set_state(2, DNODE_DEAD); ticks(25);
    check("boot list: a peer that died is left at once, and may be asked again", before && bl_row[2] == 1 && ask_to == 3);
}

#elif defined(T_PROTECT)
DNODE_TABLE_DEFINE
int pk_node_row(pk_node_t id) { return id < DNODE_ROWS ? (int)id : -1; }
int pk_node_row_find(pk_node_t id) { return pk_node_row(id); }
pk_node_t pk_node_of_row(int r) { return (pk_node_t)r; }
int pk_node_row_on_reuse(pk_node_row_clear_fn f) { (void)f; return 0; }
UB region_size(void) { return 4; }
void region_recompute(void) { }
BOOL region_is_member(pk_node_t n) { return n < 4; }
INT swim_wide_alive(pk_node_t *o, INT m) { (void)o; (void)m; return 0; }
BOOL swim_peer_reads_v2(pk_node_t n) { (void)n; return FALSE; }
void pfs_repl_set_announce_hook(PFSR_ANN_HOOK f) { (void)f; }
void pfs_repl_set_sync_filter(PFSR_SYNC_FILTER f) { (void)f; }
void pfs_repl_set_announce_suppress(INT on) { (void)on; }
void pfs_repl_reannounce(const U1 *id) { (void)id; }
static int pushed_to[8];
void pfs_repl_push(const U1 *id, pk_node_t n) { (void)id; pushed_to[n]++; }
INT pfs_has(const U1 *id) { (void)id; return 1; }
void pfs_id_compute(const void *b, UW n, U1 *id) { memset(id, 0, PFS_ID_LEN); memcpy(id, b, n < 32 ? n : 32); }
ER tk_dly_tsk(RELTIM t) { (void)t; return E_OK; }
static void cmd(const char *s) { protect_cmd((const UB *)s, (UW)strlen(s)); }
static void run(void)
{
    U1 id[PFS_ID_LEN] = { 7 };
    protect_init();
    for (int n = 0; n < 4; n++) dnode_set_state(n, DNODE_ALIVE);
    protect_declare(id, 10, 2);
    protect_note_holder(2, id); protect_note_holder(3, id);
    protect_tick(200);
    check("protect: two live holders are enough", protect_threat_level() == 0 && find_obj(id)->holder_count == 2);
    dnode_set_state(3, DNODE_SUSPECT); protect_tick(200);
    check("protect: a SUSPECT holder still counts", protect_threat_level() == 0);
    dnode_set_state(3, DNODE_DEAD); protect_tick(200);
    check("protect: a DEAD holder is not a replica", protect_threat_level() > 0 && find_obj(id)->holder_count == 1);
    for (int i = 0; i < 40; i++) protect_tick(200);
    check("protect: the unit is driven to a live neighbour again", pushed_to[0] > 0 && !pushed_to[3]);
    protect_note_holder(0, id);
    check("protect: and is safe again", protect_threat_level() == 0);
    cmd("off");  check("protect off", !actuator_enabled);
    cmd("on  "); check("protect on", actuator_enabled);
    UW d = st_declared; cmd("office notes");
    check("protect: `office notes` is a text, not `off`", actuator_enabled && st_declared == d + 1);
    cmd("off"); d = st_declared; cmd("only this text");
    check("protect: `only this text` is a text, not `on`", !actuator_enabled && st_declared == d + 1);
}

#elif defined(T_MOE)
static MOE_SCORE pub; static int pubs;
W kdds_pub(W h, const void *d, W n) { (void)h; memcpy(&pub, d, (size_t)n); pubs++; return 0; }
static void run(void)
{
    moe_init();
    h_score_pub = 3; h_score_sub[2] = 4;
    my_total = 5; update_my_accuracy(); broadcast_score();
    check("moe: a node with no feedback does not advertise 0 %", pub.accuracy[0] == 50 && pub.accuracy[2] == 50);
    for (int i = 0; i < 98; i++) for (UB c = 0; c < 3; c++) moe_feedback(c, c);
    for (int i = 0; i < 98; i++) moe_feedback(2, 0);
    my_total += 392; update_my_accuracy();
    check("moe: three classes always right are not held at 33 %", my_accuracy[0] >= 95 && my_accuracy[1] >= 95);
    check("moe: half right is 50 %", my_accuracy[2] >= 49 && my_accuracy[2] <= 51);
    pubs = 0; (void)st_test_seam(); broadcast_score();
    check("moe: the self-test leaves the score topics open", pubs == 1 && h_score_sub[2] == 4);
}

#elif defined(T_LINEAGE)
static U1 head[PFS_ID_LEN];
INT pfs_dag_read(const UB *n, UW l, void *b, UW max) { (void)n; (void)l; return pfs_get(head, b, max); }
static void append(U4 kind, U4 seq, int v1)
{
    LM_SELF_ENTRY e; memset(&e, 0, sizeof e);
    e.magic = LM_SELF_MAGIC; e.version = v1 ? 1 : LM_SELF_VER; e.seq = seq;
    e.age_ms = kind << 28; memcpy(e.prev_entry, head, PFS_ID_LEN);
    blk_add(&e, v1 ? LM_SELF_ENTRY_V1_SIZE : (UW)sizeof e, head);
}
static void run(void)
{
    INT g, r, b, ok;
    append(LM_UNIT_EV_GERM, 1, 1);                       /* an old v1 entry */
    for (U4 s = 2; s <= 40; s++) append(s == 20 ? LM_UNIT_EV_REAP : 5, s, 0);
    append(LM_UNIT_EV_GERM, 41, 0);
    INT rc = lm_self_unit_lineage_check(&g, &r, &b, &ok);
    check("lineage: a chain of 41 entries verifies", rc == 1 && ok == 1);
    check("lineage: its events are counted, the v1 one too", g == 2 && r == 1 && b == 0);
    blk[10].d[20] ^= 1;
    rc = lm_self_unit_lineage_check(&g, &r, &b, &ok);
    check("lineage: a changed entry breaks it", rc == 0 && ok == 0 && g == 0);
}

#elif defined(T_DTR)
static jmp_buf stop; static int subs, dlys, sigs; static DTR_RESULT latched; static W llen;
W kdds_open(const char *n, W q) { (void)n; (void)q; return 1; }
W kdds_sub(W h, void *b, W n, W t)
{
    (void)h; (void)t;
    if (++subs > 100) longjmp(stop, 1);
    memcpy(b, &latched, (size_t)(llen < n ? llen : n)); return llen < n ? llen : n;
}
ER tk_dly_tsk(RELTIM t) { (void)t; dlys++; return E_OK; }
ER tk_sig_sem(ID s, INT n) { (void)s; (void)n; sigs++; return E_OK; }
static void one(void) { subs = dlys = sigs = 0; if (!setjmp(stop)) dtr_task(0, 0); }
static void run(void)
{
    drpc_my_node = 2;
    llen = 1; one();
    check("dtr: a short dtr/result does not make the task spin", dlys >= 99 && !sigs);
    llen = sizeof latched; latched.magic = 0x1234; one();
    check("dtr: nor does one with a wrong magic", dlys >= 99 && !sigs);
    latched.magic = DTR_RESULT_MAGIC; latched.req_id = 9; one();
    check("dtr: a result is taken once, then the task sleeps", dlys >= 98 && sigs == 1 && dtr_last_result.req_id == 9);
}

#elif defined(T_DRPC)
static UW now_ms; static int sems;
ER tk_get_otm(SYSTIM *t) { memset(t, 0, sizeof *t); t->lo = now_ms; return E_OK; }
ER tk_sig_sem(ID s, INT n) { (void)s; (void)n; sems++; return E_OK; }
INT udp_send(UW ip, UH s, UH d, const UB *p, UH n) { (void)ip; (void)s; (void)d; (void)p; (void)n; return 0; }
static void req(UH seq, UH call, UW obj)
{
    DRPC_PKT p; memset(&p, 0, sizeof p);
    p.magic = DRPC_MAGIC; p.version = DRPC_VERSION; p.type = DRPC_REQ;
    p.seq = seq; p.src_node = 2; p.dst_node = 1; p.call_id = call; p.obj_id = obj; p.arg[0] = 1;
    drpc_rx(0, 0, (const UB *)&p, sizeof p);
}
static void run(void)
{
    drpc_my_node = 1; now_ms = 0xFFFFFF00u;              /* across the wrap */
    req(1, DRPC_CALL_SIG_SEM, 5);
    now_ms += 2000; req(1, DRPC_CALL_SIG_SEM, 5);
    check("drpc: a retransmitted call runs once", sems == 1);
    req(1, DRPC_CALL_SIG_SEM, 6);
    check("drpc: the same seq for another object is another call", sems == 2);
    now_ms += 20000; req(1, DRPC_CALL_SIG_SEM, 5);
    check("drpc: seq 1 again after the caller's reboot is executed", sems == 3);
}

#elif defined(T_DPROC)
KDDS_TOPIC kdds_topics[KDDS_TOPIC_MAX];
BOOL vfs_ready = TRUE;
static UW now_ms = 100; static int ended[8], nended;
W kdds_open(const char *n, W q)
{
    static int k; (void)q;
    strcpy(kdds_topics[k].name, n); kdds_topics[k].open = 1; return k++;
}
W kdds_pub(W h, const void *d, W n) { memcpy(kdds_topics[h].data, d, (size_t)n); kdds_topics[h].data_len = (UH)n; kdds_topics[h].data_seq++; return 0; }
ER tk_get_otm(SYSTIM *t) { memset(t, 0, sizeof *t); t->lo = now_ms++; return E_OK; }
static ID gone;                                          /* a task that has ended by itself */
ER tk_ref_tsk(ID t, T_RTSK *r) { memset(r, 0, sizeof *r); r->tskstat = TTS_WAI; return t == gone ? E_NOEXS : E_OK; }
static DNODE peer[8];                                    /* what this process calls the nodes; UNKNOWN at first */
DNODE *dnode_row_rd(pk_node_t n) { return &peer[n & 7]; }
ER tk_ter_tsk(ID t) { ended[nended++ & 7] = t; return E_OK; }
ER tk_del_tsk(ID t) { (void)t; return E_OK; }
void user_proc_teardown(ID t) { (void)t; }
ID elf_exec(const char *p, const char *c) { static ID n = 41; (void)p; (void)c; return n++; }
/* two nodes in one process: what a node keeps for itself is swapped, the rows are shared
 * (as if every publication reached both) */
static struct { DPROC_ENTRY own[DPROC_MAX]; UW lost[DPROC_MAX]; } keep[8];
static void as(UB node)
{
    memcpy(keep[drpc_my_node].own, own, sizeof own); memcpy(keep[drpc_my_node].lost, own_lost, sizeof own_lost);
    drpc_my_node = node;
    memcpy(own, keep[node].own, sizeof own); memcpy(own_lost, keep[node].lost, sizeof own_lost);
}
#define PUT_OWN(s, n, t, at) do { memset(&own[s], 0, sizeof own[s]); own[s].node_id = (n); own[s].tid = (t); own[s].start_tick = (at); own[s].state = DPROC_RUNNING; } while (0)
static DPROC_ENTRY row(INT s) { DPROC_ENTRY e; memcpy(&e, kdds_topics[s].data, sizeof e); return e; }
static int was_ended(ID t) { for (int i = 0; i < nended && i < 8; i++) if (ended[i] == t) return 1; return 0; }
static void fresh(void) { memset(keep, 0, sizeof keep); memset(own, 0, sizeof own); memset(own_lost, 0, sizeof own_lost); nended = 0; gone = 0; memset(peer, 0, sizeof peer);
    for (int i = 0; i < DPROC_MAX; i++) kdds_topics[i].data_len = 0; }
/* DPROC-BACK: node 3 runs /d.elf, node 1 calls it DEAD and starts its own copy */
static void back(void)
{
    fresh(); as(3); dproc_register("/d.elf", 31);
    as(1); dproc_on_node_dead(3);
    ID copy = (ID)row(0).tid;
    check("dproc: a dead node's process is started here", row(0).node_id == 1 && copy >= 41);
    dproc_reap_killed(); check("dproc: b0 and runs on while that node is silent", !nended);
    as(3); dproc_reap_killed();
    check("dproc: b1 a node that was never dead takes its process back",
          row(0).node_id == 3 && row(0).tid == 31 && row(0).state == DPROC_RUNNING && !nended);
    as(1); dproc_reap_killed(); dproc_reap_killed();
    check("dproc: b2 the copy ends, once, and only the copy", nended == 1 && was_ended(copy));
    as(3); dproc_reap_killed(); dproc_reap_killed();
    check("dproc: b3 then nothing more", nended == 1 && row(0).node_id == 3 && row(0).tid == 31);
    as(1); dproc_on_node_dead(3);
    check("dproc: b4 when it does die the process is started again", row(0).node_id == 1 && row(0).tid != (UW)copy);

    fresh(); as(3); dproc_register("/d.elf", 31); as(1); dproc_on_node_dead(3); copy = (ID)row(0).tid;
    as(3); memset(own, 0, sizeof own);                   /* node 3 did reboot */
    dproc_reap_killed(); as(1); dproc_reap_killed();
    check("dproc: b5 a node that did reboot takes nothing back", row(0).node_id == 1 && !nended);
    as(3); PUT_OWN(0, 3, 31, 7);                         /* and has another task of that tid */
    dproc_reap_killed(); check("dproc: b6 nor for a new task with the old tid", row(0).node_id == 1 && !nended);

    fresh(); as(3); dproc_register("/d.elf", 31); as(1); dproc_on_node_dead(3); copy = (ID)row(0).tid;
    dproc_kill_by_name("d.elf"); as(3); dproc_reap_killed();
    check("dproc: b7 a kill of the copy ends the first one too", nended == 2 && was_ended(copy) && was_ended(31) && row(0).state == DPROC_KILLED);

    fresh(); as(3); dproc_register("/d.elf", 31); as(1); dproc_on_node_dead(3); copy = (ID)row(0).tid;
    DPROC_ENTRY lost = row(0);
    as(3); dproc_reap_killed(); kdds_pub(0, &lost, sizeof lost);   /* node 1's row again: the taking back was lost */
    dproc_reap_killed(); as(1); dproc_reap_killed();
    check("dproc: b8 taken back again when the first word was lost", row(0).node_id == 3 && nended == 1 && was_ended(copy));

    fresh(); as(3); dproc_register("/d.elf", 31); as(1); dproc_register("/e.elf", 12);
    DPROC_ENTRY e = row(0); e.path[1] = 'e'; e.node_id = 1; e.tid = 12; kdds_pub(0, &e, sizeof e);   /* both took slot 0 at boot */
    as(3); dproc_reap_killed(); check("dproc: b9 another node's own process in the slot is no copy", !nended && row(0).node_id == 1);
}
/* more than one heir, and what happens around the taking back (audit-324). The same on nodes that
 * hear only a part of it: dproc_net_test.c */
static ID taken(void) { fresh(); as(3); dproc_register("/d.elf", 31); as(1); dproc_on_node_dead(3); return (ID)row(0).tid; }
static void look(int a, int b, int c) { as((UB)a); dproc_reap_killed(); as((UB)b); dproc_reap_killed(); as((UB)c); dproc_reap_killed(); }
static void back2(void)
{
    fresh(); as(3); dproc_register("/d.elf", 31); DPROC_ENTRY first = row(0);
    as(1); dproc_on_node_dead(3); ID c1 = (ID)row(0).tid; DPROC_ENTRY r1 = row(0);
    as(2); kdds_pub(0, &first, sizeof first); dproc_on_node_dead(3); ID c2 = (ID)row(0).tid;
    kdds_pub(0, &r1, sizeof r1);                         /* they hear each other again: node 1's row is the one that stays */
    look(3, 1, 2);
    check("dproc: c1 two heirs: both copies end, the first one stays", nended == 2 && was_ended(c1) && was_ended(c2) && row(0).node_id == 3);

    fresh(); as(3); dproc_register("/d.elf", 31); as(0); dproc_on_node_dead(3); as(1); dproc_on_node_dead(0);
    for (int k = 0; k < 3; k++) look(3, 0, 1);           /* 3 -> 0 -> 1, nobody was dead */
    check("dproc: c2 taken over twice in a row: the first one is left", nended == 2 && !was_ended(31) && row(0).node_id == 3);

    c1 = taken(); as(3); dproc_exit_by_tid(31); look(3, 1, 3);
    check("dproc: c3 a program that has ended takes nothing back", row(0).node_id == 1 && !nended);
    c1 = taken(); gone = 31; look(3, 1, 3);              /* no guard told dproc.c of the end */
    check("dproc: c3b nor when nobody said so", row(0).node_id == 1 && !nended);

    c1 = taken(); as(3); dproc_reap_killed(); as(1); dproc_on_node_dead(3); c2 = (ID)row(0).tid;   /* DEAD again before the copy was ended */
    look(3, 1, 3);
    check("dproc: c4 called DEAD again at once: no copy is forgotten", was_ended(c1) && (c1 == c2 || was_ended(c2)) && row(0).node_id == 3);

    fresh(); as(3); dproc_register("/d.elf", 31); first = row(0);        /* node 2 runs its own: same tid, same moment, same slot */
    as(2); PUT_OWN(0, 2, 31, first.start_tick);
    as(1); dproc_on_node_dead(3); as(2); dproc_reap_killed();
    check("dproc: c5 the mark says which node: node 2's own process claims nothing", row(0).node_id == 1 && !nended);

    c1 = taken(); as(3); dproc_reap_killed(); as(1); peer[3].state = DNODE_DEAD;    /* taken back, and then it does die */
    dproc_on_node_dead(3); dproc_reap_killed();
    check("dproc: d1 the first one dies after taking back: the copy goes on, no second one", !nended && row(0).node_id == 1 && row(0).tid == (UW)c1);
    peer[3].state = DNODE_ALIVE; look(3, 1, 3);          /* it was not dead this time either */
    check("dproc: d2 and gives way when that was wrong", nended == 1 && was_ended(c1) && row(0).node_id == 3);

    c1 = taken(); r1 = row(0); as(2); kdds_pub(0, &r1, sizeof r1); dproc_on_node_dead(1); c2 = (ID)row(0).tid; first = row(0);
    as(3); PUT_OWN(0, 3, 0, 0);                          /* node 3 is dead, 1 and 2 each have a copy, */
    as(1); dproc_reap_killed(); as(2); kdds_pub(0, &r1, sizeof r1); dproc_reap_killed();   /* and each hears of the other's at once */
    check("dproc: d3 of two copies the lower node's stays", nended == 1 && was_ended(c2));

    c1 = taken(); DPROC_ENTRY e = row(0); e.state = DPROC_EXITED; kdds_pub(0, &e, sizeof e); as(3); dproc_reap_killed();
    check("dproc: d4 the copy ended, the first one runs: the table has it again", row(0).node_id == 3 && row(0).tid == 31 && row(0).state == DPROC_RUNNING && !nended);

    fresh(); as(3); dproc_register("/d.elf", 31); UH was = kdds_topics[0].data_seq; as(1); dproc_on_node_dead(3); UH d1 = (UH)(kdds_topics[0].data_seq - was);
    as(3); was = kdds_topics[0].data_seq; dproc_reap_killed(); UH d2 = (UH)(kdds_topics[0].data_seq - was);
    was = kdds_topics[0].data_seq; dproc_kill_by_name("d.elf"); UH d3 = (UH)(kdds_topics[0].data_seq - was);
    check("dproc: d5 the row's number steps ahead: a copy < taking back < a kill", d1 > 1 && d2 > 2 * d1 && d3 > d1 + d2);

    fresh(); as(3); dproc_register("/d.elf", 31); first = row(0); was = kdds_topics[0].data_seq;
    as(1); dproc_on_node_dead(3); d1 = kdds_topics[0].data_seq;
    kdds_topics[0].data_seq = was; memcpy(kdds_topics[0].data, &first, sizeof first); as(2); dproc_on_node_dead(3); d2 = kdds_topics[0].data_seq;
    check("dproc: d6 two heirs of one row write different numbers", d1 != d2);

    fresh(); as(3); dproc_register("/d.elf", 31); as(1); PUT_OWN(0, 1, 12, 5);    /* node 1's own program took slot 0 at the same moment */
    as(2); dproc_kill_by_name("d.elf"); as(1); dproc_reap_killed(); int early_ = row(0).state != DPROC_KILLED;
    dproc_register("/f.elf", 13); int over = row(0).tid == 13;
    now_ms += 3000; as(3); dproc_reap_killed();
    check("dproc: d7 a kill waits for its node before another program's row comes back", !early_ && nended == 1 && was_ended(31));
    check("dproc: d8 a new program does not take the slot of one that runs here", !over);
    now_ms += 6000; as(1); dproc_reap_killed();
    check("dproc: d9 then the table has the other program", row(0).node_id == 1 && row(0).tid == 12 && row(0).state == DPROC_RUNNING && nended == 1);
}
static void run(void)
{
    dproc_init();
    dproc_register("/a.elf", 11);
    DPROC_ENTRY e; memcpy(&e, kdds_topics[0].data, sizeof e);
    dproc_reap_killed(); check("dproc: a running process is left alone", !nended);
    drpc_my_node = 2; dproc_kill_by_name("a.elf");       /* the other node's `kill` */
    check("dproc: the killing node ends no task of its own", !nended);
    drpc_my_node = 1; dproc_reap_killed();
    check("dproc: the owner ends the process another node killed", nended == 1 && ended[0] == 11);
    dproc_reap_killed(); check("dproc: once", nended == 1);
    dproc_register("/b.elf", 12); dproc_kill_by_name("b.elf"); dproc_reap_killed();
    check("dproc: a local kill ends it once", nended == 2);
    dproc_register("/c.elf", 11);                        /* the tid is used again */
    e.state = DPROC_KILLED; kdds_pub(0, &e, sizeof e);   /* an old row arrives late */
    dproc_reap_killed(); check("dproc: an old row does not end a new task", nended == 2);
    back();
    back2();
}

#elif defined(T_KLOADER)
static int npush; static void push(UW ip) { (void)ip; npush++; }
static void run(void)
{
    KL_BEACON_PKT b = { KLOAD_MAGIC, KLOAD_VERSION, KLOAD_BEACON, 0, 0, 0 };
    kloader_set_auto_push(1);
    for (UW ip = 1; ip <= 5; ip++) kloader_beacon_rx(ip, 0, (const UB *)&b, sizeof b);
    kloader_beacon_drain(push);
    check("kloader: more beacons than the queue holds do not empty it", npush == BEACON_QUEUE_MAX - 1);
}

#elif defined(T_DMN)
static UB sn = 100;
UB intero_scalar(void) { return sn; }
static void run(void)
{
    UW e0 = dmn_effective_idle_threshold();
    dmn_set_idle_threshold(200);
    UW e1 = dmn_effective_idle_threshold();
    check("dmn: `dmn set idle` counts under a steady S_n", e1 == dmn_thresh_for_sn(200, 100) && e1 != e0);
    sn = 105;
    check("dmn: a small S_n move still does not", dmn_effective_idle_threshold() == e1);
}
#endif

int main(void)
{
    run();
    return fails != 0;
}
