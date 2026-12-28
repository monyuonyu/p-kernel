/* ark_post.c - see ark_post.h (K1, research/ark-keys-recovery.md). Hosted only (no
 * bare-metal Makefile lists the ark_* files): the crown does not move. Everything but
 * ark_post_is and ark_post_newest runs on the custody task (ark_cust.c). */
#include "ark_post.h"
#include "ark_peer.h"
#include "ark_pub.h"
#include "ark_cust.h"
#include "pmesh.h"
#include "drpc.h"
#include "sign.h"

extern int pfs_dur_write(const char *fname, const void *data, unsigned len);
extern int pfs_dur_read(const char *fname, void *buf, unsigned maxlen);
extern int pfs_dur_exists(const char *fname);
extern long time(long *);
IMPORT void sio_send_frame(const UB *buf, INT size);
INT ark_peer_pin_ed(UW node, U1 ed[32]);
INT ark_cust_kick(void);
/* ark_rec.c: this device's newest sealed index. 0, -1 = none, -2 = the records are busy */
extern INT ark_rec_index(U1 id[32], UW *nrec, UW *n);

#define POST_VER    1u
#define POSTS_FILE  "ark.posts"            /* kept for others */
#define POSTS_MAGIC 0x31545350u            /* "PST1" */
#define POST_MAX    64
#define POST_DEV    3                      /* devices of one person: the blobs and the answer fit the inbox (4) */
#define SIGN_FILE   "ark.sign"             /* those given back to us, the best first */
#define SIGN_MAGIC  0x334E4753u            /* "SGN3" */
#define SIGN_MAX    8

typedef struct __attribute__((packed)) {
    U1 ark[32], ed[32];
    UW n, stamp, _r[2];
    U1 blob[ARKPOST_BLOB];
} post_ent;
typedef struct __attribute__((packed)) { UW magic, n, stamp; post_ent e[POST_MAX]; } post_file;
typedef struct { UW nrec, n; unsigned long long t; U1 id[32], dev[8]; } sign_ent;
typedef struct { UW magic, n; sign_ent e[SIGN_MAX]; } sign_file;

static post_file pf;
static UW acked[DNODE_MAX];                /* the n each peer has proven to keep (this run) */
static struct { uint64_t at; UW n, tries; } snt[DNODE_MAX];    /* n was sent tries times, not again before at */
static U1 put_m[ARKPOST_PUT_LEN]; static UW put_n;             /* the signpost under way, of version put_n */
#define AGAIN_MAX   3600u
static INT dirty;
void ark_post_wrote(void) { __atomic_store_n(&dirty, 1, __ATOMIC_RELEASE); (void)ark_cust_kick(); }
static const U1 AAD[8] = { 'A', 'K', 'S', 'P', 'O', 'S', 'T', '1' };

/* a line in one piece, as in ark_cust.c (the custody task only) */
static void con(const char *s)
{
    static U1 l[256]; static INT n;
    for (; *s; s++) { l[n++] = (U1)*s; if (*s == '\n' || n == (INT)sizeof l) { sio_send_frame((const UB *)l, n); n = 0; } }
}
static void cpy(void *d, const void *s, UW n) { U1 *a = d; const U1 *b = s; while (n--) *a++ = *b++; }
static void zero(void *p, UW n) { volatile U1 *q = p; while (n--) *q++ = 0; }
static INT  same(const U1 *a, const U1 *b, UW n) { U1 d = 0; while (n--) d |= (U1)(*a++ ^ *b++); return d == 0; }
static void put32(U1 *p, UW v) { p[0] = (U1)v; p[1] = (U1)(v >> 8); p[2] = (U1)(v >> 16); p[3] = (U1)(v >> 24); }
static UW   get32(const U1 *p) { return (UW)p[0] | (UW)p[1] << 8 | (UW)p[2] << 16 | (UW)p[3] << 24; }
static void con_num(const char *k, UW v) { char t[12], b[12]; INT i = 0, j = 0; do { t[i++] = (char)('0' + v % 10); v /= 10; } while (v); while (i) b[j++] = t[--i]; b[j] = 0; con(k); con(b); }

/* what the device signs: its number, then the message up to the signature */
#define SIGNED_LEN (4 + ARKPOST_PUT_LEN - 64)
static void signed_msg(U1 out[SIGNED_LEN], UW owner, const U1 *m) { put32(out, owner); cpy(out + 4, m, ARKPOST_PUT_LEN - 64); }

static INT posts_load(void)
{
    INT n = pfs_dur_read(POSTS_FILE, &pf, sizeof pf);
    if (n == (INT)sizeof pf && pf.magic == POSTS_MAGIC && pf.n <= POST_MAX) return 0;
    zero(&pf, sizeof pf);
    pf.magic = POSTS_MAGIC;
    return (n >= 0 || pfs_dur_exists(POSTS_FILE)) ? -1 : 0;
}

/* ---- the peer ------------------------------------------------------------- */
static void keep(UW src, const U1 *m)
{
    static UW pn[ARKP_PIN_MAX]; static U1 pk[ARKP_PIN_MAX][32];
    U1 ed[32], s[SIGNED_LEN], a[ARKPOST_ACK_LEN];
    const U1 *ark = 0;
    if (get32(m + 4) != POST_VER || ark_peer_pin_ed(src, ed) != 0) return;     /* not pinned: not kept, silently */
    INT np = ark_peer_pinned(pn, pk, ARKP_PIN_MAX);
    for (INT i = 0; i < np; i++) if (pn[i] == src) ark = pk[i];
    signed_msg(s, src, m);
    if (!ark || !sign_verify(s, SIGNED_LEN, m + ARKPOST_PUT_LEN - 64, ed)) return;
    if (posts_load() != 0) { con("[ark-post] ark.posts unreadable (not replaced)\r\n"); return; }
    UW n = get32(m + 8);
    INT at = -1, old = -1; UW dev = 0;
    for (UW i = 0; i < pf.n; i++) {
        if (!same(pf.e[i].ark, ark, 32)) continue;
        dev++;
        if (same(pf.e[i].ed, ed, 32)) at = (INT)i;
        else if (old < 0 || pf.e[i].stamp < pf.e[old].stamp) old = (INT)i;
    }
    if (at < 0 || n > pf.e[at].n) {
        if (at < 0 && dev >= POST_DEV) at = old;           /* a fourth device: the longest silent one goes */
        if (at < 0) { if (pf.n >= POST_MAX) { con("[ark-post] full\r\n"); return; } at = (INT)pf.n++; }
        post_ent *e = &pf.e[at];
        zero(e, sizeof *e);
        cpy(e->ark, ark, 32); cpy(e->ed, ed, 32);
        e->n = n; e->stamp = ++pf.stamp;
        cpy(e->blob, m + 16, ARKPOST_BLOB);
        if (pfs_dur_write(POSTS_FILE, &pf, sizeof pf) != 0) { con("[ark-post] ark.posts not written\r\n"); return; }
        con_num("[ark-post] kept node=", src); con_num(" n=", n); con("\r\n");
    } else n = pf.e[at].n;                                 /* a resend: say again what is kept */
    zero(a, sizeof a);                                     /* no token of that person: it goes without a proof */
    put32(a, ARKPOST_ACK); put32(a + 4, POST_VER); put32(a + 8, n);
    (void)ark_cust_kept_mac(a + 12, ark, drpc_my_node, m + ARKPOST_PUT_LEN - 64, n);
    (void)pmesh_send((pk_node_t)src, ARKPEER_PORT, a, ARKPOST_ACK_LEN);
}

void ark_post_give(UW src, const U1 ark[32])
{
    if (posts_load() != 0) return;
    U1 g[ARKPOST_GIVE_LEN];
    UW sent = 0;
    for (UW i = 0; i < pf.n && sent < POST_DEV; i++) {
        if (!same(pf.e[i].ark, ark, 32)) continue;
        zero(g, 16);
        put32(g, ARKPOST_GIVE); put32(g + 4, POST_VER);
        cpy(g + 16, pf.e[i].blob, ARKPOST_BLOB);
        if (pmesh_send((pk_node_t)src, ARKPEER_PORT, g, ARKPOST_GIVE_LEN) == 0) sent++;
    }
}

/* ---- the owner ------------------------------------------------------------ */
static INT post_mac(U1 out[32], const U1 sk[32], const U1 body[ARKPOST_BODY])
{
    static const char L[16] = "p-k ark post 1";
    U1 t[16 + ARKPOST_BODY], h[64];
    cpy(t, L, 16); cpy(t + 16, body, ARKPOST_BODY);
    INT r = arkc_hmac_sha512(sk, 32, t, sizeof t, h);
    cpy(out, h, 32); zero(h, sizeof h);
    return r;
}
static INT blob_make(U1 blob[ARKPOST_BLOB], const U1 id[32], UW nrec, UW n)
{
    U1 sk[33], pub[32], pt[ARKPOST_PT];
    arkc_box b;
    if (!sign_node_key_ensure() || !sign_node_pubkey()) return -1;
    INT kn = pfs_dur_read("ark.key", sk, sizeof sk);
    if (kn == 32) arkc_x25519_base(pub, sk);
    if (kn != 32 || arkc_box_new(&b) != 0) { zero(sk, sizeof sk); return -1; }
    unsigned long long t = (unsigned long long)time(0);
    zero(pt, sizeof pt);
    cpy(pt, id, 32); put32(pt + 32, nrec); put32(pt + 36, n);
    put32(pt + 40, (UW)t); put32(pt + 44, (UW)(t >> 32));
    cpy(pt + 48, sign_node_pubkey(), 8);
    INT r = post_mac(pt + ARKPOST_BODY, sk, pt);
    zero(sk, sizeof sk);
    if (r == 0) r = arkc_box_wrap(&b, pub, blob);
    if (r == 0) r = arkc_box_seal(&b, AAD, sizeof AAD, pt, sizeof pt, blob + ARKC_WRAP_LEN, blob + ARKC_WRAP_LEN + ARKPOST_PT);
    arkc_box_wipe(&b);
    return r;
}

void ark_post_tick(void)
{
#ifndef ARK_POST_NC_NO_SEND
    static UW pn[ARKP_PIN_MAX]; static U1 pk[ARKP_PIN_MAX][32];
    U1 *m = put_m, id[32], s[SIGNED_LEN]; UW nrec = 0, n = 0;
    static uint64_t last;
    /* the task wakes for every message; looking takes the records' flag for a moment (the
     * shell would say busy), so: when a version was written, else every 5 s at most */
    uint64_t now = ark_cust_now_s();
    if (!__atomic_exchange_n(&dirty, 0, __ATOMIC_ACQ_REL) && now >= last && now - last < 5) return;
    last = now;
    if (drpc_my_node == PK_NODE_NONE || !pfs_dur_exists("ark.key")) return;
    /* to whom: the pinned peers, and those that took `ark key back` (a device just come back
     * has pinned nobody yet; the blob is sealed, so whoever gets it can only keep it) */
    INT np = ark_peer_pinned(pn, pk, ARKP_PIN_MAX), r = -2, any = 0;
    static U1 to[DNODE_MAX];
    for (UW p = 0; p < DNODE_MAX; p++) {
        to[p] = (U1)ark_cust_took(p);
        for (INT i = 0; i < np && !to[p]; i++) to[p] = pn[i] == p;
        if (to[p]) any = 1;
    }
    if (!any) return;
    for (INT t = 0; t < 10 && (r = ark_rec_index(id, &nrec, &n)) == -2; t++) tk_dly_tsk(100);
    if (r != 0 || n == 0) return;
    for (UW p = 0; p < DNODE_MAX; p++) {
        if (!to[p] || p == drpc_my_node || acked[p] >= n) continue;
        if (dnode_state((pk_node_t)p) != DNODE_ALIVE) { snt[p].n = 0; continue; }     /* at once when it is back */
        if (snt[p].n != n) { snt[p].n = n; snt[p].tries = 0; snt[p].at = 0; }
#ifndef ARK_POST_NC_EAGER
        if (now < snt[p].at
#ifndef ARK_POST_NC_CLOCK
            && snt[p].at - now <= AGAIN_MAX                /* more: the clock was set back */
#endif
           ) continue;
#endif
        if (put_n != n) {
            put_n = 0;
            zero(m, ARKPOST_PUT_LEN);
            put32(m, ARKPOST_PUT); put32(m + 4, POST_VER); put32(m + 8, n);
            if (blob_make(m + 16, id, nrec, n) != 0) return;
            signed_msg(s, drpc_my_node, m);
            if (!sign_artifact(s, SIGNED_LEN, m + ARKPOST_PUT_LEN - 64)) return;
            put_n = n;
        }
        snt[p].at = now + (snt[p].tries < 9 ? 5u << snt[p].tries++ : AGAIN_MAX);
        ark_cust_token(p);                                 /* first: the answer is proven with it */
        (void)pmesh_send((pk_node_t)p, ARKPEER_PORT, m, ARKPOST_PUT_LEN);
    }
#endif
}

/* "I keep version n" */
static void kept(UW src, const U1 *m)
{
    U1 w[32];
    UW n = get32(m + 8);
    if (src >= DNODE_MAX || put_n == 0 || n <= acked[src]) return;
#ifndef ARK_POST_NC_ACK_BARE
    if (ark_cust_kept_mac(w, 0, src, put_m + ARKPOST_PUT_LEN - 64, n) != 0 || !same(w, m + 12, 32)) return;
#endif
    acked[src] = n;
}

/* a goes before b: more records, then newer. -DARK_POST_NC_BY_TIME: newer only */
static INT better(const sign_ent *a, const sign_ent *b)
{
#ifndef ARK_POST_NC_BY_TIME
    if (a->nrec != b->nrec) return a->nrec > b->nrec;
#endif
    return a->t != b->t ? a->t > b->t : a->n > b->n;
}
static void sign_load(sign_file *f)
{
    if (pfs_dur_read(SIGN_FILE, f, sizeof *f) == (INT)sizeof *f && f->magic == SIGN_MAGIC && f->n <= SIGN_MAX) return;
    zero(f, sizeof *f);
    f->magic = SIGN_MAGIC;
}
/* one given back: open it, keep it in its place */
static void got(UW src, const U1 *blob)
{
    U1 sk[33], pt[ARKPOST_PT];
    arkc_box b;
    INT kn = pfs_dur_read("ark.key", sk, sizeof sk);
    INT r = kn == 32 ? arkc_box_unwrap(&b, sk, blob) : -1;
    if (r == 0) { r = arkc_box_open(&b, AAD, sizeof AAD, blob + ARKC_WRAP_LEN, ARKPOST_PT, blob + ARKC_WRAP_LEN + ARKPOST_PT, pt); arkc_box_wipe(&b); }
    con_num("[ark-post] node ", src);
    if (r != 0) { zero(sk, sizeof sk); con(": a signpost that does not open with this ark key, skipped\r\n"); return; }
    U1 w[32];
    r = post_mac(w, sk, pt) == 0 && same(w, pt + ARKPOST_BODY, 32) ? 0 : -1;
    zero(sk, sizeof sk);
#ifdef ARK_POST_NC_NO_MAC
    r = 0;
#endif
    if (r != 0) { con(": a signpost not made with this ark key, skipped\r\n"); return; }
    static sign_file c;
    sign_ent f;
    zero(&f, sizeof f);
    cpy(f.id, pt, 32); cpy(f.dev, pt + 48, 8); f.nrec = get32(pt + 32); f.n = get32(pt + 36);
    f.t = (unsigned long long)get32(pt + 40) | (unsigned long long)get32(pt + 44) << 32;
    con_num(": an index with nrec=", f.nrec); con_num(" n=", f.n);
    sign_load(&c);
    UW at = 0;
    for (UW i = 0; i < c.n; i++) if (same(c.e[i].id, f.id, 32)) { con(i == 0 ? " (the best so far)\r\n" : " (heard before)\r\n"); return; }
#if !defined ARK_POST_NC_ALL_VERS && !defined ARK_POST_NC_FIRST
    /* one row a device: peers that were off give back its older ones, and nine of those
     * pushed another device's only one out (audit-337) */
    for (UW i = 0; i < c.n; i++) if (same(c.e[i].dev, f.dev, 8)) {
        if (c.e[i].n >= f.n) { con(" (an older one of that device)\r\n"); return; }
        for (UW j = i + 1; j < c.n; j++) c.e[j - 1] = c.e[j];
        c.n--;
        break;
    }
#endif
#ifndef ARK_POST_NC_FIRST
    while (at < c.n && !better(&f, &c.e[at])) at++;
#else
    at = c.n;
#endif
    if (at == SIGN_MAX) { con(" (not kept: eight better ones)\r\n"); return; }
    if (c.n < SIGN_MAX) c.n++;
    for (UW i = c.n - 1; i > at; i--) c.e[i] = c.e[i - 1];
    c.e[at] = f;
    con(pfs_dur_write(SIGN_FILE, &c, sizeof c) != 0 ? " (ark.sign not written)\r\n" : at == 0 ? " (the best so far)\r\n" : " (kept)\r\n");
}

INT ark_post_heard(UW i, U1 id[32], UW *nrec)
{
    sign_file f;
    sign_load(&f);
    if (i >= f.n) return 0;
    cpy(id, f.e[i].id, 32); *nrec = f.e[i].nrec;
    return 1;
}

/* ---- the wire ------------------------------------------------------------- */
INT ark_post_is(const UB *d, UH len)
{
    if (len < 4) return 0;
    UW mg = get32(d);
    return (mg == ARKPOST_PUT && len == ARKPOST_PUT_LEN) || (mg == ARKPOST_ACK && len == ARKPOST_ACK_LEN) ||
           (mg == ARKPOST_GIVE && len == ARKPOST_GIVE_LEN);
}

void ark_post_msg(UW src, const U1 *m, INT asked)
{
    UW mg = get32(m);
    if (get32(m + 4) != POST_VER) return;
    if (mg == ARKPOST_PUT) keep(src, m);
    else if (mg == ARKPOST_ACK) kept(src, m);
    else if (mg == ARKPOST_GIVE && asked) got(src, m + 16);
}
