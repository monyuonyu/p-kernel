/*
 * replica_marks_test.c — [replica-marks]: a deleted topic stays deleted, and a topic nobody deleted stays
 * (docs/architecture/30-module/replica-marks.md, inbox #64). kdds.c and replica.c whole, NN nodes in one
 * process: a node is a copy of their tables. persist.c (x86) on a disk that is a list of files. replica_marks_test [items | all|short <start> <len> | rand <seed> <ms>]
 *
 * The judge of `all` and `rand` does not ask the product: every making of a topic is an id of its own, and a
 * node is {ids it has, ids it has ever met}. A whole round from a to b makes b's set what a set with that
 * knowledge must be; a delete empties the set of the node where the user typed it. A round whose list is lost
 * only adds. What happens in the middle of a round counts as if it had happened before it. A delete that is
 * heard takes from the others the ids he knew who typed it; when he knew none, it is a delete of the name. `short`
 * is `all` with every topic made by a program that opens, publishes and closes; `rand` mixes both.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>
#define REPLICA_DISK
#define main kernel_h_main                      /* kernel.h declares one */
#include "../../arch/common/kdds.c"
#include "../../arch/common/replica.c"
#include "../../arch/x86/persist.c"
#undef main
int atoi(const char *); char *getenv(const char *); void abort(void);

#define NN 4
pk_node_t drpc_my_node = 0; UW net_my_ip;
static DNODE al = { .state = DNODE_ALIVE };
DNODE *dnode_row_rd(pk_node_t n) { (void)n; return &al; }
pk_node_t region_coordinator(void) { return 0; }
INT swim_wide_alive(pk_node_t *o, INT n) { (void)o; (void)n; return 0; }
BOOL swim_peer_speaks_n4(pk_node_t n) { (void)n; return FALSE; }
static int loud;
void sio_send_frame(const UB *b, INT n) { if (loud) fwrite(b, 1, (size_t)n, stdout); }
static int depth;                 /* every region that is entered is left */
void pk_nosw_enter(void) { depth++; }
void pk_nosw_leave(void) { if (--depth < 0) abort(); }
ER tk_get_otm(SYSTIM *t) { t->hi = 0; t->lo = 1000; return 0; }
BOOL region_is_member(pk_node_t n) { (void)n; return TRUE; }
void region_recompute(void) {}
TMO degrade_replica_interval(void) { return 3000; }
ID tk_cre_sem(CONST T_CSEM *c) { (void)c; return 5; }
ER tk_del_sem(ID i) { (void)i; return 0; }
ER tk_sig_sem(ID i, INT n) { (void)i; (void)n; return 0; }
ER tk_wai_sem(ID i, INT n, TMO t) { (void)i; (void)n; (void)t; return E_TMOUT; }
W pmesh_bind(UH p, pmesh_recv_fn f) { (void)p; (void)f; return 0; }
static UW ent = 77;
int sign_entropy(unsigned char *o, int n) { for (int i = 0; i < n; i++) { ent = ent * 1103515245u + 12345u; o[i] = (unsigned char)(ent >> 16); } return 1; }

/* ---- the disk of a node: files by name ---- */
typedef struct { char name[64]; UB b[4096]; INT len; } FILE_;
static FILE_ disk[4][40]; static int fd_f = -1; static UW fd_at;
static FILE_ *file_(const char *p) { for (int i = 0; i < 40; i++) if (!strcmp(disk[drpc_my_node][i].name, p)) return &disk[drpc_my_node][i]; return NULL; }
BOOL vfs_ready = TRUE;
INT vfs_open(const char *p) { FILE_ *f = file_(p); if (!f) return -1; fd_f = (int)(f - disk[drpc_my_node]); fd_at = 0; return 3; }
INT vfs_create(const char *p) { FILE_ *f = file_(p); if (!f) f = file_(""); if (!f) abort(); strcpy(f->name, p); f->len = 0; fd_f = (int)(f - disk[drpc_my_node]); fd_at = 0; return 3; }
INT vfs_write(INT fd, const void *b, UW n) { FILE_ *f = &disk[drpc_my_node][fd_f]; (void)fd; if (fd_at + n > sizeof f->b) abort(); memcpy(f->b + fd_at, b, n); fd_at += n; f->len = (INT)fd_at; return (INT)n; }
INT vfs_read(INT fd, void *b, UW n) { FILE_ *f = &disk[drpc_my_node][fd_f]; (void)fd; if (n > (UW)f->len - fd_at) n = (UW)f->len - fd_at; memcpy(b, f->b + fd_at, n); fd_at += n; return (INT)n; }
void vfs_close(INT fd) { (void)fd; }
INT vfs_unlink(const char *p) { FILE_ *f = file_(p); if (!f) return -1; f->name[0] = 0; return 0; }
INT vfs_rename(const char *a, const char *b) { FILE_ *f = file_(a); if (!f) return -1; vfs_unlink(b); strcpy(f->name, b); return 0; }
INT vfs_readdir_from(const char *p, INT skip, VFS_DIRENT *o, INT max)
{
    INT n = 0; (void)p;
    for (int i = 0; i < 40 && n < max; i++) if (disk[drpc_my_node][i].name[0] && skip-- <= 0) { memset(&o[n], 0, sizeof o[n]); strcpy(o[n].name, disk[drpc_my_node][i].name + 1); o[n++].size = (UW)disk[drpc_my_node][i].len; }
    return n;
}
INT vfs_readdir(const char *p, VFS_DIRENT *o, INT max) { return vfs_readdir_from(p, 0, o, max); }
INT tm_putstring(CONST UB *s) { if (loud) printf("%s", (const char *)s); return 0; }

/* ---- the wire: what a node sends waits here until the test hands it over ---- */
typedef struct { int src, dst; UH port, len; UB b[1400]; } Q;
static Q q[4096]; static int nq, qoff;
static int up[NN][NN];
W pmesh_send(pk_node_t d, UH p, const UB *b, UH n)
{
    if (qoff || d >= NN || !up[drpc_my_node][d]) return 0;
    if (nq == 4096) abort();
    q[nq].src = drpc_my_node; q[nq].dst = d; q[nq].port = p; q[nq].len = n; memcpy(q[nq++].b, b, n); return 0;
}
/* something happens on the sender between two parts */
static void (*between)(void);
ER tk_dly_tsk(RELTIM t) { (void)t; if (depth) abort(); if (between) { void (*f)(void) = between; between = NULL; f(); } return 0; }

/* ---- nodes ---- */
typedef struct { KDDS_TOPIC t[KDDS_TOPIC_MAX]; KDDS_HANDLE_SLOT h[KDDS_HANDLE_MAX]; __typeof__(rp) r; __typeof__(forget) f; } NODE;
static NODE st[NN]; static int me;
static void sw(int n)
{
    if (depth) abort();
    if (n == me) return;
    memcpy(st[me].t, kdds_topics, sizeof kdds_topics); memcpy(st[me].h, kdds_handles, sizeof kdds_handles); st[me].r = rp; memcpy(st[me].f, forget, sizeof forget);
    me = n; drpc_my_node = (pk_node_t)n;
    memcpy(kdds_topics, st[n].t, sizeof kdds_topics); memcpy(kdds_handles, st[n].h, sizeof kdds_handles); rp = st[n].r; memcpy(forget, st[n].f, sizeof forget);
}
static void boot(int n) { sw(n); memset(&rp, 0, sizeof rp); memset(kdds_topics, 0, sizeof kdds_topics); memset(forget, 0, sizeof forget); kdds_init(); kdds_drop_hook = NULL; replica_init(); }
/* the power comes back on a node with a disk (x86) */
static void boot_disk(int n) { boot(n); memset(&rp, 0, sizeof rp); persist_restore_all(); replica_init(); }
static void keep(int n) { sw(n); kdds_drop_hook = topic_dropped; persist_checkpoint(); }
static void again(void)
{
    nq = 0; qoff = 0; between = NULL; memset(disk, 0, sizeof disk);
    for (int a = 0; a < NN; a++) { for (int b = 0; b < NN; b++) up[a][b] = a != b; }
    for (int a = 0; a < NN; a++) boot(a);
    nq = 0;
}
static void flush(void) { for (int i = 0; i < nq; i++) { sw(q[i].dst); (q[i].port == REPLICA_PORT ? replica_rx : kdds_rx)((pk_node_t)q[i].src, q[i].port, q[i].b, q[i].len); } nq = 0; }
static int slot(int n, const char *t) { sw(n); for (int i = 0; i < KDDS_TOPIC_MAX; i++) if (kdds_topics[i].open && !strcmp(kdds_topics[i].name, t)) return i; return -1; }
static int there(int n, const char *t) { int i = slot(n, t); return i >= 0 && kdds_topics[i].data_len > 0; }
static int says(int n, const char *t, const char *d) { int i = slot(n, t); return i >= 0 && !strcmp((char *)kdds_topics[i].data, d); }
/* one round a -> b; drop = the packet that is lost (-1 none) */
static void round_(int a, int b, int drop)
{
    sw(a); int from = nq; replica_send_round((pk_node_t)b);
    int k = 0, to = from;
    for (int i = from; i < nq; i++, k++) if (k != drop) q[to++] = q[i];
    nq = to; flush();
}
/* time for the numbers; a round that is under way does not grow old by it */
static void ticks(int n, int k) { sw(n); while (k--) { replica_tick(); for (int i = 0; i < RP_ROUNDS; i++) rp.round[i].idle = 0; } }
/* open, publish, and keep the handle or close it; heard = the others get the packet */
static W pub(int n, const char *t, const char *d, int heard)
{
    sw(n); W h = kdds_open(t, KDDS_QOS_LATEST_ONLY); int was = qoff; qoff = !heard;
    kdds_pub(h, d, (W)strlen(d) + 1); qoff = was; flush(); return h;
}
static void old(int n, const char *t, const char *d) { pub(n, t, d, 0); ticks(n, 6); }   /* made, and it has its number */
/* `topic pub` of the shell: open, publish, close */
static void brief(int n, const char *t, const char *d, int heard) { W h = pub(n, t, d, heard); sw(n); kdds_close(h); }
/* k times 3 seconds, on all */
static void all_rounds(int k);
static void steps(int k) { while (k--) { for (int a = 0; a < NN; a++) ticks(a, 1); all_rounds(1); } }
static void late(int n, const char *t, const char *d)      /* a packet of the topic that comes only now */
{
    static Q l; memset(&l, 0, sizeof l); l.src = 0; l.dst = n; l.port = KDDS_PORT; l.len = sizeof(KDDS_PKT); KDDS_PKT *p = (KDDS_PKT *)l.b;
    p->magic = KDDS_MAGIC; p->version = KDDS_VERSION; p->type = KDDS_DATA_PKT; p->data_len = (UH)(strlen(d) + 1); p->name_len = (UH)(strlen(t) + 1); strcpy(p->name, t); strcpy((char *)p->data, d);
    q[0] = l; nq = 1; flush();
}
static void del(int n, const char *t, int heard) { sw(n); int was = qoff; qoff = !heard; kdds_delete_cluster(t); qoff = was; flush(); }
static void all_rounds(int k) { while (k--) for (int a = 0; a < NN; a++) for (int b = 0; b < NN; b++) if (a != b && up[a][b]) round_(a, b, -1); }
static int count(const char *t) { int c = 0; for (int n = 0; n < NN; n++) c += there(n, t); return c; }

static void off(int n, int on) { for (int a = 0; a < NN; a++) if (a != n) up[a][n] = up[n][a] = on; }
/* the first k packets of a round a -> b arrive; the others wait in q for rest() */
static void hold(int a, int b, int k)
{
    static Q w[64]; sw(a); nq = 0; replica_send_round((pk_node_t)b); int n = nq; memcpy(w, q, (size_t)n * sizeof(Q));
    nq = k; flush(); memcpy(q, w + k, (size_t)(n - k) * sizeof(Q)); nq = n - k;
}
static void rest(void) { flush(); }

static int fails;
static void item(const char *what, int ok) { printf("[replica-marks] %s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) fails++; }

static void hit_reclaim(void)          /* the sender's table is full: a topic without a handle goes, in the middle of a round */
{
    int i = slot(me, "zz"); if (i < 0) return;
    kdds_slot_hook(i, KDDS_SLOT_RECLAIM); kdds_topics[i].open = 0;
}
static void hit_new(void) { int s = me; pub(s, "a0", "new", 0); }

static void disks(void)
{
    char n[16]; int ok;
    again(); old(0, "t", "x"); all_rounds(1); keep(3); off(3, 0); del(0, "t", 1); all_rounds(1); off(3, 1); boot_disk(3); ok = there(3, "t"); round_(3, 0, -1); all_rounds(1);
    item("p1 off while others delete it, and back from the disk: it stays deleted", ok && !count("t"));

    again(); old(0, "t", "x"); all_rounds(1); keep(3); off(3, 0); del(3, "t", 0); keep(3); boot_disk(3); ok = !there(3, "t"); off(3, 1); round_(0, 3, -1); ok = ok && !there(3, "t"); all_rounds(2);
    item("p2 deleted by one alone, who starts again before he meets the others: it is deleted on all", ok && !count("t"));

    again(); old(0, "t", "x"); old(0, "u", "x"); all_rounds(1); keep(3); sw(3); ok = vfs_unlink("/kd_t.dat") == 0; boot_disk(3); ok = ok && !there(3, "t") && there(3, "u"); all_rounds(2);
    item("p3 the record of a topic cannot be read after a start: that is no delete, it comes back", ok && count("t") == NN);

    again(); old(0, "t", "x"); all_rounds(1); keep(3); old(3, "n", "x"); all_rounds(1); sw(3); replica_tab_get(&num_tab); vfs_create("/replica.tab"); vfs_write(3, &num_tab, sizeof num_tab); boot_disk(3);
    ok = !there(3, "n"); all_rounds(2);
    item("p4 the list was written and the record was not: nothing is deleted for that", ok && count("n") == NN && count("t") == NN);

    again(); old(0, "a/b", "x"); old(0, "a_b", "x"); all_rounds(1); keep(3); boot_disk(3); ok = there(3, "a/b") + there(3, "a_b") == 1; all_rounds(2);
    item("p5 two names with one file: neither is deleted", ok && count("a/b") == NN && count("a_b") == NN);

    again(); pub(3, "t", "x", 0); keep(3); sw(3); { FILE_ *f = file_("/kd_t.dat"); f->b[4] = 2; f->len = 232; vfs_unlink("/replica.tab"); } boot_disk(3); ok = there(3, "t"); ticks(3, 6); all_rounds(1);
    item("p6 a disk of an older kernel, without numbers: its topics reach all", ok && count("t") == NN);

    again(); old(0, "vital/0", "x"); old(0, "t", "x"); all_rounds(1); keep(3); boot_disk(3); ok = !there(3, "vital/0") && there(3, "t"); all_rounds(2);
    item("p7 a topic of this start only is not on the disk: that is no delete", ok && count("vital/0") == NN);

    again(); old(0, "t", "x"); all_rounds(1); { char n[16]; for (int i = 0; i < 300; i++) { sprintf(n, "vital/%d", i); pub(3, n, "x", 0); } } ticks(3, 6); off(3, 0); del(3, "t", 0); keep(3); boot_disk(3); off(3, 1); round_(0, 3, -1);
    int p8 = !there(3, "t");
    item("p8 three hundred topics of this start only: a delete is kept over a start all the same", p8);

    /* the power of all goes: nobody is left who could tell */
    again(); for (int i = 0; i < 12; i++) { sprintf(n, "t%d", i); old(0, n, "x"); } old(0, "keep", "x"); all_rounds(1); for (int a = 0; a < NN; a++) keep(a);
    for (int i = 0; i < 12; i++) { sprintf(n, "t%d", i); del(0, n, 1); } for (int a = 0; a < NN; a++) keep(a); ok = 1; for (int a = 0; a < NN; a++) { sw(a); for (int i = 0; i < 12; i++) { sprintf(n, "/kd_t%d.dat", i); ok = ok && !file_(n); } }
    for (int a = 0; a < NN; a++) boot_disk(a); steps(8); for (int i = 0; i < 12; i++) { sprintf(n, "t%d", i); ok = ok && !count(n); }
    item("p9 twelve deletes between two saves, then the power of all goes: none is back, and no record is left", ok && count("keep") == NN);

    again(); for (int i = 0; i < 12; i++) { sprintf(n, "t%d", i); old(0, n, "x"); } old(0, "keep", "x"); all_rounds(1); for (int a = 0; a < NN; a++) keep(a);
    for (int i = 0; i < 12; i++) { sprintf(n, "t%d", i); del(0, n, 1); } for (int a = 0; a < NN; a++) { sw(a); num_save(); } for (int a = 0; a < NN; a++) boot_disk(a);
    ok = 1; for (int i = 0; i < 12; i++) { sprintf(n, "t%d", i); ok = ok && !count(n); } steps(8); for (int i = 0; i < 12; i++) { sprintf(n, "t%d", i); ok = ok && !count(n); }
    item("p10 the power goes after the list is written and before the records are removed: none is back", ok && count("keep") == NN);

    again(); old(0, "t", "one"); all_rounds(1); keep(3); del(3, "t", 1); old(3, "t", "two"); all_rounds(1); sw(3); num_save(); boot_disk(3); ok = !there(3, "t"); all_rounds(2);
    item("p11 deleted and made again, and the power goes before the new record: the old one is not back, the new one comes", ok && count("t") == NN && says(3, "t", "two"));

    again(); old(3, "t", "x"); all_rounds(1); keep(3); { int i = slot(3, "t"); kdds_slot_hook(i, KDDS_SLOT_RECLAIM); kdds_topics[i].open = 0; } sw(3); num_save(); for (int a = 0; a < NN; a++) boot(a); boot_disk(3); all_rounds(2);
    item("p12 a full table let a topic go: that is no delete for its record either", count("t") == NN);

    again(); old(0, "t", "x"); all_rounds(1); keep(3); sw(3); { FILE_ *f = file_("/replica.tab"); if (f) ((REPLICA_DISK_TAB *)f->b)->nheld = 0; } boot_disk(3); ok = there(3, "t"); all_rounds(2);
    item("p13 the list on the disk is damaged: it is not taken", ok && count("t") == NN);

    again(); pub(3, "t", "x", 0); keep(3); sw(3); { FILE_ *f = file_("/kd_t.dat"); f->b[4] = 2; f->len = 232; vfs_unlink("/replica.tab"); } boot_disk(3); { W h = kdds_open("t", KDDS_QOS_LATEST_ONLY); kdds_close(h); } ok = there(3, "t"); steps(4);
    item("p14 a topic from a disk of an older kernel is read by a program that ends: it is not lost", ok && count("t") == NN);

    again(); old(3, "t", "x"); keep(3); sw(3); { static FILE_ l; FILE_ *f = file_("/replica.tab"); if (f) l = *f; old(3, "n", "x"); keep(3); f = file_("/replica.tab"); if (f) *f = l; } boot_disk(3); ok = there(3, "n"); all_rounds(2);
    item("p15 the list on the disk is older than a record: the topic is not deleted for that", ok && count("n") == NN && count("t") == NN);

    again(); old(0, "t", "a"); old(3, "t", "b"); round_(0, 3, -1); keep(3); sw(0); ok = rp.num[slot(3, "t")][1].c != 0; del(0, "t", 1); sw(3); num_save(); boot_disk(3); { int i = slot(3, "t"); ok = ok && i >= 0 && rp.num[i][0].c && !rp.num[i][1].c; } all_rounds(2);
    item("p16 one of two numbers was deleted, and the power goes before the record is written: only the other one is back", ok && count("t") == NN);
}

static void items(void)
{
    char n[16]; int ok;
    again(); for (int i = 1; i <= 12; i++) { sprintf(n, "t%d", i); old(0, n, "x"); } all_rounds(1); ok = count("t9") == NN;
    up[0][3] = up[3][0] = 0; for (int i = 1; i <= 12; i++) { sprintf(n, "t%d", i); del(0, n, 1); } up[0][3] = up[3][0] = 1; all_rounds(2);
    for (int i = 1; i <= 12; i++) { sprintf(n, "t%d", i); ok = ok && !count(n); }
    item("m1 twelve deletes: one who was away hears of them all", ok);

    again(); old(0, "t", "one"); all_rounds(1); del(0, "t", 1); ok = !count("t"); old(0, "t", "two"); all_rounds(2);
    ok = ok && count("t") == NN && says(3, "t", "two"); all_rounds(2);
    item("m2 a deleted name is made again: it is on all, and stays", ok && count("t") == NN);

    again(); old(0, "t", "one"); all_rounds(1); up[0][3] = up[3][0] = up[1][3] = up[3][1] = up[2][3] = up[3][2] = 0;
    del(0, "t", 1); boot(0); all_rounds(2); up[0][3] = up[3][0] = up[1][3] = up[3][1] = up[2][3] = up[3][2] = 1; round_(3, 0, -1); all_rounds(2);
    item("m3 the one who deleted starts again, and one who missed it comes back: it stays deleted", !count("t"));

    again(); old(0, "t", "one"); all_rounds(1); ok = count("t") == NN; sw(0); kdds_close(0); all_rounds(2); ok = ok && count("t") == NN;
    item("m4 the last handle is closed: that is no delete", ok);

    again(); old(0, "a", "x"); old(0, "zz", "x"); for (int i = 0; i < 9; i++) { sprintf(n, "f%d", i); old(0, n, "x"); }
    all_rounds(1); sw(0); between = hit_reclaim; round_(0, 1, -1); between = NULL; ok = there(1, "zz"); all_rounds(2);
    item("m5 a full table lets a topic go in the middle of a round: that is no delete, and it comes back", ok && count("zz") == NN);

    again(); for (int i = 0; i < 12; i++) { sprintf(n, "f%d", i); old(0, n, "x"); } all_rounds(1);
    for (int d = 0; d < 4; d++) round_(0, 1, d);
    ok = 1; for (int i = 0; i < 12; i++) { sprintf(n, "f%d", i); ok = ok && there(1, n); } all_rounds(1);
    item("m6 a part of a round is lost: nothing is deleted for that", ok && count("f11") == NN);

    again(); for (int i = 0; i < 12; i++) { sprintf(n, "f%d", i); old(0, n, "x"); } all_rounds(1); sw(0); { int i = slot(0, "f0"); kdds_topic_drop(i); }
    sw(0); between = hit_new; round_(0, 1, -1); between = NULL; ok = there(1, "f11"); all_rounds(2);
    item("m7 a topic is made in the middle of a round: the last ones are not taken for deleted", ok && count("f11") == NN);

    again(); pub(0, "t", "one", 1); ok = count("t") == NN; del(0, "t", 1); ok = ok && !count("t"); pub(0, "u", "late", 0);
    late(1, "t", "one");
    ok = ok && there(1, "t"); for (int k = 0; k < 40; k++) { for (int a = 0; a < NN; a++) ticks(a, 1); all_rounds(1); }
    item("m8 deleted before it had a number, and a packet of it comes late: it does not live", ok && !count("t"));

    again(); W h = pub(0, "t", "one", 1); sw(0); kdds_close(h); for (int k = 0; k < 8; k++) { for (int a = 0; a < NN; a++) ticks(a, 1); all_rounds(1); }
    ok = count("t") == NN; boot(3); round_(1, 3, -1);
    item("m9 published once by a short program: it lives on, also on one who starts later", ok && there(3, "t"));

    again(); for (int a = 0; a < NN; a++) old(a, "t", "x"); all_rounds(3); ok = count("t") == NN; del(2, "t", 1); all_rounds(2);
    item("m10 all made the same name apart: one delete takes it from all", ok && !count("t"));

    /* eight tables of numbers for one topic: only the four largest are kept, and it must not vanish */
    again(); up[0][1] = up[1][0] = up[2][3] = up[3][2] = 0; for (int a = 0; a < NN; a++) old(a, "t", "x"); all_rounds(1);
    for (int r = 0; r < 6; r++) { boot(r % NN); old(r % NN, "t", "y"); round_(r % NN, (r + 2) % NN, -1); }
    for (int a = 0; a < NN; a++) for (int b = 0; b < NN; b++) up[a][b] = a != b; all_rounds(3); ok = count("t") == NN; del(1, "t", 0); all_rounds(3);
    item("m11 more makings than a topic can name: it does not vanish, and can be deleted", ok && !count("t"));

    again(); old(0, "t", "one"); all_rounds(1); up[0][1] = up[1][0] = 0; del(0, "t", 1); up[0][1] = up[1][0] = 1;
    sw(1); between = NULL; int full = 0; char g[16]; while (full < KDDS_TOPIC_MAX) { sprintf(g, "g%d", full++); if (kdds_open_poll(g, 0) < 0) break; }
    old(0, "v", "x"); round_(0, 1, -1); ok = !there(1, "v"); all_rounds(1); int c0 = there(0, "v") + there(2, "v") + there(3, "v");
    item("m12 one has no room for a topic: it does not tell the others that it is deleted", ok && c0 == 3);

    again(); for (int k = 0; k < 200; k++) { boot(k % 3); old(k % 3, "t", "x"); old(k % 3, "keep", "x"); all_rounds(1); del(k % 3, "t", 1); all_rounds(1); }
    item("m13 two hundred starts and deletes, more than the list holds: what lives lives on", count("keep") == NN && !count("t"));

    /* his data has a larger data_seq than the new one, which begins in another slot */
    again(); old(0, "t", "zero"); pub(0, "t", "half", 0); pub(0, "t", "one", 0); all_rounds(1); up[0][1] = up[1][0] = 0; del(0, "t", 0); old(0, "w", "x"); old(0, "t", "two"); up[0][1] = up[1][0] = 1; round_(0, 1, -1);
    item("m14 deleted and made again while one was away: he has the new data", says(1, "t", "two"));

    again(); old(2, "t", "x"); round_(2, 1, -1); del(1, "t", 0); round_(1, 0, -1); boot(1); round_(0, 2, -1); ok = !there(2, "t"); all_rounds(2);
    item("m15 who deleted is gone, and only one who never had it heard of it: the topic is gone all the same", ok && !count("t"));

    again(); for (int k = 0; k < 200; k++) { boot(k % 4); old(k % 4, k & 4 ? "t" : "u", "x"); if (k % 3 == 0) { up[0][1] = up[1][0] = k & 1; } round_(k % 4, (k + 1) % 4, -1); }
    for (int a = 0; a < NN; a++) for (int b = 0; b < NN; b++) up[a][b] = a != b; all_rounds(4); UW f0 = replica_stats.forgot; all_rounds(3);
    item("m16 lists that are full: they settle, and are not turned over at every round", f0 > 0 && replica_stats.forgot == f0);

    again(); sw(3); rp.my_tab[0] = 2; old(3, "t", "x");
    for (int k = 0; k < 4; k++) { boot(1); rp.my_tab[0] = 100 + 2 * (UW)k; old(1, "t", "y"); round_(1, 0, -1); }
    round_(3, 0, -1); off(3, 0); del(0, "t", 1); off(3, 1); round_(3, 0, -1);
    item("m17 a number there was no place for is remembered as seen: its topic does not come back", !there(0, "t"));

    again(); for (int i = 0; i < 12; i++) { sprintf(n, "f%d", i); old(0, n, "x"); } hold(0, 1, 3); { int i = slot(1, "f0"); ok = i >= 0; kdds_slot_hook(i, KDDS_SLOT_RECLAIM); kdds_topics[i].open = 0; }
    rest(); round_(1, 0, -1); ok = ok && there(0, "f0"); all_rounds(2);
    item("m18 a full table lets a topic go that this round has just brought: that is no delete", ok && count("f0") == NN);

    again(); old(0, "t", "x"); round_(0, 3, -1); off(3, 0); ok = !there(1, "t"); del(0, "t", 1); off(3, 1); round_(3, 1, -1);
    item("m19 one who never had it is told of the delete: he does not take it from one who missed it", ok && !there(1, "t"));

    again(); old(0, "t", "x"); old(1, "t", "y"); del(0, "t", 1); ok = there(1, "t"); all_rounds(2);
    item("m20 told of a delete by one who did not know my topic of that name: mine stays", ok && count("t") == NN && says(0, "t", "y"));

    again(); old(0, "t", "x"); all_rounds(1); for (int k = 0; k < 120; k++) { boot(3); old(3, "z", "x"); round_(3, 0, -1); del(3, "z", 0); round_(3, 0, -1); }
    ok = there(1, "t"); sw(0); ok = ok && replica_stats.forgot > 0; del(0, "t", 0); round_(0, 1, -1);
    item("m21 a full list forgets what is gone, not what is there: the delete of an old topic is told", ok && !there(1, "t"));

    again(); for (int i = 0; i < 12; i++) { sprintf(n, "f%d", i); old(0, n, "x"); } all_rounds(1); del(0, "f0", 0); round_(0, 1, 3); ok = there(1, "f0"); round_(0, 1, -1);
    item("m22 the end of a round is lost: the next one deletes", ok && !there(1, "f0"));

    again(); old(2, "y", "x"); round_(2, 0, -1); for (int i = 0; i < 12; i++) { sprintf(n, "f%d", i); old(0, n, "x"); }
    sw(1); for (int i = 0; ; i++) { sprintf(n, "g%d", i); if (kdds_open_poll(n, 0) < 0) break; }
    hold(0, 1, 2); ok = !there(1, "y"); sw(1); kdds_close(0); { static Q w[64]; int k = nq; memcpy(w, q, (size_t)k * sizeof(Q)); nq = 0; round_(2, 1, -1); ok = ok && there(1, "y"); memcpy(q, w, (size_t)k * sizeof(Q)); nq = k; }
    rest(); ok = ok && there(1, "y"); round_(1, 2, -1);
    item("m23 no room at first, then another one brings it before the round ends: it stays", ok && there(2, "y"));

    /* made again at once, by programs that end (audit-319) */
    again(); brief(0, "t", "one", 1); steps(8); ok = count("t") == NN; del(0, "t", 1); steps(1); ok = ok && !count("t"); brief(0, "t", "two", 1); steps(2); ok = ok && count("t") == NN; steps(30);
    item("m24 made again by a short program 3 s after the delete: it is on all, and stays", ok && count("t") == NN && says(3, "t", "two"));

    again(); brief(0, "t", "one", 1); steps(8); del(0, "t", 1); steps(15); brief(1, "t", "two", 1); steps(2); ok = count("t") == NN; steps(30);
    item("m25 made again on another node 45 s after the delete: it is on all, and stays", ok && count("t") == NN && says(3, "t", "two"));

    again(); brief(0, "t", "one", 1); steps(8); del(0, "t", 1); steps(1); boot(1); brief(1, "t", "two", 1); steps(2); ok = count("t") == NN; steps(30);
    item("m26 made again on one who has just started and does not know of the delete: it is on all, and stays", ok && count("t") == NN && says(3, "t", "two"));

    again(); brief(0, "t", "one", 1); steps(8); boot(3); del(3, "t", 1); ok = !count("t"); steps(8);
    item("m27 deleted by one who has just started and never had it: it is deleted on all", ok && !count("t"));

    again(); pub(0, "t", "one", 1); ticks(0, 3); ok = there(1, "t"); del(1, "t", 1); ok = ok && !count("t"); steps(8);
    item("m28 deleted by one who had not heard its number yet: it is deleted on all", ok && !count("t"));

    again(); old(0, "t", "one"); all_rounds(1); del(0, "t", 1); old(1, "t", "two"); ok = !there(0, "t") && !there(2, "t"); round_(1, 2, -1); del(0, "t", 1); ok = ok && !count("t"); steps(8);
    item("m29 the same name deleted twice by one, who did not hear of the new one between: that is deleted too", ok && !count("t"));

    again(); del(3, "t", 1); late(2, "t", "one"); late(3, "t", "one"); ok = there(2, "t") && there(3, "t"); steps(8);
    item("m30 a delete is heard before the topic itself: it does not live", ok && !count("t"));

    again(); pub(1, "t", "x", 0); del(1, "t", 0); pub(0, "t", "one", 1); sw(1); { W h = kdds_open("t", KDDS_QOS_LATEST_ONLY); kdds_close(h); } sw(1); ok = rp.my_c[0] == 0; steps(4);
    item("m31 who only read a topic gives it no number of his own", ok && count("t") == NN && (sw(1), rp.my_c[0] == 0));

    again(); for (int i = 0; i < 9; i++) { sprintf(n, "f%d", i); old(0, n, "x"); } all_rounds(1); del(0, "f0", 0); del(0, "f8", 0); { int i = slot(0, "f4"); kdds_slot_hook(i, KDDS_SLOT_RECLAIM); kdds_topics[i].open = 0; }
    round_(0, 1, -1); ok = !there(1, "f0") && !there(1, "f8") && there(1, "f4") && there(1, "f3") && there(1, "f5"); all_rounds(2);
    item("m32 a full table lets go one number in the middle: the deletes before and after it are not forgotten", ok && !count("f0") && !count("f8") && count("f4") == NN);

    again(); old(0, "t", "one"); all_rounds(1); del(0, "t", 0); all_rounds(1); old(2, "t", "two"); round_(2, 3, -1); ok = !there(1, "t") && there(3, "t"); del(1, "t", 1); ok = ok && !count("t"); steps(8);
    item("m33 learns of a delete by a round, then deletes the new one of that name he did not hear of: that is deleted too", ok && !count("t"));

    again(); brief(0, "t", "one", 0); boot(3); pub(0, "t", "two", 1); ok = there(3, "t"); brief(3, "t", "three", 1); ok = ok && there(3, "t"); del(3, "t", 1); ok = ok && !count("t"); steps(8);
    item("m34 written and deleted by one who has just started and only heard a packet of it: it is deleted on all", ok && !count("t"));

    again(); brief(0, "t", "one", 1); brief(3, "t", "two", 1); off(0, 0); boot(0); ok = says(3, "t", "two"); for (int k = 0; k < 8; k++) steps(1); off(0, 1); steps(2);
    item("m35 written by one who only heard of it, and the owner is gone before his number came: it is on all, and stays", ok && count("t") == NN && says(0, "t", "two"));

    again(); pub(1, "t", "x", 0); del(1, "t", 0); sw(1); { W h = kdds_open("t", KDDS_QOS_LATEST_ONLY); pub(0, "t", "one", 1); ok = there(1, "t"); sw(1); kdds_close(h); } ok = ok && rp.my_c[0] == 0; steps(4);
    item("m36 opened before the topic came, read and closed: he gives it no number of his own either", ok && count("t") == NN && (sw(1), rp.my_c[0] == 0));
    disks();
}

/* ---- the judge ---- */
#define NIDS 64
typedef unsigned long long SET;
static SET has_[NN], met_[NN]; static int ids;
static int many;                 /* a topic would need more numbers than it can hold: a limit, not judged */
static void ideal(int a, int b) { if (__builtin_popcountll((has_[a] & ~met_[b]) | has_[b]) > REPLICA_NUM_MAX) many = 1; SET h = (has_[a] & has_[b]) | (has_[a] & ~met_[b]) | (has_[b] & ~met_[a]); has_[b] = h; met_[b] |= met_[a]; }
static void j_again(void) { again(); memset(has_, 0, sizeof has_); memset(met_, 0, sizeof met_); ids = 0; }
#define N3 3
static int op(int k);
static unsigned rnd(unsigned n);
static int mid_a, mid_k, mid_did;
static void mid(void) { static Q hold[64]; int n = nq; memcpy(hold, q, (size_t)n * sizeof(Q)); nq = 0; mid_did = op(mid_k); sw(mid_a); memcpy(q, hold, (size_t)n * sizeof(Q)); nq = n; }
static int shorts;                      /* 1 = by a short program, 2 = either */
static int op(int k)                   /* 0..: write, delete quietly, delete heard by one, round, start again */
{
    if (k < N3) { if (!has_[k]) { if (ids == NIDS) return 0; has_[k] |= 1ull << ids; met_[k] |= 1ull << ids; ids++; } if (shorts == 1 || (shorts == 2 && rnd(2))) brief(k, "t", "x", 0); else old(k, "t", "x"); return 1; }
    k -= N3;
    if (k < N3) { if (!has_[k]) return 0; has_[k] = 0; del(k, "t", 0); return 1; }
    k -= N3;
    if (k < N3 * (N3 - 1)) { int a = k / (N3 - 1), b = k % (N3 - 1); if (b >= a) b++; ideal(a, b); round_(a, b, -1); return 1; }
    k -= N3 * (N3 - 1);
    if (k < N3) { has_[k] = met_[k] = 0; boot(k); return 1; }
    k -= N3;                                         /* the rest is for `rand` */
    int kind = k / (N3 * (N3 - 1)), a = k % (N3 * (N3 - 1)) / (N3 - 1), b = k % (N3 - 1); if (b >= a) b++;
    int c = N3 - a - b;
    if (kind == 0) { has_[b] |= has_[a] & ~met_[b]; if (__builtin_popcountll(has_[b]) > REPLICA_NUM_MAX) many = 1; met_[b] |= has_[a]; round_(a, b, 0); return 1; }      /* the list is lost */
    if (kind == 1 || kind == 2) {                    /* the sender's user makes or deletes it after the list has left */
        mid_a = a; mid_k = kind == 1 ? a : N3 + a; mid_did = 0;
        sw(a); between = mid; replica_send_round((pk_node_t)b); between = NULL; if (mid_did) { ideal(a, b); flush(); return 1; }
        nq = 0; return 0;
    }
    if (kind == 6) {                                 /* a types a delete, and all hear it: also when he does not have it */
        SET d = has_[a]; if (b < c) return 0;        /* one of the two */
        for (int n = 0; n < N3; n++) if (n != a) { if (d) { has_[n] &= ~d; met_[n] |= d; } else has_[n] = 0; }
        has_[a] = 0; del(a, "t", 1); return 1;
    }
    /* on the receiver: list of a; then he deletes, makes, or hears a whole round of c; then the rest of a */
    static Q keep_[64]; static SET ha, ma; sw(a); int from = nq; replica_send_round((pk_node_t)b); int n = nq - from;
    memcpy(keep_, q + from, (size_t)n * sizeof(Q)); ha = has_[a]; ma = met_[a];
    nq = 0; q[nq++] = keep_[0]; flush();
    op(kind == 3 ? N3 + b : kind == 4 ? b : 2 * N3 + c * (N3 - 1) + (b > c ? b - 1 : b));
    nq = 0; for (int i = 1; i < n; i++) q[nq++] = keep_[i]; flush();
    if (__builtin_popcountll((ha & ~met_[b]) | has_[b]) > REPLICA_NUM_MAX) many = 1;
    { SET h = (ha & has_[b]) | (ha & ~met_[b]) | (has_[b] & ~ma); has_[b] = h; met_[b] |= ma; }
    return 1;
}
#define OPS (3 * N3 + N3 * (N3 - 1))
#define OPS_ALL (OPS + 7 * N3 * (N3 - 1))
static const char *opname(int k)
{
    static char s[30];
    if (k >= OPS) { int x = k - OPS, a = x % (N3 * (N3 - 1)) / (N3 - 1), b = x % (N3 - 1); if (b >= a) b++;
        sprintf(s, "%s%d>%d", (const char *[]){ "lost-list", "R+Wsender", "R+Dsender", "R+Dreceiver", "R+Wreceiver", "R+Rthird", "Dheard" }[x / (N3 * (N3 - 1))], a, b); return s; }
    if (k < N3) sprintf(s, "W%d", k); else if (k < 2 * N3) sprintf(s, "D%d", k - N3);
    else if (k < 2 * N3 + N3 * (N3 - 1)) { k -= 2 * N3; int a = k / (N3 - 1), b = k % (N3 - 1); if (b >= a) b++; sprintf(s, "R%d>%d", a, b); }
    else sprintf(s, "B%d", k - 2 * N3 - N3 * (N3 - 1));
    return s;
}
static long states, wrong;
static int same(void) { for (int n = 0; n < N3; n++) if (there(n, "t") != (has_[n] != 0)) return 0; return 1; }
static int settle(void)                /* everybody hears everybody, twice: all the same, and right */
{
    for (int k = 0; k < 2; k++) for (int a = 0; a < N3; a++) for (int b = 0; b < N3; b++) if (a != b) { ideal(a, b); round_(a, b, -1); }
    return same();
}
static NODE sv[8][N3]; static struct { SET h[NN], m[NN]; int ids; UW ent; } sj[8];
static void save(int d) { int w = me; sw(NN - 1); for (int n = 0; n < N3; n++) sv[d][n] = st[n]; memcpy(sj[d].h, has_, sizeof has_); memcpy(sj[d].m, met_, sizeof met_); sj[d].ids = ids; sj[d].ent = ent; sw(w); }
static void load(int d) { sw(NN - 1); for (int n = 0; n < N3; n++) st[n] = sv[d][n]; memcpy(has_, sj[d].h, sizeof has_); memcpy(met_, sj[d].m, sizeof met_); ids = sj[d].ids; ent = sj[d].ent; }
static int hist[64];
static void bad(int len) { if (wrong++ < 5) { printf("  WRONG:"); for (int i = 0; i < len; i++) printf(" %s", opname(hist[i])); printf("; has"); for (int n = 0; n < N3; n++) printf(" %d/%d", there(n, "t"), has_[n] != 0); printf("\n"); } }
static void dig(int d, int len)
{
    save(d);
    for (int k = 0; k < OPS; k++) {
        load(d); hist[d] = k;
        if (op(k) != 1) continue;
        states++;
        if (!same()) { bad(d + 1); continue; }
        if (d + 1 < len) { dig(d + 1, len); continue; }
        if (!settle()) bad(d + 1);
    }
}
static unsigned long long rs;
static unsigned rnd(unsigned n) { rs ^= rs >> 12; rs ^= rs << 25; rs ^= rs >> 27; return (unsigned)((rs * 2685821657736338717ull) >> 33) % n; }
int main(int ac, char **av)
{
    loud = getenv("T") != NULL;
    if (ac < 2 || !strcmp(av[1], "items")) { items(); printf("[replica-marks] %s\n", fails ? "RED" : "ALL PASS"); return fails != 0; }
    if (!strcmp(av[1], "all") || !strcmp(av[1], "short")) {
        shorts = av[1][0] == 's';
        int s = atoi(av[2]), len = atoi(av[3]); j_again();
        if (s >= 1) { op(0); for (int b = 1; b < N3; b++) { ideal(0, b); round_(0, b, -1); } }           /* it is on all */
        if (s >= 2) { op(2 * N3); op(N3 + 1); op(1); }                                                 /* and 1 has made it anew */
        dig(0, len); printf("[replica-marks] %s, start %d, up to %d operations: %ld states, wrong %ld\n", av[1], s, len, states, wrong); return wrong != 0;
    }
    shorts = 2; long ms = atoi(av[3]), runs = 0, over = 0; rs = 88172645463325252ull ^ ((unsigned long long)atoi(av[2]) * 1000003ull); struct timespec t0, t; clock_gettime(CLOCK_MONOTONIC, &t0);
    do {
        j_again(); many = 0; int len = 5 + (int)rnd(40), i;
        for (i = 0; i < len; i++) { int k = (int)rnd(4) ? (int)rnd(OPS - N3) : (int)rnd(8) ? OPS + (int)rnd(OPS_ALL - OPS) : (int)rnd(OPS); hist[i] = k; if (op(k) != 1) continue; if (many || !same()) break; }
        int right = i == len && settle();
        if (many) over++; else if (!right) bad(i < len ? i + 1 : len);
        runs++; clock_gettime(CLOCK_MONOTONIC, &t);
    } while ((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000 < ms);
    printf("[replica-marks] random, seed %s: %ld runs, wrong %ld (%ld more past the limit of %d numbers)\n", av[2], runs - over, wrong, over, REPLICA_NUM_MAX); return wrong != 0;
}
