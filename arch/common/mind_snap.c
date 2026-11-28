/*
 *  mind_snap.c — ROADMAP 1-5, the mind snapshot (PR-1). Hosted only.
 *
 *  Design, record layout and pass lines (fixed before this code):
 *  docs/architecture/30-module/research/mind-snapshot.md. Test:
 *  tests/host/run_mind_snapshot.sh, negatives tests/host/run_mind_snapshot_nc.sh.
 *
 *  `mind snapshot`       build a MIND_SNAP record (mind_snap.h) from the live
 *                        state; if its id equals the "self/snap" head's content
 *                        id say "unchanged", else save it under "self/snap" and
 *                        link it with one self/lin entry (LM_SELF_EV_SNAPSHOT).
 *  `mind snapshot show`  read the "self/snap" head back, check its bytes hash to
 *                        the id the manifest names, print it, and check that the
 *                        newest snapshot entry of self/lin names it. Read-only.
 *
 *  The output lines are read by the test (memo §2); do not change their shape.
 *  No time goes into the record: the same state is the same id (S1).
 *
 *  Negative controls (memo §3, each must turn one check red):
 *    -DMSNAP_NC_BYNAME   the code slot sums unit NAMES only (the genome shape)
 *    -DMSNAP_NC_NOFACTS  the facts slot is left absent
 *    -DMSNAP_NC_NOLINK   no self/lin entry is appended
 *    -DMSNAP_NC_SELFLIN  the lineage slot counts our own snapshot entries
 */
#ifdef _TK_HOSTED_LIBC_
#include "kernel.h"
#include "pfs_block.h"
#include "pfs_dag.h"
#include "lm_self.h"
#include "genome.h"        /* GENOME_WEIGHTS_REF "dtr/weights" */
#include "conscience.h"    /* LAW_FLOOR_REF "law/floor"         */
#include "ark_profile.h"   /* ARK_PROF_REF "self/prof"          */
#include "mind_snap.h"

IMPORT void sio_send_frame(const UB *buf, INT size);

/* "lm/engrams" is private to lm_consolidate.c (LM_ENG_REF there) */
#define MSNAP_ENG_REF      "lm/engrams"
#define MSNAP_ENG_REF_LEN  10
#define MSNAP_UNIT_PFX     "unit/"
#define MSNAP_UNIT_PFX_LEN 5
#define MSNAP_WALK_MAX     PFSD_LOG_MAX

static const char *const ms_names[MSNAP_NSLOT + 1] = {
    "?", "code", "dtr", "r3", "facts", "engrams", "lineage", "floor", "stop", "human"
};
static const char *const ms_states[4] = { "absent", "head", "digest", "unreadable" };

static void ms_puts(const char *s)
{
    INT n = 0; while (s[n]) n++;
    sio_send_frame((const UB *)s, n);
}
static void ms_putdec(UW v)
{
    char b[12]; INT i = 11; b[i] = '\0';
    if (v == 0) { ms_puts("0"); return; }
    while (v > 0 && i > 0) { b[--i] = (char)('0' + v % 10); v /= 10; }
    ms_puts(&b[i]);
}
static void ms_putid(const U1 id[PFS_ID_LEN])
{
    static const char hx[] = "0123456789abcdef";
    char o[2 * PFS_ID_LEN + 1];
    for (INT i = 0; i < PFS_ID_LEN; i++) { o[2 * i] = hx[id[i] >> 4]; o[2 * i + 1] = hx[id[i] & 0xF]; }
    o[2 * PFS_ID_LEN] = '\0';
    ms_puts(o);
}
static void ms_cpy(void *d, const void *s, UW n) { for (UW i = 0; i < n; i++) ((U1 *)d)[i] = ((const U1 *)s)[i]; }
static void ms_zero(void *d, UW n) { for (UW i = 0; i < n; i++) ((U1 *)d)[i] = 0; }
static INT  ms_eq(const U1 *a, const U1 *b, UW n) { for (UW i = 0; i < n; i++) if (a[i] != b[i]) return 0; return 1; }
static INT  ms_slen(const char *s) { INT n = 0; while (s[n]) n++; return n; }

static MSNAP_REC ms_rec;        /* the record being built   */
static MSNAP_REC ms_rd;         /* the record read by show  */
static LM_SELF_ENTRY ms_ent;    /* a self/lin entry         */

static void ms_set(UB k, UB state, UW seq, const U1 *id)
{
    MSNAP_SLOT *s = &ms_rec.slot[k - 1];
    s->kind = k; s->state = state; s->_pad = 0; s->seq = (U4)seq;
    if (id) ms_cpy(s->id, id, PFS_ID_LEN); else ms_zero(s->id, PFS_ID_LEN);
}

/* a slot that is a p-fs head: the head manifest id (absent / unreadable) */
static void ms_head_slot(UB k, const char *name, UW nlen)
{
    U1 mid[PFS_ID_LEN]; UW seq = 0;
    if (!pfs_dag_head_id((const UB *)name, nlen, mid, &seq)) { ms_set(k, MSNAP_S_ABSENT, 0, 0); return; }
    if (!pfs_dag_man_get(mid, 0, 0, 0)) { ms_set(k, MSNAP_S_UNREADABLE, seq, mid); return; }
    ms_set(k, MSNAP_S_HEAD, seq, mid);
}

/* the code slot: the unit/ refs sorted by name, summed with their heads */
static char ms_unit[PFS_REF_MAX][PFS_NAME_MAX + 1];
static UW   ms_nunit;
static void ms_unit_cb(void *ctx, const char *name, UW seq, pk_node_t origin)
{
    (void)ctx; (void)seq; (void)origin;
    INT n = ms_slen(name);
    if (n <= MSNAP_UNIT_PFX_LEN || !ms_eq((const U1 *)name, (const U1 *)MSNAP_UNIT_PFX, MSNAP_UNIT_PFX_LEN)) return;
    if (ms_nunit >= PFS_REF_MAX) return;
    ms_cpy(ms_unit[ms_nunit], name, (UW)n + 1);
    ms_nunit++;
}
static INT ms_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (INT)(UB)*a - (INT)(UB)*b;
}
static void ms_code_slot(void)
{
    static U1 img[PFS_REF_MAX * (1 + PFS_NAME_MAX + PFS_ID_LEN)];
    char t[PFS_NAME_MAX + 1];
    UW n = 0;
    ms_nunit = 0;
    (void)pfs_dag_foreach_ref(ms_unit_cb, 0);
    for (UW i = 1; i < ms_nunit; i++)                  /* insertion sort by name */
        for (UW j = i; j > 0 && ms_strcmp(ms_unit[j - 1], ms_unit[j]) > 0; j--) {
            ms_cpy(t, ms_unit[j], sizeof t); ms_cpy(ms_unit[j], ms_unit[j - 1], sizeof t);
            ms_cpy(ms_unit[j - 1], t, sizeof t);
        }
    if (ms_nunit == 0) { ms_set(MSNAP_K_CODE, MSNAP_S_ABSENT, 0, 0); return; }
    INT bad = 0;
    for (UW i = 0; i < ms_nunit; i++) {
        INT ln = ms_slen(ms_unit[i]);
        U1 mid[PFS_ID_LEN];
        img[n++] = (U1)ln;
        ms_zero(img + n, PFS_NAME_MAX); ms_cpy(img + n, ms_unit[i], (UW)ln); n += PFS_NAME_MAX;
#ifndef MSNAP_NC_BYNAME
        if (!pfs_dag_head_id((const UB *)ms_unit[i], (UW)ln, mid, 0)) ms_zero(mid, PFS_ID_LEN);
        else if (!pfs_dag_man_get(mid, 0, 0, 0)) bad = 1;
        ms_cpy(img + n, mid, PFS_ID_LEN); n += PFS_ID_LEN;
#else
        (void)mid;                                     /* negative control: names only */
#endif
    }
    U1 id[PFS_ID_LEN];
    pfs_id_compute(img, n, id);
    ms_set(MSNAP_K_CODE, bad ? MSNAP_S_UNREADABLE : MSNAP_S_HEAD, ms_nunit, id);
}

/* read the self/lin entry a manifest names into ms_ent: 1 ok, 0 not */
static INT ms_lin_entry(const U1 man[PFS_ID_LEN], U1 prev[PFS_ID_LEN], UW *seq)
{
    U1 cid[PFS_ID_LEN];
    if (!pfs_dag_man_get(man, prev, cid, seq)) return 0;
    if (!pfs_has(cid)) return 0;
    INT g = pfs_get(cid, &ms_ent, (UW)sizeof ms_ent);
    if ((g != (INT)sizeof ms_ent && g != LM_SELF_ENTRY_V1_SIZE) || ms_ent.magic != LM_SELF_MAGIC) return 0;
    return 1;
}
static INT ms_is_snap_entry(void)
{
    return LM_UNIT_EV_KIND(ms_ent.age_ms) == LM_SELF_EV_SNAPSHOT;
}

/* the lineage slot: the newest self/lin manifest whose entry is not a snapshot
 * entry (else every snapshot would change the next one's id, memo §2) */
static void ms_lineage_slot(void)
{
    U1 man[PFS_ID_LEN], prev[PFS_ID_LEN]; UW seq = 0;
    if (!pfs_dag_head_id((const UB *)LM_SELF_REF, LM_SELF_REF_LEN, man, &seq)) {
        ms_set(MSNAP_K_LINEAGE, MSNAP_S_ABSENT, 0, 0); return;
    }
    for (INT d = 0; d < MSNAP_WALK_MAX; d++) {
        if (!ms_lin_entry(man, prev, &seq)) { ms_set(MSNAP_K_LINEAGE, MSNAP_S_UNREADABLE, seq, man); return; }
#ifndef MSNAP_NC_SELFLIN
        if (ms_is_snap_entry()) {
            INT z = 1; for (INT i = 0; i < PFS_ID_LEN; i++) if (prev[i]) z = 0;
            if (z) { ms_set(MSNAP_K_LINEAGE, MSNAP_S_ABSENT, 0, 0); return; }
            ms_cpy(man, prev, PFS_ID_LEN);
            continue;
        }
#endif
        ms_set(MSNAP_K_LINEAGE, MSNAP_S_HEAD, seq, man);
        return;
    }
    ms_set(MSNAP_K_LINEAGE, MSNAP_S_UNREADABLE, seq, man);   /* walk too long */
}

static void ms_build(void)
{
    U1 a[PFS_ID_LEN], b[PFS_ID_LEN]; UW ea = 0, nb = 0;
    ms_zero(&ms_rec, sizeof ms_rec);
    ms_rec.magic = MSNAP_MAGIC; ms_rec.version = MSNAP_VER; ms_rec.nslot = MSNAP_NSLOT;
    ms_code_slot();
    ms_head_slot(MSNAP_K_DTR, GENOME_WEIGHTS_REF, GENOME_WEIGHTS_REF_LEN);
    r3_snap_digest(a, &ea, b, &nb);
    ms_set(MSNAP_K_R3, MSNAP_S_DIGEST, ea, a);
#ifndef MSNAP_NC_NOFACTS
    ms_set(MSNAP_K_FACTS, MSNAP_S_DIGEST, nb, b);
#else
    ms_set(MSNAP_K_FACTS, MSNAP_S_ABSENT, 0, 0);
#endif
    ms_head_slot(MSNAP_K_ENGRAMS, MSNAP_ENG_REF, MSNAP_ENG_REF_LEN);
    ms_lineage_slot();
    ms_head_slot(MSNAP_K_FLOOR, LAW_FLOOR_REF, LAW_FLOOR_REF_LEN);
    swarm_stop_snap(a, &ea);
    ms_set(MSNAP_K_STOP, MSNAP_S_DIGEST, ea, a);
    ms_head_slot(MSNAP_K_HUMAN, ARK_PROF_REF, ARK_PROF_REF_LEN);
}

static void ms_print_slots(const MSNAP_REC *r)
{
    for (INT i = 0; i < MSNAP_NSLOT; i++) {
        const MSNAP_SLOT *s = &r->slot[i];
        ms_puts("[snap]   ");
        ms_puts((s->kind >= 1 && s->kind <= MSNAP_NSLOT) ? ms_names[s->kind] : "?");
        ms_puts(" "); ms_puts(s->state <= MSNAP_S_UNREADABLE ? ms_states[s->state] : "?");
        ms_puts(" seq="); ms_putdec(s->seq);
        ms_puts(" id="); ms_putid(s->id); ms_puts("\r\n");
    }
}

/* the "self/snap" head: its manifest seq and the content id it names (1), or 0 */
static INT ms_snap_head(UW *seq, U1 cid[PFS_ID_LEN])
{
    U1 mid[PFS_ID_LEN];
    if (!pfs_dag_head_id((const UB *)MSNAP_REF, MSNAP_REF_LEN, mid, seq)) return 0;
    return pfs_dag_man_get(mid, 0, cid, seq);
}

static void ms_take(void)
{
    U1 id[PFS_ID_LEN], cid[PFS_ID_LEN]; UW seq = 0;
    ms_build();
    pfs_id_compute(&ms_rec, (UW)sizeof ms_rec, id);
    if (ms_snap_head(&seq, cid) && ms_eq(cid, id, PFS_ID_LEN)) {
        ms_puts("[snap] unchanged seq="); ms_putdec(seq);
        ms_puts(" id="); ms_putid(id); ms_puts("\r\n");
        ms_print_slots(&ms_rec);
        return;
    }
    INT r = pfs_dag_save((const UB *)MSNAP_REF, MSNAP_REF_LEN, &ms_rec, (UW)sizeof ms_rec);
    if (r != PFS_OK || !ms_snap_head(&seq, cid) || !ms_eq(cid, id, PFS_ID_LEN)) {
        ms_puts("[snap] failed: could not save self/snap (rc ");
        if (r < 0) { ms_puts("-"); ms_putdec((UW)(-r)); } else ms_putdec((UW)r);
        ms_puts("; the name table holds "); ms_putdec(PFS_REF_MAX); ms_puts(" names)\r\n");
        return;
    }
    ms_puts("[snap] took seq="); ms_putdec(seq);
    ms_puts(" id="); ms_putid(id); ms_puts("\r\n");
    ms_print_slots(&ms_rec);
#ifndef MSNAP_NC_NOLINK
    UW lseq = 0; U1 lm[PFS_ID_LEN];
    r = lm_self_append_snapshot(id);
    if (r == PFS_OK && pfs_dag_head_id((const UB *)LM_SELF_REF, LM_SELF_REF_LEN, lm, &lseq)) {
        ms_puts("[snap] linked self/lin seq="); ms_putdec(lseq); ms_puts("\r\n");
    } else {
        ms_puts("[snap] link failed: self/lin not appended\r\n");
    }
#endif
}

/* the newest snapshot entry on self/lin names id (1), or not (0) */
static INT ms_link_ok(const U1 id[PFS_ID_LEN])
{
    U1 man[PFS_ID_LEN], prev[PFS_ID_LEN]; UW seq = 0;
    if (!pfs_dag_head_id((const UB *)LM_SELF_REF, LM_SELF_REF_LEN, man, &seq)) return 0;
    for (INT d = 0; d < MSNAP_WALK_MAX; d++) {
        if (!ms_lin_entry(man, prev, &seq)) return 0;
        if (ms_is_snap_entry()) return ms_eq(ms_ent.eng_digest, id, PFS_ID_LEN);
        INT z = 1; for (INT i = 0; i < PFS_ID_LEN; i++) if (prev[i]) z = 0;
        if (z) return 0;
        ms_cpy(man, prev, PFS_ID_LEN);
    }
    return 0;
}

static void ms_show(void)
{
    U1 cid[PFS_ID_LEN], rid[PFS_ID_LEN]; UW seq = 0;
    INT g = -1;
    if (ms_snap_head(&seq, cid) && pfs_has(cid))
        g = pfs_get(cid, &ms_rd, (UW)sizeof ms_rd);
    if (g == (INT)sizeof ms_rd) pfs_id_compute(&ms_rd, (UW)sizeof ms_rd, rid);
    if (g != (INT)sizeof ms_rd || !ms_eq(rid, cid, PFS_ID_LEN) || ms_rd.magic != MSNAP_MAGIC ||
        ms_rd.version != MSNAP_VER || ms_rd.nslot != MSNAP_NSLOT) {
        ms_puts("[snap] show: unreadable\r\n");
        return;
    }
    ms_puts("[snap] show seq="); ms_putdec(seq);
    ms_puts(" id="); ms_putid(cid); ms_puts("\r\n");
    ms_print_slots(&ms_rd);
    ms_puts(ms_link_ok(cid) ? "[snap] link ok\r\n" : "[snap] link missing\r\n");
}

static INT ms_word(const UB **pp, const UB *end, const char *w)
{
    const UB *p = *pp;
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    INT n = ms_slen(w);
    if (end - p < n || !ms_eq(p, (const U1 *)w, (UW)n)) return 0;
    if (p + n < end && p[n] != ' ' && p[n] != '\t' && p[n] != '\r' && p[n] != '\n') return 0;
    *pp = p + n;
    return 1;
}

void mind_snap_cmd(const UB *p, const UB *end)
{
    const UB *q = p;
    while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
    if (q >= end)                       ms_take();
    else if (ms_word(&q, end, "show"))  ms_show();
    else ms_puts("usage: mind snapshot [show]\r\n");
}
#endif /* _TK_HOSTED_LIBC_ */
