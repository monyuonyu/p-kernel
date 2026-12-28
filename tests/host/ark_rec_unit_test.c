/*
 * ark_rec_unit_test.c — restore after a missing block, the list of many records, the
 * body handed to the page, the check of a stale deposit (arch/common/ark_rec.c is
 * included whole with the real crypto; p-fs, the node-local files and the peers below
 * are tables in memory, so an id here is a plain hash, not SHA-256).
 * Run: tests/host/run_galaxy_unit.sh
 */
#include <stdio.h>
#include <string.h>
#define ARK_CHAIN_MAX 3u                     /* a long chain is restored in parts */
#include "../../arch/common/ark_rec.c"
extern void *malloc(__SIZE_TYPE__), *realloc(void *, __SIZE_TYPE__);     /* stdlib.h fights include/stdint.h */
extern int atoi(const char *);

/* ---- p-fs ---- */
static struct blk { U1 id[PFS_ID_LEN]; UW len; U1 *d; INT hide; } *bl; static UW nbl, cbl;
static struct ref { char name[32]; U1 d[256]; INT len; } refs[8];
void pfs_id_compute(const void *p, UW n, U1 id[PFS_ID_LEN])
{
    const U1 *q = p;
    for (UW w = 0; w < PFS_ID_LEN / 8; w++) {
        uint64_t h = 1469598103934665603ull + w * 0x9E3779B97F4A7C15ull;
        for (UW i = 0; i < n; i++) h = (h ^ q[i]) * 1099511628211ull;
        memcpy(id + 8 * w, &h, 8);
    }
}
static struct blk *find(const U1 *id) { for (UW i = nbl; i-- > 0;) if (!memcmp(bl[i].id, id, PFS_ID_LEN)) return &bl[i]; return 0; }
INT pfs_has(const U1 id[PFS_ID_LEN]) { struct blk *b = find(id); return b && !b->hide; }
INT pfs_get(const U1 id[PFS_ID_LEN], void *o, UW max)
{
    struct blk *b = find(id);
    if (!b || b->hide || b->len > max) return PFS_E_NOTFOUND;
    memcpy(o, b->d, b->len); return (INT)b->len;
}
INT pfs_repl_put(const void *p, UW n, U1 *id)
{
    U1 t[PFS_ID_LEN]; pfs_id_compute(p, n, t);
    if (!find(t)) {
        if (nbl == cbl) bl = realloc(bl, (cbl = cbl * 2 + 64) * sizeof *bl);
        struct blk *b = &bl[nbl++]; memcpy(b->id, t, PFS_ID_LEN); b->len = n; b->hide = 0; b->d = malloc(n); memcpy(b->d, p, n);
    }
    if (id) memcpy(id, t, PFS_ID_LEN);
    return PFS_OK;
}
static struct ref *ref(const UB *n, UW nl) { for (INT i = 0; i < 8; i++) if (refs[i].name[0] && !strncmp(refs[i].name, (const char *)n, nl)) return &refs[i]; return 0; }
INT pfs_dag_read(const UB *n, UW nl, void *o, UW max)
{
    struct ref *r = ref(n, nl);
    if (!r) return PFS_E_NOTFOUND;
    memcpy(o, r->d, (UW)r->len < max ? (UW)r->len : max); return r->len;
}
INT pfs_dag_save(const UB *n, UW nl, const void *d, UW len)
{
    struct ref *r = ref(n, nl);
    for (INT i = 0; !r && i < 8; i++) if (!refs[i].name[0]) { r = &refs[i]; memcpy(r->name, n, nl); }
    memcpy(r->d, d, len); r->len = (INT)len; return PFS_OK;
}
void pfs_repl_want(const U1 id[PFS_ID_LEN]) { (void)id; }
void pfs_repl_reannounce(const U1 id[PFS_ID_LEN]) { (void)id; }
UW   kdds_pub_fanout(void) { return 1; }
ER   tk_dly_tsk(RELTIM t) { (void)t; return E_OK; }

/* ---- the node-local files ---- */
static struct file { char name[32]; U1 d[2048]; INT len; } files[16];
static const char *no_write;                  /* a file that cannot be written now */
static struct file *file(const char *n) { for (INT i = 0; i < 16; i++) if (!strcmp(files[i].name, n)) return &files[i]; return 0; }
int pfs_dur_write(const char *n, const void *d, unsigned len)
{
    if (no_write && !strcmp(n, no_write)) return -1;
    struct file *f = file(n);
    for (INT i = 0; !f && i < 16; i++) if (!files[i].name[0]) { f = &files[i]; strcpy(f->name, n); }
    memcpy(f->d, d, len); f->len = (INT)len; return 0;
}
int pfs_dur_read(const char *n, void *o, unsigned max)
{
    struct file *f = file(n);
    if (!f) return -1;
    INT k = f->len < (INT)max ? f->len : (INT)max; memcpy(o, f->d, (size_t)k); return k;
}
int pfs_dur_exists(const char *n) { return file(n) != 0; }

/* ---- the peers: nodes 1..5, node 0 is this one ---- */
pk_node_t drpc_my_node = 0;
DNODE_TABLE_DEFINE;
INT ark_peer_pinned(UW *node, U1 (*k)[32], INT max)
{
    INT i;
    for (i = 0; i < 5 && i < max; i++) { U1 s[32]; memset(s, 0x40 + i, 32); node[i] = (UW)i + 1; arkc_x25519_base(k[i], s); }
    return i;
}
INT ark_cust_send(const U1 (*ids)[32], const UH *nodes, INT n, const U1 hp[32], UW ep, const U1 hd[32], void (*pr)(const char *))
{ (void)ids; (void)nodes; (void)n; (void)hp; (void)ep; (void)hd; (void)pr; return 0; }
uint64_t ark_cust_now_s(void) { return 1700000000u; }
/* the signposts (ark_post.c, K1; its own tests: run_ark_post.sh): none heard of here */
static INT post_wrote;
void ark_post_wrote(void) { post_wrote++; }
INT ark_post_heard(UW i, U1 id[32], UW *nrec) { (void)i; (void)id; (void)nrec; return 0; }
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }

static int fails;
static void check(const char *what, int ok) { printf("[ark-unit] %s %s\n", ok ? "PASS" : "FAIL", what); fails += !ok; }
static char say[1 << 16];
static void pr(const char *s) { if (strlen(say) + strlen(s) + 1 < sizeof say) strcat(say, s); }
static int sh(const char *cmd, const char *want) { say[0] = 0; ark_rec_cmd((const UB *)cmd, (UW)strlen(cmd), pr); return strstr(say, want) != 0; }
static INT nrec(void) { return desc_load() > 0 ? (INT)desc.nrec : 0; }
static void fresh(void) { memset(refs, 0, sizeof refs); }                 /* a new node with the same ark.key */

int main(void)
{
    char rs[96] = "rec restore ";
    UW no, seq;

    /* ---- restore, one block of record 2 not there ---- */
    struct blk *gone = 0;
    check("three records", ark_rec_http_put(-1, (const U1 *)"one", 3, &no, &seq) == 0 && ark_rec_http_put(-1, (const U1 *)"two", 3, &no, &seq) == 0
          && ark_rec_http_put(1, (const U1 *)"two b", 5, &no, &seq) == 0 && ark_rec_http_put(-1, (const U1 *)"three", 5, &no, &seq) == 0);
    check("each written version asks for a new signpost", post_wrote == 4);
    for (UW i = 0; i < nbl; i++) if (*(UW *)bl[i].d == AKS_FRAG_MAGIC) gone = &bl[i];
    U1 sd3[PFS_ID_LEN]; desc_load(); memcpy(sd3, desc.sdesc, PFS_ID_LEN);
    for (UW i = 0; i < PFS_ID_LEN; i++) sprintf(rs + strlen(rs), "%02x", desc.sdesc[i]);
    fresh(); gone->hide = 1;
    check("restore stops at the missing block", sh(rs, "a fragment of record 2 is missing"));
    gone->hide = 0;
    check("the same restore goes on when the block is there", sh(rs, "restore done nrec=3") && nrec() == 3);
    check("record 1 has its 2 versions", sh("rec sum 1 @1", "len=3") && sh("rec sum 1", "seq=2 len=5"));
    check("a node with all of them refuses", sh(rs, "already has records") && nrec() == 3);
    fresh();
    ark_rec_http_put(-1, (const U1 *)"mine", 4, &no, &seq);
    check("a node with records of its own refuses", sh(rs, "already has records") && nrec() == 1);

    /* ---- a record with more versions than chain[] holds ---- */
    fresh(); sh(rs, "done");
    INT vers = 0;
    for (INT i = 0; i < 7; i++) { char t[8]; sprintf(t, "v%d", i); vers += ark_rec_http_put(2, (const U1 *)t, 2, &no, &seq) == 0; }
    char rl[96] = "rec restore ";
    desc_load();
    for (UW i = 0; i < PFS_ID_LEN; i++) sprintf(rl + strlen(rl), "%02x", desc.sdesc[i]);
    fresh();
    check("a long chain is restored whole", vers == 7 && sh(rl, "restore done nrec=3") && sh("rec sum 2", "seq=8 len=2")
          && sh("rec sum 2 @1", "len=5") && sh("rec sum 2 @4", "len=2") && sh("rec get 2 @5", "v3"));

    /* ---- the body for the page stays after the shell reads another record ---- */
    fresh(); sh(rs, "done");
    const U1 *b = 0; UW len = 0;
    INT g = ark_rec_http_get(2, &b, &len);
    sh("rec get 0", "one"); sh("rec set 0 another text", "seq=2");
    check("the page's bytes are its own", g == 0 && len == 5 && !memcmp(b, "three", 5));

    /* ---- the list, longer than the buffer (64 KB in galaxy.c, about 850 records) ---- */
    fresh();
    INT put = 0;
    for (INT i = 0; i < 40; i++) put += ark_rec_http_put(-1, (const U1 *)"x", 1, &no, &seq) == 0;
    static char o[1025]; UW from = 0; INT rows = 0, pages = 0, whole = 1, next_no = 0;
    for (; pages < 9; pages++) {
        INT n = ark_rec_http_list(from, o, 1024);
        if (n <= 0 || o[n] != 0 || strncmp(o, "{\"records\":[", 12) || strcmp(o + n - 2, "}\n")) { whole = 0; break; }
        for (char *p = o; (p = strstr(p, "{\"no\":")) != 0; p++) { whole &= atoi(p + 6) == next_no++; rows++; }
        char *q = strstr(o, "],\"next\":");
        if (!q) { whole &= strcmp(o + n - 3, "]}\n") == 0; break; }
        from = (UW)atoi(q + 9);
    }
    check("40 records are listed over the pages of a 1 KB buffer, each once", put == 40 && whole && rows == 40 && pages >= 2);

    /* ---- a deposit that failed after the heir key was replaced ---- */
    for (UW n = 1; n <= 5; n++) dnode_set_state(n, DNODE_ALIVE);
    check("deposited over 5", sh("heir deposit", "deposited n=5 k=3 epoch=1"));
    check("nothing to do", sh("heir check", "need=0") && !strstr(say, "deposited"));
    dnode_set_state(4, DNODE_DEAD); dnode_set_state(5, DNODE_DEAD);
    no_write = DEPO_FILE;
    check("the key is replaced, the deposit fails", sh("heir check", "rotated key") && strstr(say, "ark.heir.depo not written"));
    no_write = 0;
    dnode_set_state(4, DNODE_ALIVE); dnode_set_state(5, DNODE_ALIVE);
    U1 hk[32]; memcpy(hk, heir_pub, 32);
    check("the next check deposits the new key", sh("heir check", "epoch=2") && depo_load() == 1 && !arkd_stale(&depo.rec, heir_pub));
    check("after another rotate", memcmp(hk, heir_pub, 32) != 0 && strstr(say, "rotated"));

    /* ---- a rotate that stopped in the middle: the key is new, its chain is short ---- */
    check("three records for the heir", sh("rec vis 0 heir", "") + sh("rec vis 1 heir", "") + sh("rec vis 2 heir", "") == 3
          && sh("heir rotate", "relinked=3") && sh("heir deposit", "deposited n=5"));
    dnode_set_state(4, DNODE_DEAD); dnode_set_state(5, DNODE_DEAD);
    U1 srid[PFS_ID_LEN]; gone = 0;
    desc_load(); (void)sfind(desc.sroot, desc.depth, desc.fanout, 1, srid);
    for (UW i = 0; i < nbl; i++) if (!memcmp(bl[i].id, srid, PFS_ID_LEN)) gone = &bl[i];
    gone->hide = 1;
    check("the rotate stops at record 1", sh("heir check", "record 1 does not open"));
    gone->hide = 0; dnode_set_state(4, DNODE_ALIVE); dnode_set_state(5, DNODE_ALIVE);
    check("the next check links all three before it deposits", sh("heir check", "relinked=3") && strstr(say, "deposited n=5"));
    return fails != 0;
}
