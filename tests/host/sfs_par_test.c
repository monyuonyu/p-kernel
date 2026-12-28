/*
 * sfs_par_test.c — [sfs-par]: three nodes whose sfs_boot_task really run side by side, on a clock
 * (docs/architecture/30-module/sfs-versions.md, "同期"). sfs_ver_test.c runs one node after the
 * other, so what happens while a sender waits for its peer, or while a big file is being written,
 * does not show there (audit-316). Here each task is a coroutine and changes over when it sleeps.
 *   A step is 10 ms. net_task of a node takes up to 8 packets a step from an inbox of 24 (the rest is
 *   lost) and stands still while it writes; 4 KB on the disk are 60 ms, reading the folder 200 ms. A peer that is not heard is
 *   SUSPECT after 5 s and DEAD after 8 s, each node with a view of its own.
 *   c1  each of three has eight files of 30 KB and asks the next one at the same moment: nobody waits for
 *       the other in a circle (that takes over 200 s). Not at the same moment, one may be cut off and asked for again
 *       (up to 73 s): what a finished sync sends back has no window and can run into another one (SFS-PUSH-OVERLAP)
 *   c2  the power of the one who asked goes in the middle: what a third one sends is in the
 *       saved table at once, and his own question is answered when the dead one is known dead
 *   c3  the user writes a name while a big file of that name is being written, and sfs is told 0.1 s
 *       later (cp): his bytes are on both nodes, at every moment
 *   c4  the one who asked is SUSPECT for two seconds, and is not dead: the sync is whole at the first try
 *   c5  he is taken for DEAD for two seconds, and lives: the answer goes on, whole at the first try; at 24 moments
 *   c6  he restarts in the middle, before anybody missed him: his new question ends the old answer
 *   c7  a peer that never says how far it is (a kernel of before the window): slow, but all is there
 *   c8  the link is gone for 100 s in the middle: all there within three minutes after it is back
 *   c9  he asks while the other still takes him for DEAD (he came back, and heard of the other from a third)
 *   c10 the packet of his question comes twice
 *   c11 the power of one goes while his question waits for its turn, and he is known dead before the answer to
 *       him begins (audit-317): one who lives and asks then is answered soon
 *   c12 what he says is lost for seven seconds and he is taken for DEAD, and lives: the answer is given up, he is told
 *       that this was not all, and asks again; at 24 moments
 * Output: "[sfs-par] PASS|FAIL <item>", then ALL PASS or RED. T=1 in the environment: every line of every node.
 */
#define SFS_PAR
#define main ver_main
#include "sfs_ver_test.c"
#undef main
#include <ucontext.h>

#define STEP 10
#define INBOX 24
#define TAKES 8
#define DISK_MS 60
#define FOLDER_MS 200
#define LATENCY 10
static long now;
static ucontext_t world, task[NN];
static char *stk[NN];
static long wake[NN], busy[NN], seen_at[NN][NN], doubt_to[NN][NN];
static UB doubt[NN][NN];         /* until doubt_to: what a node takes another for, whatever it hears */
static int alive[NN], cur = -1, innet = -1, mute[NN];
static long incomplete[NN], whole_[NN];
typedef struct P { struct P *next; long at; int src, dst; UH len; UB b[1400]; } P;
static P *ph;

static UB view(int a, int b)
{
    long t = now - seen_at[a][b];
    if (doubt_to[a][b] > now) return doubt[a][b];
    return a == b || t < 5000 ? DNODE_ALIVE : t < 8000 ? DNODE_SUSPECT : DNODE_DEAD;
}
static void be(int n) { sw(n); for (int m = 0; m < NN; m++) DROWW(m).state = view(n, m); }

static void par_print(const UB *b, INT n)
{
    static char line[NN][400]; static int at[NN];
    for (INT i = 0; i < n; i++) {
        if (at[me_] < 399) line[me_][at[me_]++] = (char)b[i];
        if (b[i] != '\n') continue;
        line[me_][at[me_]] = 0; at[me_] = 0;
        if (strstr(line[me_], "sync incomplete")) incomplete[me_]++;
        if (strstr(line[me_], "in sync with")) whole_[me_]++;
        if (getenv("T")) printf("%7.2f %d| %s", now / 1000.0, me_, line[me_]);
    }
}
static long twice;               /* > 0: the next question comes again, so many ms later */
static void post(int d, const UB *b, UH n, long at)
{
    P *q = malloc(sizeof *q), **pp = &ph;
    q->at = at; q->src = me_; q->dst = d; q->len = n; memcpy(q->b, b, n);
    while (*pp && (*pp)->at <= at) pp = &(*pp)->next;
    q->next = *pp; *pp = q;
}
static W par_send(pk_node_t d, const UB *b, UH n)
{
    if (mute[me_] && ((const SFS_PKT *)b)->type == SFS_SYNC_ACK) return 0;
    if (!up[me_][d] || !alive[d]) return 0;          /* the sender does not notice */
    post(d, b, n, now + LATENCY);
    if (twice && ((const SFS_PKT *)b)->type == SFS_SYNC_REQ && ((const SFS_PKT *)b)->in_sync) { post(d, b, n, now + LATENCY + twice); twice = 0; }
    return 0;
}
static void step(void);
static void par_sleep(long t)
{
    if (innet >= 0 || par_locks) { printf("asleep in net_task or with a lock\n"); abort(); }
    if (cur >= 0) { int n = cur; wake[n] = now + t; swapcontext(&task[n], &world); }
    else { int was = me_; long e = now + t; while (now < e) step(); be(was); }      /* the shell */
}
static void par_disk(const char *name, UW n)
{
    if (!strcmp(name, SFS_ROOT)) { if (cur >= 0 && !par_locks) par_sleep(FOLDER_MS); return; }
    if (strcmp(name, SFS_TMP)) return;
    long c = (long)((n + 4095) / 4096) * DISK_MS;
    if (innet >= 0) busy[innet] = (busy[innet] > now ? busy[innet] : now) + c;
    else if (cur >= 0 && !par_locks) par_sleep(c);
}
static void body(void) { sfs_boot_task(0, NULL); }
static void start(int n)
{
    alive[n] = 1; busy[n] = 0; for (int m = 0; m < NN; m++) seen_at[n][m] = now;
    be(n); sfs_init();
    if (!stk[n]) stk[n] = malloc(1 << 20);
    getcontext(&task[n]); task[n].uc_stack.ss_sp = stk[n]; task[n].uc_stack.ss_size = 1 << 20; task[n].uc_link = NULL;
    makecontext(&task[n], body, 0); wake[n] = now;
}
static void step(void)
{
    int box[NN] = { 0 }, in[NN] = { 0 };
    now += STEP;
    for (int a = 0; a < NN; a++) for (int b = 0; b < NN; b++) if (alive[b] && up[a][b]) seen_at[a][b] = now;
    for (P **pp = &ph; *pp; ) {
        P *q = *pp; int d = q->dst;
        if (q->at > now) break;
        if (alive[d] && busy[d] <= now && in[d] < TAKES) {
            in[d]++; be(d); innet = d; sfs_rx((pk_node_t)q->src, SFS_PORT, q->b, q->len); innet = -1;
        } else if (alive[d] && ++box[d] <= INBOX) { pp = &q->next; continue; }
        *pp = q->next; free(q);
    }
    for (int n = 0; n < NN; n++) if (alive[n] && wake[n] <= now) { be(n); cur = n; swapcontext(&world, &task[n]); cur = -1; }
}
static void run(long s) { for (long e = now + s * 1000; now < e; ) step(); }
static void again(void)                              /* three new nodes that have met */
{
    for (int a = 0; a < NN; a++) for (int i = 0; i < NF; i++) disk[a][i].used = 0;
    while (ph) { P *q = ph; ph = q->next; free(q); }
    memset(st, 0, sizeof st); memset(doubt_to, 0, sizeof doubt_to); memset(mute, 0, sizeof mute);
    sw(1); sw(0); memset(st, 0, sizeof st);
    for (int a = 0; a < NN; a++) for (int b = 0; b < NN; b++) up[a][b] = a != b;
    for (int a = 0; a < NN; a++) start(a);
    run(8);
    for (int a = 0; a < NN; a++) incomplete[a] = whole_[a] = 0;
}
static void cut_all(void) { memset(up, 0, sizeof up); }
static char big_[40000];
static const char *text(int c, int len) { memset(big_, 'a' + c % 26, (size_t)len); big_[len] = 0; return big_; }
static void user(int n, const char *p, const char *t, long told)     /* told: ms from the write until sfs hears of it */
{
    be(n); INT d = vfs_create(p); vfs_write(d, t, (UW)strlen(t)); vfs_close(d);
    for (long e = now + told; now < e; ) step();
    be(n); sfs_push(p);
}
static char nm_[40];
static const char *nm(char set, int k) { snprintf(nm_, sizeof nm_, "/shared/%c%d", set, k); return nm_; }
static int have(int n, char set, int k) { int c = 0; for (int i = 0; i < k; i++) c += has(n, nm(set, i), text(set + i, 30000)); return c; }
static void fill(int n, char set) { for (int i = 0; i < 8; i++) user(n, nm(set, i), text(set + i, 30000), 0); }
static void ask(int a, int b) { be(a); sfs_sync.want[b] = 1; }
static __typeof__(sfs_sync) *sfs_sync_of(int n) { be(n); return &sfs_sync; }
static int eight(int n, char set) { return have(n, set, 8) == 8; }
/* seconds until node n has the eight files of a set, up to max */
static long till(int n, char set, long max) { long t = 0; while (t < max && !eight(n, set)) { run(1); t++; } return t; }
static void result(const char *what, int ok, const char *fmt, long a, long b)
{
    char w[300], x[100]; snprintf(x, sizeof x, fmt, a, b); snprintf(w, sizeof w, "%s (%s)", what, x);
    printf("[sfs-par] %s %s\n", ok ? "PASS" : "FAIL", w); fflush(stdout); if (!ok) fails++;
}
/* node 0 has eight files, 1 asks, three seconds go by */
static void half(void) { again(); cut_all(); fill(0, 'b'); run(2); link_(0, 1, 1); ask(1, 0); run(3); }

int main(void)
{
    long t, u; int ok;

    again(); cut_all(); fill(0, 'b'); fill(1, 'j'); fill(2, 'r'); run(2);
    link_(0, 1, 1); link_(1, 2, 1); link_(2, 0, 1); for (int n = 0; n < 3; n++) { be(n); sync_request((pk_node_t)((n + 1) % 3)); }
    for (t = 0; t < 300; t++) { for (ok = 1, u = 0; u < 3; u++) ok = ok && eight((int)u, 'b') && eight((int)u, 'j') && eight((int)u, 'r'); if (ok) break; run(1); }
    result("c1 three nodes ask in a circle, eight files of 30 KB each: all on all in 30 s, no sync cut off",
           ok && t <= 30 && !(incomplete[0] + incomplete[1] + incomplete[2]), "%ld s, %ld cut off", t, incomplete[0] + incomplete[1] + incomplete[2]);

    half(); ok = !eight(1, 'b'); alive[1] = 0; link_(0, 2, 1); user(2, "/shared/his", "his", 0); ask(2, 0);
    for (t = 0; t < 300; t++) { run(1); sw(0); if (has(0, "/shared/his", "his") && !sfs_sync.dirty) break; }
    u = t + till(2, 'b', 400);
    result("c2 the one who asked is dead: a third one's file is in the saved table in 3 s, he has all in 30 s", ok && t < 3 && u <= 30, "%ld s, %ld s", t + 1, u);

    for (t = 0, u = 0; u < 60; u++) {                /* the file is being written from about 0.2 to 0.7 s */
        again(); link_(0, 2, 0); link_(1, 2, 0); user(0, F, "one", 0); run(2); user(0, F, text('c', 30000), 0);
        for (int k = 0; k < 2 * u; k++) step();
        user(1, F, "his", 100); run(15); ask(0, 1); run(5); ask(1, 0); run(5);
        FILE_ *a = ff(0, F), *b = ff(1, F);
        ok = a && b && a->len == b->len && !memcmp(a->data, b->data, a->len);
        for (int n = 0; n < 2; n++) ok = ok && (has(n, F, "his") || old_(n, "his") == 1);
        if (!ok) t++;
    }
    result("c3 written by the user while a big one is being written, told 0.1 s later: his bytes are on both", t == 0, "%ld of %ld moments wrong", t, u);

    half(); doubt[0][1] = DNODE_SUSPECT; doubt_to[0][1] = now + 2000; t = till(1, 'b', 300); run(2);
    result("c4 the one who asked is SUSPECT for two seconds: whole at the first try", t <= 30 && !incomplete[1] && whole_[1], "%ld s, %ld cut off", t, incomplete[1]);

    for (ok = 1, t = 0, u = 0; u < 24; u++) {         /* also when nothing is on its way: the end comes in order then */
        half(); for (int k = 0; k < 5 * u; k++) step();
        ok = ok && !eight(1, 'b'); doubt[0][1] = DNODE_DEAD; doubt_to[0][1] = now + 2000; long x = till(1, 'b', 300); if (x > t) t = x;
        run(2); ok = ok && !incomplete[1] && whole_[1];
    }
    result("c5 a living one is taken for DEAD for two seconds: whole at the first try", ok && t <= 30, "%ld s at the worst of %ld moments", t, u);

    half(); ok = !eight(1, 'b'); link_(1, 2, 1); start(1); t = till(1, 'b', 900);
    result("c6 the one who asked starts again before he is missed: all there in 30 s", ok && t <= 30, "%ld s, %ld cut off", t, incomplete[1]);

    again(); cut_all(); fill(0, 'b'); run(2); link_(0, 1, 1); mute[1] = 1; ask(1, 0); t = till(1, 'b', 900); run(20);
    result("c7 one that never says how far it is: all there in 150 s, whole at the first try", t <= 150 && !incomplete[1], "%ld s, %ld cut off", t, incomplete[1]);

    half(); ok = !eight(1, 'b'); link_(0, 1, 0); run(100); link_(0, 1, 1); t = till(1, 'b', 900);
    result("c8 the link is gone for 100 s: all there in 3 minutes after it is back", ok && t <= 180, "%ld s, %ld cut off", t, incomplete[1]);

    again(); cut_all(); fill(0, 'b'); run(2); link_(0, 1, 1); doubt[0][1] = DNODE_DEAD; doubt_to[0][1] = now + 3000; ask(1, 0); t = till(1, 'b', 300); run(2);
    result("c9 one who has just come back asks while he is still taken for DEAD: whole at the first try", t <= 30 && !incomplete[1] && whole_[1], "%ld s, %ld cut off", t, incomplete[1]);

    for (ok = 1, t = 0, u = 0; u < 40; u++) {        /* before the answer begins, while the folder is read, while it is given */
        again(); cut_all(); fill(0, 'b'); run(2); link_(0, 1, 1); twice = 10 + 30 * u; ask(1, 0); long x = till(1, 'b', 300); run(2);
        if (x > t) t = x;
        ok = ok && !twice && !incomplete[1] && whole_[1];
    }
    result("c10 his question comes a second time, up to 1.2 s later: whole at the first try", ok && t <= 30, "%ld s at the worst of %ld delays", t, u);

    again(); cut_all(); fill(0, 'b'); run(2); link_(0, 1, 1); link_(0, 2, 1); ask(1, 0); run(1); ask(2, 0); run(1);
    ok = !eight(1, 'b') && sfs_sync_of(0)->reply[2]; alive[2] = 0; doubt[0][2] = DNODE_DEAD; doubt_to[0][2] = now + 100000000;
    t = till(1, 'b', 60); run(1); ok = ok && whole_[1]; whole_[1] = 0; ask(1, 0);
    for (u = 0; u < 400 && !whole_[1]; u++) run(1);
    result("c11 one dies while his question waits for its turn: the next question of one who lives is answered in 30 s", ok && u <= 30, "%ld s, after %ld s for the first", u, t);

    for (ok = 1, t = 0, u = 0; u < 24; u++) {
        half(); for (int k = 0; k < 5 * u; k++) step();
        ok = ok && !eight(1, 'b'); mute[1] = 1; doubt[0][1] = DNODE_DEAD; doubt_to[0][1] = now + 7000; run(7); mute[1] = 0;
        long x = till(1, 'b', 300); if (x > t) t = x;
    }
    result("c12 a living one is not heard for seven seconds and taken for DEAD: he asks again, all there in 2 minutes", ok && t <= 120, "%ld s at the worst of %ld moments", t, u);

    printf("[sfs-par] %s\n", fails ? "RED" : "ALL PASS");
    return fails != 0;
}
