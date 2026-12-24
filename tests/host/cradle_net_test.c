/*
 * cradle_net_test.c — the lesson bridge between a teacher and a student
 * (arch/common/cradle_net.c is included whole). The topic and the named refs live
 * in shared memory, each life of a node is a child process: a reboot forgets what
 * the node kept in RAM and nothing else. Run: tests/host/run_ark_unit.sh
 */
#include "../../arch/common/cradle_net.c"
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

pk_node_t drpc_my_node = 1;

/* ---- p-fs as the bridge sees it: 16 names, a chain of versions each ---- */
#define VERS 64
static struct shared {
    CRADLE_TEACH_PKT pkt; int have;
    struct { char name[17]; UW n; UW len[VERS]; UB body[VERS][256]; } ref[PFS_REF_MAX];
    int refs, reads, calls, last_len; char last[256]; int answer;
} *g;
static int ref_of(const UB *name, UW nl)
{
    for (int i = 0; i < g->refs; i++)
        if (strlen(g->ref[i].name) == nl && !memcmp(g->ref[i].name, name, nl)) return i;
    return -1;
}
/* ids: byte 0 = 'M' manifest / 'C' content, 1 = ref, 2 = version (1..) */
static void mk_id(U1 id[PFS_ID_LEN], char k, int r, UW v)
{ memset(id, 0, PFS_ID_LEN); if (v) { id[0] = (U1)k; id[1] = (U1)r; id[2] = (U1)v; } }
INT pfs_dag_save(const UB *name, UW nl, const void *b, UW len)
{
    int r = ref_of(name, nl);
    if (r < 0) {
        if (g->refs == PFS_REF_MAX) return PFS_E_FULL;
        r = g->refs++; memcpy(g->ref[r].name, name, nl); g->ref[r].name[nl] = 0;
    }
    UW v = g->ref[r].n++;
    g->ref[r].len[v] = len; memcpy(g->ref[r].body[v], b, len);
    return PFS_OK;
}
INT pfs_dag_read(const UB *name, UW nl, void *b, UW max)
{
    if (++g->reads > 5000) _exit(9);               /* would go on for 2^32 reads */
    int r = ref_of(name, nl);
    if (r < 0 || !g->ref[r].n) return PFS_E_NOTFOUND;
    UW v = g->ref[r].n - 1, len = g->ref[r].len[v];
    memcpy(b, g->ref[r].body[v], len < max ? len : max);
    return (INT)len;
}
INT pfs_dag_head_id(const UB *name, UW nl, U1 id[PFS_ID_LEN], UW *seq)
{
    int r = ref_of(name, nl);
    if (r < 0) return 0;
    mk_id(id, 'M', r, g->ref[r].n);
    if (seq) *seq = g->ref[r].n;
    return 1;
}
INT pfs_get(const U1 id[PFS_ID_LEN], void *b, UW max)
{
    int r = id[1]; UW v = id[2];
    g->reads++;
    if (id[0] == 'C') { UW n = g->ref[r].len[v - 1]; memcpy(b, g->ref[r].body[v - 1], n < max ? n : max); return (INT)n; }
    if (id[0] != 'M') return PFS_E_NOTFOUND;
    PFSD_MANIFEST m; memset(&m, 0, sizeof m);
    m.magic = PFSD_MAN_MAGIC; m.version = PFSD_VERSION; m.seq = v;
    mk_id(m.prev, 'M', r, v - 1); mk_id(m.content, 'C', r, v);
    memcpy(b, &m, sizeof m);
    return (INT)sizeof m;
}

/* ---- the rest of the node ---- */
W kdds_open_poll_scoped(const char *n, W q, W s) { (void)n; (void)q; (void)s; return 1; }
W kdds_pub(W h, const void *b, W n) { (void)h; (void)n; memcpy(&g->pkt, b, sizeof g->pkt); g->have = 1; return n; }
W kdds_sub(W h, void *b, W n, W t)
{ (void)h; (void)n; (void)t; if (!g->have) return 0; memcpy(b, &g->pkt, sizeof g->pkt); return (W)sizeof g->pkt; }
UB region_teacher(void) { return 2; }
INT swarm_stop_is_stopped(void) { return 0; }
int cradle_get_enabled(void) { return 1; }
int cradle_lesson_len(void) { return 0; }
int cradle_lesson_ingest(const UB *b, int n)
{ g->calls++; g->last_len = n; memcpy(g->last, b, (size_t)n); g->last[n] = 0; return g->answer ? g->answer : n; }
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
ER tk_dly_tsk(RELTIM t) { (void)t; return E_OK; }

static int fails;
static void check(const char *what, int ok)
{ printf("[cradle-unit] %s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) fails++; fflush(stdout); }
#define LIFE(...) ({ fflush(stdout); pid_t p_ = fork(); int st_; if (!p_) { __VA_ARGS__; _exit(0); } \
                     waitpid(p_, &st_, 0); st_ == 0; })
static int emit(int n)
{ char b[64]; drpc_my_node = 2; int l = sprintf(b, "lesson %d%.*s", n, n % 7, "......"); return cradle_teach_emit((UB *)b, (UW)l); }
static int got(int n) { char b[64]; sprintf(b, "lesson %d%.*s", n, n % 7, "......"); return !strcmp(g->last, b); }
static void beacon(UW seq, const char *ref, UW len)      /* as an older teacher, or a liar */
{
    memset(&g->pkt, 0, sizeof g->pkt); g->have = 1;
    g->pkt.magic = CRADLE_MAGIC; g->pkt.teacher_node = 2; g->pkt.seq = seq; g->pkt.body_len = len;
    strncpy((char *)g->pkt.body_ref, ref, sizeof g->pkt.body_ref);
    memcpy(g->pkt.vocab_fp, CRADLE_BYTE_FP, MT_VOCAB_FP_LEN);
}

int main(void)
{
    int ok;
    g = mmap(0, sizeof *g, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);

    /* 40 lessons and a table of 16 names */
    ok = LIFE(for (int i = 1; i <= 40; i++) if (!emit(i)) _exit(1));
    check("a teacher can give more lessons than there are names", ok);
    check("and leaves names for others", g->refs < PFS_REF_MAX);
    cradle_poll_and_pull();
    check("the student has the newest one", g->calls == 1 && got(40));
    for (int i = 0; i < 5; i++) cradle_poll_and_pull();
    check("once", g->calls == 1);

    /* the teacher reboots; its refs do not */
    LIFE(emit(41));
    cradle_poll_and_pull();
    check("a lesson after the teacher's reboot arrives", g->calls == 2 && got(41));

    /* the beacon is ahead of the ref: what is there first, then the new one */
    g->ref[0].n--; g->pkt.seq = 45;                         /* 41 withdrawn: 40 is seen */
    cradle_poll_and_pull();
    check("nothing old is taught again while the body is on its way", g->calls == 2);
    g->ref[0].n++;

    /* refused for good: asked once. Deferred: asked again */
    LIFE(emit(42));
    g->answer = -1; g->calls = 0;
    for (int i = 0; i < 5; i++) cradle_poll_and_pull();
    check("a refused lesson is refused once, not at every poll", g->calls == 1);
    g->answer = 0;
    LIFE(emit(43));
    cradle_poll_and_pull();
    check("the next one is taken", g->calls == 2 && got(43));

    /* an older teacher: one name per lesson; the newest name may be late */
    memset(g, 0, sizeof *g);
    ct_seen_hw[2] = 0;
    pfs_dag_save((UB *)"ct/2/1", 6, "old teacher 1", 13);
    beacon(1, "ct/2/1", 13); cradle_poll_and_pull();
    check("an older teacher is still understood", g->calls == 1 && !strcmp(g->last, "old teacher 1"));
    pfs_dag_save((UB *)"ct/2/2", 6, "old teacher 2", 13);
    beacon(3, "ct/2/3", 13); cradle_poll_and_pull();
    check("also when its newest name is late", g->calls == 2 && !strcmp(g->last, "old teacher 2"));

    /* the seq comes from the wire */
    g->reads = 0;
    ok = LIFE(beacon(0xFFFFFFFFu, "nosuch", 13); cradle_poll_and_pull());
    check("a seq of 2^32-1 costs a handful of reads", ok && g->reads < 100);

    printf("[cradle-unit] %s\n", fails ? "RED" : "ALL PASS");
    return fails != 0;
}
