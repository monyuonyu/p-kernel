/*
 * sfs_all_test.c — [sfs-all]: every short history of one /shared file on three nodes, and long
 * random ones (docs/architecture/30-module/sfs-versions.md, rules 6 and 7). It runs the nodes of
 * sfs_ver_test.c, and is itself told nothing of versions: it only follows what the users did.
 *   A write is covered when a user later wrote or deleted that name on a node which knew it.
 *   After everybody has synced with everybody:
 *     a covered write is shown on no node; if some write is not covered, all nodes show the
 *     same one of those; and each of those is still on every node, shown or in /shared/old.
 *   The nodes stop talking: a run is over within 50000 packets.
 * sfs_all all <start> <depth> [same]   every sequence of up to <depth> operations:
 *     write or delete on a node, heard by none, one or both of the others; a sync from one node;
 *     a node drops its delete marks. The nodes are cut off in between: nothing else gets through.
 *     start 0: nothing yet. 1: all three have the third version of the file. 2: node 2 was away.
 *     same: only two different texts are written, so that the same bytes come again.
 * sfs_all rand <seed> <seconds> <loss> <same> <settle>   random runs: cuts, reboots, lost packets
 *     (one in ten), dropped marks. settle 1: a push is followed by the sync it may ask
 *     for; 2: the next operation comes while packets of the last ones are still on the way.
 * sfs_all fault <seed> <seconds>   as rand with loss, and nodes that stop before their table is saved,
 *     lose the file, cannot save the table for a while, or get a new disk. A deleted file may come
 *     back here, and a copy whose table is gone may lose to a delete and be only in /shared/old
 *     (the limits in sfs-versions.md; the first is counted), but a write that was on some node after
 *     the last fault (and written while the table could be saved) and that nobody covered must still be somewhere, and all nodes must agree.
 * SFS_RUN=<n> in the environment: print what the n-th random run does.
 * Which writes a node knew: in "all" the test's own bookkeeping, in "rand" the node's list of seen
 * numbers (with lost packets the test cannot tell).
 * SFS_SOFT set: a write that nobody covered need not be kept on every node, one will do (the
 * form before 2026-12-26 kept it only where it lost).
 * Output: "[sfs-all] ... wrong <n>", exit 1 when n > 0.
 */
#define main ver_main
#include "sfs_ver_test.c"
#undef main
long time(long *); int atoi(const char *);
#define OPS 256
static struct { unsigned dead; UW tab, c; int rm; char t[16]; } op_[OPS];     /* dead: covered */
static int nop;
static int soft;                   /* do not ask that a write is still on every node: one is enough */
static char trace[OPS][28];
static long returned;
static int faults;
static unsigned char lost_[OPS];   /* a fault took the last copy: not asked for */
static int nt;

static void cutall(void)  { memset(up, 0, sizeof up); }
static void joinall(void) { for (int a = 0; a < NN; a++) for (int b = 0; b < NN; b++) up[a][b] = a != b; }
static void syncall(int r) { while (r--) for (int a = 0; a < NN; a++) for (int b = a + 1; b < NN; b++) both(a, b); }
static int  inold(int n, const char *t) { return has(n, F, t) || old_(n, t); }

/* everybody meets everybody; 1 = as it must be */
static int verdict(const char **why)
{
    joinall(); syncall(NN == 3 ? 3 : 4);
    if (arrived > most) { *why = "the nodes never stop talking"; return 0; }
    FILE_ *a = ff(0, F);
    int live = 0, one = 0;
    for (int n = 1; n < NN; n++) {
        FILE_ *b = ff(n, F);
        if (!a != !b || (a && (a->len != b->len || memcmp(a->data, b->data, a->len)))) { *why = "the nodes differ"; return 0; }
    }
    for (int i = 0; i < nop; i++) if (!op_[i].rm && !op_[i].dead && !(faults && lost_[i])) {
        live++;
        one |= a && has(0, F, op_[i].t);
        int c = 0; for (int n = 0; n < NN; n++) c += inold(n, op_[i].t);
        if (c < (soft ? 1 : NN)) { *why = "a write nobody replaced or deleted is not on every node"; if (!a) *why = "a write nobody replaced or deleted is GONE"; return 0; }
    }
    if (live && !a && !faults) { *why = "a write nobody replaced or deleted is GONE from /shared"; return 0; }
    if (faults && a) { for (int i = 0; i < nop; i++) if (op_[i].dead && !op_[i].rm && has(0, F, op_[i].t)) returned++; return 1; }
    if (a && !live)   { *why = "a deleted file is BACK"; return 0; }
    if (a && !one)    { *why = "a replaced version is BACK"; return 0; }
    return 1;
}

/* ---- every short history ---- */
static unsigned K[NN];             /* the operations each node knows of */
static int same_;
typedef struct { FILE_ disk[NN][NF]; UB st[sizeof st]; unsigned K[NN], dead[16]; int nop, nt; } SNAP;
static void snap(SNAP *s)
{ out(me_); memcpy(s->disk, disk, sizeof disk); memcpy(s->st, st, sizeof st); memcpy(s->K, K, sizeof K); for (int i = 0; i < 16; i++) s->dead[i] = op_[i].dead; s->nop = nop; s->nt = nt; }
static void back(const SNAP *s)
{ memcpy(disk, s->disk, sizeof disk); memcpy(st, s->st, sizeof st); memcpy(K, s->K, sizeof K); for (int i = 0; i < 16; i++) op_[i].dead = s->dead[i]; nop = s->nop; nt = s->nt; in(me_); }

static int knew(int n, int i) { sw(n); tab_load(); return seen_has(sfs_tab.seen, op_[i].tab, op_[i].c); }
/* a node that has a write on its disk knows it, whichever way it came (with only two texts: by its number) */
static void look(void)
{
    for (int n = 0; n < NN; n++) for (int i = 0; i < nop; i++)
        if (!op_[i].rm && !op_[i].dead && (same_ ? knew(n, i) : inold(n, op_[i].t))) K[n] |= 1u << i;
}
#define TEXT(o) (same_ ? (o) & 1 : (o))
static int says(int n, int o) { char t[16]; snprintf(t, sizeof t, "text %d", TEXT(o)); return has(n, F, t); }
/* a user on n writes (or deletes), the nodes in hear get it */
static void user(int n, int rm, int hear)
{
    int o = nop++;
    snprintf(op_[o].t, sizeof op_[o].t, "text %d", TEXT(o));
    sw(n); tab_load(); op_[o].tab = sfs_tab.seen[0].tab; op_[o].c = sfs_tab.seen[0].hi + 1;
    op_[o].rm = rm; op_[o].dead = 0;
    for (int i = 0; i < o; i++) if (K[n] >> i & 1) op_[i].dead = 1;
    K[n] |= 1u << o;
    cutall();
    for (int m = 0; m < NN; m++) if (hear >> m & 1) link_(n, m, 1);
    if (rm) rm_(n, F); else put_(n, F, op_[o].t);
    for (int m = 0; m < NN; m++) if (hear >> m & 1) K[m] |= 1u << o;
    cutall(); look();
}
static void sync1(int n, int m)
{
    cutall(); link_(n, m, 1); sync_(n, m); cutall();
    K[n] |= K[m]; look();
}
static int markon(int n) { return marks(n) > 0; }
static void drop(int n) { days(n, 400); marks_expire(); tab_save(); tab_flush(); boot(n); sw(n); tab_load(); }

#define VIS (1u << 22)
static struct { unsigned long long h; int d; } vis[VIS];
static long states, wrong;
static unsigned long long h64(unsigned long long h, const void *p, size_t n) { const unsigned char *b = p; while (n--) h = (h ^ *b++) * 1099511628211ull; return h; }
static unsigned long long key(void)
{
    unsigned long long h = 14695981039346656037ull;
    out(me_);
    for (int n = 0; n < NN; n++) {
        const SFS_TAB *t = (const SFS_TAB *)st[n].tab;
        for (int i = 0; i < NF; i++) if (disk[n][i].used && disk[n][i].name[8] != '.') { h = h64(h, disk[n][i].name, strlen(disk[n][i].name)); h = h64(h, disk[n][i].data, disk[n][i].len); }
        for (int i = 0; i < SFS_ENT_MAX; i++) if (t->e[i].used) {
            const SFS_ENT *e = &t->e[i];
            UW v[9] = { (UW)i, e->ver, e->sum, e->base, e->tab, e->c, e->writer, e->dead, e->lost };
            h = h64(h, e->path, strlen(e->path)); h = h64(h, v, sizeof v);
        }
        h = h64(h, t->seen, sizeof t->seen); h = h64(h, &K[n], sizeof K[n]);
    }
    for (int i = 0; i < nop; i++) h = h64(h, &op_[i].dead, sizeof op_[i].dead);
    return h ? h : 1;
}
static int seen_state(int depth)
{
    unsigned long long h = key(); unsigned i = (unsigned)(h % VIS);
    while (vis[i].h && vis[i].h != h) i = (i + 1) % VIS;
    if (vis[i].h && vis[i].d >= depth) return 1;
    int first = !vis[i].h;
    vis[i].h = h; vis[i].d = depth;
    if (states > VIS / 2) { printf("[sfs-all] too many states\n"); fflush(stdout); abort(); }
    if (!first) return 0;
    states++;
    SNAP *s = malloc(sizeof *s); const char *why = "";
    snap(s); arrived = 0;
    if (!verdict(&why)) {
        if (wrong++ < 3) { printf("  WRONG after:"); for (int k = 0; k < s->nt; k++) printf(" %s;", trace[k]); printf(" then all meet: %s\n", why); }
        back(s); free(s); return 1;                  /* its longer histories say nothing new */
    }
    back(s); free(s);
    return 0;
}
static void walk(int depth)
{
    if (seen_state(depth) || depth == 0 || nop >= 15) return;
    SNAP *s = malloc(sizeof *s); snap(s);
#define TRY(cond, act, ...) do { if (cond) { snprintf(trace[nt++], sizeof trace[0], __VA_ARGS__); act; walk(depth - 1); back(s); } } while (0)
    for (int n = 0; n < NN; n++) {
        for (int h = 0; h < 1 << NN; h++) if (!(h >> n & 1)) {
            TRY(!says(n, nop), user(n, 0, h), "%d writes%s%s%s", n, h & 1 ? " >0" : "", h & 2 ? " >1" : "", h & 4 ? " >2" : "");
            TRY(ff(n, F) != NULL, user(n, 1, h), "%d deletes%s%s%s", n, h & 1 ? " >0" : "", h & 2 ? " >1" : "", h & 4 ? " >2" : "");
        }
        for (int m = 0; m < NN; m++) TRY(m != n, sync1(n, m), "%d syncs from %d", n, m);
        TRY(markon(n), drop(n), "%d drops the mark", n);
    }
    free(s);
}

/* ---- long random histories ---- */
static int tell_all;               /* SFS_RUN=<n>: print what run n does */
static void say(const char *w, int n, int m)
{
    if (!tell_all) return;
    printf("%s %d %d\n", w, n, m);
    for (int k = 0; k < NN; k++) {
        FILE_ *f = ff(k, F); sw(k); printf("   |%d %.*s old %d hi %u:", k, f ? (int)f->len : 1, f ? (char *)f->data : "-", old_(k, NULL), (unsigned)sfs_tab.seen[0].hi);
        for (int i = 0; i < SFS_ENT_MAX; i++) { SFS_ENT *e = &sfs_tab.e[i]; if (e->used && !strcmp(e->path, F)) printf(" %04x:%u v%u%s%s%s", (unsigned)e->tab & 0xffff, (unsigned)e->c, (unsigned)e->ver, e->dead ? " MARK" : "", e->lost ? " lost" : "", ""); }
        printf("\n");
    }
}
static void ruser(int n, int rm, const char *t)
{
    if (rm ? !ff(n, F) : has(n, F, t)) return;       /* the same bytes again are no new version */
    int o = nop++;
    snprintf(op_[o].t, sizeof op_[o].t, "%s", t); op_[o].rm = rm; op_[o].dead = 0;
    for (int i = 0; i < o; i++) if (knew(n, i) || (faults && has(n, F, op_[i].t))) op_[i].dead = 1;   /* after a fault: he saw it */
    sw(n); tab_load(); op_[o].tab = sfs_tab.seen[0].tab; op_[o].c = sfs_tab.seen[0].hi + 1;
    if (no_table) lost_[o] = 1;                      /* its number may not outlive a stop */
    if (rm) rm_(n, F); else put_(n, F, t);
    say(rm ? "rm" : t, n, o);
}
static void fault(int n, int m)
{
    int kind = (int)rnd(4);
    if (kind == 0 && up[n][m]) { still = n; if (rnd(2)) sync_(n, m); else sync_(m, n); still = -1; boot(n); }
    if (kind == 1) no_table = !no_table;
    if (kind == 2) { sw(n); vfs_unlink(F); }
    if (kind == 3 && rnd(3) == 0) { for (int i = 0; i < NF; i++) disk[n][i].used = 0; boot(n); }
    say(kind == 0 ? "stop unsaved" : kind == 1 ? "no_table" : kind == 2 ? "file lost" : "new disk?", n, m);
    for (int i = 0; i < nop; i++) if (!op_[i].rm) { int c = 0; for (int q = 0; q < NN; q++) c += inold(q, op_[i].t); if (!c) lost_[i] = 1; }
}
static void random_runs(int secs, int loss, int same, int settle)
{
    long end = time(0) + secs, runs = 0; char t[16];
    for (; time(0) < end; runs++) {
        unsigned long long seed = rs; const char *why = "";
        tell_all = getenv("SFS_RUN") && atoi(getenv("SFS_RUN")) == runs;
        fresh(); nop = 0; lossy = 0; arrived = 0; memset(lost_, 0, sizeof lost_); no_table = 0;
        int away = (int)rnd(NN + 2), a = (int)rnd(NN), b = (a + 1 + (int)rnd(NN - 1)) % NN;
        for (int q = 0; q < NN; q++) if (away < NN && away != a) link_(away, q, 0);
        for (int q = 0; q < 3; q++) { snprintf(t, sizeof t, "start %d", q); ruser(a, 0, t); }
        if (rnd(2)) syncall(1);
        cutall(); if (rnd(2)) link_(a, b, 1);
        ruser(a, 1, ""); cutall();
        if (rnd(4)) drop(a);
        if (rnd(2)) drop(b);
        lossy = loss; few = settle == 2 || (faults && rnd(2)) ? 12 : 0;
        for (int k = 0; k < 7 * NN; k++) {
            int n = (int)rnd(NN), m = (n + 1 + (int)rnd(NN - 1)) % NN;
            if (faults && rnd(5) == 0) fault(n, m);
            if (settle == 1) for (int q = 0; q < 45; q++) { work(); pump(); }
            switch (rnd(8)) {
            case 0: case 1: snprintf(t, sizeof t, same ? "start %d" : "op %d", same ? (int)rnd(3) : k); ruser(n, 0, t); break;
            case 2: ruser(n, 1, ""); break;
            case 3: case 4: link_(n, m, rnd(3) != 0); break;
            case 5: if (!faults) { sw(n); tab_flush(); } boot(n); say("stop", n, n); break;
            case 6: sync_(n, m); say("sync", n, m); break;
            case 7: drop(n); say("drop", n, n); break;
            }
        }
        lossy = few = 0; pump(); states++; no_table = 0; say("end", 0, 0);
        if (!verdict(&why) && wrong++ < 5) printf("  WRONG: run %ld (state %llu): %s\n", runs, seed, why);
        say("all met", 0, 0);
        if (tell_all) for (int i = 0; i < nop; i++) if (!op_[i].dead && !op_[i].rm) printf("not covered: op %d \"%s\" %04x:%u%s\n", i, op_[i].t, (unsigned)op_[i].tab & 0xffff, (unsigned)op_[i].c, lost_[i] ? " (its last copy was lost)" : "");
    }
}

int main(int ac, char **av)
{
    soft = getenv("SFS_SOFT") != NULL; most = 50000;
    if (ac > 6 && !strcmp(av[1], "rand")) {
        int loss = atoi(av[4]), same = atoi(av[5]), settle = atoi(av[6]);
        rs += (unsigned long long)atoi(av[2]) * 7919ull * 1000003ull;
        random_runs(atoi(av[3]), loss, same, settle);
        printf("[sfs-all] random, %d nodes, seed %s, loss %d, same bytes %d, settle %d: %ld runs, wrong %ld\n", NN, av[2], loss, same, settle, states, wrong);
        return wrong != 0;
    }
    if (ac > 3 && !strcmp(av[1], "fault")) {
        faults = soft = 1; rs += (unsigned long long)atoi(av[2]) * 104729ull * 1000003ull;
        random_runs(atoi(av[3]), 1, 0, 0);
        printf("[sfs-all] faults, %d nodes, seed %s: %ld runs, a deleted or replaced file back in %ld, wrong %ld\n", NN, av[2], states, returned, wrong);
        return wrong != 0;
    }
    int start = atoi(av[2]), depth = atoi(av[3]); same_ = ac > 4;
    fresh();
    if (start) for (int i = 0; i < 3; i++) user(0, 0, start == 1 ? 6 : 2);
    if (start) sync1(1, 0);
    if (start == 1) sync1(2, 0);
    walk(depth);
    printf("[sfs-all] all, start %d, up to %d operations%s: %ld states, wrong %ld\n", start, depth, same_ ? ", the same bytes" : "", states, wrong);
    return wrong != 0;
}
