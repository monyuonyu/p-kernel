/*
 * sfs_ver_test.c — [sfs-ver]: which copy of a /shared file survives (inbox #64-1, -2;
 * docs/architecture/30-module/sfs-versions.md). arch/common/sfs.c is included whole and
 * run as three nodes in one process: each has its own disk (the vfs below) and its own
 * copy of sfs.c's state, swapped in before a call. pmesh_send queues, pump() delivers.
 * -DSFS_V1 builds the same test on the sfs.c of before 2026-12-25 (no versions).
 *   v1  edited while away: the edit survives the next boot sync, on both
 *   v2  edited on both sides: both end with one copy, the other is in /shared/old
 *   v3  deleted while the peer was away, then a reboot: it stays deleted
 *   v4  written again under the same name after a delete: it reaches the others
 *   v5  the peer comes back after the mark's lifetime: still deleted, its copy in old
 *   v6  a file made far away meanwhile is not taken for a deleted one
 *   v7  more deletes than the table holds: none comes back
 *   v8  a new node gets everything, marks too
 *   v9  the same version with other bytes: both choose the same copy, the other in old
 *   v10 a transfer with a wrong byte is not written
 *   v11 a node that lost its table or a file gets the files again, and deletes nothing
 *   v12 a plain update and a repeated push leave nothing in old
 *   v13 three nodes, a mark passed on by one that did not delete
 *   v14 a peer asks between the unlink and sfs_delete: the delete still wins
 *   v15 a copy that grew over SFS_MAX_FILE_SIZE is not replaced or deleted by a peer
 *   v16 40 random runs (writes, deletes, cuts, reboots, one packet in ten lost): after
 *       a few whole syncs the three hold the same files
 * A mark that was dropped (audit-311 found the first seven red), "gone" = 400 days:
 *   xa  pushed after the last whole sync, deleted, gone; the peer is back: stays deleted
 *   xb  the same for an edit pushed after the last whole sync
 *   xc  control: as xa while the mark lives
 *   xd  missing at one sync, written again with the same bytes: not deleted
 *   xe  unreadable at one sync, readable at the next: not deleted
 *   xf  the power goes when the answer to a sync has left: a new file is not deleted
 *   xg  a new disk, made at the same uptime as the old one: a new file is not deleted
 *   xi  as xa, the mark pushed out of a full table
 *   xj  gone; one peer is back with an old copy, then another with a newer one: both dead
 *   xk  gone, and a new file under the name; the peer is back with the deleted one, which
 *       has the higher version: the new file stays, on both
 *   xl  as xa, but written by the one who comes back
 *   xm  a sync that is cut off, or loses a file, is asked for again within minutes
 *   xn  a lost file came back from a peer in an older version; the newer one still wins
 *   xo  control: a table full of files does not take one more, and does not have it deleted later
 *   xp  the table cannot be saved, then the power goes: a new file is not deleted
 *   xq  a node that heard of the delete but never of the file drops the mark; a third one
 *       brings the file: stays deleted on all three
 *   xs  in one sync one file is lost and another comes twice: not taken for a whole sync
 *   xt  the same with two answers that overlap (the first was given up)
 *   xu  the peer deleted a file and dropped the mark: one sync from it is enough, also when
 *       nothing gets back to it
 *   xv  one node holds a file whose delete it has not heard of, the other an old delete
 *       mark that the first has seen and dropped: each has seen the other's, both are dead
 * audit-312, after the mark is dropped (each red on ceab6a60):
 *   ya  a new file under the name; the deleted copy comes back by way of a third node that
 *       refuses it: the new file stays, on all three
 *   yf  the same bytes are written again: they stay
 *   yh  the new file met the deleted one on a third node, and lost by the numbers: it stays
 *   yk  as yh, the new file has the bytes the deleted one had one version earlier
 *   yd  a file nobody deleted lost by the numbers to one that was deleted: it is there again
 *   yl  the losing copy of two is gone from /shared/old on one node: it comes again
 *   ym  the same files on all nodes from before the table: one version each, and a delete holds
 *   yn  a node lost its table, not the file, which was deleted meanwhile: the mark holds
 *   yo  a delete pushed to a node that missed the last edit deletes there too, without a sync
 *   yp  the power goes after a copy took the place of another, before the table is saved: the
 *       other one is still alive
 *   yq  edited three times on one side, once on the other: the one with more edits is shown
 *   yr  a push meets a copy its sender never knew: the sender has it at once, without a sync
 *   ys  only the one who deleted asks for a sync: the peer's copy goes too
 *   yt  both tables are full and each has a version the other cannot take: they stop talking
 *   yu  a node learns from a whole sync what the other had seen: a third one's copy of a file
 *       deleted there goes, also when the one who deleted it is gone for good
 *   yv  a push that was lost is noticed by the next one, and asked for within a minute
 * audit-313, a stop or an old disk at the wrong moment (d1 d2 d7 red on 16d6648e):
 *   d1  two versions, a peer's delete of one is heard, the power goes before the table is saved:
 *       the other one, which nobody deleted, stays on all three (d1c: the same without the stop)
 *   d2  a disk is put back to an old copy and a file is written before the first sync, so its
 *       number is used twice: old and new files are all there, on both
 *   d3  control: the same, the first sync before the first write
 *   d7  as d2 with one name: both show the same copy, the other is in old on both
 *   d8  as d7, and the peer has replaced the version whose number is used again: the new one stays
 *   d9  a disk is put back, and a push comes before the first sync: the files it does not have stay
 *   da  as d2, but the node that knows the number comes only after the others have met
 *   db  as d8, more files are written after the disk was put back than before, and nothing the
 *       peer still has bears one of the numbers
 *   dc  a started node whose first peer did not answer: what it writes reaches the others within minutes
 *   dd  as da, only the one who knows the number asks; the new file is deleted then: it stays deleted
 *   de  as dd, the third node has a new disk and hears of the new number first: both files stay
 *   df  what was deleted before the copy of the disk was made stays deleted after it is put back
 *   dg  as da, a push is the first to meet the one who knows the number, with or without the version
 *   dh  as d1, the deleted version is not the one its node had: its copy is in old at the stop
 * audit-315 (e1 e2 e3 e3m and the w items red on b616a38f):
 *   e1  a disk is put back, and an unchanged file is pushed before the first sync: the newer version
 *       the peer has is not replaced by it
 *   e2  deleted, the disk put back to before the delete, the file pushed before the first sync: it
 *       stays deleted (e2c: the first sync before the push)
 *   e3  two versions; the user writes the hidden one back, and a packet comes before sfs_push: his
 *       choice is shown (e3c: nothing comes between; e3m: with mv, which tells sfs nothing; e3r: as e3m,
 *       some time after a restart)
 *   e5  a number is used twice between two deleted ones: neither of the two comes back
 *   e6  two numbers used twice, noticed one after the other: all four files are there
 *   e7  a disk is put back, it is noticed, the table cannot be saved, the power goes; a file is
 *       deleted before the next meeting: it stays deleted (e8: it is noticed while the table is saved)
 *   e9  as e1, a third node was heard, but the table cannot be saved: the list that goes with the push
 *       names no number that is not on the disk
 *   ea  as e3m, after a restart, sfs has looked at the name, and the first packet is not a list
 *   s1  a file in a folder that the peer does not have gets there, and the sync is whole; so does a
 *       change of it, and a delete
 *   s2  as s1, its losing version comes back from /shared/old after the folder is gone
 * files over 2 KB, written by sfs_boot_task (naps: the others run while a sender waits):
 *   b1  the user writes the same name while such a file waits to be written: both versions stay
 *   b2  a push that comes while such a file waits: it is there within a minute
 *   b3  eight files of 30 KB in one sync: all there, whole at the first try (b4: both have eight, and ask at once)
 *   b5  deleted by its writer while it waits to be written: it is not written
 *   b6  a sync of what the other has already, files and then marks: no wait for an answer that does not come
 *   w1 w2 w5 w10 (built with -DSFS_SILENT -DNN=12): so many peers are up and never answer (nodes
 *       without /shared) before the one that does: what a started node writes is there in 5 s,
 *       and what was written while it was off is there after 30 s for each of them
 *   wl  as w2, the one that answers cannot be reached at first: 15 s
 *   xr  60 random runs with marks dropped: all three agree, and what was deleted on a node
 *       that had it is on none; what nobody replaced or deleted is still somewhere
 */
#include "../../arch/common/sfs.c"
#include <stdio.h>
#include <string.h>
/* not <stdlib.h>: its int64_t is not the kernel's */
void *malloc(size_t); void free(void *); void abort(void); char *getenv(const char *);

#ifndef NN
#define NN 3
#endif
#ifndef NF
#define NF 160
#endif
#ifndef FSZ
#define FSZ 34000        /* the version table is a file too; v15 needs one over 32 KB */
#endif
typedef struct { char name[128]; UB data[FSZ]; UW len; int used; } FILE_;
static FILE_ disk[NN][NF];
static int no_table;              /* 1: the version table cannot be saved */
static char dirs[4][8][64];       /* the folders of a node; only s1 and s2 look (tree) */
static int ndir[4], tree;
static void (*mid)(void);         /* called once while the version table is being saved */
#if defined(SFS_PAR)              /* sfs_par_test.c: sleeps, sends, disk writes, locks and lines are its own */
static void par_sleep(long); static W par_send(pk_node_t, const UB *, UH); static void par_disk(const char *, UW); static void par_print(const UB *, INT);
static int par_locks;
#endif
static int me_;
pk_node_t drpc_my_node = 0;
BOOL vfs_ready = TRUE;
DNODE_TABLE_DEFINE

/* ---- the vfs: a flat list of names per node ---- */
static struct { FILE_ *f; UW at; } fdt[8];
static FILE_ *ff(int n, const char *p)
{ for (int i = 0; i < NF; i++) if (disk[n][i].used && !strcmp(disk[n][i].name, p)) return &disk[n][i]; return NULL; }
static INT fdnew(FILE_ *f) { for (int i = 0; i < 8; i++) if (!fdt[i].f) { fdt[i].f = f; fdt[i].at = 0; return i; } abort(); }
INT  vfs_open(const char *p) { FILE_ *f = ff(me_, p); return f ? fdnew(f) : -1; }
static int homeless(const char *p)      /* the folder p goes to is not there */
{
    char d[128]; snprintf(d, sizeof d, "%s", p); *strrchr(d, '/') = 0;
    if (!tree || !strcmp(d, "/shared") || !strcmp(d, "/shared/old")) return 0;
    for (int i = 0; i < ndir[me_]; i++) if (!strcmp(dirs[me_][i], d)) return 0;
    return 1;
}
INT  vfs_create(const char *p)
{
    if (homeless(p)) return -1;
    FILE_ *f = ff(me_, p);
    for (int i = 0; !f && i < NF; i++) if (!disk[me_][i].used) { f = &disk[me_][i]; f->used = 1; snprintf(f->name, sizeof f->name, "%s", p); }
    if (!f) abort();
    f->len = 0; return fdnew(f);
}
INT  vfs_read(INT d, void *b, UW n)
{ FILE_ *f = fdt[d].f; UW l = f->len - fdt[d].at; if (n > l) n = l; memcpy(b, f->data + fdt[d].at, n); fdt[d].at += n; return (INT)n; }
INT  vfs_write(INT d, const void *b, UW n)
{
#if defined(SFS_PAR)
    par_disk(fdt[d].f->name, n);
#endif
  FILE_ *f = fdt[d].f; if (fdt[d].at + n > FSZ) return -1; memcpy(f->data + fdt[d].at, b, n); fdt[d].at += n; f->len = fdt[d].at; return (INT)n; }
void vfs_close(INT d) { fdt[d].f = NULL; }
UW   vfs_fsize(INT d) { return fdt[d].f->len; }
INT  vfs_unlink(const char *p) { FILE_ *f = ff(me_, p); if (!f) return -1; f->used = 0; return 0; }
INT  vfs_rename(const char *o, const char *p)
{ FILE_ *f = ff(me_, o), *g = ff(me_, p); if (mid && !strcmp(p, "/shared/.sfs_ver")) { void (*m)(void) = mid; mid = NULL; m(); } if (!f || homeless(p) || (no_table && !strcmp(p, "/shared/.sfs_ver"))) return -1; if (g && g != f) g->used = 0; snprintf(f->name, sizeof f->name, "%s", p); return 0; }
INT  vfs_mkdir(const char *p)
{ if (!tree) return 0; if (homeless(p) || ndir[me_] == 8) return -1; for (int i = 0; i < ndir[me_]; i++) if (!strcmp(dirs[me_][i], p)) return -1; snprintf(dirs[me_][ndir[me_]++], 64, "%s", p); return 0; }
INT  vfs_readdir(const char *p, VFS_DIRENT *e, INT max)
{
    INT n = 0; size_t l = strlen(p);
#if defined(SFS_PAR)
    par_disk(p, 0);
#endif
    for (int i = 0; i < NF && n < max; i++) {
        const char *q = disk[me_][i].name;
        if (!disk[me_][i].used || strncmp(q, p, l) || q[l] != '/' || q[l + 1] == '.' || strchr(q + l + 1, '/')) continue;
        snprintf(e[n].name, sizeof e[n].name, "%s", q + l + 1); e[n].size = disk[me_][i].len; e[n].is_dir = FALSE; n++;
    }
    return n;
}

/* ---- the net ---- */
typedef struct Q { struct Q *next; int src, dst; UH len; UB b[1400]; } Q;
static Q *qh, *qt;
static int up[NN][NN], spoil, lossy, drop_at, drop_on, twice_at;   /* twice_at: the n-th packet comes twice; drop_at: lose the n-th packet from now, drop_on: and all after it */
static int tap_on;
static FILE_ at_end[NF];         /* node 0's disk when its SFS_SYNC_END left */
static unsigned long long rs = 88172645463325252ull;
static unsigned rnd(unsigned n) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (unsigned)((rs >> 20) % n); }
W pmesh_send(pk_node_t d, UH p, const UB *b, UH n)
{
    (void)p;
#if defined(SFS_PAR)
    return d >= NN ? -1 : par_send(d, b, n);
#endif
    if (d >= NN || !up[me_][d]) return -1;
    if (lossy && rnd(10) == 0) return 0;
    if (drop_at && --drop_at == 0) { drop_at = drop_on; return 0; }
#if !defined(SFS_V1)
    if (tap_on && me_ == 0 && ((const SFS_PKT *)b)->type == SFS_SYNC_END) memcpy(at_end, disk[0], sizeof at_end);
#endif
    int again = twice_at && --twice_at == 0;
twice:;
    Q *q = malloc(sizeof *q); q->next = NULL; q->src = me_; q->dst = d; q->len = n; memcpy(q->b, b, n);
    if (spoil && ((SFS_PKT *)q->b)->type == SFS_FILE_CHUNK) ((SFS_PKT *)q->b)->data[0] ^= 1;
    if (qt) qt->next = q; else qh = q;
    qt = q;
    if (again) { again = 0; goto twice; }
    return 0;
}
INT  pmesh_bind(UH p, pmesh_recv_fn f) { (void)p; (void)f; return 0; }
static void nap(RELTIM t);
#if defined(SFS_PAR)
ER   tk_dly_tsk(RELTIM t) { par_sleep((long)t); return E_OK; }
#else
ER   tk_dly_tsk(RELTIM t) { nap(t); return E_OK; }
#endif
void tk_ext_tsk(void) {}
static UW otm = 1000;
int  sign_entropy(unsigned char *o, int n) { static unsigned x = 7; while (n--) { x = x * 1103515245u + 12345u; *o++ = (unsigned char)(x >> 16); } return 0; }
ER   tk_get_otm(SYSTIM *t) { t->hi = 0; t->lo = otm += 7; return E_OK; }
ID   tk_cre_mtx(CONST T_CMTX *c) { (void)c; return 1; }
#if defined(SFS_PAR)
ER   tk_loc_mtx(ID i, TMO t) { (void)i; (void)t; par_locks++; return E_OK; }
ER   tk_unl_mtx(ID i) { (void)i; par_locks--; return E_OK; }
void sio_send_frame(const UB *b, INT n) { par_print(b, n); }
#else
ER   tk_loc_mtx(ID i, TMO t) { (void)i; (void)t; return E_OK; }
ER   tk_unl_mtx(ID i) { (void)i; return E_OK; }
void sio_send_frame(const UB *b, INT n) { if (getenv("V")) printf("%d| %.*s", me_, n, b); }
#endif

/* ---- three nodes ---- */
#if defined(SFS_V1)
static struct { char t[SFS_TOMB_MAX][SFS_PATH_MAX]; UB a[SFS_TOMB_MAX]; UB rx[sizeof sfs_rx_state]; } st[NN];
static void out(int n) { memcpy(st[n].t, sfs_tomb, sizeof sfs_tomb); memcpy(st[n].a, sfs_tomb_active, sizeof sfs_tomb_active); memcpy(st[n].rx, &sfs_rx_state, sizeof sfs_rx_state); }
static void in(int n)  { memcpy(sfs_tomb, st[n].t, sizeof sfs_tomb); memcpy(sfs_tomb_active, st[n].a, sizeof sfs_tomb_active); memcpy(&sfs_rx_state, st[n].rx, sizeof sfs_rx_state); }
static void days(int n, int d) { (void)n; (void)d; }
static int marks(int n) { (void)n; return 0; }
#define MANY (SFS_TOMB_MAX + 8)
#else
static struct { UB tab[sizeof sfs_tab]; UB rx[sizeof sfs_rx_state]; UB sync[sizeof sfs_sync]; BOOL ok; } st[NN];
static void out(int n) { memcpy(st[n].tab, &sfs_tab, sizeof sfs_tab); memcpy(st[n].rx, &sfs_rx_state, sizeof sfs_rx_state); memcpy(st[n].sync, &sfs_sync, sizeof sfs_sync); st[n].ok = sfs_tab_ok; }
static void in(int n)  { memcpy(&sfs_tab, st[n].tab, sizeof sfs_tab); memcpy(&sfs_rx_state, st[n].rx, sizeof sfs_rx_state); memcpy(&sfs_sync, st[n].sync, sizeof sfs_sync); sfs_tab_ok = st[n].ok; }
static void sw(int n);
static void days(int n, int d) { sw(n); tab_load(); sfs_tab.hours += (UW)d * 24; tab_save(); tab_flush(); }
static int marks(int n) { int c = 0; sw(n); for (int i = 0; i < SFS_ENT_MAX; i++) c += sfs_tab.e[i].used && sfs_tab.e[i].dead; return c; }
#define MANY (SFS_ENT_MAX + 8)
#endif
static void sw(int n) { if (n == me_) return; out(me_); me_ = n; drpc_my_node = (pk_node_t)n; in(n); }
static void boot(int n) { sw(n); sfs_init(); }
static void link_(int a, int b, int on) { up[a][b] = up[b][a] = on; }
static int still = -1;           /* this node's sfs_boot_task does nothing: its table is not saved */
/* what sfs_boot_task does between its waits, on every node (the old sfs.c has none) */
static void work(void)
{
#if !defined(SFS_V1)
    int was = me_;
    for (int n = 0; n < NN; n++) if (n != still) { sw(n); sfs_work(); }
    sw(was);
#endif
}
static int few;                  /* > 0: only some of the packets on the way arrive now, the others later */
static long most, arrived;       /* most > 0: after so many packets the rest is thrown away */
static void pump(void) { int k = few ? (int)rnd((unsigned)few) : -1; if (few && rnd(2)) work(); while (qh && k--) { Q *q = qh; qh = q->next; if (!qh) qt = NULL; sw(q->dst); if (!most || ++arrived <= most) sfs_rx((pk_node_t)q->src, SFS_PORT, q->b, q->len); free(q); if (!qh) work(); } }
/* naps: while a node sleeps in the middle of its work, what is on the way arrives, and every 250 ms the
 * other nodes look; one that sleeps itself (room) does what it does between its sleeps */
#ifndef LONGEST
#define LONGEST 14000       /* b3 and b4: ms asleep */
#endif
static int naps;
static long ms;                  /* slept so far */
static void arrive(void) { for (int k = 0; qh && k < 400; k++) { Q *q = qh; qh = q->next; if (!qh) qt = NULL; sw(q->dst); sfs_rx((pk_node_t)q->src, SFS_PORT, q->b, q->len); free(q); } }
static void nap(RELTIM t)
{
    static int asleep[NN];
    if (!naps) return;
    int was = me_; long at = ms / TICK; ms += (long)t; asleep[was]++;
    arrive();
    if (ms / TICK != at) for (int n = 0; n < NN; n++) if (n != was) { sw(n); if (!asleep[n]) sfs_work(); else { store_full(); ack(FALSE); } }
    sw(was); asleep[was]--;
}
static void sync_(int n, int m) { sw(n); if (up[n][m]) sync_request((pk_node_t)m); pump(); }
static void both(int a, int b) { sync_(a, b); sync_(b, a); }
static void put_(int n, const char *p, const char *txt)
{ sw(n); INT d = vfs_create(p); if (d < 0) return; vfs_write(d, txt, (UW)strlen(txt)); vfs_close(d); sfs_push(p); pump(); }
static void rm_(int n, const char *p) { sw(n); if (vfs_unlink(p) == 0) sfs_delete(p); pump(); }
static int has(int n, const char *p, const char *txt)
{ FILE_ *f = ff(n, p); return f && f->len == strlen(txt) && !memcmp(f->data, txt, f->len); }
static int old_(int n, const char *txt)       /* a file under /shared/old with these bytes; txt NULL = how many */
{
    int c = 0;
    for (int i = 0; i < NF; i++) {
        FILE_ *f = &disk[n][i];
        if (!f->used || strncmp(f->name, "/shared/old/", 12)) continue;
        c += !txt || (f->len == strlen(txt) && !memcmp(f->data, txt, f->len));
    }
    return c;
}
static void fresh(void)
{
    for (int a = 0; a < NN; a++) for (int i = 0; i < NF; i++) disk[a][i].used = 0;
    memset(st, 0, sizeof st);
    for (int a = 0; a < NN; a++) for (int b = 0; b < NN; b++) up[a][b] = a != b;
    for (int a = 0; a < NN; a++) { DROWW(a).state = DNODE_ALIVE; boot(a); }
}
static void two(void) { fresh(); link_(0, 2, 0); link_(1, 2, 0); }
static void minutes(int m) { for (int i = 0; i < m * 240; i++) { work(); pump(); } }   /* sfs_boot_task looks 4 times a second */
static int fails;
static void check(const char *what, int ok)
{ printf("[sfs-ver] %s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) fails++; }

#define F "/shared/f.txt"
static Q *hello;                 /* e8: a packet of node 1, for node 0 */
static void hello_in(void) { sfs_rx(1, SFS_PORT, hello->b, hello->len); }
#if defined(SFS_SILENT)
/* quarter seconds until node a has txt in p */
static long until_(int a, const char *p, const char *txt, int late)
{
    long t = 0;
    for (; !has(a, p, txt) && t < 3600 * 4; t++) { if (late && t == 5 * 4) link_(0, a, 1); work(); pump(); }
    return t;
}
int main(void)
{
    static const int silent[] = { 1, 2, 5, 10, 2 };
    char w[128];
    for (int i = 0; i < 5; i++) {
        int k = silent[i], a = k + 1, late = i == 4;
        fresh(); for (int n = 1; n < NN; n++) if (n != a) { up[n][0] = 0; if (n > a) DROWW(n).state = DNODE_DEAD; }
        put_(0, F, "one"); both(0, a); both(a, 0); int ok = has(a, F, "one");
        link_(0, a, 0); put_(a, "/shared/his", "his"); link_(0, a, !late);
        boot(0); sw(0); tab_load(); sfs_boot_sync(); put_(0, F, "two");
        long t = until_(a, F, "two", late), u = t + until_(0, "/shared/his", "his", 0);
        snprintf(w, sizeof w, "w%d silent peers before the one that answers: there in 5 s, his after 30 s for each (%ld s; %ld s)", k, t / 4, u / 4);
        if (late) snprintf(w, sizeof w, "wl the one that answers cannot be reached at first: there in 15 s (%ld s; his %ld s)", t / 4, u / 4);
        check(w, ok && t <= (late ? 60 : 20) && u <= (k * 30 + 5) * 4);
    }
    printf("[sfs-ver] %s\n", fails ? "RED" : "ALL PASS");
    return fails != 0;
}
#else
int main(void)
{
    char p[64]; int i, ok;

    fresh(); link_(0, 2, 0); link_(1, 2, 0);              /* two nodes, unless said */
    put_(0, F, "one"); both(0, 1);
    link_(0, 1, 0); put_(1, F, "two, edited away"); link_(0, 1, 1);
    boot(1); sync_(1, 0);
    check("v1 an edit made while away survives the boot sync, on both",
          has(1, F, "two, edited away") && has(0, F, "two, edited away"));

    fresh(); link_(0, 2, 0); link_(1, 2, 0);
    put_(0, F, "one"); both(0, 1); link_(0, 1, 0);
    put_(0, F, "A side"); put_(1, F, "B side"); link_(0, 1, 1); both(0, 1);
    ok = has(0, F, "A side") && has(1, F, "A side") && old_(1, "B side") == 1 && old_(0, "A side") == 0;
    ok |= has(0, F, "B side") && has(1, F, "B side") && old_(0, "A side") == 1 && old_(1, "B side") == 0;
    check("v2 edited on both sides: one copy on both, the other in old", ok);

    fresh(); link_(0, 2, 0); link_(1, 2, 0);
    put_(0, F, "one"); both(0, 1); link_(0, 1, 0);
    rm_(0, F); boot(0); link_(0, 1, 1); boot(1); both(0, 1);
    check("v3 deleted while the peer was away, then a reboot: it stays deleted", !ff(0, F) && !ff(1, F));

    fresh(); link_(0, 2, 0); link_(1, 2, 0);
    put_(0, F, "one"); rm_(0, F); put_(0, F, "again"); both(0, 1);
    check("v4 written again after a delete: it reaches the peer", has(0, F, "again") && has(1, F, "again"));

    fresh(); link_(0, 2, 0); link_(1, 2, 0);
    put_(0, F, "one"); both(0, 1); link_(0, 1, 0);
    rm_(0, F); days(0, 400); boot(0); put_(0, "/shared/g.txt", "g"); link_(0, 1, 1);
    i = marks(0);                              /* 0: the mark itself is gone */
    boot(1); both(1, 0);
    check("v5 back after the mark's lifetime: still deleted, the copy in old",
          i == 0 && !ff(0, F) && !ff(1, F) && old_(1, "one") == 1 && has(1, "/shared/g.txt", "g"));

    fresh(); link_(0, 2, 0); link_(1, 2, 0);
    put_(0, F, "one"); both(0, 1); link_(0, 1, 0);
    put_(1, "/shared/new.txt", "made away"); days(0, 400); days(1, 400); link_(0, 1, 1); both(0, 1);
    check("v6 a file made away meanwhile is not taken for a deleted one",
          has(0, "/shared/new.txt", "made away") && has(1, "/shared/new.txt", "made away"));

    fresh(); link_(0, 2, 0); link_(1, 2, 0);
    for (i = 0; i < 20; i++) { snprintf(p, sizeof p, "/shared/m%d", i); put_(0, p, "x"); }
    both(0, 1); link_(0, 1, 0);
    for (i = 0; i < 20; i++) { snprintf(p, sizeof p, "/shared/m%d", i); rm_(0, p); }
    for (i = 0; i < MANY; i++) { snprintf(p, sizeof p, "/shared/t%d", i); put_(0, p, "y"); rm_(0, p); }
    link_(0, 1, 1); both(1, 0);
    for (ok = 1, i = 0; i < 20; i++) { snprintf(p, sizeof p, "/shared/m%d", i); if (ff(0, p) || ff(1, p)) ok = 0; }
    check("v7 more deletes than the table holds: none comes back", ok);

    fresh(); link_(0, 2, 0); link_(1, 2, 0);
    put_(0, F, "one"); put_(0, "/shared/d", "d"); rm_(0, "/shared/d"); days(0, 80);
    link_(0, 2, 1); sync_(2, 0);
    check("v8 a new node gets the files, not the deleted one", has(2, F, "one") && !ff(2, "/shared/d"));

    fresh(); link_(0, 2, 0); link_(1, 2, 0); link_(0, 1, 0);
    sw(0); i = vfs_create(F); vfs_write(i, "from A", 6); vfs_close(i);     /* files from before the table */
    sw(1); i = vfs_create(F); vfs_write(i, "from B", 6); vfs_close(i);
    link_(0, 1, 1); both(0, 1);
    ok = has(0, F, "from A") && has(1, F, "from A") && old_(1, "from B") == 1;
    ok |= has(0, F, "from B") && has(1, F, "from B") && old_(0, "from A") == 1;
    check("v9 the same version, other bytes: both choose the same copy, the other in old", ok);

    fresh(); link_(0, 2, 0); link_(1, 2, 0);
    put_(0, F, "one"); both(0, 1); spoil = 1; put_(0, F, "two"); spoil = 0;
    ok = has(1, F, "one"); both(0, 1);
    check("v10 a transfer with a wrong byte is not written; the next sync brings it", ok && has(1, F, "two"));

    fresh(); link_(0, 2, 0); link_(1, 2, 0);
    put_(0, F, "one"); put_(0, "/shared/g.txt", "g"); both(0, 1); both(0, 1);
    sw(1); vfs_unlink(F); both(1, 0); ok = has(0, F, "one") && has(1, F, "one");
    for (i = 0; i < NF; i++) disk[1][i].used = 0;                          /* a new disk */
    boot(1); both(1, 0); both(0, 1);
    ok = ok && has(0, F, "one") && has(1, F, "one") && has(0, "/shared/g.txt", "g") && has(1, "/shared/g.txt", "g");
    check("v11 a lost file or table: the files come again, nothing is deleted", ok);

    fresh(); link_(0, 2, 0); link_(1, 2, 0);
    put_(0, F, "one"); put_(0, F, "two"); sw(0); sfs_push(F); pump(); both(0, 1); put_(1, F, "three"); rm_(0, F);
    check("v12 updates in turn and a delete leave nothing in old", !ff(1, F) && old_(0, NULL) + old_(1, NULL) == 0);

    fresh();
    put_(0, F, "one"); both(0, 1); both(0, 2); both(1, 2);
    link_(0, 2, 0); link_(1, 2, 0); rm_(0, F); boot(1); link_(1, 2, 1); boot(2); both(2, 1);
    check("v13 a peer that heard of the delete tells the third", !ff(1, F) && !ff(2, F));

    fresh(); link_(0, 2, 0); link_(1, 2, 0);
    put_(0, F, "one"); put_(0, F, "two"); both(0, 1);
    sw(0); vfs_unlink(F); sync_(1, 0); sw(0); sfs_delete(F); pump(); both(0, 1);
    check("v14 a peer asks between the unlink and sfs_delete: the delete wins", !ff(0, F) && !ff(1, F));

    fresh(); link_(0, 2, 0); link_(1, 2, 0);
    put_(0, F, "one"); both(0, 1);
    static char bigt[SFS_MAX_FILE_SIZE + 2];
    memset(bigt, 'b', SFS_MAX_FILE_SIZE + 1);
    put_(1, F, bigt); put_(0, F, "two"); ok = has(1, F, bigt); rm_(0, F); both(0, 1);
    check("v15 a copy grown over the size limit is left alone", ok && has(1, F, bigt));

    for (ok = 1, i = 0; i < 40 && ok; i++) {
        fresh(); lossy = 1;
        for (int k = 0; k < 40; k++) {
            int n = (int)rnd(NN), m = (n + 1 + (int)rnd(NN - 1)) % NN; char t[32];
            snprintf(p, sizeof p, "/shared/r%u", rnd(4)); snprintf(t, sizeof t, "run %d op %d", i, k);
            switch (rnd(6)) {
            case 0: case 1: put_(n, p, t); break;
            case 2: rm_(n, p); break;
            case 3: link_(n, m, (int)rnd(2)); break;
            case 4: boot(n); break;
            case 5: sync_(n, m); break;
            }
        }
        lossy = 0;
        for (int a = 0; a < NN; a++) for (int b = 0; b < NN; b++) up[a][b] = a != b;
        for (int r = 0; r < 3; r++) { both(0, 1); both(1, 2); both(2, 0); }
        for (int k = 0; k < 4; k++) {
            snprintf(p, sizeof p, "/shared/r%d", k);
            FILE_ *a = ff(0, p);
            for (int n = 1; n < NN; n++) {
                FILE_ *b = ff(n, p);
                if (!a != !b || (a && (a->len != b->len || memcmp(a->data, b->data, a->len)))) {
                    printf("run %d: %s differs on 0 and %d\n", i, p, n); ok = 0;
                }
            }
        }
    }
    check("v16 random runs with loss, cuts and reboots end with the same files on all three", ok);

#if !defined(SFS_V1)
#define ALL3(t) (has(0, F, t) && has(1, F, t) && has(2, F, t))
#define MEET() do { for (int a = 0; a < NN; a++) for (int b = 0; b < NN; b++) up[a][b] = a != b; for (int r = 0; r < 3; r++) { both(0, 1); both(0, 2); both(1, 2); } } while (0)
/* a started node gives none of its new numbers away before it has heard a peer: a push from n will do */
#define HEAR(n) put_(n, "/shared/w", "w")
#define GONE(n) do { days(n, 400); boot(n); } while (0)
    two(); both(0, 1); put_(0, F, "one"); link_(0, 1, 0);
    rm_(0, F); GONE(0); link_(0, 1, 1); boot(1); both(1, 0); both(0, 1);
    check("xa pushed after the last whole sync, deleted, the mark gone: stays deleted", !ff(0, F) && !ff(1, F));

    two(); put_(0, F, "one"); both(0, 1); put_(0, F, "two"); link_(0, 1, 0);
    rm_(0, F); GONE(0); link_(0, 1, 1); boot(1); both(1, 0); both(0, 1);
    check("xb edited after the last whole sync, deleted, the mark gone: stays deleted", !ff(0, F) && !ff(1, F));

    two(); both(0, 1); put_(0, F, "one"); link_(0, 1, 0);
    rm_(0, F); boot(0); link_(0, 1, 1); boot(1); both(1, 0); both(0, 1);
    check("xc control: as xa while the mark lives", !ff(0, F) && !ff(1, F));

    two(); put_(0, "/shared/g.txt", "g"); link_(0, 1, 0); put_(0, F, "one"); link_(0, 1, 1);
    sw(0); vfs_unlink(F); both(1, 0);
    put_(0, F, "one"); both(0, 1);
    check("xd missing at one sync, written again: a live file is not deleted", has(0, F, "one") && has(1, F, "one"));

    two(); link_(0, 1, 0); put_(0, F, "one"); link_(0, 1, 1);
    { FILE_ *f = ff(0, F); f->name[0] = '#'; both(1, 0); f->name[0] = '/'; }
    both(1, 0); both(0, 1);
    check("xe unreadable at one sync: a live file is not deleted", has(0, F, "one") && has(1, F, "one"));

    two(); put_(0, "/shared/g.txt", "g"); both(0, 1); both(1, 0);
    { sw(0); INT d = vfs_create("/shared/h.txt"); vfs_write(d, "h", 1); vfs_close(d); }   /* found by the scan of the answer */
    tap_on = 1; sync_(1, 0); tap_on = 0;
    sw(1); memcpy(disk[0], at_end, sizeof at_end);
    link_(0, 1, 0); boot(0); put_(0, F, "new after the stop"); link_(0, 1, 1); both(1, 0); both(0, 1);
    check("xf the power goes when the answer has left: a new file is not deleted",
          has(0, F, "new after the stop") && has(1, F, "new after the stop"));

    two(); otm = 1000; sw(0); tab_load(); put_(0, "/shared/g.txt", "g"); put_(0, "/shared/h.txt", "h"); both(1, 0);
    for (i = 0; i < NF; i++) disk[0][i].used = 0;
    link_(0, 1, 0); boot(0); otm = 1000; put_(0, F, "on the new disk"); link_(0, 1, 1); both(1, 0); both(0, 1);
    check("xg a new disk at the same uptime: a new file is not deleted", has(0, F, "on the new disk") && has(1, F, "on the new disk"));

    two(); both(0, 1); put_(0, F, "one"); link_(0, 1, 0); rm_(0, F);
    for (i = 0; i < MANY; i++) { snprintf(p, sizeof p, "/shared/t%d", i); put_(0, p, "y"); rm_(0, p); }
    link_(0, 1, 1); both(1, 0); both(0, 1);
    check("xi as xa, the mark pushed out of a full table: stays deleted", !ff(0, F) && !ff(1, F));

    fresh(); put_(0, F, "one"); both(1, 0); both(2, 0); both(0, 1); both(0, 2);
    link_(1, 0, 0); link_(1, 2, 0); put_(0, F, "two"); put_(0, F, "three"); both(0, 2);
    link_(2, 0, 0); rm_(0, F); GONE(0);
    link_(1, 0, 1); both(1, 0); link_(2, 0, 1); both(2, 0); both(0, 1); both(1, 0);
    check("xj two old copies come back one after the other: both stay deleted", !ff(0, F) && !ff(1, F) && !ff(2, F));

    two(); put_(0, F, "one"); put_(0, F, "two"); put_(0, F, "three"); both(0, 1); both(1, 0); link_(0, 1, 0);
    rm_(0, F); GONE(0); put_(0, "/shared/z", "z"); put_(0, F, "a new file"); link_(0, 1, 1); boot(1); both(1, 0); both(0, 1);
    check("xk a new file under the name of a deleted one stays", has(0, F, "a new file") && has(1, F, "a new file"));

    two(); both(0, 1); both(1, 0); put_(1, F, "one"); link_(0, 1, 0);
    rm_(0, F); GONE(0); link_(0, 1, 1); boot(1); both(1, 0); both(0, 1);
    check("xl written by the one who comes back, deleted by the other: stays deleted", !ff(0, F) && !ff(1, F));

    for (ok = 1, i = 0; i < 2; i++) {
        two(); link_(0, 1, 0); for (int k = 0; k < 3; k++) { snprintf(p, sizeof p, "/shared/c%d", k); put_(0, p, "c"); }
        link_(0, 1, 1); drop_at = 5; drop_on = !i;           /* the request, the seen numbers and one file pass */
        sync_(1, 0); int part = ff(1, "/shared/c1") == NULL;
        drop_at = drop_on = 0; minutes(5);
        ok = ok && part && has(1, "/shared/c0", "c") && has(1, "/shared/c1", "c") && has(1, "/shared/c2", "c");
    }
    check("xm a sync that was cut off is asked for again within minutes", ok);

    fresh(); put_(0, F, "one"); both(1, 0); both(2, 0);
    link_(1, 0, 0); link_(1, 2, 0); put_(0, F, "two"); both(2, 0); both(0, 2); link_(2, 0, 0);
    sw(0); vfs_unlink(F); link_(1, 0, 1); both(0, 1); ok = has(0, F, "one"); both(1, 0);
    link_(2, 0, 1); link_(1, 2, 1); both(2, 1); both(0, 2); both(1, 0); both(2, 0);
    check("xn a lost file came back older; the newer one still wins", ok && has(0, F, "two") && has(1, F, "two") && has(2, F, "two"));

    two(); link_(0, 1, 0);
    for (i = 0; i < SFS_ENT_MAX; i++) { snprintf(p, sizeof p, "/shared/n%d", i); put_(1, p, "n"); }
    link_(0, 1, 1); put_(0, F, "one"); both(1, 0); both(0, 1); both(1, 0);
    check("xo a full table does not take one more, and does not have it deleted", has(0, F, "one"));

    two(); put_(0, "/shared/g.txt", "g"); both(0, 1); both(1, 0);
    no_table = 1; put_(0, "/shared/h.txt", "h"); both(1, 0); no_table = 0;
    link_(0, 1, 0); boot(0); put_(0, F, "new after the stop"); link_(0, 1, 1); both(1, 0); both(0, 1);
    check("xp the table could not be saved, then a stop: a new file is not deleted",
          has(0, F, "new after the stop") && has(1, F, "new after the stop"));

    fresh(); link_(1, 0, 0); link_(1, 2, 0); put_(0, F, "one"); both(0, 2); both(2, 0);
    link_(0, 2, 0); link_(1, 2, 1); drop_on = 0; rm_(2, F);       /* 1 hears it as a push */
    link_(1, 2, 0); GONE(1); put_(1, "/shared/z", "z"); link_(0, 1, 1); both(0, 1); both(1, 0);
    ok = !ff(0, F) && !ff(1, F);                      /* also if 2 never comes back */
    link_(1, 2, 1); link_(0, 2, 1); both(1, 2); both(2, 0); both(0, 1);
    check("xq the mark dropped by one that never had the file: stays deleted", ok && !ff(0, F) && !ff(1, F) && !ff(2, F));

    /* node 0 has c0 c2 c1, node 1 has c0 c2; the answer is the seen numbers, START CHUNK for each, the end.
     * Lost: c1's START (its chunk then belongs to nothing). Twice: c0's START. */
    two(); put_(0, "/shared/c0", "c"); put_(0, "/shared/c2", "c"); link_(0, 1, 0); put_(0, "/shared/c1", "c"); link_(0, 1, 1);
    drop_at = 7; twice_at = 3; sync_(1, 0); drop_at = twice_at = 0;
    ok = !ff(1, "/shared/c1"); minutes(3); both(0, 1); both(1, 0);
    check("xs one file lost and another twice is not a whole sync", ok && has(0, "/shared/c1", "c") && has(1, "/shared/c1", "c"));

    /* the late first answer brings c0 c1 (no end); meanwhile n took the place before them, and
     * the second answer is n (lost) c0 c1 end: 0 1 of the one and 2 of the other look whole */
    two(); link_(0, 1, 0); put_(0, "/shared/x", "x"); rm_(0, "/shared/x"); put_(0, "/shared/c0", "c"); put_(0, "/shared/c1", "c");
    GONE(0); link_(0, 1, 1); boot(1);
    Q *late;
    sw(1); sync_request(0); sw(0); sfs_rx(1, SFS_PORT, qh->b, qh->len); free(qh); qh = qt = NULL; sfs_work();
    { int n = 0; for (Q *q = qh; q; q = q->next) n++; Q *q = qh; for (int k = 0; k < n - 2; k++) q = q->next; free(q->next); q->next = NULL; qt = q; }
    late = qh; qh = qt = NULL;
    link_(0, 1, 0); put_(0, "/shared/n", "n"); link_(0, 1, 1); qh = qt = NULL;
    sw(1); sync_request(0); sw(0); sfs_rx(1, SFS_PORT, qh->b, qh->len); free(qh); qh = qt = NULL; drop_at = 2; sfs_work(); drop_at = 0;
    { Q *q = late; while (q->next) q = q->next; q->next = qh; qh = late; }
    pump(); ok = !ff(1, "/shared/n"); both(0, 1);
    check("xt two answers that overlap are not one whole sync", ok && has(0, "/shared/n", "n"));

    two(); put_(0, F, "one"); both(1, 0); both(0, 1); link_(0, 1, 0); rm_(0, F); GONE(0); link_(0, 1, 1); boot(1);
    sw(1); sync_request(0); up[1][0] = 0; pump(); up[1][0] = 1;
    check("xu a sync from the one that deleted it takes the file away at once", !ff(1, F) && old_(1, "one") == 1);

    /* 2 deletes r (mark M), 0 keeps M, 2 drops it; 1, which never heard of M, writes X: 2 gets it;
     * 1 deletes X, unheard, and gets M from 0 */
    fresh(); for (i = 0; i < 4; i++) put_(2, F, i & 1 ? "a" : "b");
    both(0, 2); both(2, 0); link_(1, 0, 0); link_(1, 2, 0); rm_(1, F); GONE(1); put_(1, "/shared/z", "z"); rm_(2, F); both(0, 2);
    link_(0, 2, 0); GONE(2); put_(2, "/shared/y", "y"); link_(1, 2, 1);
    sw(1); sync_request(2); up[2][1] = 0; pump(); up[2][1] = 1; HEAR(2);      /* both have just started: 1 asks, the answer is lost */
    put_(1, F, "X"); ok = has(2, F, "X");
    link_(1, 2, 0); rm_(1, F); GONE(1); put_(1, "/shared/z", "zz"); link_(0, 1, 1); both(1, 0);
    link_(0, 1, 0); link_(1, 2, 1); both(1, 2); both(2, 1);
    check("xv each has seen the other's: the file stays deleted", ok && !ff(1, F) && !ff(2, F));

    fresh(); put_(0, F, "a"); put_(0, F, "b"); put_(0, F, "c"); MEET();
    link_(1, 0, 0); link_(1, 2, 0); rm_(0, F); link_(0, 2, 0); GONE(0); put_(0, "/shared/z", "z"); GONE(2); put_(2, "/shared/z", "z");
    ok = marks(0) == 0 && marks(2) == 0; put_(0, F, "a new file"); link_(1, 2, 1); both(1, 2); MEET();
    check("ya a deleted copy, refused by a third node: the new file under its name stays", ok && ALL3("a new file"));

    fresh(); put_(0, F, "one"); MEET();
    link_(1, 0, 0); link_(1, 2, 0); rm_(0, F); link_(0, 2, 0); GONE(0); put_(0, "/shared/z", "z"); GONE(2); put_(2, "/shared/z", "z");
    ok = marks(0) == 0 && marks(2) == 0; put_(0, F, "one"); link_(0, 1, 1); both(0, 1); both(1, 0); link_(0, 1, 0);
    link_(1, 2, 1); both(1, 2); MEET();
    check("yf the same bytes written again after a delete: they stay", ok && ALL3("one"));

    for (int k = 0; k < 2; k++) {
        const char *nw = k ? "b" : "a new file";
        fresh(); link_(0, 1, 0); link_(0, 2, 0); put_(2, F, "a"); put_(2, F, "b"); put_(2, F, "X"); both(1, 2); both(2, 1); link_(1, 2, 0);
        rm_(2, F); GONE(2); put_(2, "/shared/z", "z"); ok = marks(2) == 0; link_(0, 2, 1); HEAR(0); put_(2, F, nw); ok = ok && has(0, F, nw); link_(0, 2, 0);
        link_(0, 1, 1); both(0, 1); link_(0, 1, 0); MEET();
        check(k ? "yk as yh, with the bytes of an earlier version" : "yh a new file that lost to the deleted one by the numbers stays", ok && ALL3(nw));
    }

    fresh(); link_(0, 1, 0); link_(1, 2, 0); put_(0, F, "x1"); put_(0, F, "X"); both(0, 2); link_(0, 2, 0);
    rm_(0, F); GONE(0); put_(0, "/shared/z", "z"); ok = marks(0) == 0; link_(0, 1, 1); put_(1, F, "Z"); ok = ok && has(0, F, "Z"); link_(0, 1, 0);
    link_(1, 2, 1); both(1, 2); link_(1, 2, 0); link_(0, 1, 1); both(0, 1); MEET();
    check("yd a file nobody deleted, that lost to a deleted one, is there again", ok && ALL3("Z"));

    two(); link_(0, 1, 0); put_(0, F, "A side"); put_(1, F, "B side"); link_(0, 1, 1); both(0, 1);
    ok = old_(0, "A side") == 1 && old_(1, "A side") == 1;
    for (i = 0; i < NF; i++) if (disk[0][i].used && !strncmp(disk[0][i].name, "/shared/old/", 12)) disk[0][i].used = 0;
    both(1, 0); both(0, 1); both(1, 0);
    check("yl the losing copy is gone on one node: it comes again", ok && old_(0, "A side") == 1 && has(0, F, "B side") && has(1, F, "B side"));

    fresh();
    for (int n = 0; n < NN; n++) { sw(n); i = vfs_create(F); vfs_write(i, "old", 3); vfs_close(i); i = vfs_create("/shared/g.txt"); vfs_write(i, "g", 1); vfs_close(i); }
    MEET();
    for (ok = 1, i = 0; i < NN; i++) { int c = 0; sw(i); for (int k = 0; k < SFS_ENT_MAX; k++) c += sfs_tab.e[k].used; ok = ok && c == 2 && old_(i, NULL) == 0; }
    rm_(1, F); MEET();
    check("ym the same files from before the table: one version each, a delete holds", ok && !ff(0, F) && !ff(1, F) && !ff(2, F) && ALL3("old") == 0 && has(2, "/shared/g.txt", "g"));

    two(); put_(0, F, "one"); both(1, 0); link_(0, 1, 0); rm_(0, F);
    for (i = 0; i < NF; i++) if (disk[1][i].used && !strcmp(disk[1][i].name, "/shared/.sfs_ver")) disk[1][i].used = 0;
    boot(1); link_(0, 1, 1); both(0, 1); both(1, 0);
    check("yn a node lost its table, not the file, deleted meanwhile: the mark holds", !ff(0, F) && !ff(1, F));

    two(); put_(0, F, "one"); link_(0, 1, 0); put_(0, F, "two"); link_(0, 1, 1); rm_(0, F);
    check("yo a delete is heard by a node that missed the last edit: the file goes at once", !ff(1, F) && old_(1, "one") == 1);

    two(); link_(0, 1, 0); put_(0, F, "A side"); put_(1, F, "B side"); link_(0, 1, 1);
    still = 0; sync_(0, 1); still = -1; ok = has(0, F, "B side") && old_(1, "A side") == 0; boot(0); both(0, 1); both(1, 0);
    check("yp a stop before the table is saved: the version in old is still alive", ok && has(0, F, "B side") && has(1, F, "B side") && old_(1, "A side") == 1);

    two(); link_(0, 1, 0); put_(1, F, "one edit"); for (i = 0; i < 3; i++) put_(0, F, i == 0 ? "x" : i == 1 ? "xx" : "three edits"); link_(0, 1, 1); both(0, 1);
    check("yq the version with the higher number is shown, whoever wrote it", has(0, F, "three edits") && has(1, F, "three edits") && old_(0, "one edit") == 1);

    two(); link_(0, 1, 0); put_(0, F, "A side"); put_(1, F, "x"); link_(0, 1, 1); put_(1, F, "B side");
    check("yr a push meets a copy its sender never knew: he has it without a sync", has(0, F, "B side") && old_(0, "A side") == 1 && old_(1, "A side") == 1);

    two(); put_(0, F, "one"); link_(0, 1, 0); rm_(0, F); GONE(0); put_(0, "/shared/z", "z"); link_(0, 1, 1); ok = marks(0) == 0; sync_(0, 1);
    check("ys only the one who deleted syncs: the peer's copy goes too", ok && !ff(0, F) && !ff(1, F) && old_(1, "one") == 1);

    two(); for (i = 0; i < SFS_ENT_MAX - 1; i++) { snprintf(p, sizeof p, "/shared/n%d", i); put_(0, p, "n"); }
    link_(0, 1, 0); put_(0, F, "A"); put_(1, F, "B side"); link_(0, 1, 1); most = 300; arrived = 0; put_(0, F, "A side"); minutes(1);
    check("yt two full tables, each with a version the other cannot take: they stop talking", arrived < 20 && has(0, F, "A side") && has(1, F, "B side"));
    most = 0;

    /* 0 wrote F and 2 has it, 1 never heard of it; 0 deleted it and dropped the mark */
    fresh(); link_(1, 0, 0); link_(1, 2, 0); put_(0, F, "one"); both(0, 2); link_(0, 2, 0);
    rm_(0, F); GONE(0); put_(0, "/shared/z", "z"); ok = marks(0) == 0 && has(2, F, "one");
    link_(0, 1, 1); both(1, 0); both(0, 1); link_(0, 1, 0); link_(1, 2, 1); both(1, 2); both(2, 1);
    check("yu what a peer had seen is learned from a whole sync: a third one's deleted copy goes", ok && !ff(1, F) && !ff(2, F) && old_(2, "one") == 1);

    two(); put_(0, "/shared/a", "a"); minutes(1); link_(0, 1, 0); put_(0, F, "one"); link_(0, 1, 1); put_(0, "/shared/b", "b");
    ok = has(1, "/shared/b", "b") && !ff(1, F); minutes(1);
    check("yv a lost push is noticed by the next one and asked for within a minute", ok && has(1, F, "one"));

    static FILE_ kept[NF];
#define KEEP(n) do { sw(n); tab_flush(); memcpy(kept, disk[n], sizeof kept); } while (0)
#define PUT_BACK(n) do { sw(n); memcpy(disk[n], kept, sizeof kept); boot(n); } while (0)
#define G(set, k) (snprintf(p, sizeof p, "/shared/%s%d", set, k), p)
    for (int stop = 0; stop < 2; stop++) {
        fresh(); link_(0, 2, 0); link_(1, 2, 0); put_(0, F, "a"); put_(0, F, "b"); put_(0, F, "S"); link_(0, 1, 0);
        put_(2, F, "T"); link_(1, 2, 1); both(1, 2); both(2, 1); link_(1, 2, 0);
        ok = has(1, F, "S") && old_(1, "T") && has(2, F, "S") && old_(2, "T");
        link_(0, 1, 1); if (stop) still = 1; rm_(0, F); still = -1; if (stop) boot(1);
        both(1, 0); both(0, 1); MEET();
        check(stop ? "d1 a stop after a delete was heard: the other version, which nobody deleted, stays"
                   : "d1c control: as d1 without the stop", ok && ALL3("T"));
    }
    for (int early = 1; early >= 0; early--) {
        two(); put_(0, G("g", 0), "g"); KEEP(0);
        for (i = 1; i < 9; i++) put_(0, G("g", i), "g");
        both(0, 1); both(1, 0); link_(0, 1, 0); PUT_BACK(0);
        if (early) put_(0, G("n", 0), "new");
        link_(0, 1, 1); both(0, 1); both(1, 0); if (!early) put_(0, G("n", 0), "new");
        for (i = 1; i < 5; i++) put_(0, G("n", i), "new");
        minutes(2);
        for (ok = 1, i = 0; i < 9; i++) ok = ok && has(0, G("g", i), "g") && has(1, G("g", i), "g");
        for (i = 0; i < 5; i++) ok = ok && has(0, G("n", i), "new") && has(1, G("n", i), "new");
        check(early ? "d2 a disk put back to an old copy, a file written before the first sync: every file is there"
                    : "d3 control: as d2, the first sync before the first write", ok);
    }
    two(); put_(0, F, "one"); KEEP(0); put_(0, F, "two"); link_(0, 1, 0); PUT_BACK(0); put_(0, F, "2b"); link_(0, 1, 1);
    both(0, 1); both(1, 0); minutes(2);
    ok = has(0, F, "two") && has(1, F, "two") && old_(0, "2b") == 1 && old_(1, "2b") == 1;
    ok |= has(0, F, "2b") && has(1, F, "2b") && old_(0, "two") == 1 && old_(1, "two") == 1;
    check("d7 as d2 with one name: both show the same copy, the other is in old", ok);

    for (ok = 1, i = 0; i < 2; i++) {            /* the peer hears of the new file by a push, or is asked first */
        two(); put_(0, F, "one"); KEEP(0); put_(0, F, "two"); put_(0, F, "three"); link_(0, 1, 0); PUT_BACK(0);
        if (i) put_(0, "/shared/n", "2b"); link_(0, 1, 1); if (!i) put_(0, "/shared/n", "2b");
        both(1, 0); both(0, 1); minutes(2);
        ok = ok && has(0, "/shared/n", "2b") && has(1, "/shared/n", "2b") && has(0, F, "three") && has(1, F, "three");
    }
    check("d8 as d2, the number used again is of a version replaced since: the new file stays", ok);

    two(); put_(0, G("g", 0), "g"); KEEP(0); for (i = 1; i < 9; i++) put_(0, G("g", i), "g");
    link_(0, 1, 0); PUT_BACK(0); link_(0, 1, 1); put_(1, G("g", 8), "edited"); both(1, 0); both(0, 1);
    for (ok = 1, i = 0; i < 9; i++) ok = ok && has(0, G("g", i), i < 8 ? "g" : "edited") && has(1, G("g", i), i < 8 ? "g" : "edited");
    check("d9 a disk put back, a push before the first sync: the files it does not have stay", ok);

    fresh(); put_(0, G("g", 0), "g"); MEET(); KEEP(0); link_(0, 1, 0); link_(1, 2, 0); put_(0, G("g", 1), "g"); link_(0, 2, 0);
    PUT_BACK(0); put_(0, G("n", 0), "new"); link_(0, 1, 1); both(0, 1); both(1, 0); MEET(); minutes(3);
    for (ok = 1, i = 0; i < 3; i++) ok = ok && has(i, G("g", 1), "g") && has(i, G("n", 0), "new");
    check("da as d2, the one who knows the number comes after the others have met: both files stay", ok);

    for (ok = 1, i = 0; i < 2; i++) {
        two(); put_(0, F, "one"); KEEP(0); put_(0, F, "two"); put_(1, F, "his"); link_(0, 1, 0); PUT_BACK(0); link_(0, 1, i);
        for (int k = 0; k < 4; k++) put_(0, G("n", k), "new");
        link_(0, 1, 1); both(1, 0); both(0, 1); minutes(2);
        for (int k = 0; k < 4; k++) ok = ok && has(0, G("n", k), "new") && has(1, G("n", k), "new");
    }
    check("db as d8, more files written after than before: they all stay", ok);

    two(); put_(0, F, "one"); both(0, 1); both(1, 0); boot(0); put_(0, F, "two"); ok = has(1, F, "one"); minutes(2);
    check("dc a started node that heard nobody asks again: what it writes reaches the peer", ok && has(1, F, "two"));

    for (int k = 0; k < 2; k++) {
        fresh(); put_(0, G("g", 0), "g"); MEET(); KEEP(0); link_(0, 1, 0); link_(1, 2, 0); put_(0, G("g", 1), "g"); link_(0, 2, 0);
        PUT_BACK(0); put_(0, G("n", 0), "new"); link_(0, 1, 1); both(0, 1); both(1, 0); link_(0, 1, 0);
        ok = has(1, G("n", 0), "new");
        link_(0, 2, 1); sync_(2, 0); minutes(3); ok = ok && has(0, G("g", 1), "g") && has(2, G("n", 0), "new"); link_(0, 2, 0);
        if (k) { for (i = 0; i < NF; i++) disk[1][i].used = 0; boot(1); }
        link_(0, 1, 1); if (k) sync_(1, 0); else { sync_(0, 1); rm_(0, G("n", 0)); }
        MEET(); minutes(3);
        for (i = 0; i < 3; i++) ok = ok && has(i, G("g", 1), "g") && (k ? has(i, G("n", 0), "new") : !ff(i, G("n", 0)));
        check(k ? "de as dd, the third node has a new disk: both files stay" : "dd as da, only the one who knows the number asks, then the new file is deleted: it stays so", ok);
    }

    fresh(); put_(0, F, "one"); MEET(); link_(0, 2, 0); link_(1, 2, 0); rm_(0, F); GONE(0); GONE(1); both(0, 1); both(1, 0); put_(0, "/shared/z", "z"); ok = marks(0) + marks(1) == 0;
    KEEP(0); put_(0, "/shared/y", "y"); link_(0, 1, 0); PUT_BACK(0); put_(0, "/shared/n", "n"); link_(0, 1, 1); sync_(1, 0); link_(0, 1, 0);
    ok = ok && has(1, "/shared/n", "n"); link_(0, 2, 1); both(2, 0); both(0, 2);
    check("df deleted before the copy of the disk was made: stays deleted", ok && !ff(0, F) && !ff(2, F));

    for (ok = 1, i = 0; i < 2; i++) {            /* 2 has replaced it, or still has it (then no whole sync is needed) */
        fresh(); put_(0, F, "one"); MEET(); KEEP(0); link_(0, 1, 0); link_(1, 2, 0); put_(0, i ? "/shared/g" : F, "two"); if (!i) put_(0, F, "three"); link_(0, 2, 0);
        PUT_BACK(0); link_(0, 1, 1); both(0, 1); link_(0, 2, 1); put_(0, "/shared/n", "2b"); if (!i) { minutes(3); MEET(); }
        for (int n = 0; n < 3; n++) ok = ok && has(n, "/shared/n", "2b") && (n == 1 && i || has(n, i ? "/shared/g" : F, i ? "two" : "three"));
    }
    check("dg as da, a push is the first to meet the one who knows the number: both files stay", ok);

    fresh(); link_(0, 2, 0); link_(1, 2, 0); for (i = 0; i < 4; i++) put_(0, F, i & 1 ? "a" : "S"); put_(0, F, "S"); link_(0, 1, 0);
    put_(2, F, "T"); link_(1, 2, 1); both(1, 2); both(2, 1); link_(1, 2, 0); put_(0, F, "S2");
    ok = has(1, F, "S") && old_(1, "T") == 1; link_(0, 1, 1); still = 1; rm_(0, F); still = -1; ok = ok && has(1, F, "T") && old_(1, "S") == 1; boot(1);
    sw(1); tab_load(); note_local(F, FALSE); ok = ok && has(1, F, "S") && old_(1, "T") == 1;      /* the folder is what the table says */
    both(1, 0); both(0, 1);
    { int c = 0; sw(1); for (i = 0; i < SFS_ENT_MAX; i++) c += is_of(&sfs_tab.e[i], F) && !sfs_tab.e[i].dead; ok = ok && c == 1; }
    MEET();
    check("dh as d1, the deleted version is in old at the stop: the other one stays", ok && ALL3("T"));

    two(); put_(0, F, "one"); link_(0, 1, 0); put_(0, F, "two"); KEEP(0); put_(0, F, "three"); link_(0, 1, 1); put_(0, F, "four"); link_(0, 1, 0);
    ok = has(1, F, "four"); PUT_BACK(0); put_(0, "/shared/g", "g"); put_(0, "/shared/h", "h"); link_(0, 1, 1);
    sw(0); sfs_push(F); pump(); both(0, 1); both(1, 0); minutes(3);
    check("e1 a disk put back, an old version pushed before the first sync: the newer one stays", ok && has(1, F, "four") && has(0, F, "four"));

    for (int push = 1; push >= 0; push--) {
        two(); put_(0, F, "one"); both(0, 1); both(1, 0); KEEP(0); rm_(0, F); put_(0, "/shared/g", "g"); put_(0, "/shared/h", "h"); link_(0, 1, 0);
        ok = !ff(1, F); PUT_BACK(0); link_(0, 1, 1); if (push) { sw(0); sfs_push(F); pump(); } both(0, 1); both(1, 0); minutes(3);
        check(push ? "e2 deleted, the disk put back, pushed before the first sync: it stays deleted"
                   : "e2c control: as e2, the first sync before the push", ok && !ff(0, F) && !ff(1, F));
    }

    for (int how = 0; how < 4; how++) {          /* node 1 shows S2 and has T in old; the user there wants T */
        two(); put_(0, F, "base"); both(0, 1); link_(0, 1, 0); put_(0, F, "S"); put_(0, F, "S1"); put_(0, F, "S2"); put_(1, F, "T"); link_(0, 1, 1); both(0, 1); both(1, 0);
        if (how == 3) { boot(1); both(1, 0); both(0, 1); } ok = has(1, F, "S2") && old_(1, "T") == 1; sw(1);
        if (how < 2) { INT d = vfs_create(F); vfs_write(d, "T", 1); vfs_close(d); if (!how) sync_(0, 1); sw(1); sfs_push(F); pump(); }
        else { char o[SFS_PATH_MAX + 24]; old_name(o, F, sf_sum("T", 1)); ok = ok && vfs_rename(o, F) == 0; minutes(1); }
        both(0, 1); both(1, 0); minutes(2);
        check(how == 0 ? "e3 the user writes the other version back, a packet comes before sfs_push: it is shown"
            : how == 1 ? "e3c control: as e3, nothing comes between" : how == 2 ? "e3m the user moves the other version back, sfs is not told: it is shown" : "e3r as e3m, some time after a restart", ok && has(0, F, "T") && has(1, F, "T"));
    }

    /* 2 has F (deleted by 0, the mark is gone) and g, whose number 0 gives to n after its disk was put back.
     * 1 has late, deleted by 0 after that, its mark gone too */
    fresh(); put_(0, F, "one"); MEET(); link_(1, 2, 0); link_(0, 2, 0); rm_(0, F); GONE(0); GONE(1); both(1, 0); put_(0, "/shared/z", "z"); KEEP(0);
    ok = marks(0) == 0; link_(0, 1, 0); link_(0, 2, 1); put_(0, "/shared/g", "g"); link_(0, 2, 0); ok = ok && has(2, F, "one") && has(2, "/shared/g", "g");
    PUT_BACK(0); link_(0, 1, 1); both(0, 1); put_(0, "/shared/n", "n"); put_(0, "/shared/late", "late"); ok = ok && has(1, "/shared/late", "late"); link_(0, 1, 0);
    rm_(0, "/shared/late"); for (i = 0; i < MANY; i++) { snprintf(p, sizeof p, "/shared/t%d", i); put_(0, p, "y"); rm_(0, p); }
    sw(0); for (i = 0; i < SFS_ENT_MAX; i++) ok = ok && !is_of(&sfs_tab.e[i], "/shared/late");
    link_(0, 2, 1); sw(2); sfs_push("/shared/g"); pump(); minutes(3); both(2, 0); both(0, 2); link_(0, 1, 1); both(1, 0); both(0, 1); MEET();
    for (i = 0; i < 3; i++) ok = ok && has(i, "/shared/n", "n") && has(i, "/shared/g", "g") && !ff(i, F) && !ff(i, "/shared/late");
    check("e5 a number used twice between two deleted ones: both files stay, neither deleted one is back", ok);

    fresh(); put_(0, "/shared/z", "z"); MEET(); KEEP(0); link_(0, 1, 0); link_(1, 2, 0); put_(0, G("g", 1), "g"); put_(0, G("g", 2), "g"); link_(0, 2, 0);
    PUT_BACK(0); link_(0, 1, 1); both(0, 1); put_(0, G("n", 1), "new"); put_(0, G("n", 2), "new"); ok = has(1, G("n", 2), "new"); link_(0, 2, 1);
    for (i = 1; i < 3; i++) { sw(2); sfs_push(G("g", i)); pump(); }
    MEET(); minutes(3);
    for (i = 0; i < 3; i++) for (int k = 1; k < 3; k++) ok = ok && has(i, G("g", k), "g") && has(i, G("n", k), "new");
    check("e6 two numbers used twice, noticed one after the other: all four files are there", ok);

    for (int k = 0; k < 2; k++) {
        two(); for (i = 0; i < 4; i++) put_(0, G("g", i), "g"); both(0, 1); both(1, 0); KEEP(0); put_(0, G("g", 4), "g"); link_(0, 1, 0);
        PUT_BACK(0); if (!k) put_(0, "/shared/n", "n"); sw(1); link_(0, 1, 1); sync_request(0); hello = qh; qh = qt = NULL; sfs_sync.from = PK_NODE_NONE;
        still = 0;
        if (!k) { sw(0); hello_in(); no_table = 1; sfs_work(); pump(); sfs_work(); pump(); no_table = 0; }
        else { mid = hello_in; put_(0, "/shared/n", "n"); }
        link_(0, 1, 0); still = -1; boot(0); rm_(0, "/shared/n"); free(hello); link_(0, 1, 1); both(0, 1); both(1, 0); minutes(3);
        ok = !ff(0, "/shared/n") && !ff(1, "/shared/n") && has(0, G("g", 4), "g") && has(1, G("g", 4), "g");
        check(k ? "e8 as e7, it is noticed while the table is being saved" : "e7 a disk put back, noticed, the table not saved, a stop, a delete: it stays deleted", ok);
    }

    fresh(); put_(0, F, "one"); MEET(); link_(0, 2, 0); link_(1, 2, 0); link_(0, 1, 0); put_(0, F, "two"); KEEP(0); put_(0, F, "three"); link_(0, 1, 1); put_(0, F, "four"); link_(0, 1, 0);
    ok = has(1, F, "four"); PUT_BACK(0); link_(0, 2, 1); HEAR(2); no_table = 1; put_(0, "/shared/g", "g"); put_(0, "/shared/h", "h"); ok = ok && !ff(2, "/shared/h"); link_(0, 2, 0); link_(0, 1, 1);
    sw(0); sfs_push(F); pump(); ok = ok && has(1, F, "four"); no_table = 0; put_(0, "/shared/i", "i"); both(0, 1); both(1, 0); minutes(3);
    ok = ok && has(0, F, "four") && has(1, F, "four") && has(1, "/shared/h", "h");       /* not g: its number is one that 1 has seen (the limits) */
    check("e9 as e1, a third node was heard but the table cannot be saved: the newer version stays", ok);

    two(); put_(0, F, "base"); both(0, 1); link_(0, 1, 0); put_(0, F, "S"); put_(0, F, "S1"); put_(0, F, "S2"); put_(1, F, "T"); link_(0, 1, 1); both(0, 1); both(1, 0);
    ok = has(1, F, "S2") && old_(1, "T") == 1; link_(0, 1, 0); put_(0, F, "four"); boot(1); link_(0, 1, 1); sw(1); sfs_push(F);      /* sfs has looked at F; nobody was heard */
    while (qh) { Q *q = qh; qh = q->next; sw(0); sfs_rx(1, SFS_PORT, q->b, q->len); free(q); } qt = NULL; sw(0); sfs_work();
    ok = ok && qh && ((SFS_PKT *)qh->b)->type == SFS_VER_GONE;
    sw(1); { char o[SFS_PATH_MAX + 24]; old_name(o, F, sf_sum("T", 1)); ok = ok && !sfs_sync.heard && vfs_rename(o, F) == 0; } pump(); both(0, 1); both(1, 0); minutes(2);
    check("ea as e3m, after a restart and before anybody was heard: what he moved back is shown", ok && has(0, F, "T") && has(1, F, "T"));

    static char big[8][30001];
    for (int k = 0; k < 8; k++) { memset(big[k], 'a' + k, 30000); big[k][30000] = 0; }
    two(); link_(0, 1, 0); put_(0, F, big[0]); link_(0, 1, 1); still = 1; sync_(1, 0); ok = !ff(1, F);
    put_(1, F, "his"); still = -1; minutes(3); both(0, 1); both(1, 0); minutes(1);
    { int a = has(1, F, big[0]), b = has(1, F, "his"); ok = ok && a + b == 1 && has(0, F, a ? big[0] : "his") && old_(0, a ? "his" : big[0]) == 1 && old_(1, a ? "his" : big[0]) == 1; }
    check("b1 the user writes the name while a big file waits to be written: both versions stay", ok);

    fresh(); link_(1, 2, 1); still = 1; put_(0, F, big[0]); put_(2, "/shared/g", "g"); ok = !ff(1, F) && !ff(1, "/shared/g"); still = -1; minutes(1);
    check("b2 a push that comes while a big file waits to be written: there within a minute", ok && has(1, F, big[0]) && has(1, "/shared/g", "g"));

    for (int k = 0; k < 2; k++) {                /* k: 1 has eight too, and both ask at the same time */
        two(); link_(0, 1, 0); for (i = 0; i < 8; i++) { put_(0, G("b", i), big[i]); if (k) put_(1, G("c", i), big[7 - i]); }
        link_(0, 1, 1); naps = 1; ms = 0; if (k) { sw(0); sync_request(1); } sw(1); sync_request(0);
        for (i = 0; i < 240; i++) for (int n = 0; n < 2; n++) { sw(n); sfs_work(); arrive(); }
        naps = 0; for (ok = 1, i = 0; i < 2; i++) { sw(i); ok = ok && sfs_sync.fails[!i] == 0; }
        printf("  %ld ms\n", ms); ok = ok && ms < LONGEST;
        for (i = 0; i < 8; i++) for (int n = 0; n < 2; n++) ok = ok && has(n, G("b", i), big[i]) && (!k || has(n, G("c", i), big[7 - i]));
        check(k ? "b4 as b3, both have eight and ask at once" : "b3 eight files of 30 KB in one sync: whole at the first try", ok);
    }

    two(); still = 1; put_(0, F, big[0]); ok = !ff(1, F); rm_(0, F); still = -1; pump(); work(); minutes(1); both(0, 1);
    check("b5 deleted by its writer while it waits to be written: it is not written", ok && !ff(0, F) && !ff(1, F) && old_(1, NULL) == 0);

    for (ok = 1, i = 0; i < 2; i++) {
        two(); for (int k = 0; k < 40; k++) { put_(0, G("k", k), "k"); if (i) rm_(0, G("k", k)); }
        both(0, 1); naps = 1; ms = 0; sw(1); sync_request(0);
        for (int k = 0; k < 40; k++) for (int n = 0; n < 2; n++) { sw(n); sfs_work(); arrive(); }
        naps = 0; sw(1); printf("  %ld ms\n", ms); ok = ok && ms < 5000 && sfs_sync.from == PK_NODE_NONE && !sfs_sync.fails[0];
    }
    check("b6 a sync of what the other has already: no wait for an answer that does not come", ok);

#define S "/shared/a/b/s.txt"
    tree = 1; two(); sw(0); vfs_mkdir("/shared/a"); vfs_mkdir("/shared/a/b"); put_(0, S, "one"); put_(0, F, "f"); ok = has(1, S, "one");
    sw(1); sync_request(0); pump(); ok = ok && !sfs_sync.want[0] && !sfs_sync.fails[0] && has(1, F, "f");      /* it was whole: nothing is asked again */
    put_(1, S, "two"); ok = ok && has(0, S, "two"); rm_(0, S); both(0, 1); both(1, 0);
    check("s1 a file in a folder the peer does not have: it gets there, its change and its delete too", ok && !ff(0, S) && !ff(1, S));

    memset(ndir, 0, sizeof ndir); two(); link_(0, 1, 0); for (int n = 0; n < 2; n++) { sw(n); vfs_mkdir("/shared/a"); vfs_mkdir("/shared/a/b"); put_(n, S, n ? "B side" : "A side"); }
    link_(0, 1, 1); both(0, 1); both(1, 0); ok = has(0, S, "B side") && old_(0, "A side") == 1;
    sw(0); vfs_unlink(S); ndir[0] = 0; sync_scan(); ok = ok && has(0, S, "A side"); both(0, 1); both(1, 0); minutes(3);
    check("s2 the folder is gone with the file in it: the version in old is shown, the other one comes again", ok && has(0, S, "B side") && has(1, S, "B side") && old_(0, "A side") == 1);
    tree = 0;

    static char dead[400][32], live[400][32]; int nd, nl;
#define NOTE(set, cnt, f) snprintf(set[cnt++], 32, "%.*s", (int)(f)->len, (char *)(f)->data)
    for (ok = 1, i = 0; i < 60 && ok; i++) {
        fresh(); lossy = 1; nd = nl = 0;
        for (int k = 0; k < 60; k++) {
            int n = (int)rnd(NN), m = (n + 1 + (int)rnd(NN - 1)) % NN; char t[32];
            snprintf(p, sizeof p, "/shared/r%u", rnd(4)); snprintf(t, sizeof t, "run %d op %d", i, k);
            unsigned op = rnd(8);
            switch (op) {
            case 0: case 1: case 2: case 3: {
                FILE_ *f = ff(n, p); int w = op < 2;
                if (f) for (int q = 0; q < nl; q++) if (has(n, p, live[q])) live[q][0] = 0;
                if (f && !w) NOTE(dead, nd, f);
                if (w) { put_(n, p, t); snprintf(live[nl++], 32, "%s", t); } else if (f) rm_(n, p);
                break; }
            case 4: link_(n, m, (int)rnd(2)); break;
            case 5: boot(n); break;
            case 6: sync_(n, m); break;
            case 7: GONE(n); break;
            }
        }
        lossy = 0;
        for (int a = 0; a < NN; a++) for (int b = 0; b < NN; b++) up[a][b] = a != b;
        for (int r = 0; r < 4; r++) { both(0, 1); both(1, 2); both(2, 0); }
        for (int k = 0; k < 4; k++) {
            snprintf(p, sizeof p, "/shared/r%d", k);
            FILE_ *a = ff(0, p);
            for (int n = 1; n < NN; n++) {
                FILE_ *b = ff(n, p);
                if (!a != !b || (a && (a->len != b->len || memcmp(a->data, b->data, a->len)))) { printf("run %d: %s differs on 0 and %d\n", i, p, n); ok = 0; }
            }
            for (int n = 0; n < NN; n++) for (int d = 0; d < nd; d++)
                if (has(n, p, dead[d])) { printf("run %d: %s on %d is \"%s\", which was deleted\n", i, p, n, dead[d]); ok = 0; }
        }
        for (int q = 0; q < nl; q++) if (live[q][0]) {
            int c = 0; for (int n = 0; n < NN; n++) for (int z = 0; z < NF; z++) c += disk[n][z].used && has(n, disk[n][z].name, live[q]);
            if (!c) { printf("run %d: \"%s\" is lost\n", i, live[q]); ok = 0; }
        }
    }
    check("xr random runs with marks dropped: all agree, nothing deleted is back", ok);
#endif

    printf("[sfs-ver] %s\n", fails ? "RED" : "ALL PASS");
    return fails != 0;
}
#endif
