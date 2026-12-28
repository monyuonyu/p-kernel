/*
 *  arch/common/ark_rec.c — the ark's records and their index (ark-entry.md 2.1, 2.4, 2.7;
 *  lines E1, E2, E4 of 3). Hosted only (v1 keeps records in the ARK backend, 2.2).
 *
 *  A record is a chain of versions. Each version is one ARK_REC block (no name, through
 *  pfs_repl_put) that points at its previous version by id and at its body fragments
 *  (ARK_FRAG blocks of up to 3584 bytes; their first 4 bytes are not MW_MAGIC, so mw_gc
 *  never picks them). Nothing is overwritten: a new version is new blocks.
 *
 *  `ark/rec` holds only the index: a descriptor {nrec, depth, fanout, root id}. The
 *  index is a tree of ARK_IDX blocks, `fanout` ids each (127 fill a 4 KB block); level 0
 *  holds each record's newest ARK_REC id. When the tree is full the old root becomes
 *  child 0 of a new root and depth grows by one, so a record keeps its place. Write
 *  order (2.1): fragments -> ARK_REC -> index leaf .. root -> the ark/rec version. A
 *  stop anywhere before the last step leaves the previous index whole (line E1c).
 *  Limit: every change leaves `depth` old index blocks (ark_compact keeps all blocks).
 *
 *  `ark/heir` holds the heir's public key (33 B: 1 set / 0 cleared, key). Its versions
 *  are pfs_dag's chain (the log reads back 64 versions at most, PFSD_LOG_MAX).
 *
 *  E3 (ark-entry.md 5): every version is also sealed (a new key box per version, the
 *  record key wrapped to the node's ark key in PKERNEL_PFS_DIR/ark.key) as AKSF fragments
 *  and an AKSR, and a sealed twin of the index (AKSI nodes, AKSD descriptor; same fanout,
 *  at most 124) is written with it. Only these "AKS" blocks leave the node; `ark rec
 *  restore <AKSD id>` on a node with the same ark.key rebuilds everything from them.
 *  Negative controls: -DARK_REC_PLAIN, -DARK_REC_SAME_KEY, -DARK_REC_INDEX_LOCAL,
 *  -DARK_REC_AAD_INNER (tests/host/run_ark_e3.sh). Test env: PKERNEL_ARK_REC_TAMPER=1,
 *  PKERNEL_ARK_REC_STOP=2 (_exit before the AKSD).
 *
 *  The plain ark stays on its node: pfs_repl does not announce or send a block whose first bytes are "AKR", and
 *  pfs_dag neither beacons nor adopts a name under "ark/" (refs are region-wide and the
 *  newer seq wins, so two nodes' indexes would eat each other). -DARK_REC_SHARED turns
 *  both off (negative control). Limit: the pfs_dag manifest of ark/rec and ark/heir
 *  (name and content id, no content) is still announced; ark/heir's content is not
 *  "AKR" (the heir key is a public key).
 *
 *  Shell: ark rec new <kind> <text> | fill <kind> <len> <seed> | set <no> <text>
 *         | setfill <no> <len> <seed> | vis <no> self|heir|public | get <no> [@seq]
 *         | sum <no> [@seq] | log <no> | ls ;  ark heir [set <64 hex> | clear | log]
 *  Test env (hosted): PKERNEL_ARK_REC_FANOUT (read only when the index is created, then
 *  kept in the descriptor), PKERNEL_ARK_REC_STOP=1 (_exit before the ark/rec version).
 *  Negative controls: -DARK_REC_OVERWRITE (a new version drops its previous id),
 *  -DARK_REC_DESC_FIRST (ark/rec before the index blocks), -DARK_REC_DEFAULT_PUBLIC.
 */
#include "kernel.h"
#include "pk_nosw.h"
#include "pfs_block.h"
#include "pfs_dag.h"
#include "pfs_repl.h"
#include "ark_crypto.h"
#include "ark_peer.h"
#include "ark_depo.h"
#include "ark_pub.h"
#include "drpc.h"
#include "ark_shamir.h"
#include "ark_cust.h"
#include "ark_post.h"

extern char *getenv(const char *);
extern int   pfs_dur_write(const char *fname, const void *data, unsigned len);
extern int   pfs_dur_read(const char *fname, void *buf, unsigned maxlen);
extern int   pfs_dur_exists(const char *fname);
extern long  time(long *);
extern void  _exit(int);

#define ARK_REC_MAGIC   0x52524B41UL   /* "AKRR" LE */
#define ARK_FRAG_MAGIC  0x46524B41UL   /* "AKRF" LE */
#define ARK_IDX_MAGIC   0x49524B41UL   /* "AKRI" LE */
#define ARK_DESC_MAGIC  0x44524B41UL   /* "AKRD" LE */
#define ARK_REC_VER     1u
#define ARK_FRAG_DATA   3584u
#define ARK_REC_HDR     68u
#define ARK_REC_FRAGS   ((PFS_BLOCK_MAX - ARK_REC_HDR) / PFS_ID_LEN)      /* 125 */
#define ARK_REC_BODY    (ARK_REC_FRAGS * ARK_FRAG_DATA)                   /* 448000 */
#define ARK_IDX_HDR     16u
#define ARK_IDX_IDS     ((PFS_BLOCK_MAX - ARK_IDX_HDR) / PFS_ID_LEN)      /* 127 */
#define ARK_DEPTH_MAX   24u

/* E3 (ark-entry.md 5): the sealed copies, the only ark blocks that leave the node */
#define AKS_REC_MAGIC   0x52534B41UL   /* "AKSR" LE */
#define AKS_FRAG_MAGIC  0x46534B41UL   /* "AKSF" LE */
#define AKS_IDX_MAGIC   0x49534B41UL   /* "AKSI" LE */
#define AKS_DESC_MAGIC  0x44534B41UL   /* "AKSD" LE */
#define AKS_HEIR_MAGIC  0x48534B41UL   /* "AKSH" LE: a link of the heir chain (ark-handover.md §8 4b-1) */
#define AKS_INNER       32u
#define AKS_REC_HDR     148u
#define AKS_REC_AAD     132u                                              /* before the tag */
#define AKS_REC_FRAGS   ((PFS_BLOCK_MAX - AKS_REC_HDR) / PFS_ID_LEN)      /* 123 */
#define AKS_CT_MAX      (AKS_REC_FRAGS * ARK_FRAG_DATA)
#define AKS_BODY_MAX    (AKS_CT_MAX - AKS_INNER)                          /* 440800 */
#define AKS_BLK_HDR     112u
#define AKS_BLK_AAD     96u
#define AKS_BLK_CT      (PFS_BLOCK_MAX - AKS_BLK_HDR)                     /* 3984 */
#define ARK_FANOUT      ((AKS_BLK_CT - 4u) / PFS_ID_LEN)                  /* 124 */
#ifndef ARK_CHAIN_MAX
#define ARK_CHAIN_MAX   1024u     /* versions held at a time while a record is restored */
#endif
_Static_assert(ARK_FANOUT == 124 && ARK_FANOUT <= ARK_IDX_IDS, "one fanout for both trees (audit-170 1)");

enum { VIS_SELF = 0, VIS_HEIR = 1, VIS_PUBLIC = 2 };

typedef struct __attribute__((packed)) {
    UW magic, version, rec_no, seq;
    U1 prev[PFS_ID_LEN];               /* previous version's ARK_REC id; 0 = first */
    UW time_lo, time_hi;
    U1 kind, vis, learn, _pad;
    UW len, nfrag;
    U1 frag[ARK_REC_FRAGS][PFS_ID_LEN];
} ARK_REC;
_Static_assert(sizeof(ARK_REC) == ARK_REC_HDR + ARK_REC_FRAGS * PFS_ID_LEN, "ARK_REC");

typedef struct __attribute__((packed)) {
    UW magic, len;
    U1 data[ARK_FRAG_DATA];
} ARK_FRAG;

typedef struct __attribute__((packed)) {
    UW magic, level, count, _pad;
    U1 id[ARK_IDX_IDS][PFS_ID_LEN];
} ARK_IDX;
_Static_assert(sizeof(ARK_IDX) <= PFS_BLOCK_MAX, "ARK_IDX");

typedef struct __attribute__((packed)) {
    UW magic, version, nrec, depth, fanout, _pad;
    U1 root[PFS_ID_LEN];
    U1 sroot[PFS_ID_LEN];              /* E3: the sealed tree's root AKSI */
    U1 sdesc[PFS_ID_LEN];              /* E3: the newest AKSD (what `restore` takes) */
} ARK_DESC;
#define ARK_DESC_V1 (24u + PFS_ID_LEN)  /* an index written before E3 */

/* AKSR: AAD = the first 132 bytes (magic .. wrap); the fragment ids are after the tag
 * (each names its ciphertext, which the tag covers) */
typedef struct __attribute__((packed)) {
    UW magic, version, seq;
    U1 prev[PFS_ID_LEN];               /* previous version's AKSR id */
    UW ctlen, nfrag;
    U1 wrap[ARKC_WRAP_LEN], tag[16];
    U1 frag[AKS_REC_FRAGS][PFS_ID_LEN];
} AKS_REC;
_Static_assert(sizeof(AKS_REC) == AKS_REC_HDR + AKS_REC_FRAGS * PFS_ID_LEN, "AKS_REC");

/* the inner head, sealed in front of the body: nothing of it is readable outside */
typedef struct __attribute__((packed)) {
    UW rec_no, seq;
    U1 kind, vis, learn, _pad;
    UW time_lo, time_hi, len, _r[2];
} AKS_INNER_HDR;
_Static_assert(sizeof(AKS_INNER_HDR) == AKS_INNER, "AKS_INNER");

/* AKSI (an index node, pt = count + ids) and AKSD (pt = AKS_DPT). AAD = the first 96
 * bytes (magic, version, level, ctlen, wrap). Each block has its own new box. */
typedef struct __attribute__((packed)) {
    UW magic, version, level, ctlen;
    U1 wrap[ARKC_WRAP_LEN], tag[16];
    U1 ct[AKS_BLK_CT];
} AKS_BLK;
_Static_assert(sizeof(AKS_BLK) == PFS_BLOCK_MAX, "AKS_BLK");
typedef struct __attribute__((packed)) { UW count; U1 id[ARK_FANOUT][PFS_ID_LEN]; } AKS_NPT;
typedef struct __attribute__((packed)) { UW nrec, depth, fanout, _pad; U1 root[PFS_ID_LEN]; } AKS_DPT;

static void (*P)(const char *);
static ARK_REC  rec;
static ARK_FRAG frag;
static ARK_IDX  node;
static ARK_DESC desc;
static U1       body[ARK_REC_BODY];
static U1       path[ARK_DEPTH_MAX][PFS_ID_LEN];
static AKS_REC  srec;
static AKS_BLK  sblk;
static AKS_NPT  snode;
static U1       sbuf[AKS_CT_MAX];
static U1       spath[ARK_DEPTH_MAX][PFS_ID_LEN];
static U1       chain[ARK_CHAIN_MAX][PFS_ID_LEN];
static U1       ark_priv[32], ark_pub[32];
static INT      ark_key_ok;
/* 4b-1: the heir key (ark.heir.key, apart from ark.key) and the box key of the version
 * just sealed when it goes to the heir (vis heir / public) */
static U1       heir_priv[32], heir_pub[32];
static INT      heir_key_ok;
static U1       hk_k[32];
static INT      hk_have;

/* ---- small helpers ------------------------------------------------------ */
static void zero(void *p, UW n) { U1 *q = p; while (n--) *q++ = 0; }
static void cpy(void *d, const void *s, UW n) { U1 *a = d; const U1 *b = s; while (n--) *a++ = *b++; }
static INT  is0(const U1 *p) { for (UW i = 0; i < PFS_ID_LEN; i++) if (p[i]) return 0; return 1; }
static INT  same32(const U1 *a, const U1 *b) { U1 d = 0; for (UW i = 0; i < 32; i++) d |= (U1)(a[i] ^ b[i]); return d == 0; }
static void pdec(UW v) { char b[12]; INT i = 11; b[i] = 0; do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v); P(b + i); }
static void phex(const U1 *p, UW n)
{
    static const char h[] = "0123456789abcdef"; char b[3]; b[2] = 0;
    for (UW i = 0; i < n; i++) { b[0] = h[p[i] >> 4]; b[1] = h[p[i] & 15]; P(b); }
}
static const char *visname(U1 v) { return v == VIS_SELF ? "self" : v == VIS_HEIR ? "heir" : v == VIS_PUBLIC ? "public" : "?"; }
static void err(const char *m) { P("[ark-rec] error: "); P(m); P("\r\n"); }

static const UB *skip(const UB *a, UW *al) { while (*al && (*a == ' ' || *a == '\t')) { a++; (*al)--; } return a; }
static UW wordlen(const UB *a, UW al) { UW n = 0; while (n < al && a[n] != ' ' && a[n] != '\t') n++; return n; }
static INT word_is(const UB *a, UW n, const char *w)
{
    UW i = 0; while (w[i] && i < n && a[i] == (UB)w[i]) i++;
    return i == n && w[i] == 0;
}
/* parse a decimal word; returns 0 and sets *v, or -1 */
static INT num(const UB **a, UW *al, UW *v)
{
    *a = skip(*a, al);
    UW n = wordlen(*a, *al), x = 0;
    if (n == 0 || n > 9) return -1;
    for (UW i = 0; i < n; i++) { if ((*a)[i] < '0' || (*a)[i] > '9') return -1; x = x * 10 + (UW)((*a)[i] - '0'); }
    *a += n; *al -= n; *v = x; return 0;
}

/* ---- index -------------------------------------------------------------- */
static INT desc_load(void)
{
    zero(&desc, sizeof desc);
    INT n = pfs_dag_read((const UB *)"ark/rec", 7, &desc, sizeof desc);
    if (n == PFS_E_NOTFOUND) { zero(&desc, sizeof desc); return 0; }    /* no index yet */
    if ((n != (INT)sizeof desc && n != (INT)ARK_DESC_V1) || desc.magic != ARK_DESC_MAGIC || desc.version != ARK_REC_VER
        || desc.fanout < 2 || desc.fanout > ARK_IDX_IDS || desc.depth > ARK_DEPTH_MAX) return -1;
    return 1;
}

static INT node_get(const U1 id[PFS_ID_LEN], UW level)
{
    INT n = pfs_get(id, &node, sizeof node);
    if (n < (INT)ARK_IDX_HDR || node.magic != ARK_IDX_MAGIC || node.level != level
        || node.count > desc.fanout || n != (INT)(ARK_IDX_HDR + node.count * PFS_ID_LEN)) return -1;
    return 0;
}

static UW digit(UW no, UW level)
{
    UW d = no;
    for (UW l = 0; l < level; l++) d /= desc.fanout;
    return d % desc.fanout;
}

/* newest ARK_REC id of record `no` */
static INT index_find(UW no, U1 out[PFS_ID_LEN])
{
    if (no >= desc.nrec || desc.depth == 0) return -1;
    cpy(out, desc.root, PFS_ID_LEN);
    for (UW l = desc.depth; l-- > 0;) {
        if (node_get(out, l) != 0) return -1;
        UW k = digit(no, l);
        if (k >= node.count || is0(node.id[k])) return -1;
        cpy(out, node.id[k], PFS_ID_LEN);
    }
    return 0;
}

/* Build the path for record `no` set to `rid`, leaf to root. put=0 only computes ids.
 * The new root id is left in desc.root. Returns 0 or -1. */
static INT index_walk(UW no, const U1 rid[PFS_ID_LEN], INT put)
{
    U1 child[PFS_ID_LEN];
    cpy(child, rid, PFS_ID_LEN);
    for (UW l = 0; l < desc.depth; l++) {
        if (is0(path[l])) { zero(&node, sizeof node); node.magic = ARK_IDX_MAGIC; node.level = l; }
        else if (node_get(path[l], l) != 0) return -1;
        UW k = digit(no, l);
        cpy(node.id[k], child, PFS_ID_LEN);
        if (node.count < k + 1) node.count = k + 1;
        UW blen = ARK_IDX_HDR + node.count * PFS_ID_LEN;
        if (put) { if (pfs_repl_put(&node, blen, child) != PFS_OK) return -1; }
        else pfs_id_compute(&node, blen, child);
    }
    cpy(desc.root, child, PFS_ID_LEN);
    return 0;
}

static void stop_test(void)
{
    const char *e = getenv("PKERNEL_ARK_REC_STOP");
    if (e && e[0] == '1') { P("[ark-rec] stop-test: stopped before the ark/rec version\r\n"); _exit(0); }
}
/* PKERNEL_ARK_REC_STOP=2: _exit after the index blocks, before the AKSD (run_ark_e3.sh e3s) */
static void stop_test_sdesc(void)
{
    const char *e = getenv("PKERNEL_ARK_REC_STOP");
    if (e && e[0] == '2') { P("[ark-rec] stop-test: stopped before the AKSD\r\n"); _exit(0); }
}

/* ---- E3: the node's ark key and the sealed blocks ------------------------ */
/* The ark key (X25519) in PKERNEL_PFS_DIR/ark.key (0600, pfs_dur_write); made from
 * getrandom the first time. Without it nothing is written (no unsealed-only records). */
static INT ark_key(void)
{
    if (ark_key_ok) return 0;
    U1 kb[33];
    INT kn = pfs_dur_read("ark.key", kb, 33);
    if (kn == 32) { cpy(ark_priv, kb, 32); zero(kb, 33); }
    else {
        zero(kb, 33);
        /* audit-172: make a key only when there is none. A file that is there but does
         * not read as 32 bytes (no permission, an I/O error, cut short) was replaced by a
         * new key: every sealed copy of the old key could not be opened again. */
#ifndef ARK_REC_KEY_REPLACE
        if (kn >= 0 || pfs_dur_exists("ark.key")) return -1;
#endif
        arkc_box b;
        if (arkc_box_new(&b) != 0) return -1;
        cpy(ark_priv, b.k, 32); arkc_box_wipe(&b);
        if (pfs_dur_write("ark.key", ark_priv, 32) != 0) { zero(ark_priv, 32); return -1; }
    }
    arkc_x25519_base(ark_pub, ark_priv);
    ark_key_ok = 1;
    return 0;
}

/* a block this node does not hold yet: WANT it from the region, wait up to ~20 s */
static INT fetch(const U1 id[PFS_ID_LEN])
{
    for (UW i = 0; i < 200; i++) {
        if (pfs_has(id)) return 0;
        if (i % 20 == 0) pfs_repl_want(id);
        tk_dly_tsk(100);
    }
    return pfs_has(id) ? 0 : -1;
}

/* seal pt[0..len) under a new box wrapped to `to` (this node's key, or the heir key), put it; id out */
static INT sblk_put_to(const U1 to[32], UW magic, UW level, const void *pt, UW len, U1 id[PFS_ID_LEN])
{
    arkc_box b;
    if (len > AKS_BLK_CT || arkc_box_new(&b) != 0) return -1;
    zero(&sblk, sizeof sblk);
    sblk.magic = magic; sblk.version = ARK_REC_VER; sblk.level = level; sblk.ctlen = len;
    INT r = arkc_box_wrap(&b, to, sblk.wrap);
    cpy(sblk.ct, pt, len);
    if (r == 0) r = arkc_box_seal(&b, (const U1 *)&sblk, AKS_BLK_AAD, sblk.ct, len, sblk.ct, sblk.tag);
    arkc_box_wipe(&b);
    if (r != 0) return -1;
    return pfs_repl_put(&sblk, AKS_BLK_HDR + len, id) == PFS_OK ? 0 : -1;
}
static INT sblk_put(UW magic, UW level, const void *pt, UW len, U1 id[PFS_ID_LEN])
{
    return sblk_put_to(ark_pub, magic, level, pt, len, id);
}

/* fetch and open with `priv`; the plaintext length, or -1 (missing, wrong form, cannot open) */
static INT sblk_get_with(const U1 priv[32], const U1 id[PFS_ID_LEN], UW magic, UW level, void *pt, UW maxlen)
{
    if (fetch(id) != 0) return -1;
    INT n = pfs_get(id, &sblk, sizeof sblk);
    if (n < (INT)AKS_BLK_HDR || sblk.magic != magic || sblk.version != ARK_REC_VER || sblk.level != level
        || sblk.ctlen > maxlen || n != (INT)(AKS_BLK_HDR + sblk.ctlen)) return -1;
    arkc_box b;
    if (arkc_box_unwrap(&b, priv, sblk.wrap) != 0) return -1;
    INT r = arkc_box_open(&b, (const U1 *)&sblk, AKS_BLK_AAD, sblk.ct, sblk.ctlen, sblk.tag, pt);
    arkc_box_wipe(&b);
    return r == 0 ? (INT)sblk.ctlen : -1;
}
static INT sblk_get(const U1 id[PFS_ID_LEN], UW magic, UW level, void *pt, UW maxlen)
{
    return sblk_get_with(ark_priv, id, magic, level, pt, maxlen);
}

/* ---- 4b-1 (ark-handover.md §8): the heir key and the AKSH chain ----------------
 * One heir key per node (X25519, ark.heir.key next to ark.key, made once, never
 * replaced here; a new one comes with the re-share, H5). A version written with vis
 * heir or public gets one AKSH, sealed to the heir key: the previous AKSH, the record
 * number and version, the AKSR id and that version's box key. The chain's head is the
 * node-local file ark.heir.head (handed to the heir with the shares, 4c). A vis self
 * version gets none, so k shares of the heir key never read it. AKS_REC is unchanged.
 * -DARK_HEIR_NC_SELF_TOO: self versions get an AKSH too (K1, K2 red).
 * -DARK_HEIR_NC_ARK_KEY: the heir key is ark.key (K2 red: tryself opens). */
typedef struct __attribute__((packed)) {
    U1 prev[PFS_ID_LEN];
    UW rec_no, seq;
    U1 srid[PFS_ID_LEN];
    U1 k[32];
} AKS_HPT;

static INT heir_key(INT make)
{
    if (heir_key_ok) return 0;
    U1 kb[33];
    INT kn = pfs_dur_read("ark.heir.key", kb, 33);
    if (kn == 32) { cpy(heir_priv, kb, 32); zero(kb, 33); }
    else {
        zero(kb, 33);
        if (!make || kn >= 0 || pfs_dur_exists("ark.heir.key")) return -1;   /* never replaced */
#ifdef ARK_HEIR_NC_ARK_KEY
        if (ark_key() != 0) return -1;
        cpy(heir_priv, ark_priv, 32);
#else
        arkc_box b;
        if (arkc_box_new(&b) != 0) return -1;
        cpy(heir_priv, b.k, 32); arkc_box_wipe(&b);
#endif
        if (pfs_dur_write("ark.heir.key", heir_priv, 32) != 0) { zero(heir_priv, 32); return -1; }
    }
    arkc_x25519_base(heir_pub, heir_priv);
    heir_key_ok = 1;
    return 0;
}

/* the head of the chain into out; 1 = there is one, 0 = none yet, -1 = unreadable */
static INT heir_head(U1 out[PFS_ID_LEN])
{
    U1 hb[PFS_ID_LEN + 1];
    INT hn = pfs_dur_read("ark.heir.head", hb, sizeof hb);
    if (hn == PFS_ID_LEN) { cpy(out, hb, PFS_ID_LEN); return 1; }
    zero(out, PFS_ID_LEN);
    return (hn >= 0 || pfs_dur_exists("ark.heir.head")) ? -1 : 0;
}

/* the AKSH of the version just sealed (hk_k) */
static INT heir_link(UW no, UW seq, const U1 srid[PFS_ID_LEN])
{
    if (heir_key(1) != 0) return -1;
    static AKS_HPT h;
    zero(&h, sizeof h);
    if (heir_head(h.prev) < 0) return -1;            /* do not fork the chain on an unreadable head */
    h.rec_no = no; h.seq = seq; cpy(h.srid, srid, PFS_ID_LEN); cpy(h.k, hk_k, 32);
    U1 id[PFS_ID_LEN];
    INT r = sblk_put_to(heir_pub, AKS_HEIR_MAGIC, 0, &h, sizeof h, id);
    zero(&h, sizeof h);
    if (r != 0 || pfs_dur_write("ark.heir.head", id, PFS_ID_LEN) != 0) return -1;
    P("[ark-heir] link no="); pdec(no); P(" seq="); pdec(seq); P(" hid="); phex(id, 8); P("\r\n");
    return 0;
}

static INT snode_get(const U1 id[PFS_ID_LEN], UW level, UW fanout)
{
    INT n = sblk_get(id, AKS_IDX_MAGIC, level, &snode, sizeof snode);
    if (n < 4 || snode.count > fanout || n != (INT)(4 + snode.count * PFS_ID_LEN)) return -1;
    return 0;
}

static UW sdigit(UW no, UW level, UW fanout)
{
    for (UW l = 0; l < level; l++) no /= fanout;
    return no % fanout;
}

/* the newest AKSR id of record `no` in a sealed tree */
static INT sfind(const U1 root[PFS_ID_LEN], UW depth, UW fanout, UW no, U1 out[PFS_ID_LEN])
{
    if (depth == 0 || is0(root)) return -1;
    cpy(out, root, PFS_ID_LEN);
    for (UW l = depth; l-- > 0;) {
        if (snode_get(out, l, fanout) != 0) return -1;
        UW k = sdigit(no, l, fanout);
        if (k >= snode.count || is0(snode.id[k])) return -1;
        cpy(out, snode.id[k], PFS_ID_LEN);
    }
    return 0;
}

/* The sealed tree gets the same change as the plain one (index_set): record `no` -> srid.
 * desc is the state before the change; the new sealed root goes to sroot. */
static INT sindex_update(UW no, const U1 srid[PFS_ID_LEN], U1 sroot[PFS_ID_LEN])
{
    UW depth = desc.depth, nrec = desc.nrec, f = desc.fanout;
    cpy(sroot, desc.sroot, PFS_ID_LEN);
    if (f > ARK_FANOUT) return -1;                        /* an index made before E3 */
    if (nrec && is0(sroot)) return -1;                    /* records without a sealed copy */
    if (no == nrec) {
        UW cap = 1;
        for (UW l = 0; l < depth; l++) cap *= f;
        if (depth == 0 || nrec == cap) {
            if (depth >= ARK_DEPTH_MAX) return -1;
            if (depth) {                                  /* old root -> child 0 */
                zero(&snode, sizeof snode); snode.count = 1;
                cpy(snode.id[0], sroot, PFS_ID_LEN);
                if (sblk_put(AKS_IDX_MAGIC, depth, &snode, 4 + PFS_ID_LEN, sroot) != 0) return -1;
            }
            depth++;
        }
    }
    zero(spath, sizeof spath);
    if (nrec || depth > 1) {
        U1 cur[PFS_ID_LEN];
        cpy(cur, sroot, PFS_ID_LEN);
        INT have = nrec != 0;
        for (UW l = depth; l-- > 0;) {
            if (!have) break;
            cpy(spath[l], cur, PFS_ID_LEN);
            if (snode_get(cur, l, f) != 0) return -1;
            UW k = sdigit(no, l, f);
            if (l == 0) break;
            if (k >= snode.count || is0(snode.id[k])) { have = 0; continue; }
            cpy(cur, snode.id[k], PFS_ID_LEN);
        }
    }
    U1 child[PFS_ID_LEN];
    cpy(child, srid, PFS_ID_LEN);
    for (UW l = 0; l < depth; l++) {
        if (is0(spath[l])) zero(&snode, sizeof snode);
        else if (snode_get(spath[l], l, f) != 0) return -1;
        UW k = sdigit(no, l, f);
        cpy(snode.id[k], child, PFS_ID_LEN);
        if (snode.count < k + 1) snode.count = k + 1;
        if (sblk_put(AKS_IDX_MAGIC, l, &snode, 4 + snode.count * PFS_ID_LEN, child) != 0) return -1;
    }
    cpy(sroot, child, PFS_ID_LEN);
    return 0;
}

/* the AKSD for desc (already the new nrec/depth) and the sealed root; its id -> desc.sdesc */
static INT sdesc_put(const U1 sroot[PFS_ID_LEN])
{
    cpy(desc.sroot, sroot, PFS_ID_LEN);
#ifdef ARK_REC_INDEX_LOCAL
    zero(desc.sdesc, PFS_ID_LEN);
    return 0;
#else
    AKS_DPT d;
    zero(&d, sizeof d);
    d.nrec = desc.nrec; d.depth = desc.depth; d.fanout = desc.fanout;
    cpy(d.root, sroot, PFS_ID_LEN);
    return sblk_put(AKS_DESC_MAGIC, 0, &d, sizeof d, desc.sdesc);
#endif
}

/* point record `no` (no == nrec appends) at version `rid` and save a new ark/rec */
static INT index_set(UW no, const U1 rid[PFS_ID_LEN], const U1 srid[PFS_ID_LEN])
{
    if (desc.magic != ARK_DESC_MAGIC) {
        zero(&desc, sizeof desc);
        desc.magic = ARK_DESC_MAGIC; desc.version = ARK_REC_VER; desc.fanout = ARK_FANOUT;
        const char *e = getenv("PKERNEL_ARK_REC_FANOUT");
        if (e && e[0]) {
            UW f = 0; for (const char *c = e; *c >= '0' && *c <= '9'; c++) f = f * 10 + (UW)(*c - '0');
            if (f >= 2 && f <= ARK_FANOUT) desc.fanout = f;
        }
    }
    if (no > desc.nrec) return -1;
    U1 sroot[PFS_ID_LEN];
#ifndef ARK_REC_INDEX_LOCAL
    if (sindex_update(no, srid, sroot) != 0) return -1;
#else
    (void)srid; zero(sroot, PFS_ID_LEN);                  /* negative control: no AKSI / AKSD */
#endif
    if (no == desc.nrec) {                                /* append: grow if full */
        UW cap = 1;
        for (UW l = 0; l < desc.depth; l++) cap *= desc.fanout;
        if (desc.depth == 0 || desc.nrec == cap) {
            if (desc.depth >= ARK_DEPTH_MAX) return -1;
            if (desc.depth) {                             /* old root -> child 0 */
                zero(&node, sizeof node);
                node.magic = ARK_IDX_MAGIC; node.level = desc.depth; node.count = 1;
                cpy(node.id[0], desc.root, PFS_ID_LEN);
                if (pfs_repl_put(&node, ARK_IDX_HDR + PFS_ID_LEN, desc.root) != PFS_OK) return -1;
            }
            desc.depth++;
        }
    }
    /* path ids, root to leaf (zero = a node that does not exist yet) */
    zero(path, sizeof path);
    if (desc.nrec || desc.depth > 1) {
        U1 cur[PFS_ID_LEN];
        cpy(cur, desc.root, PFS_ID_LEN);
        INT have = !(desc.nrec == 0);
        for (UW l = desc.depth; l-- > 0;) {
            if (!have) break;
            cpy(path[l], cur, PFS_ID_LEN);
            if (node_get(cur, l) != 0) return -1;
            UW k = digit(no, l);
            if (l == 0) break;
            if (k >= node.count || is0(node.id[k])) { have = 0; continue; }
            cpy(cur, node.id[k], PFS_ID_LEN);
        }
    }
    UW nrec = (no == desc.nrec) ? desc.nrec + 1 : desc.nrec;
#ifdef ARK_REC_DESC_FIRST
    {   /* negative control: the new ark/rec goes first, then the index blocks */
        ARK_DESC keep = desc;
        if (index_walk(no, rid, 0) != 0) return -1;
        desc.nrec = nrec;
        if (sdesc_put(sroot) != 0) return -1;
        if (pfs_dag_save((const UB *)"ark/rec", 7, &desc, sizeof desc) != PFS_OK) return -1;
        stop_test();
        U1 sd[PFS_ID_LEN]; cpy(sd, desc.sdesc, PFS_ID_LEN);
        desc = keep;
        if (index_walk(no, rid, 1) != 0) return -1;
        desc.nrec = nrec; cpy(desc.sroot, sroot, PFS_ID_LEN); cpy(desc.sdesc, sd, PFS_ID_LEN);
        return 0;
    }
#else
    if (index_walk(no, rid, 1) != 0) return -1;
    desc.nrec = nrec;
    stop_test_sdesc();
    if (sdesc_put(sroot) != 0) return -1;                 /* AKSD after the trees' roots */
    stop_test();
    return pfs_dag_save((const UB *)"ark/rec", 7, &desc, sizeof desc) == PFS_OK ? 0 : -1;
#endif
}

/* ---- records ------------------------------------------------------------ */
static INT rec_load(const U1 id[PFS_ID_LEN], ARK_REC *r)
{
    INT n = pfs_get(id, r, sizeof *r);
    if (n < (INT)ARK_REC_HDR || r->magic != ARK_REC_MAGIC || r->version != ARK_REC_VER
        || r->nfrag > ARK_REC_FRAGS || n != (INT)(ARK_REC_HDR + r->nfrag * PFS_ID_LEN)) return -1;
    return 0;
}

/* the version `seq` (0 = newest) of record `no` into rec; returns 0 or -1 */
static INT rec_find(UW no, UW seq)
{
    U1 id[PFS_ID_LEN];
    if (index_find(no, id) != 0 || rec_load(id, &rec) != 0) return -1;
    while (seq && rec.seq != seq) {
        if (rec.seq < seq || is0(rec.prev)) return -1;
        cpy(id, rec.prev, PFS_ID_LEN);
        if (rec_load(id, &rec) != 0) return -1;
    }
    return 0;
}

static INT body_read(const ARK_REC *r)
{
    UW off = 0;
    for (UW i = 0; i < r->nfrag; i++) {
        INT n = pfs_get(r->frag[i], &frag, sizeof frag);
        if (n < 8 || frag.magic != ARK_FRAG_MAGIC || frag.len > ARK_FRAG_DATA
            || n != (INT)(8 + frag.len) || off + frag.len > r->len) return -1;
        cpy(body + off, frag.data, frag.len); off += frag.len;
    }
    return off == r->len ? 0 : -1;
}

/* write body[0..len) as fragments into rec.frag, then rec itself; rid gets its id */
static INT rec_write(UW len, U1 rid[PFS_ID_LEN], INT new_body)
{
    if (new_body) {
        rec.len = len; rec.nfrag = (len + ARK_FRAG_DATA - 1) / ARK_FRAG_DATA;
        for (UW i = 0; i < rec.nfrag; i++) {
            UW n = len - i * ARK_FRAG_DATA; if (n > ARK_FRAG_DATA) n = ARK_FRAG_DATA;
            frag.magic = ARK_FRAG_MAGIC; frag.len = n;
            cpy(frag.data, body + i * ARK_FRAG_DATA, n);
            if (pfs_repl_put(&frag, 8 + n, rec.frag[i]) != PFS_OK) return -1;
        }
    }
    rec.magic = ARK_REC_MAGIC; rec.version = ARK_REC_VER;
    return pfs_repl_put(&rec, ARK_REC_HDR + rec.nfrag * PFS_ID_LEN, rid) == PFS_OK ? 0 : -1;
}

/* E3: seal the inner head (from rec) and body[0..rec.len) under a new box, once (nonce 0),
 * as AKSF fragments and an AKSR pointing at prev_srid; srid gets its id */
#ifdef ARK_REC_SAME_KEY
static U1 same_k[32]; static INT same_have;               /* negative control */
#endif
static INT srec_write(const U1 prev_srid[PFS_ID_LEN], U1 srid[PFS_ID_LEN])
{
    UW tot = AKS_INNER + rec.len;
    if (rec.len > AKS_BODY_MAX) return -1;
    AKS_INNER_HDR in;
    zero(&in, sizeof in);
    in.rec_no = rec.rec_no; in.seq = rec.seq; in.kind = rec.kind; in.vis = rec.vis; in.learn = rec.learn;
    in.time_lo = rec.time_lo; in.time_hi = rec.time_hi; in.len = rec.len;
    cpy(sbuf, &in, AKS_INNER); cpy(sbuf + AKS_INNER, body, rec.len);
    zero(&srec, sizeof srec);
    srec.magic = AKS_REC_MAGIC; srec.version = ARK_REC_VER; srec.seq = rec.seq;
    cpy(srec.prev, prev_srid, PFS_ID_LEN);
    srec.ctlen = tot; srec.nfrag = (tot + ARK_FRAG_DATA - 1) / ARK_FRAG_DATA;
    arkc_box b;
    if (arkc_box_new(&b) != 0) return -1;
#ifdef ARK_REC_SAME_KEY
    if (same_have) cpy(b.k, same_k, 32); else { cpy(same_k, b.k, 32); same_have = 1; }
#endif
    INT r = arkc_box_wrap(&b, ark_pub, srec.wrap);
#ifdef ARK_REC_AAD_INNER
    U1 aad[AKS_REC_AAD + 1];                              /* negative control: the first draft's AAD */
    cpy(aad, &srec, AKS_REC_AAD); aad[AKS_REC_AAD] = rec.kind;
    if (r == 0) r = arkc_box_seal(&b, aad, sizeof aad, sbuf, tot, sbuf, srec.tag);
#else
    if (r == 0) r = arkc_box_seal(&b, (const U1 *)&srec, AKS_REC_AAD, sbuf, tot, sbuf, srec.tag);
#endif
#ifndef ARK_HEIR_NC_SELF_TOO
    hk_have = rec.vis != VIS_SELF;                        /* 4b-1: heir and public go to the heir */
#else
    hk_have = 1;
#endif
    if (hk_have) cpy(hk_k, b.k, 32);
    arkc_box_wipe(&b);
    if (r != 0) return -1;
#ifdef ARK_REC_PLAIN
    cpy(sbuf, &in, AKS_INNER); cpy(sbuf + AKS_INNER, body, rec.len);   /* negative control */
#endif
    for (UW i = 0; i < srec.nfrag; i++) {
        UW n = tot - i * ARK_FRAG_DATA; if (n > ARK_FRAG_DATA) n = ARK_FRAG_DATA;
        frag.magic = AKS_FRAG_MAGIC; frag.len = n;
        cpy(frag.data, sbuf + i * ARK_FRAG_DATA, n);
        if (pfs_repl_put(&frag, 8 + n, srec.frag[i]) != PFS_OK) return -1;
    }
    return pfs_repl_put(&srec, AKS_REC_HDR + srec.nfrag * PFS_ID_LEN, srid) == PFS_OK ? 0 : -1;
}

/* the AKSR `srid` into srec (fetched if this node lacks it) */
static INT srec_load(const U1 srid[PFS_ID_LEN])
{
    if (fetch(srid) != 0) return -1;
    INT n = pfs_get(srid, &srec, sizeof srec);
    if (n < (INT)AKS_REC_HDR || srec.magic != AKS_REC_MAGIC || srec.version != ARK_REC_VER
        || srec.nfrag > AKS_REC_FRAGS || srec.ctlen < AKS_INNER || srec.ctlen > AKS_CT_MAX
        || srec.nfrag != (srec.ctlen + ARK_FRAG_DATA - 1) / ARK_FRAG_DATA
        || n != (INT)(AKS_REC_HDR + srec.nfrag * PFS_ID_LEN)) return -1;
    return 0;
}

/* open the AKSR `srid`: rec's fields (not frag ids) and body. -1 = missing or cannot open;
 * then nothing of the plaintext is left in body/rec */
static INT srec_read_key(const U1 srid[PFS_ID_LEN], const U1 *key);
static INT srec_read(const U1 srid[PFS_ID_LEN]) { return srec_read_key(srid, 0); }
/* key = the version's box key (from an AKSH), or 0: unwrap with ark.key */
static INT srec_read_key(const U1 srid[PFS_ID_LEN], const U1 *key)
{
    if (srec_load(srid) != 0) return -2;                  /* -2: a block is missing */
    UW off = 0;
    for (UW i = 0; i < srec.nfrag; i++) {
        if (fetch(srec.frag[i]) != 0) return -2;
        INT n = pfs_get(srec.frag[i], &frag, sizeof frag);
        if (n < 8 || frag.magic != AKS_FRAG_MAGIC || frag.len > ARK_FRAG_DATA
            || n != (INT)(8 + frag.len) || off + frag.len > srec.ctlen) return -1;
        cpy(sbuf + off, frag.data, frag.len); off += frag.len;
    }
    if (off != srec.ctlen) return -1;
    const char *t = getenv("PKERNEL_ARK_REC_TAMPER");    /* test: one stored bit flipped */
    if (t && t[0] == '1') sbuf[srec.ctlen - 1] ^= 1;
    if (t && t[0] == '2') srec.prev[0] ^= 1;              /* audit-172: a bit of the outer head (in the AAD) */
    arkc_box b;
    if (key) { cpy(b.k, key, 32); b.live = 1; b.sealed = 1; }
    else if (arkc_box_unwrap(&b, ark_priv, srec.wrap) != 0) return -1;
    INT r = arkc_box_open(&b, (const U1 *)&srec, AKS_REC_AAD, sbuf, srec.ctlen, srec.tag, sbuf);
    arkc_box_wipe(&b);
    if (r != 0) return -1;
    AKS_INNER_HDR in;
    cpy(&in, sbuf, AKS_INNER);
    if (in.len != srec.ctlen - AKS_INNER || in.seq != srec.seq) { zero(sbuf, srec.ctlen); return -1; }
    zero(&rec, sizeof rec);
    rec.rec_no = in.rec_no; rec.seq = in.seq; rec.kind = in.kind; rec.vis = in.vis; rec.learn = in.learn;
    rec.time_lo = in.time_lo; rec.time_hi = in.time_hi; rec.len = in.len;
    cpy(body, sbuf + AKS_INNER, in.len);
    zero(sbuf, srec.ctlen);
    return 0;
}

/* the key fingerprint of the AKSR `srid` (8 bytes of sha256 of the record key) */
static INT srec_fp(const U1 srid[PFS_ID_LEN], U1 fp[PFS_ID_LEN])
{
    if (srec_load(srid) != 0) return -1;
    arkc_box b;
    if (arkc_box_unwrap(&b, ark_priv, srec.wrap) != 0) return -1;
    pfs_id_compute(b.k, 32, fp);
    arkc_box_wipe(&b);
    return 0;
}

static void say_ver(const char *verb)
{
    P("[ark-rec] "); P(verb); P(" no="); pdec(rec.rec_no); P(" seq="); pdec(rec.seq);
    P(" vis="); P(visname(rec.vis)); P(" learn="); P(rec.learn ? "yes" : "no");
    P(" kind="); pdec(rec.kind); P(" len="); pdec(rec.len);
}

static void fill(UW len, UW seed)
{
    for (UW i = 0; i < len; i++) body[i] = (U1)((seed + i * 7 + (i >> 9) * 13) & 255);
}

/* E5 (ark-entry.md 6): `ark rec learn` sets this before put_version; -1 = keep */
static void life_auto(void);                     /* 4c-4, below the deposit */
static INT pv_learn = -1;
static UW  pv_no, pv_seq;                        /* what the last put_version wrote */

/* a new record (no == desc.nrec) or a new version of record `no` */
static INT put_version(INT is_new, UW no, UW kind, UW len, INT vis)
{
    U1 rid[PFS_ID_LEN], srid[PFS_ID_LEN], sprev[PFS_ID_LEN];
    INT d = desc_load();
    if (d < 0) { err("ark/rec is not readable"); return -1; }
    if (ark_key() != 0) { err("no ark key (PKERNEL_PFS_DIR / getrandom / an ark.key that does not read as 32 bytes is never replaced); nothing written"); return -1; }
    if (len > AKS_BODY_MAX) { err("longer than a sealed record holds"); return -1; }
    zero(sprev, PFS_ID_LEN);
    if (is_new) {
        no = desc.nrec;
        zero(&rec, sizeof rec);
        rec.kind = (U1)kind;
#ifdef ARK_REC_DEFAULT_PUBLIC
        rec.vis = VIS_PUBLIC;
#else
        rec.vis = VIS_SELF;                       /* 2.4: the default is "only me" */
#endif
        rec.learn = 0;                            /* 2.6: not used for learning */
        rec.seq = 1;
    } else {
        U1 oid[PFS_ID_LEN];
        if (index_find(no, oid) != 0 || rec_load(oid, &rec) != 0) { err("no such record"); return -1; }
        cpy(rec.prev, oid, PFS_ID_LEN);
#ifdef ARK_REC_OVERWRITE
        zero(rec.prev, PFS_ID_LEN);
#endif
        rec.seq++;
        if (vis >= 0 || pv_learn >= 0) {          /* a vis / learn version is sealed again: needs the body */
            if (vis >= 0) rec.vis = (U1)vis;
            if (pv_learn >= 0) rec.learn = (U1)pv_learn;
            if (body_read(&rec) != 0) { err("a fragment is missing or wrong"); return -1; }
            len = rec.len;
        }
#ifndef ARK_REC_INDEX_LOCAL
        if (sfind(desc.sroot, desc.depth, desc.fanout, no, sprev) != 0) { err("the sealed copy is not readable"); return -1; }
#endif
    }
    rec.rec_no = no;
    rec.len = len;
    pv_no = no; pv_seq = rec.seq;                 /* rec is reused by index_set */
    long t = time(0);
    rec.time_lo = (UW)t; rec.time_hi = (UW)((unsigned long)t >> 16 >> 16);
    /* 5: AKSF -> AKSR -> AKRF -> AKRR -> index leaf .. root (AKSI, AKRI) -> AKSD -> ark/rec */
    if (srec_write(sprev, srid) != 0) { hk_have = 0; zero(hk_k, 32); err("the sealed copy was not stored"); return -1; }
    if (hk_have) {
        INT hr = heir_link(no, rec.seq, srid);
        hk_have = 0; zero(hk_k, 32);
        if (hr != 0) { err("the heir's link was not stored (ark.heir.key / ark.heir.head)"); return -1; }
    }
    if (rec_write(len, rid, 1) != 0) { err("a block was not stored"); return -1; }
    if (index_set(no, rid, srid) != 0) { err("the index was not saved"); return -1; }
    say_ver(is_new ? "new" : "set"); P(" id="); phex(rid, 8); P(" sid="); phex(srid, 8); P("\r\n");   /* run_ark_rec.sh local looks for it on the other node */
#ifndef ARK_LIFE_NC_NO_AUTO
    life_auto();                                  /* 4c-4: every version is a sign of life (and moves the head) */
#endif
    ark_post_wrote();                             /* K1: the new index to the peers */
    return 0;
}

static INT hexv(UB c);

/* the version chain from the newest one (head), `skip` versions passed over, the next up
 * to ARK_CHAIN_MAX ids into chain[]: their number, or -1 = a version is missing. `more`
 * = older ones follow */
static INT chain_walk(const U1 head[PFS_ID_LEN], UW skip, INT *more)
{
    U1 sid[PFS_ID_LEN];
    UW m = 0;
    cpy(sid, head, PFS_ID_LEN);
    for (UW i = 0;; i++) {
        if (i >= skip) {
            if (m == ARK_CHAIN_MAX) { *more = 1; return (INT)m; }
            cpy(chain[m++], sid, PFS_ID_LEN);
        }
        if (srec_load(sid) != 0) return -1;
        if (is0(srec.prev)) { *more = 0; return (INT)m; }
        cpy(sid, srec.prev, PFS_ID_LEN);
    }
}

/* `ark rec restore <AKSD id>` (ark-entry.md 5): a node with the same ark.key and no
 * records of its own fetches the sealed index and records from the region, opens them,
 * and writes its plain records and both indexes again (the AKSR/AKSF are reused).
 * Each record is saved when it is done, so a restore that stopped at a missing block
 * goes on from there: the records here must then be the first ones of that index. */
static void restore(const U1 sd[PFS_ID_LEN])
{
    AKS_DPT dp;
    INT d = desc_load();
    if (d < 0) { P("[ark-rec] restore error: ark/rec is not readable\r\n"); return; }
    if (ark_key() != 0) { P("[ark-rec] restore error: no ark key\r\n"); return; }
    if (fetch(sd) != 0) { P("[ark-rec] restore error: the sealed index is not in the region\r\n"); return; }
    if (sblk_get(sd, AKS_DESC_MAGIC, 0, &dp, sizeof dp) != (INT)sizeof dp || dp.fanout < 2
        || dp.fanout > ARK_FANOUT || dp.depth > ARK_DEPTH_MAX) {
        P("[ark-rec] restore cannot open the sealed index (another ark key, or not an AKSD)\r\n"); return;
    }
    UW nver = 0, first = d > 0 ? desc.nrec : 0;
    INT ours = first >= dp.nrec && first;
    for (UW i = 0; i < first && !ours; i++) {
        U1 a[PFS_ID_LEN], b[PFS_ID_LEN];
        if (sfind(dp.root, dp.depth, dp.fanout, i, b) != 0) { P("[ark-rec] restore error: index of record "); pdec(i); P(" missing or cannot open\r\n"); return; }
        ours = sfind(desc.sroot, desc.depth, desc.fanout, i, a) != 0 || !same32(a, b);
    }
    if (ours) { P("[ark-rec] restore error: this node already has records\r\n"); return; }
    if (first == 0) {
        zero(&desc, sizeof desc);
        desc.magic = ARK_DESC_MAGIC; desc.version = ARK_REC_VER; desc.fanout = dp.fanout;
    }
    for (UW i = first; i < dp.nrec; i++) {
        U1 sid[PFS_ID_LEN], prid[PFS_ID_LEN];
        if (sfind(dp.root, dp.depth, dp.fanout, i, sid) != 0) { P("[ark-rec] restore error: index of record "); pdec(i); P(" missing or cannot open\r\n"); return; }
        /* the oldest version first; a chain longer than chain[] in parts */
        UW skip = 0; INT m = 0, more = 1;
        while (more) {
            m = chain_walk(sid, skip, &more);
            if (m < 0) { P("[ark-rec] restore error: a version of record "); pdec(i); P(" is missing\r\n"); return; }
            if (more) skip += ARK_CHAIN_MAX;
        }
        zero(prid, PFS_ID_LEN);
        for (;;) {
            for (UW k = (UW)m; k-- > 0;) {
                INT rr = srec_read(chain[k]);
                if (rr == -2) { P("[ark-rec] restore error: a fragment of record "); pdec(i); P(" is missing\r\n"); return; }
                if (rr != 0 || rec.rec_no != i) { P("[ark-rec] restore cannot open a version of record "); pdec(i); P("\r\n"); return; }
                cpy(rec.prev, prid, PFS_ID_LEN);
                if (rec_write(rec.len, prid, 1) != 0) { P("[ark-rec] restore error: a block was not stored\r\n"); return; }
                nver++;
            }
            if (skip == 0) break;
            skip -= ARK_CHAIN_MAX;
            m = chain_walk(sid, skip, &more);
            if (m < 0) { P("[ark-rec] restore error: a version of record "); pdec(i); P(" is missing\r\n"); return; }
        }
        if (index_set(i, prid, sid) != 0) { P("[ark-rec] restore error: the index was not saved\r\n"); return; }
    }
    P("[ark-rec] restore done nrec="); pdec(desc.nrec); P(" versions="); pdec(nver); P("\r\n");
}

/* `ark rec sync`: announce again every sealed block of the current index (AKSD, AKSI,
 * each version's AKSR and AKSF), one per 700 ms. A burst of writes outruns the peers'
 * want table (pfs_repl: 8 entries, a want that does not fit is dropped and only a new
 * announce brings it back), so a node that wrote much runs this before it may be lost. */
extern UW kdds_pub_fanout(void);
static U1 synced[256][PFS_ID_LEN];
static UW nsynced, nsync_ann, nsync_lost;
/* announce once; when it reached no peer (fanout 0: the peer list was empty for a
 * moment, seen 2026-11-09), wait and announce again, up to 10 times */
static void reann(const U1 id[PFS_ID_LEN])
{
    for (UW t = 0; t < 10; t++) {
        pfs_repl_reannounce(id);
        UW f = kdds_pub_fanout();
        nsync_ann++;
        tk_dly_tsk(700);
        if (f) return;
    }
    nsync_lost++;
}
static void sync_one(const U1 id[PFS_ID_LEN])
{
    for (UW i = 0; i < nsynced; i++) { UW k = 0; while (k < PFS_ID_LEN && synced[i][k] == id[k]) k++; if (k == PFS_ID_LEN) return; }
    if (nsynced < 256) cpy(synced[nsynced++], id, PFS_ID_LEN);
    reann(id);
}
static void cmd_sync(void)
{
    nsynced = 0; nsync_ann = 0; nsync_lost = 0;
    if (desc_load() <= 0 || is0(desc.sdesc) || ark_key() != 0) { P("[ark-rec] sync: nothing sealed\r\n"); return; }
    sync_one(desc.sdesc);
    UW nver = 0;
    for (UW i = 0; i < desc.nrec; i++) {
        /* the index nodes on record i's path, root to leaf */
        U1 cur[PFS_ID_LEN];
        cpy(cur, desc.sroot, PFS_ID_LEN);
        for (UW l = desc.depth; l-- > 0;) {
            sync_one(cur);
            if (snode_get(cur, l, desc.fanout) != 0) { P("[ark-rec] sync: index of record "); pdec(i); P(" not readable\r\n"); return; }
            UW k = sdigit(i, l, desc.fanout);
            if (k >= snode.count) { P("[ark-rec] sync: index of record "); pdec(i); P(" not readable\r\n"); return; }
            cpy(cur, snode.id[k], PFS_ID_LEN);
        }
        for (;;) {                                        /* cur = the newest AKSR */
            if (srec_load(cur) != 0) { P("[ark-rec] sync: a version of record "); pdec(i); P(" is missing\r\n"); return; }
            static U1 fr[AKS_REC_FRAGS][PFS_ID_LEN];          /* not on the shell stack */
            U1 prev[PFS_ID_LEN];
            UW nf = srec.nfrag;
            cpy(fr, srec.frag, nf * PFS_ID_LEN); cpy(prev, srec.prev, PFS_ID_LEN);
            reann(cur);
            for (UW f = 0; f < nf; f++) reann(fr[f]);
            nver++;
            if (is0(prev)) break;
            cpy(cur, prev, PFS_ID_LEN);
        }
    }
    UW nh = 0;                                            /* 4b-1: the heir chain's links */
    U1 hcur[PFS_ID_LEN];
    if (heir_key(0) == 0 && heir_head(hcur) == 1) {
        static AKS_HPT h;
        for (UW g = 0; g < 4096 && !is0(hcur); g++) {
            sync_one(hcur); nh++;
            if (sblk_get_with(heir_priv, hcur, AKS_HEIR_MAGIC, 0, &h, sizeof h) != (INT)sizeof h) break;
            cpy(hcur, h.prev, PFS_ID_LEN);
        }
        zero(&h, sizeof h);
    }
    P("[ark-rec] sync done records="); pdec(desc.nrec); P(" versions="); pdec(nver); P(" heir-links="); pdec(nh); P(" announced="); pdec(nsync_ann); P(" reached-no-peer="); pdec(nsync_lost); P("\r\n");
}

/* `ark rec teach` (ark-entry.md 6, E5): the latest version of every record whose
 * owner consented (learn=yes), bodies in record order joined by "\n", as ONE lesson
 * into cradle's ring (cradle_lesson_ingest: the conscience floor is there). A record
 * that does not fit is skipped whole and counted (full=); under 128 B nothing is
 * given. Only the plain versions on this node (AKR*) are read, never the sealed copies.
 * -DARK_REC_LEARN_ALL (the E5 negative): the consent is not looked at. */
extern int cradle_lesson_ingest(const unsigned char *body, int len);
extern const unsigned char *cradle_window_src(int *len_out);
#define TEACH_CAP 6144                         /* CRADLE_RING_BYTES (student.h) */
#define TEACH_MIN 128                          /* CRADLE_MIN_LIVE (cradle.c)    */
static U1 tbuf[TEACH_CAP];
static U1  taught_h[PFS_ID_LEN];               /* the ring's sha256 right after our teach */
static INT taught = 0;
static UW  taught_no[256], taught_n; static INT taught_over;   /* the records in that lesson */
extern void cradle_lesson_clear(void);
/* E5e: a consent withdrawn while the ring still holds the lesson teach made (same
 * sha256: not replaced by a mesh lesson since) clears the ring. What the weights
 * already learned from it stays (like S1's merged weights). */
/* [st-replay] (research/b-replay.md §5): every ark lesson leaves the replay
 * store first, whatever the ring holds now (a lesson that moved to the store
 * is no longer in the ring). Weak: no store where the student shell is absent. */
extern void cradle_lesson_mark_ark(void);
extern int  student_replay_drop_ark(void) __attribute__((weak));
static void teach_withdraw(UW no)
{
    int rl = 0;
    const unsigned char *ring;
    U1 h[PFS_ID_LEN];
    if (student_replay_drop_ark) {
        int gone = student_replay_drop_ark();
        if (gone > 0) { P("[ark-rec] learn: the replay store dropped "); pdec((UW)gone); P(" ark lesson(s)\r\n"); }
    }
    if (!taught) return;
    if (!taught_over) {                       /* a record not in the lesson: nothing to clear */
        UW k = 0;
        while (k < taught_n && taught_no[k] != no) k++;
        if (k == taught_n) return;
    }
    ring = cradle_window_src(&rl);
    if (!ring || rl <= 0) { taught = 0; return; }
    pfs_id_compute(ring, (UW)rl, h);
    for (UW k = 0; k < PFS_ID_LEN; k++) if (h[k] != taught_h[k]) { taught = 0; return; }
#ifndef ARK_REC_NO_WITHDRAW                    /* E5 negative: the ring keeps it */
    cradle_lesson_clear();
#endif
    taught = 0;
    P("[ark-rec] learn: the lesson ring held consented records; cleared (what the weights already learned stays)\r\n");
}
static void cmd_teach(void)
{
    UW nrec = 0, skipped = 0, full = 0, tl = 0;
    static UW tn[256]; INT tover = 0;
    if (desc_load() <= 0) { P("[ark-rec] teach nothing consented (no records)\r\n"); return; }
    for (UW i = 0; i < desc.nrec; i++) {
        U1 id[PFS_ID_LEN];
        if (index_find(i, id) != 0 || rec_load(id, &rec) != 0) { err("a record is not readable"); return; }
#ifndef ARK_REC_LEARN_ALL
        if (!rec.learn) { skipped++; continue; }
#endif
        if (body_read(&rec) != 0) { err("a fragment is missing or wrong"); return; }
        UW need = rec.len + (tl ? 1u : 0u);
        if (tl + need > TEACH_CAP) { full++; continue; }
        if (tl) tbuf[tl++] = '\n';
        cpy(tbuf + tl, body, rec.len); tl += rec.len;
        nrec++;
        if (nrec <= 256) tn[nrec - 1] = i; else tover = 1;
    }
    if (nrec == 0) { P("[ark-rec] teach nothing consented (skipped="); pdec(skipped); P(")\r\n"); return; }
    if (tl < TEACH_MIN) { P("[ark-rec] teach too short ("); pdec(tl); P(" B < 128): nothing given\r\n"); return; }
    /* one region: else the skipped tick at ingest's end lets cradle_net_task put a
     * mesh lesson in the ring, and that one gets the ark mark and the hash */
    PK_NOSW_ENTER();
    int rc = cradle_lesson_ingest(tbuf, (int)tl);
    int rl = 0;
    const unsigned char *ring = 0;
    U1 h[PFS_ID_LEN];
    zero(h, PFS_ID_LEN);
    if (rc > 0) {
        cradle_lesson_mark_ark();              /* [st-replay]: found again in the store on a withdrawal */
        ring = cradle_window_src(&rl);
        if (ring && rl > 0) pfs_id_compute(ring, (UW)rl, h);
    }
    PK_NOSW_LEAVE();
    if (rc <= 0) { P(rc == 0 ? "[ark-rec] teach deferred (a consolidation batch owns the ring; try again)\r\n"
                             : "[ark-rec] teach refused by the lesson ring (the conscience floor or the size)\r\n"); return; }
    if (ring && rl > 0) {
        cpy(taught_h, h, PFS_ID_LEN); taught = 1; taught_over = tover;
        taught_n = nrec <= 256 ? nrec : 256;
        for (UW k = 0; k < taught_n; k++) taught_no[k] = tn[k];
    }
    P("[ark-rec] teach records="); pdec(nrec); P(" skipped="); pdec(skipped); P(" full="); pdec(full);
    P(" bytes="); pdec(tl); P(" ring="); phex(h, 8); P("\r\n");
}

static void cmd_rec(const UB *a, UW al)
{
    a = skip(a, &al);
    UW n = wordlen(a, al);
    const UB *v = a; a += n; al -= n;
    UW x, y, z;
    if (word_is(v, n, "new") || word_is(v, n, "set")) {
        INT is_new = v[0] == 'n';
        if (num(&a, &al, &x) != 0) { err(is_new ? "usage: ark rec new <kind> <text>" : "usage: ark rec set <no> <text>"); return; }
        a = skip(a, &al);
        cpy(body, a, al);
        put_version(is_new, x, x, al, -1);
    } else if (word_is(v, n, "fill") || word_is(v, n, "setfill")) {
        INT is_new = v[0] == 'f';
        if (num(&a, &al, &x) || num(&a, &al, &y) || num(&a, &al, &z) || y > ARK_REC_BODY) { err("usage: ark rec fill <kind> <len> <seed> | setfill <no> <len> <seed>"); return; }
        fill(y, z);
        put_version(is_new, x, x, y, -1);
    } else if (word_is(v, n, "vis")) {
        if (num(&a, &al, &x) != 0) { err("usage: ark rec vis <no> self|heir|public"); return; }
        a = skip(a, &al); UW m = wordlen(a, al);
        INT vv = word_is(a, m, "self") ? VIS_SELF : word_is(a, m, "heir") ? VIS_HEIR : word_is(a, m, "public") ? VIS_PUBLIC : -1;
        if (vv < 0) { err("usage: ark rec vis <no> self|heir|public"); return; }
        put_version(0, x, 0, 0, vv);
    } else if (word_is(v, n, "learn")) {        /* E5: the learning consent, a new version */
        if (num(&a, &al, &x) != 0) { err("usage: ark rec learn <no> yes|no"); return; }
        a = skip(a, &al); UW m = wordlen(a, al);
        INT lv = word_is(a, m, "yes") ? 1 : word_is(a, m, "no") ? 0 : -1;
        if (lv < 0) { err("usage: ark rec learn <no> yes|no"); return; }
#ifdef ARK_REC_LEARN_NOVER                   /* E5 negative: no version is written */
        P("[ark-rec] learn no="); pdec(x); P(lv ? " yes" : " no"); P(" (not kept)\r\n");
#else
        pv_learn = lv;
        put_version(0, x, 0, 0, -1);
        pv_learn = -1;
        if (!lv) teach_withdraw(x);
#endif
    } else if (word_is(v, n, "teach")) {
        cmd_teach();
    } else if (word_is(v, n, "get") || word_is(v, n, "sum")) {
        INT get = v[0] == 'g';
        if (num(&a, &al, &x) != 0) { err("usage: ark rec get|sum <no> [@seq]"); return; }
        y = 0; a = skip(a, &al);
        if (al && a[0] == '@') { a++; al--; if (num(&a, &al, &y) != 0) { err("bad @seq"); return; } }
        if (desc_load() <= 0 || rec_find(x, y) != 0) { P("[ark-rec] "); P(get ? "get" : "sum"); P(" no="); pdec(x); P(" not found\r\n"); return; }
        if (body_read(&rec) != 0) { err("a fragment is missing or wrong"); return; }
        if (get) {
            say_ver("get"); P(" : ");
            char c[2]; c[1] = 0;
            for (UW i = 0; i < rec.len && i < 96; i++) { c[0] = (body[i] >= 32 && body[i] < 127) ? (char)body[i] : '.'; P(c); }
        } else {
            U1 h[PFS_ID_LEN];
            pfs_id_compute(body, rec.len, h);
            P("[ark-rec] sum no="); pdec(rec.rec_no); P(" seq="); pdec(rec.seq); P(" len="); pdec(rec.len);
            P(" sha256="); phex(h, PFS_ID_LEN);
        }
        P("\r\n");
    } else if (word_is(v, n, "log")) {
        if (num(&a, &al, &x) != 0) { err("usage: ark rec log <no>"); return; }
        U1 id[PFS_ID_LEN];
        if (desc_load() <= 0 || index_find(x, id) != 0 || rec_load(id, &rec) != 0) { P("[ark-rec] log no="); pdec(x); P(" not found\r\n"); return; }
        for (;;) {
            say_ver("log"); P(" id="); phex(id, PFS_ID_LEN); P("\r\n");   /* the full id: run_ark_mix.sh X2 */
            if (is0(rec.prev)) break;
            cpy(id, rec.prev, PFS_ID_LEN);
            if (rec_load(id, &rec) != 0) { err("a previous version is missing"); break; }
        }
    } else if (word_is(v, n, "ls")) {
        INT d = desc_load();
        if (d < 0) { err("ark/rec is not readable"); return; }
        P("[ark-rec] index nrec="); pdec(desc.nrec); P(" depth="); pdec(desc.depth); P(" fanout="); pdec(desc.fanout);
        if (!is0(desc.sdesc)) { P(" sealed="); phex(desc.sdesc, PFS_ID_LEN); }
        P("\r\n");
        for (UW i = 0; i < desc.nrec; i++) {
            if (rec_find(i, 0) != 0) { P("[ark-rec]   no="); pdec(i); P(" missing\r\n"); continue; }
            P("[ark-rec]   no="); pdec(i); P(" seq="); pdec(rec.seq); P(" vis="); P(visname(rec.vis)); P(" len="); pdec(rec.len); P("\r\n");
        }
    } else if (word_is(v, n, "sget") || word_is(v, n, "keys")) {
        INT keys = v[0] == 'k';
        if (num(&a, &al, &x) != 0) { err("usage: ark rec sget <no> [@seq] | keys <no>"); return; }
        y = 0; a = skip(a, &al);
        if (al && a[0] == '@') { a++; al--; if (num(&a, &al, &y) != 0) { err("bad @seq"); return; } }
        U1 sid[PFS_ID_LEN];
        if (desc_load() <= 0 || ark_key() != 0 || sfind(desc.sroot, desc.depth, desc.fanout, x, sid) != 0) {
            P("[ark-rec] "); P(keys ? "keys" : "sget"); P(" no="); pdec(x); P(" cannot open\r\n"); return;
        }
        for (;;) {
            if (keys) {
                U1 fp[PFS_ID_LEN];
                if (srec_fp(sid, fp) != 0) { P("[ark-rec] keys no="); pdec(x); P(" cannot open\r\n"); return; }
                P("[ark-rec] key no="); pdec(x); P(" seq="); pdec(srec.seq); P(" fp="); phex(fp, 8); P("\r\n");
            } else {
                if (srec_load(sid) != 0) { P("[ark-rec] sget no="); pdec(x); P(" cannot open\r\n"); return; }
                if (y == 0 || srec.seq == y) {
                    if (srec_read(sid) != 0) { P("[ark-rec] sget no="); pdec(x); P(" cannot open\r\n"); return; }
                    U1 h[PFS_ID_LEN];
                    pfs_id_compute(body, rec.len, h);
                    P("[ark-rec] sget no="); pdec(rec.rec_no); P(" seq="); pdec(rec.seq); P(" len="); pdec(rec.len);
                    P(" sha256="); phex(h, PFS_ID_LEN); P("\r\n");
                    return;
                }
                if (srec.seq < y) { P("[ark-rec] sget no="); pdec(x); P(" not found\r\n"); return; }
            }
            if (is0(srec.prev)) break;
            cpy(sid, srec.prev, PFS_ID_LEN);
        }
        if (!keys) { P("[ark-rec] sget no="); pdec(x); P(" not found\r\n"); }
    } else if (word_is(v, n, "sync")) {
        cmd_sync();
    } else if (word_is(v, n, "restore")) {
        a = skip(a, &al);
        U1 sd[PFS_ID_LEN];
        UW nr = 0;
        if (wordlen(a, al) == 0) {                       /* K1: the newest signpost given back */
            if (!ark_post_heard(0, sd, &nr)) { P("[ark-rec] restore error: no index known (ark key back first, or give the sealed= id)\r\n"); return; }
            P("[ark-rec] restore from a signpost: nrec="); pdec(nr); P(" sealed="); phex(sd, 8); P("\r\n");
            restore(sd);
            /* another device's, say one that wrote before it restored: nothing is lost unseen */
            for (UW i = 1; ark_post_heard(i, sd, &nr); i++) {
                P("[ark-rec] also heard of: nrec="); pdec(nr); P(" (on a device without records: ark rec restore "); phex(sd, PFS_ID_LEN); P(")\r\n");
            }
            return;
        }
        if (wordlen(a, al) != 64) { err("usage: ark rec restore [64 hex: the sealed= id]"); return; }
        for (UW i = 0; i < PFS_ID_LEN; i++) {
            INT h = hexv(a[2 * i]), l = hexv(a[2 * i + 1]);
            if (h < 0 || l < 0) { err("usage: ark rec restore [64 hex: the sealed= id]"); return; }
            sd[i] = (U1)(h * 16 + l);
        }
        restore(sd);
    } else {
        err("usage: ark rec new|fill|set|setfill|vis|learn|teach|get|sum|log|ls|sget|keys|sync|restore");
    }
}

/* ---- heir (2.7: the public key in ark/heir, the identity is not checked) ---- */
static U1 heir[33];
struct heir_seq { UW seq; };
static void heir_cb(void *ctx, const char *name, UW seq, pk_node_t o)
{
    (void)o;
    const char *w = "ark/heir"; UW i = 0;
    while (w[i] && name[i] == w[i]) i++;
    if (!w[i] && !name[i]) ((struct heir_seq *)ctx)->seq = seq;
}
static INT hexv(UB c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* ---- 4b-2 (ark-handover.md §8), second slice: deposit the heir key ------------
 * `ark heir deposit`: the heir key's secret split (ark_depo.c) over the peers pinned
 * by `ark peer` (ark.pins), each AKSS block put in p-fs and announced (it starts with
 * "AKS", not "AKR": it replicates), the record in the node-local file ark.heir.depo
 * (not replicated). `ark heir depo`: the record and stale=0|1 (the heir key now is
 * not the one deposited: deposit again, H5). No automatic deposit (peers are needed;
 * the weekly re-share is 4d). Test builds (-DARK_DEPO_TEST_HOOK) add `custody <id>`
 * (open the block addressed to this node and print its share), `share <x> <hex>` (pool
 * one share) and `join` (the pooled shares back to the heir public key): never in a shipped build (a share in the clear). */
#define DEPO_FILE  "ark.heir.depo"
#define DEPO_MAGIC 0x50444B41u                      /* "AKDP" */
typedef struct {                                   /* node-local, never sent */
    UW magic;
    arkd_deposit rec;
    U1 id[ARKR_N_MAX][PFS_ID_LEN];
} AK_DEPO;
static AK_DEPO depo;

/* 1 = a record, 0 = none, -1 = unreadable */
static INT depo_load(void)
{
    INT n = pfs_dur_read(DEPO_FILE, &depo, sizeof depo);
    if (n == (INT)sizeof depo && depo.magic == DEPO_MAGIC) return 1;
    zero(&depo, sizeof depo);
    return (n >= 0 || pfs_dur_exists(DEPO_FILE)) ? -1 : 0;
}

/* ARK-ROTATE-HEAD: the head of the chain sealed to the deposited key (depo loaded).
 * After `ark heir rotate` by hand and before depositing again, ark.heir.head is the
 * NEW key's chain, which the old key's shares do not open; the rotate kept the old
 * head in ark.heir.dhead (heir_pub 32 | head 32). Unknown: zero (the heir reads none).
 * -DARK_ROT_NC_NEW_HEAD: always ark.heir.head (R8 red). */
#define DHEAD_FILE "ark.heir.dhead"
static void depo_head(U1 out[PFS_ID_LEN])
{
    zero(out, PFS_ID_LEN);
#ifndef ARK_ROT_NC_NEW_HEAD
    if (heir_key(0) != 0 || !same32(depo.rec.heir_pub, heir_pub)) {
        U1 b[2 * PFS_ID_LEN + 1];
        if (pfs_dur_read(DHEAD_FILE, b, sizeof b) == 2 * PFS_ID_LEN && same32(depo.rec.heir_pub, b))
            cpy(out, b + PFS_ID_LEN, PFS_ID_LEN);
        return;
    }
#endif
    if (heir_head(out) < 0) zero(out, PFS_ID_LEN);
}

static INT cust_send(void)
{
    U1 hd[PFS_ID_LEN];
    depo_head(hd);
    return ark_cust_send((const U1 (*)[32])depo.id, depo.rec.node, depo.rec.n, depo.rec.heir_pub, depo.rec.epoch, hd, P);
}

static INT peer_alive(UW node)
{
#if !defined(DNODE_ROWS_IN_SLOTS)
    if (node >= DNODE_MAX) return 0;
#endif
    return dnode_state((pk_node_t)node) == DNODE_ALIVE;
}

/* ARK-RESPLIT-PICKED: the devices the person picked on the page, kept beside the deposit
 * in the node-local file ark.heir.pick (never sent). Every deposit that succeeds writes
 * its limit there (the page: the picked ones; the typed `ark heir deposit`: none = every
 * pinned peer, as before). The weekly check splits again only over the picked ones that
 * are pinned and running; fewer than 3: it refuses and sets "repick" (the page asks the
 * person to pick again). No file: no limit (deposits made before this). */
#define PICK_FILE  "ark.heir.pick"
#define PICK_MAGIC 0x4B504B41u                      /* "AKPK" */
typedef struct { UW magic, n, repick; UW node[ARKR_N_MAX]; } AK_PICK;
static AK_PICK pick;
/* 1 = a record (n = 0: no limit), 0 = none, -1 = unreadable */
static INT pick_load(void)
{
    INT n = pfs_dur_read(PICK_FILE, &pick, sizeof pick);
    if (n == (INT)sizeof pick && pick.magic == PICK_MAGIC && pick.n <= ARKR_N_MAX) return 1;
    zero(&pick, sizeof pick);
    return (n >= 0 || pfs_dur_exists(PICK_FILE)) ? -1 : 0;
}
static INT pick_put(const UW *only, INT nonly, UW repick)
{
    static AK_PICK p;
    zero(&p, sizeof p);
    p.magic = PICK_MAGIC; p.repick = repick;
    for (INT i = 0; only && i < nonly && i < ARKR_N_MAX; i++) p.node[p.n++] = only[i];
    if (pfs_dur_write(PICK_FILE, &p, sizeof p) != 0) { P("[ark-depo] error: ark.heir.pick not written\r\n"); return -1; }
    pick = p;
    return 0;
}

/* alive_only (4d-2): only the pinned peers SWIM holds ALIVE now; only[0..nonly) (4e, the
 * page): only these, the ones the person picked (0 = no such limit) */
static INT depo_deposit_from(INT alive_only, const UW *only, INT nonly)
{
    if (heir_key(1) != 0) { P("[ark-depo] error: no heir key (PKERNEL_PFS_DIR? ark.heir.key unreadable)\r\n"); return -1; }
    static UW nodes[ARKP_PIN_MAX];
    static U1 keys[ARKP_PIN_MAX][32];
    static arkd_peer pe[ARKP_PIN_MAX];
    INT mp = ark_peer_pinned(nodes, keys, ARKP_PIN_MAX), m = 0;
    for (INT i = 0; i < mp; i++) {
#ifndef ARK_RCK_NC_DEPO_ALL
        if (alive_only && !peer_alive(nodes[i])) continue;
#else
        (void)alive_only;
#endif
#ifndef ARK_GIVE_NC_ALL_PINNED
        INT in = only == 0;
        for (INT j = 0; !in && j < nonly; j++) in = only[j] == nodes[i];
        if (!in) continue;
#else
        (void)only; (void)nonly;
#endif
        pe[m].node = (uint16_t)nodes[i]; cpy(pe[m].pub, keys[i], 32); m++;
    }
    int cl = arkd_coef_len(pe, m);
    if (cl == 0) { P("[ark-depo] refused: "); pdec((UW)m); P(" pinned peer(s), need 3 (ark peer ask <node>)\r\n"); return -1; }
    INT had = depo_load();
    if (had < 0) { P("[ark-depo] error: ark.heir.depo unreadable (not replaced)\r\n"); return -1; }
    UW epoch = had == 1 ? depo.rec.epoch + 1 : 1;
    U1 coef[ARKD_COEF_MAX];
    for (int o = 0; o < cl; o += 32) {                  /* getrandom, 32 bytes per box */
        arkc_box b;
        if (arkc_box_new(&b) != 0) { zero(coef, sizeof coef); P("[ark-depo] error: no randomness\r\n"); return -1; }
        cpy(coef + o, b.k, 32); arkc_box_wipe(&b);
    }
    static U1 blk[ARKR_N_MAX][ARKD_BLK_LEN];
    arkd_deposit rec;
    int r = arkd_make(heir_priv, pe, m, epoch, coef, cl, blk, &rec);
    zero(coef, sizeof coef);
    if (r <= 0) { P("[ark-depo] error: the split failed\r\n"); return -1; }
    static AK_DEPO nd;
    zero(&nd, sizeof nd);
    nd.magic = DEPO_MAGIC; nd.rec = rec;
    for (int i = 0; i < r; i++)
        if (pfs_repl_put(blk[i], ARKD_BLK_LEN, nd.id[i]) != PFS_OK) { P("[ark-depo] error: a block was not stored\r\n"); return -1; }
    if (pfs_dur_write(DEPO_FILE, &nd, sizeof nd) != 0) { P("[ark-depo] error: ark.heir.depo not written\r\n"); return -1; }
    depo = nd;
    (void)pick_put(only, only ? nonly : 0, 0);         /* ARK-RESPLIT-PICKED: this deposit's limit */
    P("[ark-depo] deposited n="); pdec((UW)rec.n); P(" k="); pdec((UW)rec.k); P(" epoch="); pdec(rec.epoch);
    P(" heir="); phex(rec.heir_pub, 8); P("\r\n");
    for (int i = 0; i < r; i++) {
        P("[ark-depo] block x="); pdec((UW)(i + 1)); P(" node="); pdec(rec.node[i]); P(" id="); phex(nd.id[i], PFS_ID_LEN); P("\r\n");
        reann(nd.id[i]);
    }
    (void)cust_send();                                  /* 4c-3a (depo = nd: the current key) */
    return 0;
}
static void depo_deposit(void) { (void)depo_deposit_from(0, 0, 0); }

/* 4c-3a: `ark heir life` sends the sign of life again to the deposit's custodians */
static void depo_life(void)
{
    INT h = depo_load();
    if (h != 1) { P(h == 0 ? "[ark-life] not sent: nothing deposited (ark heir deposit)\r\n" : "[ark-life] not sent: ark.heir.depo unreadable\r\n"); return; }
    (void)cust_send();
}

/* 4c-4: after every record version, the same note goes out by itself when something
 * is deposited (silent when nothing is: a node without heirs writes as before). The
 * custodians then drop a pending offer (the owner is alive, H3) and the heir's next
 * release carries the newest head of the AKSH chain (4c-3c's limit). */
static void life_auto(void)
{
    if (depo_load() != 1) return;
    (void)cust_send();
}

static void depo_status(void)
{
    INT h = depo_load();
    INT hk = heir_key(0) == 0;
    if (h < 0) { P("[ark-depo] depo unreadable\r\n"); return; }
    if (h == 0) { P("[ark-depo] depo none stale=1\r\n"); return; }
    INT st = hk ? arkd_stale(&depo.rec, heir_pub) : 1;
    P("[ark-depo] depo n="); pdec((UW)depo.rec.n); P(" k="); pdec((UW)depo.rec.k); P(" epoch="); pdec(depo.rec.epoch);
    P(" heir="); phex(depo.rec.heir_pub, 8); P(" stale="); pdec((UW)st); P("\r\n");
}

#ifdef ARK_DEPO_TEST_HOOK
static INT hex_in(const UB *a, UW al, U1 *out, UW len)
{
    if (wordlen(a, al) != 2 * len) return -1;
    for (UW i = 0; i < len; i++) {
        INT h = hexv(a[2 * i]), l = hexv(a[2 * i + 1]);
        if (h < 0 || l < 0) return -1;
        out[i] = (U1)(h * 16 + l);
    }
    return 0;
}

static void depo_custody(const UB *a, UW al)
{
    U1 id[PFS_ID_LEN];
    a = skip(a, &al);
    if (hex_in(a, al, id, PFS_ID_LEN) != 0) { P("[ark-depo] usage: ark heir custody <64 hex>\r\n"); return; }
    if (ark_key() != 0) { P("[ark-depo] custody: no ark key\r\n"); return; }
    if (fetch(id) != 0) { P("[ark-depo] custody: block missing\r\n"); return; }
    static U1 b[ARKD_BLK_LEN];
    INT n = pfs_get(id, b, sizeof b);
    U1 sh[32], hp[32];
    int x = 0, k = 0;
    if (n != (INT)ARKD_BLK_LEN || arkd_open(b, (uint16_t)drpc_my_node, ark_priv, sh, &x, &k, hp) != ARKD_OK) {
        P("[ark-depo] custody: cannot open (not addressed to this node or not its key)\r\n"); return;
    }
    P("[ark-depo] custody x="); pdec((UW)x); P(" k="); pdec((UW)k); P(" heir="); phex(hp, 8);
    P(" share="); phex(sh, 32); P("\r\n");
    zero(sh, sizeof sh);
}

/* The shell line is ~128 bytes, so two shares do not fit on one line: `share <x> <64 hex>`
 * adds one share to a pool, `join` combines the pool and empties it. */
static U1 g_jx[ARKR_N_MAX], g_jsh[ARKR_N_MAX][32];
static int g_jm;

static void depo_share(const UB *a, UW al)
{
    a = skip(a, &al);
    UW n = wordlen(a, al);
    if (g_jm >= ARKR_N_MAX || n != 1 || a[0] < '1' || a[0] > '5') { P("[ark-depo] usage: ark heir share <x> <64 hex>\r\n"); return; }
    U1 x = (U1)(a[0] - '0'); a += 1; al -= 1;
    a = skip(a, &al);
    if (hex_in(a, al, g_jsh[g_jm], 32) != 0) { P("[ark-depo] usage: ark heir share <x> <64 hex>\r\n"); return; }
    g_jx[g_jm++] = x;
    P("[ark-depo] share pooled="); pdec((UW)g_jm); P("\r\n");
}

static void depo_join(void)
{
    const uint8_t *ps[ARKR_N_MAX];
    int m = g_jm;
    for (int i = 0; i < m; i++) ps[i] = g_jsh[i];
    U1 sk[32], pk[32];
    int rc = (m < 1) ? -1 : ark_shamir_combine(g_jx, ps, m, 32, sk);
    g_jm = 0;
    if (rc != ARKS_OK) { P("[ark-depo] join: error\r\n"); zero(g_jsh, sizeof g_jsh); return; }
    arkc_x25519_base(pk, sk);
    P("[ark-depo] join shares="); pdec((UW)m); P(" heir="); phex(pk, 32); P("\r\n");
    zero(sk, sizeof sk); zero(g_jsh, sizeof g_jsh);
}
#endif

/* walk the AKSH chain from id with the heir key priv (`restore`, and 4c-3c's
 * `recover` with the key the shares gave back) */
static void heir_walk(const U1 priv[32], U1 id[PFS_ID_LEN])
{
    static AKS_HPT h;
    UW got = 0;
    for (UW g = 0; g < 4096 && !is0(id); g++) {
        if (sblk_get_with(priv, id, AKS_HEIR_MAGIC, 0, &h, sizeof h) != (INT)sizeof h) {
            P("[ark-heir] restore error: link "); phex(id, 8); P(" missing or cannot open\r\n"); zero(&h, sizeof h); return;
        }
        INT rr = srec_read_key(h.srid, h.k);
        if (rr != 0 || rec.rec_no != h.rec_no || rec.seq != h.seq) {
            P("[ark-heir] restore error: the version of link "); phex(id, 8); P(rr == -2 ? " is missing\r\n" : " does not open or match\r\n");
            zero(&h, sizeof h); zero(body, sizeof body); return;
        }
        U1 sh[PFS_ID_LEN];
        pfs_id_compute(body, rec.len, sh);
        P("[ark-heir] got no="); pdec(rec.rec_no); P(" seq="); pdec(rec.seq); P(" len="); pdec(rec.len);
        P(" sha256="); phex(sh, PFS_ID_LEN); P(" vis="); P(visname(rec.vis)); P("\r\n");
        zero(body, rec.len);
        cpy(id, h.prev, PFS_ID_LEN);
        got++;
    }
    zero(&h, sizeof h);
    P("[ark-heir] restore done versions="); pdec(got); P("\r\n");
}

/* 4d-1 (ark-handover.md §8): `ark heir rotate` takes a NEW heir key (H5: the old
 * shares never read what is written after it) and starts a new AKSH chain that links
 * the newest heir/public version of every record again (the box key comes from the
 * AKSR with ark.key). Older versions stay on the old chain (the old key reads them).
 * The deposit is then stale: `ark heir deposit` splits the new key (4d-2 does it by
 * itself). Only on the owner's node: needs ark.key. */
static INT heir_rotate(void)
{
#ifdef ARK_REC_INDEX_LOCAL
    P("[ark-heir] rotate error: the index does not leave this node (ARK_REC_INDEX_LOCAL)\r\n");
    return -1;
#else
    if (ark_key() != 0) { P("[ark-heir] rotate error: no ark key\r\n"); return -1; }
    INT d = desc_load();
    if (d < 0) { P("[ark-heir] rotate error: ark/rec is not readable\r\n"); return -1; }
    if (heir_key(1) != 0) { P("[ark-heir] rotate error: ark.heir.key unreadable (not replaced)\r\n"); return -1; }
    INT dl = depo_load();                                  /* ARK-ROTATE-HEAD: the deposited key's head */
    if (dl < 0) { P("[ark-heir] rotate error: ark.heir.depo unreadable\r\n"); return -1; }
    if (dl == 1 && same32(depo.rec.heir_pub, heir_pub)) {  /* a second rotate keeps the first one's */
        U1 dh[2 * PFS_ID_LEN];
        cpy(dh, heir_pub, PFS_ID_LEN);
        if (heir_head(dh + PFS_ID_LEN) < 0 || pfs_dur_write(DHEAD_FILE, dh, sizeof dh) != 0) {
            P("[ark-heir] rotate error: ark.heir.dhead not written (not rotated)\r\n"); return -1;
        }
    }
#ifndef ARK_HEIR_NC_KEEP_KEY
    arkc_box b;
    if (arkc_box_new(&b) != 0) { P("[ark-heir] rotate error: no randomness\r\n"); return -1; }
    if (pfs_dur_write("ark.heir.key", b.k, 32) != 0) { arkc_box_wipe(&b); P("[ark-heir] rotate error: ark.heir.key not written\r\n"); return -1; }
    cpy(heir_priv, b.k, 32);
    arkc_box_wipe(&b);
    arkc_x25519_base(heir_pub, heir_priv);
#endif
    U1 z[PFS_ID_LEN];
    zero(z, PFS_ID_LEN);
    if (pfs_dur_write("ark.heir.head", z, PFS_ID_LEN) != 0) { P("[ark-heir] rotate error: ark.heir.head not written\r\n"); return -1; }
    UW re = 0;
#ifndef ARK_HEIR_NC_NO_REWRAP
    for (UW no = 0; d > 0 && no < desc.nrec; no++) {
        U1 srid[PFS_ID_LEN];
        if (sfind(desc.sroot, desc.depth, desc.fanout, no, srid) != 0 || srec_read(srid) != 0) {
            P("[ark-heir] rotate error: record "); pdec(no); P(" does not open (the new chain stops here)\r\n"); return -1;
        }
        UW seq = rec.seq; INT self = rec.vis == VIS_SELF;
        zero(body, rec.len);
        if (self) continue;
        arkc_box kb;
        if (arkc_box_unwrap(&kb, ark_priv, srec.wrap) != 0) { P("[ark-heir] rotate error: a box key\r\n"); return -1; }
        cpy(hk_k, kb.k, 32);
        arkc_box_wipe(&kb);
        INT r = heir_link(no, seq, srid);
        zero(hk_k, 32);
        if (r != 0) { P("[ark-heir] rotate error: a link was not stored\r\n"); return -1; }
        re++;
    }
#endif
    P("[ark-heir] rotated key "); phex(heir_pub, 8); P(" relinked="); pdec(re);
    P(depo_load() == 1 ? " (the deposit is stale: ark heir deposit)\r\n" : "\r\n");
    return 0;
#endif
}

/* 4d-2: `ark heir check` counts the custodians of the deposit SWIM holds ALIVE; when
 * fewer than k+1 are (arkr_need, H5) it rotates the heir key and deposits again over
 * the pinned peers that are alive now (fewer than 3: refused, the old deposit stays) */
/* 4d-3 (ark-handover.md): the time of the last check (any check, typed or not), in the
 * node-local file ark.heir.ckat; the custody task (ark_cust.c) runs ark_rec_tick every
 * minute and checks by itself when a week has passed since it.
 * -DARK_WK_NC_EVERY: checks on every tick (Q4 red). */
#define CKAT_FILE "ark.heir.ckat"
#define CK_WEEK_S (7u * 86400u)
#define CK_HOLD_S 600u
static void ckat_put(uint64_t t)
{
    U1 b[8];
    for (INT i = 0; i < 8; i++) b[i] = (U1)(t >> (8 * i));
    if (pfs_dur_write(CKAT_FILE, b, 8) != 0) P("[ark-depo] error: ark.heir.ckat not written\r\n");
}
static INT ckat_get(uint64_t *t)
{
    U1 b[9];
    if (pfs_dur_read(CKAT_FILE, b, sizeof b) != 8) return -1;
    *t = 0;
    for (INT i = 0; i < 8; i++) *t |= (uint64_t)b[i] << (8 * i);
    return 0;
}

/* the custodians of the deposit (depo loaded) SWIM holds ALIVE now */
static INT depo_alive(void)
{
    INT alive = 0;
    for (INT i = 0; i < depo.rec.n; i++) {
#ifdef ARK_RCK_NC_COUNT_PINNED
        alive++;
#else
        if (peer_alive(depo.rec.node[i])) alive++;
#endif
    }
    return alive;
}

static void depo_check(void)
{
    INT h = depo_load();
    if (h != 1) { P(h == 0 ? "[ark-depo] check: nothing deposited\r\n" : "[ark-depo] check: ark.heir.depo unreadable\r\n"); return; }
    ckat_put(ark_cust_now_s());
    INT alive = depo_alive();
    INT need = arkr_need(alive, depo.rec.k) == 1;
    P("[ark-depo] check alive="); pdec((UW)alive); P(" of n="); pdec((UW)depo.rec.n); P(" k="); pdec((UW)depo.rec.k);
    P(" epoch="); pdec(depo.rec.epoch); P(" need="); pdec((UW)need); P("\r\n");
    /* the heir key was replaced but its deposit failed (or `ark heir rotate` by hand and
     * no deposit since): the heir cannot read what is written now. Rotated again, not
     * only split: heir_rotate writes the key before the records are linked to it, so a
     * rotate that stopped in the middle left a short chain under the new key */
    INT stale = heir_key(0) == 0 && arkd_stale(&depo.rec, heir_pub);
    if (!need && !stale) return;
    UW pm[ARKP_PIN_MAX]; static U1 pk[ARKP_PIN_MAX][32];
    INT mp = ark_peer_pinned(pm, pk, ARKP_PIN_MAX), up = 0;
    INT pl = pick_load();                               /* ARK-RESPLIT-PICKED */
#ifdef ARK_PICK_NC_ALL_PINNED   /* NEGATIVE: the picks forgotten, every pinned peer alive (G6 G7 red) */
    pl = 0;
#endif
    if (pl < 0) { P("[ark-depo] check: ark.heir.pick unreadable: not split again\r\n"); return; }
    INT lim = pl == 1 && pick.n > 0;
    if (lim) {
        for (UW j = 0; j < pick.n; j++) {
            INT pinned = 0;
            for (INT i = 0; i < mp && !pinned; i++) pinned = pm[i] == pick.node[j];
            if (pinned && peer_alive(pick.node[j])) up++;
        }
        if (up < 3) {
            P("[ark-depo] check: "); pdec((UW)up); P(" picked device(s) alive, need 3: pick again\r\n");
            if (!pick.repick) { static AK_PICK q; q = pick; (void)pick_put(q.node, (INT)q.n, 1); }
            return;
        }
    } else {
        for (INT i = 0; i < mp; i++) if (peer_alive(pm[i])) up++;
        if (up < 3) { P("[ark-depo] check: "); pdec((UW)up); P(" pinned peer(s) alive, need 3: not split again\r\n"); return; }
    }
#ifndef ARK_RCK_NC_NO_ROTATE
    if (heir_rotate() != 0) return;
#endif
    if (lim) { static AK_PICK q; q = pick; (void)depo_deposit_from(1, q.node, (INT)q.n); }
    else (void)depo_deposit_from(1, 0, 0);
}

static void cmd_heir(const UB *a, UW al)
{
    a = skip(a, &al);
    UW n = wordlen(a, al);
    const UB *v = a; a += n; al -= n;
    if (word_is(v, n, "set") || word_is(v, n, "clear")) {
        zero(heir, sizeof heir);
        if (v[0] == 's') {
            a = skip(a, &al);
            if (wordlen(a, al) != 64) { P("[ark-heir] usage: ark heir set <64 hex>\r\n"); return; }
            for (UW i = 0; i < 32; i++) {
                INT h = hexv(a[2 * i]), l = hexv(a[2 * i + 1]);
                if (h < 0 || l < 0) { P("[ark-heir] usage: ark heir set <64 hex>\r\n"); return; }
                heir[1 + i] = (U1)(h * 16 + l);
            }
            heir[0] = 1;
        }
        if (pfs_dag_save((const UB *)"ark/heir", 8, heir, sizeof heir) != PFS_OK) { P("[ark-heir] error: not saved\r\n"); return; }
        P(heir[0] ? "[ark-heir] set " : "[ark-heir] cleared"); if (heir[0]) phex(heir + 1, 4); P("\r\n");
#ifndef ARK_CUST_NC_CLEAR_SILENT
        life_auto();                              /* 4c-5: a new heir list, or none, reaches the custodians */
#endif
    } else if (word_is(v, n, "log") || n == 0) {
        struct heir_seq hs = { 0 };
        (void)pfs_dag_foreach_ref(heir_cb, &hs);
        if (hs.seq == 0) { P("[ark-heir] none\r\n"); return; }
        UW from = n == 0 ? hs.seq : 1;
        for (UW s = from; s <= hs.seq; s++) {
            P("[ark-heir] seq="); pdec(s);
            if (pfs_dag_read_at((const UB *)"ark/heir", 8, s, heir, sizeof heir) != (INT)sizeof heir) P(" not readable");
            else if (heir[0]) { P(" set "); phex(heir + 1, 4); }
            else P(" cleared");
            P("\r\n");
        }
    } else if (word_is(v, n, "key")) {                   /* 4b-1 */
        if (heir_key(1) != 0) { P("[ark-heir] key: none (PKERNEL_PFS_DIR? an unreadable ark.heir.key is never replaced)\r\n"); return; }
        P("[ark-heir] key "); phex(heir_pub, 32); P("\r\n");
    } else if (word_is(v, n, "head")) {
        U1 hd[PFS_ID_LEN];
        INT h = heir_head(hd);
        if (h == 1) { P("[ark-heir] head "); phex(hd, PFS_ID_LEN); P("\r\n"); }
        else P(h == 0 ? "[ark-heir] head none\r\n" : "[ark-heir] head unreadable\r\n");
    } else if (word_is(v, n, "restore") || word_is(v, n, "tryself")) {
        INT rs = v[0] == 'r';
        const char *vn = rs ? "restore" : "tryself";
        U1 id[PFS_ID_LEN];
        a = skip(a, &al);
        INT okhex = wordlen(a, al) == 2 * PFS_ID_LEN;
        for (UW i = 0; okhex && i < PFS_ID_LEN; i++) {
            INT hh = hexv(a[2 * i]), ll = hexv(a[2 * i + 1]);
            if (hh < 0 || ll < 0) okhex = 0; else id[i] = (U1)(hh * 16 + ll);
        }
        if (!okhex) { P("[ark-heir] "); P(vn); P(" error: usage ark heir "); P(vn); P(" <64 hex>\r\n"); return; }
        if (heir_key(0) != 0) { P("[ark-heir] "); P(vn); P(" error: no ark.heir.key on this node\r\n"); return; }
        if (!rs) {                                        /* the sealed index of ark.key: must not open */
            static AKS_DPT dd;
            INT g = sblk_get_with(heir_priv, id, AKS_DESC_MAGIC, 0, &dd, sizeof dd);
            if (g < 0) P("[ark-heir] tryself: cannot open (the heir key does not open what is sealed to ark.key)\r\n");
            else { P("[ark-heir] tryself: OPENED the sealed index, nrec="); pdec(dd.nrec); P("\r\n"); }
            zero(&dd, sizeof dd);
            return;
        }
        heir_walk(heir_priv, id);
    } else if (word_is(v, n, "rotate")) {                /* 4d-1 */
        (void)heir_rotate();
    } else if (word_is(v, n, "check")) {               /* 4d-2 */
        depo_check();
    } else if (word_is(v, n, "deposit")) {               /* 4b-2 */
        depo_deposit();
    } else if (word_is(v, n, "depo")) {
        depo_status();
    } else if (word_is(v, n, "life")) {                  /* 4c-3a */
        depo_life();
    } else if (word_is(v, n, "kept")) {
        ark_cust_list(P);
    } else if (word_is(v, n, "claim")) {                 /* 4c-3b */
        UW o, nd;
        if (num(&a, &al, &o) != 0 || num(&a, &al, &nd) != 0) { P("[ark-claim] usage: ark heir claim <owner> <custodian>\r\n"); return; }
        /* the records are held by this verb already (rec_take): read the key here, not
         * through ark_rec_pub_try (busy); a claim never makes an ark.key */
        if (!pfs_dur_exists("ark.key") || ark_key() != 0) { P("[ark-claim] no ark key on this node (it is the heir's key)\r\n"); return; }
        ark_cust_claim(o, nd, ark_pub, P);
    } else if (word_is(v, n, "recover")) {
        UW o;
        if (num(&a, &al, &o) != 0) { P("[ark-claim] usage: ark heir recover <owner>\r\n"); return; }
        U1 sk[32], hd[PFS_ID_LEN];
        if (ark_cust_recover(o, sk, hd, P)) {             /* 4c-3c: read with the key given back */
            if (is0(hd)) P("[ark-heir] restore done versions=0 (no chain head in the owner's note)\r\n");
            else heir_walk(sk, hd);
        }
        zero(sk, sizeof sk);
    } else if (word_is(v, n, "clock")) {
        UW d;
        if (num(&a, &al, &d) != 0) { P("[ark-cust] usage: ark heir clock <days>\r\n"); return; }
        ark_cust_clock(d, P);
#ifdef ARK_DEPO_TEST_HOOK
    } else if (word_is(v, n, "custody")) {
        depo_custody(a, al);
    } else if (word_is(v, n, "share")) {
        depo_share(a, al);
    } else if (word_is(v, n, "join")) {
        depo_join();
#endif
    } else {
        P("[ark-heir] usage: ark heir [set <64 hex> | clear | log | key | head | restore <64 hex> | tryself <64 hex> | rotate | check | deposit | depo | life | kept | claim <o> <n> | recover <o>]\r\n");
    }
}

/* `ark rec ...` and `ark heir ...`; returns 1 if the verb was ours */
/* ---- `ark key import <64 hex>` (ark-entry.md 7.2 7): the written-down key back on a
 * node that has none. A node with an ark.key (or one that cannot be read) refuses and
 * keeps its bytes (the 269-line rule: an ark.key is never replaced). ---- */
/* `ark key back [node]` (K2, ark_cust.h): the custodians stop the heirs' waiting offers
 * and take this device's notes from here on, the heir takes this device's key */
static void key_back(const UB *a, UW al)
{
    UW one = 0;
    INT only = num(&a, &al, &one) == 0;
    if (!pfs_dur_exists("ark.key") || ark_key() != 0) { P("[ark-back] no ark key on this device (ark key import <64 hex>)\r\n"); return; }
    if (drpc_my_node == PK_NODE_NONE) { P("[ark-back] no network yet\r\n"); return; }
    if (only && one == drpc_my_node) { P("[ark-back] that is this node\r\n"); return; }
    ark_cust_back(only ? one : (UW)PK_NODE_NONE, P);
}

static void cmd_key(const UB *a, UW al)
{
    a = skip(a, &al);
    UW n = wordlen(a, al);
    if (word_is(a, n, "back")) { key_back(a + n, al - n); return; }
    if (!word_is(a, n, "import")) { err("usage: ark key import <64 hex> | back [node]"); return; }
    a += n; al -= n; a = skip(a, &al);
    U1 k[32];
    if (wordlen(a, al) != 64) { P("[ark-key] import refused: not 64 hex\r\n"); return; }
    for (UW i = 0; i < 32; i++) {
        INT h = hexv(a[2 * i]), l = hexv(a[2 * i + 1]);
        if (h < 0 || l < 0) { P("[ark-key] import refused: not 64 hex\r\n"); zero(k, 32); return; }
        k[i] = (U1)(h * 16 + l);
    }
    if (pfs_dur_exists("ark.key")) { P("[ark-key] import refused: this node has an ark.key (it is never replaced)\r\n"); zero(k, 32); return; }
    if (pfs_dur_write("ark.key", k, 32) != 0) { P("[ark-key] import failed: not written (PKERNEL_PFS_DIR?)\r\n"); zero(k, 32); return; }
    zero(k, 32);
    ark_key_ok = 0;                              /* read it again at the next use */
    P("[ark-key] import written: ark.key (the key backup marks are set, it was written down); next: ark key back\r\n");
    (void)pfs_dur_write("ark.key.shown", "1", 1);
    (void)pfs_dur_write("ark.key.done", "1", 1);
}

/* test builds only (run_ark_app.sh, the lock arms): hold the records for
 * PKERNEL_ARK_REC_HOLD_MS ms after taking them, so the other side surely
 * comes while one is inside. Not in a normal build. */
#ifdef ARK_REC_TEST_HOLD
static void test_hold(void)
{
    const char *e = getenv("PKERNEL_ARK_REC_HOLD_MS");
    INT ms = 0;
    while (e && *e >= '0' && *e <= '9' && ms < 100000) ms = ms * 10 + (*e++ - '0');
    if (ms > 0) tk_dly_tsk(ms);
}
#else
#define test_hold() ((void)0)
#endif

/* ==== one flag for the records (ark-entry.md 7.10 1) ====
 * The shell (`ark rec|heir|key`, its own task) and the galaxy routes below (the
 * galaxy task) use the same buffers (body, rec, desc, heir, the key). Whoever is
 * inside holds http_busy; the other side does nothing: the page gets 503, the shell
 * says busy in one line. Taken with an atomic exchange (the two tasks can be cut
 * between a test and a set). Falsifier -DARK_REC_SHELL_NO_FLAG: the shell goes in
 * without it (as before 2026-11-19). */
IMPORT void sio_send_frame(const UB *buf, INT size);
static void con(const char *s) { UW n = 0; while (s[n]) n++; sio_send_frame((const UB *)s, (INT)n); }
static INT http_busy;
#define ARK_HTTP_BUSY  (-9)
#define ARK_HTTP_NONE  (-4)

static INT  rec_take(void)    { return __atomic_exchange_n(&http_busy, 1, __ATOMIC_ACQ_REL) ? -1 : 0; }
static void rec_release(void) { __atomic_store_n(&http_busy, 0, __ATOMIC_RELEASE); }
static INT  http_enter(void)  { if (rec_take() != 0) return -1; if (!P) P = con; return 0; }

/* ark-handover.md §8 4a slice 2 (ark_peer.c answers a peer's ask): this node's ark
 * public key, only if it has an ark.key (an ask never makes one). 0 = out filled,
 * -1 = no ark key, -2 = the records are busy (the asker asks again). */
INT ark_rec_pub_try(U1 out[32])
{
    if (rec_take() != 0) return -2;
    INT r = -1;
    if ((ark_key_ok || pfs_dur_exists("ark.key")) && ark_key() == 0) { cpy(out, ark_pub, 32); r = 0; }
    rec_release();
    return r;
}

/* K1 (ark_post.c, the custody task): the newest sealed index, its number of records and
 * the ark/rec version. 0, -1 = none, -2 = the records are busy */
struct rec_seq { UW seq; };
static void rec_cb(void *ctx, const char *name, UW seq, pk_node_t o)
{
    (void)o;
    const char *w = "ark/rec"; UW i = 0;
    while (w[i] && name[i] == w[i]) i++;
    if (!w[i] && !name[i]) ((struct rec_seq *)ctx)->seq = seq;
}
INT ark_rec_index(U1 id[32], UW *nrec, UW *n)
{
    if (rec_take() != 0) return -2;
    INT r = -1;
    struct rec_seq s = { 0 };
    if (desc_load() > 0 && !is0(desc.sdesc)) {
        (void)pfs_dag_foreach_ref(rec_cb, &s);
        cpy(id, desc.sdesc, 32); *nrec = desc.nrec; *n = s.seq;
        r = 0;
    }
    rec_release();
    return r;
}

INT ark_rec_cmd(const UB *a, UW al, void (*pr)(const char *))
{
    P = pr;
    a = skip(a, &al);
    UW n = wordlen(a, al);
    /* ark-handover.md §8 4a slice 2: `ark peer` does not take the records' flag
     * (an ask waits up to 10 s; the answer to a peer's ask takes it briefly) */
    if (word_is(a, n, "peer")) { ark_peer_cmd(a + n, al - n, pr); return 1; }
    INT w = word_is(a, n, "rec") ? 1 : word_is(a, n, "heir") ? 2 : word_is(a, n, "key") ? 3 : 0;
    if (!w) return 0;
#ifndef ARK_REC_SHELL_NO_FLAG
    if (rec_take() != 0) { pr("[ark] busy: the page is using the records; try again\r\n"); return 1; }
#endif
    test_hold();
    if (w == 1) cmd_rec(a + n, al - n);
    else if (w == 2) cmd_heir(a + n, al - n);
    else cmd_key(a + n, al - n);
#ifndef ARK_REC_SHELL_NO_FLAG
    rec_release();
#endif
    return 1;
}

/* 4d-3: from the custody task (ark_cust.c), once a minute (every 2 s in the test-clock
 * build). Silent unless a check is due; does nothing while the shell or the page holds
 * the records, or when nothing is deposited. The first tick after a deposit starts the
 * week. */
#define CK_SETTLE_S 600u                  /* after the start SWIM has not found the peers yet: */
void ark_rec_tick(void)                   /* a check then could split again for nothing */
{
    static uint64_t t0, need_at;           /* need_at: when a due look first saw too few alive */
    uint64_t up = ark_cust_now_s();
    if (t0 == 0) t0 = up;
    if (up < t0 || up - t0 < CK_SETTLE_S) return;
    if (http_enter() != 0) return;         /* P stays the shell's or the page's: the console */
    if (depo_load() == 1) {
        uint64_t now = ark_cust_now_s(), at = 0;
        INT have = ckat_get(&at) == 0, due = have && now >= at + CK_WEEK_S;
        if (!have) ckat_put(now);
#ifdef ARK_WK_NC_EVERY
        due = have;
#endif
        if (!due) need_at = 0;             /* also when somebody checked by hand in the wait */
        else {
            /* too few custodians alive: maybe a moment's blink of SWIM, or they are restarting.
             * Nobody is looking, so wait CK_HOLD_S and look again before taking a new key */
            INT al = depo_alive(), need = arkr_need(al, depo.rec.k) == 1, hold = 0;
#ifndef ARK_WK_NC_NO_HOLD
            if (!need) need_at = 0;
            else if (need_at == 0 || now < need_at) {
                need_at = now; hold = 1;
                P("[ark-depo] a week since the last check: alive="); pdec((UW)al); P(" of n="); pdec((UW)depo.rec.n);
                P(" k="); pdec((UW)depo.rec.k); P(", looking again in 10 minutes before splitting again\r\n");
            } else if (now - need_at < CK_HOLD_S) hold = 1;
            else need_at = 0;
#endif
            if (!hold) { P("[ark-depo] a week since the last check: checking\r\n"); depo_check(); }
        }
    }
    rec_release();
}

/* ==== the galaxy routes (ark-entry.md 7.2 1-4): the same functions as the shell ====
 * Every call runs on the galaxy task and takes the flag above. The lines go to the
 * console like the shell's. */

/* a new record (no < 0) or a new version of `no` with body b[0..len); the number and
 * version out. 0 = written, ARK_HTTP_NONE = no such record, -1 = not written. */
INT ark_rec_http_put(INT no, const U1 *b, UW len, UW *out_no, UW *out_seq)
{
    if (http_enter() != 0) return ARK_HTTP_BUSY;
    test_hold();
    INT r = -1;
    if (len <= AKS_BODY_MAX) {
        if (no >= 0 && (desc_load() <= 0 || (UW)no >= desc.nrec)) r = ARK_HTTP_NONE;
        else {
            cpy(body, b, len);
            r = put_version(no < 0, no < 0 ? 0 : (UW)no, 0, len, -1);
            if (r == 0) { *out_no = pv_no; *out_seq = pv_seq; }
        }
    }
    rec_release();
    return r;
}

/* a new version that changes only how it is shown (vis 0 self, 1 heir, 2 public) or
 * the learning consent (learn 0/1); the other one is < 0 */
INT ark_rec_http_flag(UW no, INT vis, INT learn, UW *out_seq)
{
    if (http_enter() != 0) return ARK_HTTP_BUSY;
    INT r;
    if (desc_load() <= 0 || no >= desc.nrec) r = ARK_HTTP_NONE;
    else {
        pv_learn = learn;
        r = put_version(0, no, 0, 0, vis);
        pv_learn = -1;
        if (r == 0) *out_seq = pv_seq;
        if (r == 0 && learn == 0) teach_withdraw(no);
    }
    rec_release();
    return r;
}

/* the newest body of `no`: *out is a copy the shell and the custody task do not touch
 * (the page may still be reading it after the flag is released), until the next call */
INT ark_rec_http_get(UW no, const U1 **out, UW *len)
{
    if (http_enter() != 0) return ARK_HTTP_BUSY;
    INT r = ARK_HTTP_NONE;
    if (desc_load() > 0 && no < desc.nrec && rec_find(no, 0) == 0)
        r = body_read(&rec) == 0 ? 0 : -1;
    static U1 page[ARK_REC_BODY];
    if (r == 0) { cpy(page, body, rec.len); *out = page; *len = rec.len; }
    rec_release();
    return r;
}

/* /ark/rec.json into out, from record `from` on: number, version, time, how shown,
 * learning, length per record. When out is full the list ends with "next":<no>, the
 * `from` of the next page. Nothing that counts or ranks (E6). The length written, -1 (too
 * small) or ARK_HTTP_BUSY. */
#define LIST_ROW 160u                      /* more than one row, and the end after it */
static UW jput(char *o, UW at, UW cap, const char *s) { while (*s && at + 1 < cap) o[at++] = *s++; return at; }
static UW jdec(char *o, UW at, UW cap, unsigned long v)
{
    char b[24]; INT i = 23; b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    return jput(o, at, cap, b + i);
}
INT ark_rec_http_list(UW from, char *o, UW cap)
{
    if (http_enter() != 0) return ARK_HTTP_BUSY;
    UW at = 0;
    INT d = desc_load();
    at = jput(o, at, cap, "{\"records\":[");
    UW i = from;
    for (; d > 0 && i < desc.nrec && at + LIST_ROW < cap; i++) {
        if (i != from) at = jput(o, at, cap, ",");
        at = jput(o, at, cap, "{\"no\":"); at = jdec(o, at, cap, i);
        if (rec_find(i, 0) != 0) { at = jput(o, at, cap, ",\"missing\":true}"); continue; }
        at = jput(o, at, cap, ",\"seq\":"); at = jdec(o, at, cap, rec.seq);
        at = jput(o, at, cap, ",\"time\":");
        at = jdec(o, at, cap, ((unsigned long)rec.time_hi << 16 << 16) | rec.time_lo);
        at = jput(o, at, cap, ",\"vis\":\""); at = jput(o, at, cap, visname(rec.vis));
        at = jput(o, at, cap, "\",\"learn\":\""); at = jput(o, at, cap, rec.learn ? "yes" : "no");
        at = jput(o, at, cap, "\",\"len\":"); at = jdec(o, at, cap, rec.len);
        at = jput(o, at, cap, "}");
    }
    if (d > 0 && i < desc.nrec) { at = jput(o, at, cap, "],\"next\":"); at = jdec(o, at, cap, i); at = jput(o, at, cap, "}\n"); }
    else at = jput(o, at, cap, "]}\n");
    rec_release();
    if (at + 2 >= cap) return -1;              /* cut: say so rather than send half */
    o[at] = 0;
    return (INT)at;
}

/* the key backup (7.2 4): the ark key as 64 hex, ONCE. The mark ark.key.shown is written
 * before the key is handed out, so a crash cannot show it twice. 0 = out has the key,
 * -2 = shown before (410), -1 = no key / the mark not written, ARK_HTTP_BUSY = the shell
 * is inside (503). It takes the records' flag (H34, ark-entry.md 7.12): ark_key() can
 * make and write the key, and the shell's `ark key import` writes it too; without the
 * flag the page could show one key while the disk keeps the other. Falsifier
 * -DARK_KEY_BACKUP_NO_FLAG: no flag (as before 2026-11-19 20:15). */
INT ark_key_backup_hex(char out[65])
{
    static const char H[] = "0123456789abcdef";
#ifndef ARK_KEY_BACKUP_NO_FLAG
    if (http_enter() != 0) return ARK_HTTP_BUSY;
#endif
    INT r = 0;
#ifndef GALAXY_BACKUP_TWICE
    if (pfs_dur_exists("ark.key.shown")) r = -2;
#endif
    if (r == 0 && ark_key() != 0) r = -1;
    if (r == 0 && pfs_dur_write("ark.key.shown", "1", 1) != 0) r = -1;
    if (r == 0) {
        for (UW i = 0; i < 32; i++) { out[2 * i] = H[ark_priv[i] >> 4]; out[2 * i + 1] = H[ark_priv[i] & 15]; }
        out[64] = 0;
    }
#ifndef ARK_KEY_BACKUP_NO_FLAG
    rec_release();
#endif
    return r;
}
/* "written down" (POST /ark/key/backup/done): only after the key was shown */
INT ark_key_backup_done(void)
{
    if (!pfs_dur_exists("ark.key.shown")) return -1;
    return pfs_dur_write("ark.key.done", "1", 1) == 0 ? 0 : -1;
}
INT ark_key_backup_is_done(void) { return pfs_dur_exists("ark.key.done") ? 1 : 0; }

/* /ark/heir (7.2 1): the heir's public key, the same ark/heir ref as `ark heir set|clear`.
 * set: hex = 64 hex chars, or 0 to clear. 0 = saved, -3 = not 64 hex, -1 = not saved. */
INT ark_heir_http_set(const char *hex)
{
    if (http_enter() != 0) return ARK_HTTP_BUSY;
    INT r = 0;
    zero(heir, sizeof heir);
    if (hex) {
        for (UW i = 0; i < 32 && r == 0; i++) {
            INT h = hexv((UB)hex[2 * i]), l = h < 0 ? -1 : hexv((UB)hex[2 * i + 1]);
            if (h < 0 || l < 0) r = -3; else heir[1 + i] = (U1)(h * 16 + l);
        }
        if (r == 0) heir[0] = 1;
    }
    if (r == 0 && pfs_dag_save((const UB *)"ark/heir", 8, heir, sizeof heir) != PFS_OK) r = -1;
    if (r == 0) { P(heir[0] ? "[ark-heir] set " : "[ark-heir] cleared"); if (heir[0]) phex(heir + 1, 4); P(" (http)\r\n"); }
#ifndef ARK_CUST_NC_CLEAR_SILENT
    if (r == 0) life_auto();                      /* 4c-5: the page's set/clear too (no live test) */
#endif
    rec_release();
    return r;
}
/* GET /ark/heir, the deposit half (the page's heir line): null, or {"n","k","epoch",
 * "stale","alive","checked","repick"} of ark.heir.depo (alive: now, by SWIM; checked: the
 * last check's time, 0 = never; repick: the check found fewer than 3 of the picked devices
 * running and did not split again). The length, or ARK_HTTP_BUSY / -1 (unreadable, too small). */
INT ark_heir_http_dep(char *o, UW cap)
{
    if (http_enter() != 0) return ARK_HTTP_BUSY;
    UW at = 0;
    INT h = depo_load(), r;
    if (h == 0) at = jput(o, at, cap, "null");
    else if (h == 1) {
        uint64_t ck = 0;
        if (ckat_get(&ck) != 0) ck = 0;
        at = jput(o, at, cap, "{\"n\":"); at = jdec(o, at, cap, (unsigned long)depo.rec.n);
        at = jput(o, at, cap, ",\"k\":"); at = jdec(o, at, cap, (unsigned long)depo.rec.k);
        at = jput(o, at, cap, ",\"epoch\":"); at = jdec(o, at, cap, (unsigned long)depo.rec.epoch);
        at = jput(o, at, cap, ",\"stale\":");
        at = jput(o, at, cap, heir_key(0) == 0 && !arkd_stale(&depo.rec, heir_pub) ? "0" : "1");
        at = jput(o, at, cap, ",\"alive\":"); at = jdec(o, at, cap, (unsigned long)depo_alive());
        at = jput(o, at, cap, ",\"checked\":"); at = jdec(o, at, cap, (unsigned long)ck);
        at = jput(o, at, cap, pick_load() == 1 && pick.repick ? ",\"repick\":1}" : ",\"repick\":0}");
    }
    r = h < 0 || at + 1 >= cap ? -1 : (INT)at;
    if (at < cap) o[at] = 0;
    rec_release();
    return r;
}

/* ---- 4e: the deposit from the page -------------------------------------------------
 * The person picks the devices (POST /ark/heir/deposit "1 2 3"); the galaxy task only
 * writes the request down and wakes the custody task, which asks each picked device for
 * its signed key (ark_peer.c pins it, up to 10 s each) and deposits over exactly the
 * picked ones, and only if every one answered: the person chose that many, fewer is
 * their decision. GET /ark/heir/peers shows the devices and how the request went.
 * The request is written while give_st != 1 and read while it is 1 (one writer each). */
extern INT ark_cust_kick(void);
#define GIVE_ROWS 64
static INT give_st;                        /* 0 idle 1 asking 2 done 3 noanswer 4 refused 5 error */
static UW  give_node[ARKR_N_MAX], give_at; /* give_at: the node of 3 and 4 */
static INT give_n;

/* 0 = taken; -3 not 3..5 different other devices, -5 no heir chosen, -6 one is running */
INT ark_heir_http_give(const char *b, INT len)
{
    UW nd[ARKR_N_MAX]; INT n = 0;
    for (INT i = 0; i < len; ) {
        if (b[i] == ' ' || b[i] == '\r' || b[i] == '\n') { i++; continue; }
        UW v = 0; INT dg = 0;
        while (i < len && b[i] >= '0' && b[i] <= '9' && dg < 6) { v = v * 10 + (UW)(b[i++] - '0'); dg++; }
        if (dg == 0 || dg > 5 || n == ARKR_N_MAX || v == drpc_my_node || v >= PK_NODE_NONE) return -3;
        for (INT j = 0; j < n; j++) if (nd[j] == v) return -3;
        nd[n++] = v;
    }
    if (n < 3) return -3;
    if (__atomic_load_n(&give_st, __ATOMIC_ACQUIRE) == 1) return -6;
    if (http_enter() != 0) return ARK_HTTP_BUSY;
    INT have = pfs_dag_read((const UB *)"ark/heir", 8, heir, sizeof heir) == (INT)sizeof heir && heir[0] == 1;
    rec_release();
    if (!have) return -5;
    for (INT j = 0; j < n; j++) give_node[j] = nd[j];
    give_n = n; give_at = 0;
    __atomic_store_n(&give_st, 1, __ATOMIC_RELEASE);
    if (ark_cust_kick() != 0) { __atomic_store_n(&give_st, 5, __ATOMIC_RELEASE); return -1; }
    return 0;
}

/* the custody task, when it is woken */
void ark_rec_give_run(void)
{
    if (__atomic_load_n(&give_st, __ATOMIC_ACQUIRE) != 1) return;
    INT st = 2; U1 mine[ARKR_N_MAX] = { 0 };        /* pinned by this request */
    for (INT i = 0; i < give_n; i++) {     /* not under the records' flag: the page stays usable */
        INT r = ark_peer_ask(give_node[i], con);
        for (INT t = 0; r == -3 && t < 20; t++) { tk_dly_tsk(1000); r = ark_peer_ask(give_node[i], con); }
        if (r >= 0) { mine[i] = (U1)(r == 1); continue; }
        give_at = give_node[i]; st = r == -2 ? 4 : 3;
#ifndef ARK_GIVE_NC_ANYWAY
        con("[ark-depo] the page's deposit stops: a picked device did not give its key\r\n");
        /* the weekly check splits again over the pinned: one the person picked only here,
         * and then perhaps not again, must not get a share from it */
#ifndef ARK_GIVE_NC_KEEP_PINS
        for (INT j = 0; j < i; j++) {
#ifdef ARK_GIVE_NC_DROP_ALL
            mine[j] = 1;
#endif
            for (INT t = 0; mine[j] && ark_peer_drop(give_node[j], con) == -3 && t < 20; t++) tk_dly_tsk(1000);
        }
#else
        (void)mine;
#endif
        __atomic_store_n(&give_st, st, __ATOMIC_RELEASE);
        return;
#endif
    }
    INT in = http_enter();
    for (INT t = 0; in != 0 && t < 100; t++) { tk_dly_tsk(100); in = http_enter(); }
    if (in != 0) st = 5;
    else {
        if (depo_deposit_from(0, give_node, give_n) != 0) st = 5;
        else ckat_put(ark_cust_now_s());   /* a new deposit: the week starts now */
        rec_release();
    }
    __atomic_store_n(&give_st, st, __ATOMIC_RELEASE);
}

/* GET /ark/heir/peers: {"me":0,"state":"idle","at":0,"peers":[{"node":1,"alive":1,
 * "pinned":0},...]} (and "name" where the person named it): the devices SWIM holds ALIVE and the pinned ones, by number, at
 * most GIVE_ROWS ("more":1 when there are others). The length, -1 = too small */
INT ark_heir_http_peers(char *o, UW cap)
{
    static const char *const ST[] = { "idle", "asking", "done", "noanswer", "refused", "error" };
    static UW pn[ARKP_PIN_MAX]; static U1 pk[ARKP_PIN_MAX][32];
    INT np = ark_peer_pinned(pn, pk, ARKP_PIN_MAX), rows = 0, more = 0;
    INT st = __atomic_load_n(&give_st, __ATOMIC_ACQUIRE);
    UW at = jput(o, 0, cap, "{\"me\":");
    at = jdec(o, at, cap, (unsigned long)drpc_my_node);
    at = jput(o, at, cap, ",\"state\":\""); at = jput(o, at, cap, ST[st]);
    at = jput(o, at, cap, "\",\"at\":"); at = jdec(o, at, cap, (unsigned long)(st >= 3 ? give_at : 0));
    at = jput(o, at, cap, ",\"peers\":[");
    for (UW n = 0; n < DNODE_MAX; n++) {
        if (n == drpc_my_node) continue;
        INT pin = 0, up = peer_alive(n);
        for (INT i = 0; i < np && !pin; i++) pin = pn[i] == n;
        if (!up && !pin) continue;
        if (rows == GIVE_ROWS) { more = 1; break; }
        at = jput(o, at, cap, rows++ ? ",{\"node\":" : "{\"node\":"); at = jdec(o, at, cap, (unsigned long)n);
        at = jput(o, at, cap, up ? ",\"alive\":1" : ",\"alive\":0");
        at = jput(o, at, cap, pin ? ",\"pinned\":1" : ",\"pinned\":0");
        char nm[ARKPEER_NAME_JSON];                 /* the person's own name, if they gave one */
        if (pin && ark_peer_name_json(n, 0, nm)) { at = jput(o, at, cap, ",\"name\":\""); at = jput(o, at, cap, nm); at = jput(o, at, cap, "\""); }
        at = jput(o, at, cap, "}");
    }
    at = jput(o, at, cap, more ? "],\"more\":1}\n" : "]}\n");
    if (at < cap) o[at] = 0;
    return at + 1 >= cap ? -1 : (INT)at;
}

/* the heir now: 1 and out = 64 hex, 0 = none (never set, or cleared); name = what the
 * person calls the device with that key, for JSON ("" = none, or its key is not pinned) */
INT ark_heir_http_get(char out[65], char name[ARKPEER_NAME_JSON])
{
    static const char H[] = "0123456789abcdef";
    if (http_enter() != 0) return ARK_HTTP_BUSY;
    INT r = 0;
    if (pfs_dag_read((const UB *)"ark/heir", 8, heir, sizeof heir) == (INT)sizeof heir && heir[0] == 1) {
        for (UW i = 0; i < 32; i++) { out[2 * i] = H[heir[1 + i] >> 4]; out[2 * i + 1] = H[heir[1 + i] & 15]; }
        out[64] = 0;
        (void)ark_peer_name_json(0, heir + 1, name);
        r = 1;
    }
    rec_release();
    return r;
}
