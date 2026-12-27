/* ark_cust.c - 4c-3a of 30-module/ark-handover.md §8 (see ark_cust.h): the
 * owner sends its signed sign of life (AKSL) with the AKSS id to each
 * custodian; the custodian's task checks it under the pinned key and keeps
 * the share block. Hosted Linux only (in no bare-metal Makefile: the crown
 * does not move). No file I/O on the net task: rx only copies into the inbox. */
#include "ark_cust.h"
#include "ark_life.h"
#include "ark_depo.h"
#include "ark_claim.h"
#include "ark_move.h"
#include "ark_post.h"
#include "ark_peer.h"
#include "pfs_block.h"
#include "pfs_dag.h"
#include "pfs_repl.h"
#include "pmesh.h"
#include "drpc.h"
#include "sign.h"

extern int pfs_dur_write(const char *fname, const void *data, unsigned len);
extern int pfs_dur_read(const char *fname, void *buf, unsigned maxlen);
extern int pfs_dur_exists(const char *fname);
extern long time(long *);
IMPORT void sio_send_frame(const UB *buf, INT size);
INT ark_peer_pin_ed(UW node, U1 ed[32]);

#define APL_LEN     (4 + PFS_ID_LEN + 32 + ARKL_REC_LEN)
#define APO_LEN     (4 + 4 + 32)                                   /* 4c-3b offer  */
#define APA_LEN     (4 + 4 + 4 + 4 + ARKD_GIVE_LEN + ARKL_REC_LEN) /* 4c-3b answer */
#define AMQ_LEN     (4 + 4 + 32 + 32)                              /* K2, ark_cust.h */
#define AMC_LEN     (4 + 4 + 4 + 4 + ARKC_WRAP_LEN)
#define AMP_LEN     (4 + ARKM_PROOF_LEN)
#define AMR_LEN     (4 + 4 + 4 + 4)
#define MSG_MAX     APA_LEN
_Static_assert(ARKPOST_PUT_LEN <= MSG_MAX, "ark_post fits the inbox");
#define INBOX       4
#define CUST_FILE   "ark.custody"
#define CUST_MAGIC  0x3254534Bu            /* "KST2" (the note kept raw, 4c-3b) */
#define CUST_MAX    8
#define CLAIM_FILE  "ark.claim"
#define CLAIM_MAGIC 0x314D4C43u            /* "CLM1" */
#define CLAIM_MAX   16
#define LIFE_FILE   "ark.life.seq"
#define W_DEFAULT   (180ull * 86400ull)
/* APA1 status */
#define ST_NONE     0u                     /* no deposit of that owner here */
#define ST_REFUSED  1u                     /* not an heir in the owner's signed note */
#define ST_WAIT     2u
#define ST_RELEASE  3u
#define ST_DROPPED  4u
#define ST_ERROR    5u

typedef struct {
    arkl_keep keep;
    U1        id[PFS_ID_LEN];
    U1        blk[ARKD_BLK_LEN];
    INT       x, k;
    U1        note[ARKL_REC_LEN];          /* the owner's latest note as signed */
} cust_ent;
typedef struct {
    UW       magic, n;
    cust_ent e[CUST_MAX];
} cust_file;
typedef struct {                           /* the heir's side: one share from one custodian */
    UW       owner, from;
    arkd_got got;
    U1       note[ARKL_REC_LEN];
} claim_ent;
typedef struct {
    UW        magic, n;
    claim_ent e[CLAIM_MAX];
} claim_file;

static U1  inbox[INBOX][MSG_MAX];
static UH  inbox_len[INBOX];
static UW  inbox_src[INBOX];
static volatile INT inbox_used[INBOX];
static UW  inbox_lost;
static ID  inbox_sem = -1, work_sem = -1;
static cust_file cf;                       /* the custody task only */
static claim_file clf;                     /* the custody task, and recover under cl_sem */
static ID  cl_sem = -1;
static long clock_off;                     /* -DARK_CUST_TEST_CLOCK: `ark heir clock <days>` */
static uint64_t now_s(void) { return (uint64_t)(time(NULL) + clock_off); }
uint64_t ark_cust_now_s(void) { return now_s(); }
/* 4d-3: the owner's weekly check of its deposit (ark_rec.c), run from this task */
extern void ark_rec_tick(void);
extern void ark_rec_give_run(void);          /* 4e: the page asked for a deposit */
#ifdef ARK_CUST_TEST_CLOCK
#define ARK_TICK_MS 2000
#else
#define ARK_TICK_MS 60000
#endif

/* a line goes out in one piece: another task's line came in the middle of an answer
 * (2 of 218 in the kept logs), and who reads the console saw neither. The custody task only */
static void con(const char *s)
{
    static U1 l[256]; static INT n;
    for (; *s; s++) { l[n++] = (U1)*s; if (*s == '\n' || n == (INT)sizeof l) { sio_send_frame((const UB *)l, n); n = 0; } }
}
static void cpy(void *d, const void *s, UW n) { U1 *a = d; const U1 *b = s; while (n--) *a++ = *b++; }
static void zero(void *p, UW n) { volatile U1 *q = p; while (n--) *q++ = 0; }
static INT  memeq(const U1 *a, const U1 *b, UW n) { U1 d = 0; while (n--) d |= (U1)(*a++ ^ *b++); return d == 0; }
static void put32(U1 *p, UW v) { p[0] = (U1)v; p[1] = (U1)(v >> 8); p[2] = (U1)(v >> 16); p[3] = (U1)(v >> 24); }
static UW   get32(const U1 *p) { return (UW)p[0] | (UW)p[1] << 8 | (UW)p[2] << 16 | (UW)p[3] << 24; }
static void dec(char *b, UW v) { char t[12]; INT i = 0; do { t[i++] = (char)('0' + v % 10); v /= 10; } while (v); while (i) *b++ = t[--i]; *b = 0; }
static void hex(char *b, const U1 *p, UW n)
{
    static const char h[] = "0123456789abcdef";
    for (UW i = 0; i < n; i++) { b[2 * i] = h[p[i] >> 4]; b[2 * i + 1] = h[p[i] & 15]; }
    b[2 * n] = 0;
}
static void say_num(void (*pr)(const char *), const char *k, UW v) { char b[12]; dec(b, v); pr(k); pr(b); }

/* ---- K2: what `ark key back` replaced (node-local, ark.moved) -------------- */
#define MOVED_FILE  "ark.moved"
#define MOVED_MAGIC 0x31564D41u            /* "AMV1" */
#define MOVED_MAX   32
typedef struct { UW from, to; U1 old_ed[32]; } moved_ent;   /* from == to: the key changed; else the number */
typedef struct { UW magic, n; moved_ent e[MOVED_MAX]; } moved_file;
static moved_file mvf;                     /* the custody task only */
static INT moved_load(moved_file *f)
{
    INT n = pfs_dur_read(MOVED_FILE, f, sizeof *f);
    if (n == (INT)sizeof *f && f->magic == MOVED_MAGIC && f->n <= MOVED_MAX) return 0;
    zero(f, sizeof *f);
    f->magic = MOVED_MAGIC;
    return (n >= 0 || pfs_dur_exists(MOVED_FILE)) ? -1 : 0;
}
/* full: the oldest goes */
static void moved_add(UW from, UW to, const U1 old_ed[32])
{
    if (moved_load(&mvf) != 0) { con("[ark-back] ark.moved unreadable (not replaced)\r\n"); return; }
    for (UW i = 0; i < mvf.n; i++)
        if (mvf.e[i].from == from && mvf.e[i].to == to && memeq(mvf.e[i].old_ed, old_ed, 32)) return;
    if (mvf.n == MOVED_MAX) { for (UW i = 1; i < MOVED_MAX; i++) mvf.e[i - 1] = mvf.e[i]; mvf.n--; }
    moved_ent *m = &mvf.e[mvf.n++];
    m->from = from; m->to = to; cpy(m->old_ed, old_ed, 32);
    if (pfs_dur_write(MOVED_FILE, &mvf, sizeof mvf) != 0) con("[ark-back] warning: ark.moved not written\r\n");
}
/* the note checked under a device key the owner had before (f: loaded by the caller) */
static INT note_was(const moved_file *f, const U1 *note, UW owner, arkl_note *nt)
{
#ifndef ARK_CUST_NC_NO_WAS
    for (UW i = 0; i < f->n; i++)
        if (f->e[i].from == owner && f->e[i].to == owner && arkl_check(note, owner, f->e[i].old_ed, nt) == ARKL_OK) return 1;
#else
    (void)f; (void)note; (void)owner; (void)nt;
#endif
    return 0;
}

/* ---- the custodian ------------------------------------------------------- */
static INT cust_load(void)
{
    INT n = pfs_dur_read(CUST_FILE, &cf, sizeof cf);
    if (n == (INT)sizeof cf && cf.magic == CUST_MAGIC && cf.n <= CUST_MAX) return 0;
    zero(&cf, sizeof cf);
    cf.magic = CUST_MAGIC;
    /* none yet: empty; there but unreadable: -1 (never replaced) */
    return (n >= 0 || pfs_dur_exists(CUST_FILE)) ? -1 : 0;
}

static INT block_get(const U1 id[PFS_ID_LEN], U1 *b)
{
    for (UW i = 0; i < 200 && !pfs_has(id); i++) {
        if (i % 20 == 0) pfs_repl_want(id);
        tk_dly_tsk(100);
    }
    return pfs_get(id, b, ARKD_BLK_LEN) == (INT)ARKD_BLK_LEN ? 0 : -1;
}

static void refuse(UW owner, const char *why)
{
    char o[12]; dec(o, owner);
    con("[ark-cust] refused owner="); con(o); con(": "); con(why); con("\r\n");
}

static void handle(UW src, const U1 *m)
{
    U1 ed[32];
    INT pinned = ark_peer_pin_ed(src, ed) == 0;
#ifdef ARK_CUST_NC_NOPIN
    if (!pinned) { cpy(ed, m + 4 + PFS_ID_LEN, 32); pinned = 1; }   /* the claimed key believed */
#endif
    if (!pinned) { refuse(src, "not pinned (ark peer ask <owner>)"); return; }
    if (cust_load() != 0) { refuse(src, "ark.custody unreadable (not replaced)"); return; }
    INT at = -1;
    for (UW i = 0; i < cf.n; i++) if (cf.e[i].keep.owner == src) at = (INT)i;
    if (at < 0 && cf.n >= CUST_MAX) { refuse(src, "custody full"); return; }
    static cust_ent t;
    if (at >= 0) t = cf.e[at];
    else { zero(&t, sizeof t); arkl_keep_init(&t.keep, src); }
    const U1 *note = m + 4 + PFS_ID_LEN + 32;
    INT r = arkl_take(&t.keep, note, ed, now_s());
    char o[12], s[12]; dec(o, src);
    if (r == ARKL_STALE) { dec(s, get32(note + 12)); con("[ark-cust] stale owner="); con(o); con(" seq="); con(s); con("\r\n"); return; }
    if (r != ARKL_TAKEN) { refuse(src, r == ARKL_E_SIG ? "bad signature" : r == ARKL_E_NODE ? "another owner's note" : "bad note"); return; }
    cpy(t.id, m + 4, PFS_ID_LEN);
    if (block_get(t.id, t.blk) != 0) { refuse(src, "AKSS block missing"); return; }
    if (!arkl_holds(&t.keep, t.blk)) { refuse(src, "the block does not name the signed heir key"); return; }
    U1 ask[33], sh[32], hp[32];
    INT kn = pfs_dur_read("ark.key", ask, sizeof ask);
    INT x = 0, k = 0;
    INT op = kn == 32 ? arkd_open(t.blk, (uint16_t)drpc_my_node, ask, sh, &x, &k, hp) : ARKD_E_OPEN;
    zero(ask, sizeof ask); zero(sh, sizeof sh);
    if (op != ARKD_OK) { refuse(src, "the block does not open with this node's ark.key"); return; }
    t.x = x; t.k = k;
    cpy(t.note, note, ARKL_REC_LEN);
    if (at < 0) at = (INT)cf.n++;
    cf.e[at] = t;
#ifndef ARK_CUST_NC_NO_LINK
    /* K2: this owner had other numbers: its deposits under those are alive as well. Both
     * the proof then (ark.moved) and the pins now: a number may pass to a stranger later */
    if (moved_load(&mvf) == 0)
        for (UW i = 0; i < mvf.n; i++) {
            if (mvf.e[i].to != src || mvf.e[i].from == src || !ark_peer_same_ark(src, mvf.e[i].from)) continue;
            for (UW j = 0; j < cf.n; j++)
                if (cf.e[j].keep.owner == mvf.e[i].from) (void)arkl_alive(&cf.e[j].keep);
        }
#endif
    INT w = pfs_dur_write(CUST_FILE, &cf, sizeof cf);
    char h[17]; hex(h, t.keep.heir_pub, 8);
    con("[ark-cust] kept owner="); con(o);
    dec(s, t.keep.seq); con(" seq="); con(s);
    dec(s, t.keep.epoch); con(" epoch="); con(s);
    dec(s, (UW)x); con(" x="); con(s);
    dec(s, (UW)k); con(" k="); con(s);
    con(" heir="); con(h); con(w == 0 ? "\r\n" : " (ark.custody not written)\r\n");
}

/* ---- 4c-3b: the heir's offer at the custodian ------------------------------
 * APO1 magic | owner u32 | the heir's X25519 public key 32 (unsigned: what is
 * released is wrapped to that key only). arkh_offer (a resend keeps its clock,
 * an offer after a drop is new) then arkh_poll; the answer APA1 magic | owner |
 * status | seconds left | AKSG (RELEASE only) | the owner's latest note. */
static void answer(UW to, UW owner, UW st, UW left, const U1 *g, const U1 *note)
{
    static U1 a[APA_LEN];
    zero(a, sizeof a);
    put32(a, ARKCUST_ANS_MAGIC); put32(a + 4, owner); put32(a + 8, st); put32(a + 12, left);
    if (g) cpy(a + 16, g, ARKD_GIVE_LEN);
    if (note) cpy(a + 16 + ARKD_GIVE_LEN, note, ARKL_REC_LEN);
    (void)pmesh_send((pk_node_t)to, ARKPEER_PORT, a, APA_LEN);
}

static void handle_offer(UW src, const U1 *m)
{
    UW owner = get32(m + 4);
    const U1 *key = m + 8;
    char o[12], f[12]; dec(o, owner); dec(f, src);
    if (cust_load() != 0) { answer(src, owner, ST_ERROR, 0, NULL, NULL); return; }
    INT at = -1;
    for (UW i = 0; i < cf.n; i++) if (cf.e[i].keep.owner == owner) at = (INT)i;
    if (at < 0) { answer(src, owner, ST_NONE, 0, NULL, NULL); return; }
    cust_ent *e = &cf.e[at];
    uint64_t now = now_s();
    INT r = arkh_offer(&e->keep.h, key, e->keep.h.max_heir, (const uint8_t (*)[ARKH_KEY_LEN])key, 1, now);
    if (r == ARKH_DROP) {
        con("[ark-cust] offer from="); con(f); con(" owner="); con(o); con(": refused (not an heir)\r\n");
        answer(src, owner, ST_REFUSED, 0, NULL, NULL); return;   /* the note (heirs, versions) only with a share */
    }
    INT p = arkh_poll(&e->keep.h, key, now);
    (void)pfs_dur_write(CUST_FILE, &cf, sizeof cf);     /* the offer's clock survives a restart */
    if (p == ARKH_WAIT) {
        UW left = 0;
        for (INT i = 0; i < ARKH_OFFERS_MAX; i++)
            if (e->keep.h.offers[i].used && memeq(e->keep.h.offers[i].key, key, 32)) {
                uint64_t end = e->keep.h.offers[i].t_recv + e->keep.h.wait_s;
                left = end > now ? (UW)(end - now) : 0;
            }
        con("[ark-cust] offer from="); con(f); con(" owner="); con(o); con(": wait\r\n");
        answer(src, owner, ST_WAIT, left, NULL, NULL); return;
    }
    if (p != ARKH_RELEASE) {
        con("[ark-cust] offer from="); con(f); con(" owner="); con(o); con(": dropped\r\n");
        answer(src, owner, ST_DROPPED, 0, NULL, NULL); return;
    }
    U1 ask[33], sh[32], hp[32];
    static U1 g[ARKD_GIVE_LEN];
    INT kn = pfs_dur_read("ark.key", ask, sizeof ask);
    INT x = 0, k = 0;
    INT op = kn == 32 ? arkd_open(e->blk, (uint16_t)drpc_my_node, ask, sh, &x, &k, hp) : ARKD_E_OPEN;
    zero(ask, sizeof ask);
    if (op == ARKD_OK) op = arkd_give(sh, x, k, e->keep.epoch, e->keep.heir_pub, key, g);
    zero(sh, sizeof sh);
    if (op != ARKD_OK) { answer(src, owner, ST_ERROR, 0, NULL, NULL); return; }
    con("[ark-cust] offer from="); con(f); con(" owner="); con(o); con(": released\r\n");
    answer(src, owner, ST_RELEASE, 0, g, e->note);
}

/* ---- K2: `ark key back` at the peer ----------------------------------------- */
#define BACK_OPEN   4
#define BK_NONE     0u                     /* no pin with that ark key */
#define BK_TAKEN    1u
#define BK_REFUSED  2u
#define BK_BUSY     3u
static arkm_open bk_open[BACK_OPEN];       /* the custody task only */
static void back_result(UW to, UW st, UW dropped)
{
    U1 a[AMR_LEN];
    put32(a, ARKCUST_BACK_RES); put32(a + 4, ARKM_VERSION); put32(a + 8, st); put32(a + 12, dropped);
    (void)pmesh_send((pk_node_t)to, ARKPEER_PORT, a, AMR_LEN);
}
static void handle_back_ask(UW src, const U1 *m)
{
    UW one[1];
    if (get32(m + 4) != ARKM_VERSION) { back_result(src, BK_REFUSED, 0); return; }
    if (ark_peer_by_ark(m + 8, one, 1) == 0) { back_result(src, BK_NONE, 0); return; }
    /* its own slot, a free one, or the oldest */
    INT at = 0;
    for (INT i = 0; i < BACK_OPEN; i++) if (!bk_open[i].used || bk_open[i].t < bk_open[at].t) at = i;
    for (INT i = 0; i < BACK_OPEN; i++) if (bk_open[i].used && bk_open[i].src == src) at = i;
    U1 c[AMC_LEN];
    arkm_open *b = &bk_open[at];
    uint64_t now = now_s();
    /* the same ask again (the owner sends it every 2 s): the same challenge again, or on a
     * slow net the proof under way would meet a new one and be refused */
    INT again = b->used && b->src == src && memeq(b->ark_pub, m + 8, 32) && memeq(b->ed_pub, m + 40, 32)
                && now >= b->t && now - b->t <= ARKM_LIFE_S / 2;
    if (!again && arkm_challenge(b, src, m + 8, m + 40, now) != ARKM_OK) { back_result(src, BK_BUSY, 0); return; }
    zero(c, sizeof c);
    put32(c, ARKCUST_BACK_CH); put32(c + 4, ARKM_VERSION); put32(c + 8, ARKM_X25519);
    cpy(c + 16, b->wrap, ARKC_WRAP_LEN);
    (void)pmesh_send((pk_node_t)src, ARKPEER_PORT, c, AMC_LEN);
}
static void handle_back_proof(UW src, const U1 *m)
{
    char o[12], s[12]; dec(o, src);
    U1 ark[32], ed[32], old_ed[32];
    UW seq = 0;
    INT at = -1;
    for (INT i = 0; i < BACK_OPEN; i++) if (bk_open[i].used && bk_open[i].src == src) at = i;
    if (at < 0) return;                                 /* a resend after the answer, or never asked */
    cpy(ark, bk_open[at].ark_pub, 32); cpy(ed, bk_open[at].ed_pub, 32);
    if (arkm_verify(&bk_open[at], src, drpc_my_node, m + 4, now_s(), &seq) != ARKM_OK) {
        con("[ark-back] refused node="); con(o); con(": no proof of the ark key\r\n");
        back_result(src, BK_REFUSED, 0); return;
    }
    if (cust_load() != 0) { con("[ark-back] ark.custody unreadable (not replaced)\r\n"); back_result(src, BK_BUSY, 0); return; }
    static UW had[64];
    INT nh = ark_peer_by_ark(ark, had, 64);            /* before the move: the numbers it had */
    INT r = ark_peer_move(src, ark, ed, old_ed);
    for (INT t = 0; r == -3 && t < 12; t++) { tk_dly_tsk(1000); r = ark_peer_move(src, ark, ed, old_ed); }
    if (r < 0) {
        con("[ark-back] refused node="); con(o); con(r == -2 ? ": the number is another person's device\r\n" : ": busy or full\r\n");
        back_result(src, r == -2 ? BK_REFUSED : BK_BUSY, 0); return;
    }
    static const U1 none[32];
    if (!memeq(old_ed, none, 32)) moved_add(src, src, old_ed);
    UW dropped = 0; INT touched = 0;
    arkl_note nt;
    for (INT i = 0; i < nh; i++) {
        if (had[i] != src) moved_add(had[i], src, none);
        for (UW j = 0; j < cf.n; j++) {
            arkl_keep *k = &cf.e[j].keep;
            if (k->owner != had[i]) continue;
            touched = 1;
            /* start over only if the last note here is not under the key now proved: a
             * second `back`, or one after `ark peer forget`, comes out right as well */
            if (had[i] == src && arkl_check(cf.e[j].note, src, ed, &nt) != ARKL_OK) dropped += (UW)arkl_move(k, seq);
            else dropped += (UW)arkl_alive(k);
        }
    }
    INT w = touched ? pfs_dur_write(CUST_FILE, &cf, sizeof cf) : 0;
    con("[ark-back] owner is on node="); con(o); con(r == 1 ? " (new key)" : " (known key)");
    dec(s, dropped); con(" dropped="); con(s); con(w == 0 ? "\r\n" : " (ark.custody not written)\r\n");
    if (w == 0) ark_post_give(src, ark);                /* K1: before the answer, which ends the ask */
    back_result(src, w == 0 ? BK_TAKEN : BK_BUSY, dropped);
}

/* ---- K2: `ark key back` at the owner ----------------------------------------
 * A device that has just started sees no peer yet, and a custodian may be off: told
 * once, the person would believe the offers stopped while nobody had heard. So the
 * plain form leaves the node-local file ark.back, and the custody task asks every
 * peer that SWIM holds ALIVE and that has not answered, one at a time, from then on
 * (a restart too). One ask is open at a time; bk_lock: the shell or the task.
 * -DARK_BACK_NC_ONCE: only the peers seen when it was typed (M8 red). */
#define BACK_FILE   "ark.back"
#define BACK_MAGIC  0x314B4241u            /* "ABK1" */
#define BACK_WAIT_S 6u
typedef struct { UW magic, on; U1 told[DNODE_MAX]; } back_file;
static back_file bkf;                      /* under bk_lock */
static INT bk_loaded;
static INT bk_lock;
static volatile UW  bk_ask = PK_NODE_NONE;
static volatile INT bk_done;
static INT      bk_auto;                   /* the custody task holds bk_lock for an open ask */
static uint64_t bk_t;
static UW       bk_from;                   /* the next number to look at: one that never answers does not stop the rest */
static UW bk_st, bk_dropped;
/* K1: when each peer was last asked. The inbox is read by slot, not by arrival: a signpost
 * may be read after the answer that ended the ask */
static uint64_t bk_asked[DNODE_MAX];

static void back_load(void)
{
    if (bk_loaded) return;
    INT n = pfs_dur_read(BACK_FILE, &bkf, sizeof bkf);
    if (n != (INT)sizeof bkf || bkf.magic != BACK_MAGIC) { zero(&bkf, sizeof bkf); bkf.magic = BACK_MAGIC; }
    bk_loaded = 1;
}
static INT back_send(UW node)
{
    U1 q[AMQ_LEN], ask[33], pub[32];
    if (!sign_node_key_ensure() || !sign_node_pubkey()) return -1;
    INT kn = pfs_dur_read("ark.key", ask, sizeof ask);
    if (kn == 32) arkc_x25519_base(pub, ask);
    zero(ask, sizeof ask);
    if (kn != 32) return -1;
    put32(q, ARKCUST_BACK_ASK); put32(q + 4, ARKM_VERSION);
    cpy(q + 8, pub, 32); cpy(q + 40, sign_node_pubkey(), 32);
    if (node < DNODE_MAX) bk_asked[node] = now_s();
    return pmesh_send((pk_node_t)node, ARKPEER_PORT, q, AMQ_LEN) == 0 ? 0 : -1;
}
/* node answered (bk_st): done with it unless it was busy. Holds bk_lock */
static void back_note(UW node)
{
    back_load();
    U1 v = bk_st == BK_TAKEN ? 2 : 1;                   /* 2: it took the proof (ark_cust_took) */
    if (bk_st == BK_BUSY || node >= DNODE_MAX || bkf.told[node] == v) return;
    bkf.told[node] = v;
    if (pfs_dur_write(BACK_FILE, &bkf, sizeof bkf) != 0) con("[ark-back] warning: ark.back not written\r\n");
}
/* K1 (ark_post.c, the custody task): node took this device for its owner */
INT ark_cust_took(UW node) { back_load(); return node < DNODE_MAX && bkf.told[node] == 2; }
/* the custody task, every tick and after an answer: ask the next one */
static void back_auto(void)
{
#ifndef ARK_BACK_NC_ONCE
    if (bk_auto) {
        if (!bk_done && now_s() >= bk_t && now_s() - bk_t < BACK_WAIT_S) return;
        if (bk_done) {
            char n[12]; dec(n, bk_ask);
            con("[ark-back] told node "); con(n); con(bk_st == BK_TAKEN ? "\r\n" : bk_st == BK_BUSY ? ": busy, later\r\n" : ": it does not take it\r\n");
            back_note(bk_ask);
        }
        bk_ask = PK_NODE_NONE; bk_auto = 0;
        __atomic_store_n(&bk_lock, 0, __ATOMIC_RELEASE);
    }
    if (drpc_my_node == PK_NODE_NONE || __atomic_exchange_n(&bk_lock, 1, __ATOMIC_ACQ_REL)) return;
    back_load();
    for (UW k = 0; bkf.on && k < DNODE_MAX; k++) {
        UW i = (bk_from + k) % DNODE_MAX;
        if (i == drpc_my_node || bkf.told[i] || dnode_state((pk_node_t)i) != DNODE_ALIVE) continue;
        bk_from = i + 1;
        bk_done = 0; bk_t = now_s(); bk_ask = i;
        if (back_send(i) == 0) { bk_auto = 1; return; }          /* the lock stays until the answer */
        bk_ask = PK_NODE_NONE;
        break;
    }
    __atomic_store_n(&bk_lock, 0, __ATOMIC_RELEASE);
#endif
}
static void handle_back_ch(UW src, const U1 *m)
{
    if (src != bk_ask || bk_done) return;               /* only a challenge we asked for */
    if (get32(m + 4) != ARKM_VERSION || get32(m + 8) != ARKM_X25519 || !sign_node_pubkey()) return;
    static U1 a[AMP_LEN], msg[ARKM_MSG_LEN];
    U1 ask[33], sb[4]; UW seq = 0;
    if (pfs_dur_read(LIFE_FILE, sb, sizeof sb) == 4) seq = get32(sb);
    INT kn = pfs_dur_read("ark.key", ask, sizeof ask);
    put32(a, ARKCUST_BACK_PR);
    INT r = kn == 32 ? arkm_prove(a + 4, msg, m + 16, ask, drpc_my_node, src, seq, sign_node_pubkey()) : ARKM_E_ARG;
    zero(ask, sizeof ask);
    if (r == ARKM_OK && sign_artifact(msg, ARKM_MSG_LEN, a + 4 + ARKM_PROOF_LEN - 64))
        (void)pmesh_send((pk_node_t)src, ARKPEER_PORT, a, AMP_LEN);
}
static void handle_back_res(UW src, const U1 *m)
{
    if (src != bk_ask || bk_done) return;
    bk_st = get32(m + 8); bk_dropped = get32(m + 12);
    __atomic_store_n(&bk_done, 1, __ATOMIC_RELEASE);
}
/* the shell takes the lock for the whole verb; the task lets go within BACK_WAIT_S and a tick */
static INT back_take(void)
{
    for (INT t = 0; t < 100; t++) {
        if (!__atomic_exchange_n(&bk_lock, 1, __ATOMIC_ACQ_REL)) return 0;
        if (t % 10 == 0 && work_sem >= 0) tk_sig_sem(work_sem, 1);
        tk_dly_tsk(100);
    }
    return -1;
}
/* one peer, the shell waiting. Holds bk_lock. 1 = the peer took it */
static INT back_one(UW node, void (*pr)(const char *))
{
    __atomic_store_n(&bk_done, 0, __ATOMIC_RELEASE);
    bk_ask = node;
    for (UW t = 0; t < BACK_WAIT_S * 10 && !__atomic_load_n(&bk_done, __ATOMIC_ACQUIRE); t++) {
        if (t % 20 == 0) (void)back_send(node);
        tk_dly_tsk(100);
    }
    INT done = __atomic_load_n(&bk_done, __ATOMIC_ACQUIRE);
    bk_ask = PK_NODE_NONE;
    say_num(pr, "[ark-back] node ", node);
    if (!done) { pr(": no answer\r\n"); return 0; }
    back_note(node);
    if (bk_st == BK_TAKEN) { say_num(pr, ": knows you here now, offers stopped=", bk_dropped); pr("\r\n"); return 1; }
    pr(bk_st == BK_NONE ? ": does not know this ark key\r\n" : bk_st == BK_BUSY ? ": busy, try again\r\n" : ": refused\r\n");
    return 0;
}
void ark_cust_back(UW node, void (*pr)(const char *))
{
    UW told = 0, asked = 0;
    INT all = node == PK_NODE_NONE;
    if (work_sem < 0 || back_take() != 0) { pr("[ark-back] busy, try again\r\n"); return; }
    if (all) {
        zero(&bkf, sizeof bkf);
        bkf.magic = BACK_MAGIC; bkf.on = 1; bk_loaded = 1;
        if (pfs_dur_write(BACK_FILE, &bkf, sizeof bkf) != 0) pr("[ark-back] warning: ark.back not written (forgotten at a restart)\r\n");
    }
    for (UW i = all ? 0 : node; i < (all ? (UW)DNODE_MAX : node + 1); i++) {
        if (i == drpc_my_node || (all && dnode_state((pk_node_t)i) != DNODE_ALIVE)) continue;
        asked++;
        told += (UW)back_one(i, pr);
    }
    __atomic_store_n(&bk_lock, 0, __ATOMIC_RELEASE);
    say_num(pr, "[ark-back] done told=", told); say_num(pr, " of ", asked);
    pr(all ? "; this device tells the others as they appear. Next: ark rec restore, then name the heir and deposit again (ark heir set, ark heir deposit)\r\n" : "\r\n");
}

/* ---- 4c-3b: the answer at the heir ---------------------------------------- */
static INT claim_load(void)
{
    INT n = pfs_dur_read(CLAIM_FILE, &clf, sizeof clf);
    if (n == (INT)sizeof clf && clf.magic == CLAIM_MAGIC && clf.n <= CLAIM_MAX) return 0;
    zero(&clf, sizeof clf);
    clf.magic = CLAIM_MAGIC;
    return (n >= 0 || pfs_dur_exists(CLAIM_FILE)) ? -1 : 0;
}

static void handle_answer(UW src, const U1 *m)
{
    UW owner = get32(m + 4), st = get32(m + 8), left = get32(m + 12);
    const U1 *g = m + 16, *note = m + 16 + ARKD_GIVE_LEN;
    char o[12], f[12], s[12]; dec(o, owner); dec(f, src);
    con("[ark-claim] from="); con(f); con(" owner="); con(o);
    if (st == ST_WAIT) { dec(s, (left + 86399u) / 86400u); con(" wait days="); con(s); con("\r\n"); return; }
    if (st != ST_RELEASE) {
        con(st == ST_NONE ? " none\r\n" : st == ST_REFUSED ? " refused\r\n" : st == ST_DROPPED ? " dropped\r\n" : " error\r\n");
        return;
    }
    U1 ed[32];
    arkl_note nt;
    if (ark_peer_pin_ed(owner, ed) != 0) { con(" got, not kept: the owner is not pinned (ark peer ask <owner>)\r\n"); return; }
    if (arkl_check(note, owner, ed, &nt) != ARKL_OK && !(moved_load(&mvf) == 0 && note_was(&mvf, note, owner, &nt))) { con(" got, not kept: the owner's note does not check\r\n"); return; }
    U1 ask[33];
    arkd_got got;
    INT kn = pfs_dur_read("ark.key", ask, sizeof ask);
    INT op = kn == 32 ? arkd_take(g, ask, &got) : ARKD_E_OPEN;
    zero(ask, sizeof ask);
    if (op != ARKD_OK) { con(" got, not kept: does not open with this node's ark.key\r\n"); return; }
    if (!memeq(got.heir_pub, nt.heir_pub, 32)) { con(" got, not kept: names another heir key than the owner's note\r\n"); zero(&got, sizeof got); return; }
    if (cl_sem >= 0) tk_wai_sem(cl_sem, 1, TMO_FEVR);
    INT ok = claim_load() == 0;
    INT at = -1;
    for (UW i = 0; ok && i < clf.n; i++) if (clf.e[i].owner == owner && clf.e[i].from == src) at = (INT)i;
    if (ok && at < 0 && clf.n < CLAIM_MAX) at = (INT)clf.n++;
    INT w = -1;
    if (ok && at >= 0) {
        clf.e[at].owner = owner; clf.e[at].from = src; clf.e[at].got = got;
        cpy(clf.e[at].note, note, ARKL_REC_LEN);
        w = pfs_dur_write(CLAIM_FILE, &clf, sizeof clf);
    }
    zero(&clf, sizeof clf);
    if (cl_sem >= 0) tk_sig_sem(cl_sem, 1);
    char h[17]; hex(h, got.heir_pub, 8);
    dec(s, (UW)got.x); con(" got x="); con(s); dec(s, (UW)got.k); con(" k="); con(s);
    con(" heir="); con(h); con(w == 0 ? "\r\n" : " (ark.claim not written)\r\n");
    zero(&got, sizeof got);
}

static void cust_task(INT stacd, void *exinf)
{
    (void)stacd; (void)exinf;
    static U1 m[MSG_MAX];
    for (;;) {
        (void)tk_wai_sem(work_sem, 1, ARK_TICK_MS);         /* E_TMOUT: the tick only */
        for (INT i = 0; i < INBOX; i++) {
            if (!__atomic_load_n(&inbox_used[i], __ATOMIC_ACQUIRE)) continue;
            UH len = inbox_len[i];
            cpy(m, inbox[i], len);
            UW src = inbox_src[i];
            __atomic_store_n(&inbox_used[i], 0, __ATOMIC_RELEASE);
            UW mg = get32(m);
            if (mg == ARKCUST_MAGIC) handle(src, m);
            else if (mg == ARKCUST_OFFER_MAGIC) handle_offer(src, m);
            else if (mg == ARKCUST_ANS_MAGIC) handle_answer(src, m);
            else if (mg == ARKCUST_BACK_ASK) handle_back_ask(src, m);
            else if (mg == ARKCUST_BACK_CH) handle_back_ch(src, m);
            else if (mg == ARKCUST_BACK_PR) handle_back_proof(src, m);
            else if (mg == ARKCUST_BACK_RES) handle_back_res(src, m);
            else if (ark_post_is(m, len)) ark_post_msg(src, m, src < DNODE_MAX && bk_asked[src] && now_s() - bk_asked[src] <= 30u);
        }
        back_auto();
        ark_post_tick();
        ark_rec_give_run();
        ark_rec_tick();
    }
}

/* 4e: wake the custody task now (it runs ark_rec_give_run). -1 = no task */
INT ark_cust_kick(void) { if (work_sem < 0) return -1; tk_sig_sem(work_sem, 1); return 0; }

void ark_cust_init(void)
{
    T_CSEM a = { .exinf = NULL, .sematr = TA_TFIFO, .isemcnt = 1, .maxsem = 1 };
    T_CSEM w = { .exinf = NULL, .sematr = TA_TFIFO, .isemcnt = 0, .maxsem = 64 };
    inbox_sem = tk_cre_sem(&a);
    work_sem = tk_cre_sem(&w);
    cl_sem = tk_cre_sem(&a);
    T_CTSK ct = { .exinf = NULL, .tskatr = TA_HLNG | TA_RNG0, .task = (FP)cust_task,
                  .itskpri = 8, .stksz = 32768 };
    ID id = (inbox_sem >= 0 && work_sem >= 0) ? tk_cre_tsk(&ct) : E_NOMEM;
    if (id >= E_OK) tk_sta_tsk(id, 0);
    else con("[ark-cust] custody task not started\r\n");
}

INT ark_cust_rx(UW src, const UB *d, UH len)
{
    if (len < 4) return 0;
    UW mg = get32(d);
    if (!((mg == ARKCUST_MAGIC && len == APL_LEN) || (mg == ARKCUST_OFFER_MAGIC && len == APO_LEN) ||
          (mg == ARKCUST_ANS_MAGIC && len == APA_LEN) ||
          (mg == ARKCUST_BACK_ASK && len == AMQ_LEN) || (mg == ARKCUST_BACK_CH && len == AMC_LEN) ||
          (mg == ARKCUST_BACK_PR && len == AMP_LEN) || (mg == ARKCUST_BACK_RES && len == AMR_LEN) || ark_post_is(d, len))) return 0;
    if (inbox_sem < 0 || work_sem < 0) return 1;
    tk_wai_sem(inbox_sem, 1, TMO_FEVR);
    INT put = 0;
    for (INT i = 0; i < INBOX && !put; i++)
        if (!__atomic_load_n(&inbox_used[i], __ATOMIC_ACQUIRE)) {
            cpy(inbox[i], d, len); inbox_len[i] = len; inbox_src[i] = src;
            __atomic_store_n(&inbox_used[i], 1, __ATOMIC_RELEASE);
            put = 1;
        }
    if (!put) inbox_lost++;
    tk_sig_sem(inbox_sem, 1);
    if (put) tk_sig_sem(work_sem, 1);
    return 1;
}

/* ---- the owner ----------------------------------------------------------- */
struct vers { UW rec, heir; };
static void vers_cb(void *ctx, const char *name, UW seq, pk_node_t o)
{
    (void)o;
    struct vers *v = ctx;
    const char *r = "ark/rec", *h = "ark/heir";
    UW i = 0; while (r[i] && name[i] == r[i]) i++;
    if (!r[i] && !name[i]) v->rec = seq;
    i = 0; while (h[i] && name[i] == h[i]) i++;
    if (!h[i] && !name[i]) v->heir = seq;
}

INT ark_cust_send(const U1 (*ids)[32], const UH *nodes, INT n, const U1 heir_pub[32],
                  UW epoch, const U1 head[32], void (*pr)(const char *))
{
    U1 hb[33];
    if (pfs_dag_read((const UB *)"ark/heir", 8, hb, sizeof hb) != 33
#ifdef ARK_CUST_NC_CLEAR_SILENT
        || hb[0] != 1
#endif
        ) {
        pr("[ark-life] not sent: no heir (ark heir set <64 hex>)\r\n"); return 0;
    }
    if (drpc_my_node == PK_NODE_NONE || !sign_node_key_ensure() || !sign_node_pubkey()) {
        pr("[ark-life] not sent: no network or node key\r\n"); return 0;
    }
    struct vers v = { 0, 0 };
    (void)pfs_dag_foreach_ref(vers_cb, &v);
    U1 sb[4]; UW seq = 0;
    if (pfs_dur_read(LIFE_FILE, sb, sizeof sb) == 4) seq = get32(sb);
    seq++;
    put32(sb, seq);
    if (pfs_dur_write(LIFE_FILE, sb, 4) != 0) { pr("[ark-life] not sent: ark.life.seq not written\r\n"); return 0; }
    static arkl_note nt;
    zero(&nt, sizeof nt);
    nt.owner = drpc_my_node; nt.seq = seq; nt.rec_ver = v.rec; nt.heir_ver = v.heir;
    nt.wait_s = W_DEFAULT; nt.epoch = epoch;
    cpy(nt.heir_pub, heir_pub, 32);
    if (hb[0] == 1) { nt.n_heirs = 1; cpy(nt.heirs[0], hb + 1, 32); }   /* 0 heirs: cleared (4c-5) */
    cpy(nt.head, head, 32);                              /* 4c-3c: the AKSH chain head, signed */
    static U1 m[APL_LEN];
    put32(m, ARKCUST_MAGIC);
    cpy(m + 4 + PFS_ID_LEN, sign_node_pubkey(), 32);
    U1 *rec = m + 4 + PFS_ID_LEN + 32;
    if (arkl_body(rec, &nt) != ARKL_BODY_LEN || !sign_artifact(rec, ARKL_BODY_LEN, rec + ARKL_BODY_LEN)) {
        pr("[ark-life] not sent: the note was not made\r\n"); return 0;
    }
    INT sent = 0;
    for (INT i = 0; i < n; i++) {
        cpy(m + 4, ids[i], PFS_ID_LEN);
        if (pmesh_send((pk_node_t)nodes[i], ARKPEER_PORT, m, APL_LEN) == 0) sent++;
    }
    say_num(pr, "[ark-life] sent seq=", seq); say_num(pr, " rec=", v.rec); say_num(pr, " heir=", v.heir);
    say_num(pr, " epoch=", epoch); say_num(pr, " to=", (UW)sent); pr("\r\n");
    return sent;
}

void ark_cust_list(void (*pr)(const char *))
{
    static cust_file c;
    INT n = pfs_dur_read(CUST_FILE, &c, sizeof c);
    if (n < 0) { pr("[ark-cust] kept none\r\n"); return; }
    if (n != (INT)sizeof c || c.magic != CUST_MAGIC || c.n > CUST_MAX) { pr("[ark-cust] ark.custody unreadable\r\n"); return; }
    for (UW i = 0; i < c.n; i++) {
        char h[17]; hex(h, c.e[i].keep.heir_pub, 8);
        say_num(pr, "[ark-cust] keep owner=", c.e[i].keep.owner); say_num(pr, " seq=", c.e[i].keep.seq);
        say_num(pr, " epoch=", c.e[i].keep.epoch); say_num(pr, " x=", (UW)c.e[i].x); say_num(pr, " k=", (UW)c.e[i].k);
        pr(" heir="); pr(h); pr("\r\n");
    }
    say_num(pr, "[ark-cust] kept ", c.n); say_num(pr, " (inbox lost: ", inbox_lost); pr(")\r\n");
}

/* ---- 4c-3b: the heir's shell --------------------------------------------- */
void ark_cust_claim(UW owner, UW node, const U1 my_pub[32], void (*pr)(const char *))
{
    U1 m[APO_LEN];
    if (drpc_my_node == PK_NODE_NONE) { pr("[ark-claim] no network yet\r\n"); return; }
    put32(m, ARKCUST_OFFER_MAGIC); put32(m + 4, owner);
    cpy(m + 8, my_pub, 32);
    INT r = pmesh_send((pk_node_t)node, ARKPEER_PORT, m, APO_LEN);
    say_num(pr, "[ark-claim] asked ", node); say_num(pr, " for owner ", owner); pr(r == 0 ? "\r\n" : " (not sent)\r\n");
}

INT ark_cust_recover(UW owner, U1 sk_out[32], U1 head_out[32], void (*pr)(const char *))
{
    zero(sk_out, 32); zero(head_out, 32);
    static claim_file c;
    static arkd_got g[ARKD_GOT_MAX];
    if (cl_sem >= 0) tk_wai_sem(cl_sem, 1, TMO_FEVR);
    INT n = pfs_dur_read(CLAIM_FILE, &c, sizeof c);
    if (cl_sem >= 0) tk_sig_sem(cl_sem, 1);
    if (n != (INT)sizeof c || c.magic != CLAIM_MAGIC || c.n > CLAIM_MAX) { c.n = 0; }
    U1 ed[32];
    INT pinned = ark_peer_pin_ed(owner, ed) == 0;
    arkl_note best, nt;
    INT have = 0, m = 0;
    zero(&best, sizeof best);
    for (UW i = 0; i < c.n; i++) {
        if (c.e[i].owner != owner) continue;
        if (pinned && arkl_check(c.e[i].note, owner, ed, &nt) == ARKL_OK && (!have || nt.seq > best.seq)) { best = nt; have = 1; }
        if (m < ARKD_GOT_MAX) g[m++] = c.e[i].got;
    }
    /* K2: none under the owner's key now: the newest under a key it had before (the owner
     * came back on another device and was gone again before depositing anew) */
    static moved_file was;
    if (pinned && !have && moved_load(&was) == 0)
        for (UW i = 0; i < c.n; i++)
            if (c.e[i].owner == owner && note_was(&was, c.e[i].note, owner, &nt) && (!have || nt.seq > best.seq)) { best = nt; have = 1; }
    zero(&c, sizeof c);
    say_num(pr, "[ark-claim] recover owner=", owner);
    U1 sk[32], pk[32];
    unsigned used = 0;
    /* ARK-RECOVER-EPOCH: only the shares claiming the heir key of the newest checked
     * note (k old shares of an earlier deposit in ark.claim do not stop the heir) */
    INT r = arkd_recover_for(g, m, (pinned && have) ? best.heir_pub : NULL, sk, &used);
    zero(g, sizeof g);
    if (r == ARKD_E_FEW) { say_num(pr, " few shares=", (UW)m); pr("\r\n"); return 0; }
    if (r != ARKD_OK) { say_num(pr, " mismatch shares=", (UW)m); pr("\r\n"); zero(sk, 32); return 0; }
    arkc_x25519_base(pk, sk);
    if (!pinned || !have) { pr(" error: no note of the owner checks (ark peer ask <owner>)\r\n"); zero(sk, 32); return 0; }
    INT c2 = 0; for (unsigned u = used; u; u >>= 1) c2 += (INT)(u & 1u);
    char h[17]; hex(h, pk, 8);
    if (!memeq(pk, best.heir_pub, 32)) { pr(" error: not the heir key the owner signed\r\n"); zero(sk, 32); return 0; }
    say_num(pr, " recovered shares=", (UW)c2); pr(" heir="); pr(h); pr("\r\n");
    cpy(sk_out, sk, 32); zero(sk, 32);                    /* 4c-3c: the caller reads the chain */
    cpy(head_out, best.head, 32);
    return 1;
}

void ark_cust_clock(UW days, void (*pr)(const char *))
{
#ifdef ARK_CUST_TEST_CLOCK
    clock_off += (long)days * 86400L;
    say_num(pr, "[ark-cust] clock +", days); pr(" days\r\n");
#else
    (void)days;
    pr("[ark-cust] clock: test builds only (-DARK_CUST_TEST_CLOCK)\r\n");
#endif
}
