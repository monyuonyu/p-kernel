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
#include "ark_pub.h"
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
static INT tok_send(UW node);

#define APL_LEN     (4 + PFS_ID_LEN + 32 + ARKL_REC_LEN)
#define APO_LEN     (4 + 4 + 32)                                   /* 4c-3b offer  */
#define APA_LEN     (4 + 4 + 4 + 4 + ARKD_GIVE_LEN + ARKL_REC_LEN) /* 4c-3b answer */
#define NONCE_LEN   16
#define AMQ_LEN     (4 + 4 + 32 + 32 + NONCE_LEN)                  /* K2, ark_cust.h */
#define AMC_LEN     (4 + 4 + 4 + 4 + ARKC_WRAP_LEN)
#define AMP_LEN     (4 + ARKM_PROOF_LEN)
#define AMR_LEN     (4 + 4 + 4 + 4 + 32)
#define AMK_LEN     (4 + 4 + ARKC_WRAP_LEN + 32 + 16 + 64)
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

/* ---- K2: what `ark key back` showed (node-local, ark.moved) ------------------
 * MV_KEY: node had the device key ed before. MV_NUM: the holder of ark proved itself
 * from node, with the device key ed. Each person (ark key) has its own MOVED_ONE rows of
 * a kind and pushes out only its own: with one row of rows for all, an heir that came
 * back 40 times with new keys pushed the owner's out. A row for every pin: the table is
 * full only of people no longer pinned. -DARK_CUST_NC_MOVED_ALL: 32 rows for all. */
#define MOVED_FILE  "ark.moved"
#define MOVED_MAGIC 0x32564D41u            /* "AMV2" */
#define MOVED_ONE   4
#define MOVED_MAX   (2 * MOVED_ONE * ARKP_PIN_MAX)
#define MV_KEY      1u
#define MV_NUM      2u
typedef struct { UW kind, node; U1 ed[32], ark[32]; } moved_ent;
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
/* into mvf (loaded): 1 = changed (the caller writes it), 0 = there already */
static INT moved_put(UW kind, UW node, const U1 ed[32], const U1 ark[32])
{
    UW mine = 0, at = MOVED_MAX, one;
    for (UW i = 0; i < mvf.n; i++) {
        moved_ent *e = &mvf.e[i];
        if (e->kind != kind || !memeq(e->ark, ark, 32)) continue;
        if (e->node == node && memeq(e->ed, ed, 32)) return 0;
        if (kind == MV_NUM && e->node == node) { cpy(e->ed, ed, 32); return 1; }
        if (mine++ == 0) at = i;                             /* this person's oldest */
    }
#ifdef ARK_CUST_NC_MOVED_ALL
    at = mvf.n >= 32 ? 0 : MOVED_MAX; (void)one;
#else
    if (mine < MOVED_ONE) at = MOVED_MAX;
    for (UW i = 0; at == MOVED_MAX && mvf.n == MOVED_MAX && i < mvf.n; i++)
        if (ark_peer_by_ark(mvf.e[i].ark, &one, 1) == 0) at = i;
    if (at == MOVED_MAX && mvf.n == MOVED_MAX) return 0;
#endif
    if (at < MOVED_MAX) { for (UW i = at + 1; i < mvf.n; i++) mvf.e[i - 1] = mvf.e[i]; mvf.n--; }
    moved_ent *m = &mvf.e[mvf.n++];
    m->kind = kind; m->node = node; cpy(m->ed, ed, 32); cpy(m->ark, ark, 32);
    return 1;
}
/* the note checked under a device key the owner had before (f: loaded by the caller); that
 * row must be of the person pinned under the number now */
static INT note_was(const moved_file *f, const U1 *note, UW owner, arkl_note *nt)
{
#ifndef ARK_CUST_NC_NO_WAS
    U1 ark[32];
    if (ark_peer_pin_ark(owner, ark) != 0) return 0;
    for (UW i = 0; i < f->n; i++)
        if (f->e[i].kind == MV_KEY && f->e[i].node == owner &&
#ifndef ARK_CUST_NC_WAS_ANY
            memeq(f->e[i].ark, ark, 32) &&
#endif
            arkl_check(note, owner, f->e[i].ed, nt) == ARKL_OK) return 1;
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
    UW rec0 = t.keep.h.max_rec, heir0 = t.keep.h.max_heir;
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
    /* K2: this owner proved itself from here and had other numbers: its deposits under those
     * are alive as well, and go to the heirs it names now. Both the proof then (ark.moved)
     * and the pins now: a number may pass to a stranger later. Only when the note carries a
     * newer version: the weekly check deposits again with nobody there */
    INT newer = t.keep.h.max_rec > rec0 || t.keep.h.max_heir > heir0;
#ifdef ARK_CUST_NC_NOTE_ALIVE
    newer = 1;
#endif
    if (newer && moved_load(&mvf) == 0)
        for (UW i = 0; i < mvf.n; i++) {
            if (mvf.e[i].kind != MV_NUM || mvf.e[i].node != src || !memeq(mvf.e[i].ed, ed, 32)) continue;
            for (UW j = 0; j < cf.n; j++)
                if (cf.e[j].keep.owner != src && ark_peer_same_ark(src, cf.e[j].keep.owner)) (void)arkl_follow(&cf.e[j].keep, &t.keep);
        }
#else
    (void)rec0; (void)heir0;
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

/* ---- K2: the token: a peer's answer proves itself ----------------------------
 * A device that is back has the 64 hex and nothing else: it knows no peer's key, the
 * sender of a pmesh packet is a claim, and anyone who has the owner's public ark key can
 * make a challenge. So a liar could say "I took it" in a custodian's name, and the person
 * read that the offer was stopped while that custodian had heard nothing (audit-334). The
 * device that deposits therefore gives each custodian, with every note, a token made from
 * ark.key and the custodian's number, wrapped to the custodian's pinned ark key and signed.
 * The new device makes the same token from ark.key; the answer to `ark key back` carries a
 * MAC under it. Kept in the node-local file ark.toks, one for a person (ark key). */
#define TOK_FILE    "ark.toks"
#define TOK_MAGIC   0x314B4F54u            /* "TOK1" */
typedef struct { UW magic, n; struct { U1 ark[32], tok[32]; } e[ARKP_PIN_MAX]; } tok_file;
static const U1 TOK_AAD[8] = { 'A', 'K', 'T', 'O', 'K', 'E', 'N', '1' };
#define TOK_SIGNED (4 + AMK_LEN - 64)      /* the sender's number, then the message up to the signature */

static INT tok_make(U1 tok[32], const U1 ark_sk[32], UW node)
{
    static const char L[16] = "p-k ark token 1";
    U1 t[16 + 4], h[64];
    cpy(t, L, 16); put32(t + 16, node);
    INT r = arkc_hmac_sha512(ark_sk, 32, t, sizeof t, h);
    cpy(tok, h, 32); zero(h, sizeof h);
    return r;
}
/* the owner: node's token to node (pinned: its ark key is known). 0 = sent */
static INT tok_send(UW node)
{
    U1 ark[32], sk[33], tok[32], m[AMK_LEN], s[TOK_SIGNED];
    arkc_box b;
    if (ark_peer_pin_ark(node, ark) != 0) return -1;
    INT r = pfs_dur_read("ark.key", sk, sizeof sk) == 32 ? tok_make(tok, sk, node) : -1;
    zero(sk, sizeof sk);
    put32(m, ARKCUST_TOKEN); put32(m + 4, ARKM_VERSION);
    if (r == 0) {
        r = arkc_box_new(&b);
        if (r == 0) r = arkc_box_wrap(&b, ark, m + 8);
        if (r == 0) r = arkc_box_seal(&b, TOK_AAD, sizeof TOK_AAD, tok, 32, m + 8 + ARKC_WRAP_LEN, m + 8 + ARKC_WRAP_LEN + 32);
        arkc_box_wipe(&b);
    }
    zero(tok, sizeof tok);
    if (r != 0) return -1;
    put32(s, drpc_my_node); cpy(s + 4, m, AMK_LEN - 64);
    if (!sign_artifact(s, sizeof s, m + AMK_LEN - 64)) return -1;
    return pmesh_send((pk_node_t)node, ARKPEER_PORT, m, AMK_LEN) == 0 ? 0 : -1;
}
static tok_file tf;                        /* the custody task only */
static INT tok_load(void)
{
    INT n = pfs_dur_read(TOK_FILE, &tf, sizeof tf);
    if (n == (INT)sizeof tf && tf.magic == TOK_MAGIC && tf.n <= ARKP_PIN_MAX) return 0;
    zero(&tf, sizeof tf);
    tf.magic = TOK_MAGIC;
    return (n >= 0 || pfs_dur_exists(TOK_FILE)) ? -1 : 0;
}
static INT tok_find(const U1 ark[32], U1 tok[32])
{
    INT r = -1;
    if (tok_load() == 0)
        for (UW i = 0; i < tf.n; i++) if (memeq(tf.e[i].ark, ark, 32)) { cpy(tok, tf.e[i].tok, 32); r = 0; }
    zero(&tf, sizeof tf);
    return r;
}
static void handle_token(UW src, const U1 *m)
{
    U1 ark[32], ed[32], sk[33], tok[32], s[TOK_SIGNED];
    arkc_box b;
    if (get32(m + 4) != ARKM_VERSION || ark_peer_pin_ed(src, ed) != 0 || ark_peer_pin_ark(src, ark) != 0) return;
    put32(s, src); cpy(s + 4, m, AMK_LEN - 64);
#ifndef ARK_CUST_NC_TOK_ANY
    if (!sign_verify(s, sizeof s, m + AMK_LEN - 64, ed)) return;
#endif
    INT r = pfs_dur_read("ark.key", sk, sizeof sk) == 32 ? arkc_box_unwrap(&b, sk, m + 8) : -1;
    zero(sk, sizeof sk);
    if (r == 0) { r = arkc_box_open(&b, TOK_AAD, sizeof TOK_AAD, m + 8 + ARKC_WRAP_LEN, 32, m + 8 + ARKC_WRAP_LEN + 32, tok); arkc_box_wipe(&b); }
    if (r != 0) return;
    if (tok_load() != 0) con("[ark-back] ark.toks unreadable (not replaced)\r\n");
    else {
        UW at = tf.n, one;
        for (UW i = 0; i < tf.n; i++) if (memeq(tf.e[i].ark, ark, 32)) at = i;
        for (UW i = 0; at == ARKP_PIN_MAX && i < tf.n; i++) if (ark_peer_by_ark(tf.e[i].ark, &one, 1) == 0) at = i;
        if (at < ARKP_PIN_MAX && !(at < tf.n && memeq(tf.e[at].ark, ark, 32) && memeq(tf.e[at].tok, tok, 32))) {
            if (at == tf.n) tf.n++;
            cpy(tf.e[at].ark, ark, 32); cpy(tf.e[at].tok, tok, 32);
            if (pfs_dur_write(TOK_FILE, &tf, sizeof tf) != 0) con("[ark-back] warning: ark.toks not written\r\n");
        }
    }
    zero(&tf, sizeof tf); zero(tok, sizeof tok);
}
/* over the ask's nonce (so an old answer is worth nothing), who asked with which device
 * key, who answers, and the answer */
static INT res_mac(U1 out[32], const U1 tok[32], const U1 nonce[NONCE_LEN], const U1 ed[32], UW peer, UW st, UW dropped)
{
    static const char L[16] = "p-k ark moved 1";
    U1 t[16 + NONCE_LEN + 32 + 12], h[64];
#ifdef ARK_CUST_NC_MAC_ST
    st = dropped = 0;
#endif
    cpy(t, L, 16); cpy(t + 16, nonce, NONCE_LEN); cpy(t + 16 + NONCE_LEN, ed, 32);
    put32(t + 48 + NONCE_LEN, peer); put32(t + 52 + NONCE_LEN, st); put32(t + 56 + NONCE_LEN, dropped);
    INT r = arkc_hmac_sha512(tok, 32, t, sizeof t, h);
    cpy(out, h, 32); zero(h, sizeof h);
    return r;
}

/* ---- K2: `ark key back` at the peer ----------------------------------------- */
#define BACK_OPEN   4
#define BK_NONE     0u                     /* no pin with that ark key */
#define BK_TAKEN    1u
#define BK_REFUSED  2u
#define BK_BUSY     3u
static arkm_open bk_open[BACK_OPEN];       /* the custody task only */
static U1 bk_non[BACK_OPEN][NONCE_LEN];    /* the ask's nonce, for the answer */
/* ark: whose token proves the answer (none kept, or nonce NULL: it goes without a proof) */
static void back_result(UW to, UW st, UW dropped, const U1 *ark, const U1 *ed, const U1 *nonce)
{
    U1 a[AMR_LEN], tok[32];
    zero(a, sizeof a);
    if (nonce && tok_find(ark, tok) == 0 && res_mac(a + 16, tok, nonce, ed, drpc_my_node, st, dropped) != 0) zero(a, sizeof a);
    zero(tok, sizeof tok);
    put32(a, ARKCUST_BACK_RES); put32(a + 4, ARKM_VERSION); put32(a + 8, st); put32(a + 12, dropped);
    (void)pmesh_send((pk_node_t)to, ARKPEER_PORT, a, AMR_LEN);
}
static void handle_back_ask(UW src, const U1 *m)
{
    UW one[1];
    if (get32(m + 4) != ARKM_VERSION) { back_result(src, BK_REFUSED, 0, NULL, NULL, NULL); return; }
    const U1 *non = m + 72;
    if (ark_peer_by_ark(m + 8, one, 1) == 0) { back_result(src, BK_NONE, 0, m + 8, m + 40, non); return; }
    /* the slot of this very ask, a free one, or the oldest (someone who asks in the owner's
     * name does not take the owner's challenge away) */
    INT at = 0;
    for (INT i = 0; i < BACK_OPEN; i++) if (!bk_open[i].used || bk_open[i].t < bk_open[at].t) at = i;
    for (INT i = 0; i < BACK_OPEN; i++) if (bk_open[i].used && bk_open[i].src == src && memeq(bk_open[i].ed_pub, m + 40, 32) && memeq(bk_non[i], non, NONCE_LEN)) at = i;
    U1 c[AMC_LEN];
    arkm_open *b = &bk_open[at];
    uint64_t now = now_s();
    /* the same ask again (the owner sends it every 2 s): the same challenge again, or on a
     * slow net the proof under way would meet a new one and be refused */
    INT again = b->used && b->src == src && memeq(b->ark_pub, m + 8, 32) && memeq(b->ed_pub, m + 40, 32)
                && memeq(bk_non[at], non, NONCE_LEN) && now >= b->t && now - b->t <= ARKM_LIFE_S / 2;
    if (!again && arkm_challenge(b, src, m + 8, m + 40, now) != ARKM_OK) { back_result(src, BK_BUSY, 0, m + 8, m + 40, non); return; }
    cpy(bk_non[at], non, NONCE_LEN);
    zero(c, sizeof c);
    put32(c, ARKCUST_BACK_CH); put32(c + 4, ARKM_VERSION); put32(c + 8, ARKM_X25519);
    cpy(c + 16, b->wrap, ARKC_WRAP_LEN);
    (void)pmesh_send((pk_node_t)src, ARKPEER_PORT, c, AMC_LEN);
}
/* ark.moved: src was pinned with was (NULL: not, or with ed), and ark proved itself from
 * src with ed. -1 = not written (nothing may change then). Unreadable: said, and go on, or
 * the owner could never come back here */
static INT back_moved(UW src, const U1 *was, const U1 ed[32], const U1 ark[32])
{
    if (moved_load(&mvf) != 0) { con("[ark-back] ark.moved unreadable (not replaced)\r\n"); return 0; }
    INT ch = was ? moved_put(MV_KEY, src, was, ark) : 0;
    ch |= moved_put(MV_NUM, src, ed, ark);
    if (!ch || pfs_dur_write(MOVED_FILE, &mvf, sizeof mvf) == 0) return 0;
    con("[ark-back] ark.moved not written\r\n");
    return -1;
}
static void handle_back_proof(UW src, const U1 *m)
{
    char o[12], s[12]; dec(o, src);
    U1 ark[32], ed[32], old_ed[32], non[NONCE_LEN];
    UW seq = 0;
    INT at = -1, open = 0;
    /* tried on a copy: an answer to a challenge someone else made in this node's name does
     * not use ours up (the MAC is not to be guessed in 60 s) */
    for (INT i = 0; i < BACK_OPEN && at < 0; i++) {
        if (!bk_open[i].used || bk_open[i].src != src) continue;
        arkm_open one = bk_open[i];
        open = 1;
        if (arkm_verify(&one, src, drpc_my_node, m + 4, now_s(), &seq) == ARKM_OK) at = i;
        zero(&one, sizeof one);
    }
    if (!open) return;                                  /* a resend after the answer, or never asked */
    if (at >= 0) {
        cpy(ark, bk_open[at].ark_pub, 32); cpy(ed, bk_open[at].ed_pub, 32); cpy(non, bk_non[at], NONCE_LEN);
        zero(&bk_open[at], sizeof bk_open[at]);
    } else {
        con("[ark-back] refused node="); con(o); con(": no proof of the ark key\r\n");
        back_result(src, BK_REFUSED, 0, NULL, NULL, NULL); return;
    }
    if (cust_load() != 0) { con("[ark-back] ark.custody unreadable (not replaced)\r\n"); back_result(src, BK_BUSY, 0, ark, ed, non); return; }
    static UW had[64];
    INT nh = ark_peer_by_ark(ark, had, 64);            /* before the move: the numbers it had */
    /* written before the pin changes: with the power gone between the two, the old device key
     * was in neither (audit-334). -DARK_CUST_NC_PIN_FIRST: after it */
    U1 was[32]; INT hw = 0;
    for (INT i = 0; i < nh; i++) if (had[i] == src && ark_peer_pin_ed(src, was) == 0 && !memeq(was, ed, 32)) hw = 1;
#ifndef ARK_CUST_NC_PIN_FIRST
    if (back_moved(src, hw ? was : NULL, ed, ark) != 0) { back_result(src, BK_BUSY, 0, ark, ed, non); return; }
#endif
    INT r = ark_peer_move(src, ark, ed, old_ed);
    for (INT t = 0; r == -3 && t < 12; t++) { tk_dly_tsk(1000); r = ark_peer_move(src, ark, ed, old_ed); }
    if (r < 0) {
        con("[ark-back] refused node="); con(o); con(r == -2 ? ": the number is another person's device\r\n" : ": busy or full\r\n");
        back_result(src, r == -2 ? BK_REFUSED : BK_BUSY, 0, ark, ed, non); return;
    }
#ifdef ARK_CUST_NC_PIN_FIRST
    (void)back_moved(src, hw ? was : NULL, ed, ark);
#endif
    UW dropped = 0; INT touched = 0;
    arkl_note nt;
    for (INT i = 0; i < nh; i++) {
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
    back_result(src, w == 0 ? BK_TAKEN : BK_BUSY, dropped, ark, ed, non);
}

/* ---- K2: `ark key back` at the owner ----------------------------------------
 * A device that has just started sees no peer yet, and a custodian may be off: told
 * once, the person would believe the offers stopped while nobody had heard. So the
 * plain form leaves the node-local file ark.back, and the custody task asks every
 * peer that SWIM holds ALIVE and that has not answered, one at a time, from then on
 * (a restart too). Only an answer proven by the token is final. One that is not may be a
 * liar's, or a peer's that never got a token (it holds no deposit of ours): asked again
 * after 10 min, 20, ... a day, and for BACK_DAYS only, because every proof the real peer
 * takes is a sign of life and nobody may be there any more. One ask is open at a time; bk_lock: the shell or the task.
 * -DARK_BACK_NC_ONCE: only the peers seen when it was typed (M8 red). */
#define BACK_FILE   "ark.back"
#define BACK_MAGIC  0x324B4241u            /* "ABK2" */
#define BACK_WAIT_S 6u
#define BACK_DAYS   30u
typedef struct { UW magic, on; uint64_t t; U1 told[DNODE_MAX], took[DNODE_MAX]; } back_file;
static back_file bkf;                      /* under bk_lock */
static INT bk_loaded;
static INT bk_lock;
static volatile INT bk_want;              /* the shell waits for bk_lock: the task starts no new ask */
static volatile UW  bk_ask = PK_NODE_NONE;
static volatile INT bk_done;
static INT      bk_auto;                   /* the custody task holds bk_lock for an open ask */
static uint64_t bk_t;
static UW       bk_from;                   /* the next number to look at: one that never answers does not stop the rest */
static UW bk_st, bk_dropped;
static volatile INT bk_heard;              /* an answer without a proof came: 1, and wait on for a proven one */
static INT bk_proven;
static U1 bk_nonce[NONCE_LEN];             /* of the open ask */
static uint64_t bk_asked[DNODE_MAX];       /* when each peer was last asked: its challenges are answered, and (K1)
                                            * its signposts taken, for 30 s: the inbox is read by slot, not by arrival */
static uint64_t bk_again[DNODE_MAX];       /* not before then (this run) */
static U1 bk_tries[DNODE_MAX];

static void back_load(void)
{
    if (bk_loaded) return;
    INT n = pfs_dur_read(BACK_FILE, &bkf, sizeof bkf);
    if (n != (INT)sizeof bkf || bkf.magic != BACK_MAGIC) { zero(&bkf, sizeof bkf); bkf.magic = BACK_MAGIC; }
    bk_loaded = 1;
}
/* a new ask of node (bk_lock held) */
static INT back_open(UW node)
{
    arkc_box b;
    if (arkc_box_new(&b) != 0) return -1;
    cpy(bk_nonce, b.k, NONCE_LEN);
    arkc_box_wipe(&b);
    bk_st = bk_dropped = 0; bk_heard = 0; bk_proven = 0;
    __atomic_store_n(&bk_done, 0, __ATOMIC_RELEASE);
    bk_t = now_s(); bk_ask = node;
    return 0;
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
    cpy(q + 8, pub, 32); cpy(q + 40, sign_node_pubkey(), 32); cpy(q + 72, bk_nonce, NONCE_LEN);
    if (node < DNODE_MAX) bk_asked[node] = now_s();
    return pmesh_send((pk_node_t)node, ARKPEER_PORT, q, AMQ_LEN) == 0 ? 0 : -1;
}
/* node answered (bk_st): done with it if that was proven and not busy. Holds bk_lock.
 * -DARK_BACK_NC_BELIEVE: any answer is final */
static void back_note(UW node)
{
    back_load();
    if (bk_st == BK_BUSY || node >= DNODE_MAX) return;
    INT ch = bk_st == BK_TAKEN && !bkf.took[node], fin = 1;
    if (ch) bkf.took[node] = 1;                         /* proven or not: what goes there is sealed */
#ifndef ARK_BACK_NC_BELIEVE
    if (!bk_proven) {
        UW k = bk_tries[node] < 8 ? bk_tries[node]++ : 8, w = 600u << k;
        bk_again[node] = now_s() + (w > 86400u ? 86400u : w);
        if (now_s() >= bkf.t && now_s() - bkf.t < BACK_DAYS * 86400u) fin = 0;
    }
#endif
    if (fin && bkf.on && !bkf.told[node]) { bkf.told[node] = 1; ch = 1; }
    if (!ch) return;
    if (pfs_dur_write(BACK_FILE, &bkf, sizeof bkf) != 0) con("[ark-back] warning: ark.back not written\r\n");
}
/* K1 (ark_post.c, the custody task): node said it took this device for its owner */
INT ark_cust_took(UW node) { back_load(); return node < DNODE_MAX && bkf.took[node]; }
/* K1: node's token too (ark_post.c sends it with a signpost: most people never deposit) */
void ark_cust_token(UW node) { (void)tok_send(node); }
/* a label of its own: res_mac answers whoever asks, with a nonce the asker picked */
INT ark_cust_kept_mac(U1 out[32], const U1 *ark, UW peer, const U1 sig[64], UW n)
{
    static const char L[16] = "p-k ark kept 1";
    U1 sk[33], tok[32], t[16 + 64 + 8], h[64];
    INT r;
    if (ark) r = tok_find(ark, tok);
    else { r = pfs_dur_read("ark.key", sk, sizeof sk) == 32 ? tok_make(tok, sk, peer) : -1; zero(sk, sizeof sk); }
    cpy(t, L, 16); cpy(t + 16, sig, 64); put32(t + 80, peer); put32(t + 84, n);
#ifdef ARK_POST_NC_ACK_OLD
    zero(t + 16, 64);
#endif
    if (r == 0) r = arkc_hmac_sha512(tok, 32, t, sizeof t, h);
    if (r == 0) cpy(out, h, 32);
    zero(h, sizeof h); zero(tok, sizeof tok);
    return r;
}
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
        } else if (bk_heard) {
            char n[12]; dec(n, bk_ask);
            con("[ark-back] node "); con(n); con(": an answer that nothing proves\r\n");
            back_note(bk_ask);
        }
        bk_ask = PK_NODE_NONE; bk_auto = 0;
        __atomic_store_n(&bk_lock, 0, __ATOMIC_RELEASE);
    }
    /* with many peers that do not answer, the next ask followed at once and the person who
     * typed `ark key back 2` was told "busy". -DARK_BACK_NC_NO_TURN */
#ifndef ARK_BACK_NC_NO_TURN
    if (bk_want) return;
#endif
    if (drpc_my_node == PK_NODE_NONE || __atomic_exchange_n(&bk_lock, 1, __ATOMIC_ACQ_REL)) return;
    back_load();
    for (UW k = 0; bkf.on && k < DNODE_MAX; k++) {
        UW i = (bk_from + k) % DNODE_MAX;
        if (i == drpc_my_node || bkf.told[i] || now_s() < bk_again[i] || dnode_state((pk_node_t)i) != DNODE_ALIVE) continue;
        bk_from = i + 1;
        if (back_open(i) == 0 && back_send(i) == 0) { bk_auto = 1; return; }          /* the lock stays until the answer */
        bk_ask = PK_NODE_NONE;
        break;
    }
    __atomic_store_n(&bk_lock, 0, __ATOMIC_RELEASE);
#endif
}
static void handle_back_ch(UW src, const U1 *m)
{
    /* only a challenge we asked for; every one of them, also after an answer: anyone can make
     * one, and the peer's own may come second. -DARK_BACK_NC_ONE_CH: until the first answer */
#ifndef ARK_BACK_NC_ONE_CH
    if (src != bk_ask && !(src < DNODE_MAX && bk_asked[src] && now_s() - bk_asked[src] <= 30u)) return;
#else
    if (src != bk_ask || bk_done || bk_heard) return;
#endif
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
    U1 sk[33], tok[32], w[32];
    UW st = get32(m + 8), dr = get32(m + 12);
    INT ok = pfs_dur_read("ark.key", sk, sizeof sk) == 32 && tok_make(tok, sk, src) == 0 && sign_node_pubkey() &&
             res_mac(w, tok, bk_nonce, sign_node_pubkey(), src, st, dr) == 0 && memeq(w, m + 16, 32);
    zero(sk, sizeof sk); zero(tok, sizeof tok);
    if (!ok) { if (!bk_heard || st == BK_TAKEN) { bk_st = st; bk_dropped = dr; } bk_heard = 1; return; }
    bk_st = st; bk_dropped = dr; bk_proven = 1;
    __atomic_store_n(&bk_done, 1, __ATOMIC_RELEASE);
}
/* the shell takes the lock for the whole verb; the task lets go within BACK_WAIT_S and a tick */
static INT back_take(void)
{
    INT r = -1;
    bk_want = 1;
    for (INT t = 0; t < 100 && (r = __atomic_exchange_n(&bk_lock, 1, __ATOMIC_ACQ_REL) ? -1 : 0) != 0; t++) {
        if (t % 10 == 0 && work_sem >= 0) tk_sig_sem(work_sem, 1);
        tk_dly_tsk(100);
    }
    bk_want = 0;
    return r;
}
/* one peer, the shell waiting (after an answer without a proof, 2 s more for a proven one).
 * Holds bk_lock. 1 = the peer took it, 2 = something says so, 0 = no */
static INT back_one(UW node, void (*pr)(const char *))
{
    INT open = back_open(node) == 0;
    for (UW t = 0, h = 0; open && t < BACK_WAIT_S * 10 && h < 20 && !__atomic_load_n(&bk_done, __ATOMIC_ACQUIRE); t++, h += (UW)bk_heard) {
        if (t % 20 == 0) (void)back_send(node);
        tk_dly_tsk(100);
    }
    INT done = __atomic_load_n(&bk_done, __ATOMIC_ACQUIRE);
    bk_ask = PK_NODE_NONE;
    say_num(pr, "[ark-back] node ", node);
    if (!done && !bk_heard) { pr(": no answer\r\n"); return 0; }
    back_note(node);
#ifndef ARK_BACK_NC_BELIEVE
    if (!done) {
        pr(bk_st == BK_TAKEN ? ": says it knows you here now, but nothing proves that the answer came from that node\r\n" :
           bk_st == BK_NONE ? ": does not know this ark key (not proven)\r\n" :
           bk_st == BK_BUSY ? ": busy, try again (not proven)\r\n" : ": refused (not proven)\r\n");
        return bk_st == BK_TAKEN ? 2 : 0;
    }
#endif
    if (bk_st == BK_TAKEN) { say_num(pr, ": knows you here now, offers stopped=", bk_dropped); pr("\r\n"); return 1; }
    pr(bk_st == BK_NONE ? ": does not know this ark key\r\n" : bk_st == BK_BUSY ? ": busy, try again\r\n" : ": refused\r\n");
    return 0;
}
void ark_cust_back(UW node, void (*pr)(const char *))
{
    UW told = 0, asked = 0, unproven = 0;
    INT all = node == PK_NODE_NONE;
    if (work_sem < 0 || back_take() != 0) { pr("[ark-back] busy, try again\r\n"); return; }
    if (all) {
        zero(&bkf, sizeof bkf);
        bkf.magic = BACK_MAGIC; bkf.on = 1; bkf.t = now_s(); bk_loaded = 1;
        for (UW i = 0; i < DNODE_MAX; i++) { bk_again[i] = 0; bk_tries[i] = 0; }
        if (pfs_dur_write(BACK_FILE, &bkf, sizeof bkf) != 0) pr("[ark-back] warning: ark.back not written (forgotten at a restart)\r\n");
    }
    for (UW i = all ? 0 : node; i < (all ? (UW)DNODE_MAX : node + 1); i++) {
        if (i == drpc_my_node || (all && dnode_state((pk_node_t)i) != DNODE_ALIVE)) continue;
        asked++;
        INT r = back_one(i, pr);
        told += r == 1; unproven += r == 2;
    }
    __atomic_store_n(&bk_lock, 0, __ATOMIC_RELEASE);
    say_num(pr, "[ark-back] done told=", told); say_num(pr, " of ", asked);
    if (unproven) say_num(pr, ", not proven=", unproven);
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
            else if (mg == ARKCUST_TOKEN) handle_token(src, m);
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
          (mg == ARKCUST_BACK_PR && len == AMP_LEN) || (mg == ARKCUST_BACK_RES && len == AMR_LEN) ||
          (mg == ARKCUST_TOKEN && len == AMK_LEN) || ark_post_is(d, len))) return 0;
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
        (void)tok_send(nodes[i]);                        /* K2: with every note, so a lost one comes again */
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
