/* ark_cust.c - 4c-3a of 30-module/ark-handover.md §8 (see ark_cust.h): the
 * owner sends its signed sign of life (AKSL) with the AKSS id to each
 * custodian; the custodian's task checks it under the pinned key and keeps
 * the share block. Hosted Linux only (in no bare-metal Makefile: the crown
 * does not move). No file I/O on the net task: rx only copies into the inbox. */
#include "ark_cust.h"
#include "ark_life.h"
#include "ark_depo.h"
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
#define INBOX       4
#define CUST_FILE   "ark.custody"
#define CUST_MAGIC  0x3154534Bu            /* "KST1" */
#define CUST_MAX    8
#define LIFE_FILE   "ark.life.seq"
#define W_DEFAULT   (180ull * 86400ull)

typedef struct {
    arkl_keep keep;
    U1        id[PFS_ID_LEN];
    U1        blk[ARKD_BLK_LEN];
    INT       x, k;
} cust_ent;
typedef struct {
    UW       magic, n;
    cust_ent e[CUST_MAX];
} cust_file;

static U1  inbox[INBOX][APL_LEN];
static UW  inbox_src[INBOX];
static volatile INT inbox_used[INBOX];
static UW  inbox_lost;
static ID  inbox_sem = -1, work_sem = -1;
static cust_file cf;                       /* the custody task only */

static void con(const char *s) { INT n = 0; while (s[n]) n++; sio_send_frame((const UB *)s, n); }
static void cpy(void *d, const void *s, UW n) { U1 *a = d; const U1 *b = s; while (n--) *a++ = *b++; }
static void zero(void *p, UW n) { volatile U1 *q = p; while (n--) *q++ = 0; }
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
    INT r = arkl_take(&t.keep, note, ed, (uint64_t)time(NULL));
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
    if (at < 0) at = (INT)cf.n++;
    cf.e[at] = t;
    INT w = pfs_dur_write(CUST_FILE, &cf, sizeof cf);
    char h[17]; hex(h, t.keep.heir_pub, 8);
    con("[ark-cust] kept owner="); con(o);
    dec(s, t.keep.seq); con(" seq="); con(s);
    dec(s, t.keep.epoch); con(" epoch="); con(s);
    dec(s, (UW)x); con(" x="); con(s);
    dec(s, (UW)k); con(" k="); con(s);
    con(" heir="); con(h); con(w == 0 ? "\r\n" : " (ark.custody not written)\r\n");
}

static void cust_task(INT stacd, void *exinf)
{
    (void)stacd; (void)exinf;
    static U1 m[APL_LEN];
    for (;;) {
        tk_wai_sem(work_sem, 1, TMO_FEVR);
        for (INT i = 0; i < INBOX; i++) {
            if (!__atomic_load_n(&inbox_used[i], __ATOMIC_ACQUIRE)) continue;
            cpy(m, inbox[i], APL_LEN);
            UW src = inbox_src[i];
            __atomic_store_n(&inbox_used[i], 0, __ATOMIC_RELEASE);
            handle(src, m);
        }
    }
}

void ark_cust_init(void)
{
    T_CSEM a = { .exinf = NULL, .sematr = TA_TFIFO, .isemcnt = 1, .maxsem = 1 };
    T_CSEM w = { .exinf = NULL, .sematr = TA_TFIFO, .isemcnt = 0, .maxsem = 64 };
    inbox_sem = tk_cre_sem(&a);
    work_sem = tk_cre_sem(&w);
    T_CTSK ct = { .exinf = NULL, .tskatr = TA_HLNG | TA_RNG0, .task = (FP)cust_task,
                  .itskpri = 8, .stksz = 32768 };
    ID id = (inbox_sem >= 0 && work_sem >= 0) ? tk_cre_tsk(&ct) : E_NOMEM;
    if (id >= E_OK) tk_sta_tsk(id, 0);
    else con("[ark-cust] custody task not started\r\n");
}

INT ark_cust_rx(UW src, const UB *d, UH len)
{
    if (len != APL_LEN || get32(d) != ARKCUST_MAGIC) return 0;
    if (inbox_sem < 0 || work_sem < 0) return 1;
    tk_wai_sem(inbox_sem, 1, TMO_FEVR);
    INT put = 0;
    for (INT i = 0; i < INBOX && !put; i++)
        if (!__atomic_load_n(&inbox_used[i], __ATOMIC_ACQUIRE)) {
            cpy(inbox[i], d, APL_LEN); inbox_src[i] = src;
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
                  UW epoch, void (*pr)(const char *))
{
    U1 hb[33];
    if (pfs_dag_read((const UB *)"ark/heir", 8, hb, sizeof hb) != 33 || hb[0] != 1) {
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
    nt.n_heirs = 1; cpy(nt.heirs[0], hb + 1, 32);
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
