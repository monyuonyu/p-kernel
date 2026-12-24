/*
 *  cradle_net.c — Thread T lesson-bridge TRANSPORT (T-fix-b / T-1).
 *                 (docs/architecture/thread-t-impl-plan.md §2.1.)
 *
 *  The mesh carrier for a teacher's TEXT lesson to a student node. Mirrors the
 *  LM-7 mind/teach pattern (r3_incontext.c m_publish_teach / mind_net_task):
 *
 *    TEACHER side (cradle_teach_emit): pfs_dag_save the lesson body under a
 *    content ref, then kdds_pub a CRADLE_TEACH_PKT beacon on the region-scoped
 *    LATEST_ONLY topic "cradle/teach". Gated on region_teacher()==drpc_my_node
 *    (only the NOCENTRAL-elected teacher emits; T-fix-a selection). NO-OP-safe
 *    on a non-teacher / solo node.
 *
 *    STUDENT side (cradle_poll_and_pull): the STRONG override of the weak hook
 *    in student_shell.c. Called at the TOP of student_dmn_consolidate() (the DMN
 *    sleep tick) BEFORE windowing. kdds_sub(timeout=0) on cradle/teach; on a
 *    NEWER seq with a matching vocab fingerprint, pfs_dag_read the body and
 *    cradle_lesson_ingest() it into the student's lesson ring. STRICTLY
 *    NO-OP-safe: no relay / no beacon / no body -> the ring stays empty ->
 *    window() reads the fixture (the no-op contract, student_shell.c).
 *
 *  WIRE DISCIPLINE: the body is LENGTH-PREFIXED BINARY (§2.1 risk 10) — never a
 *  C-string; a live lesson is tok_decode output incl. NUL/control bytes. The
 *  body_ref names a p-fs DAG object; body_len bounds the read.
 *
 *  ONE-MIND / NOCENTRAL: the student trains via its OWN distill path (the ring
 *  feeds sleep_rounds -> st_backward); this TU only MOVES BYTES, it never
 *  averages weights. The teacher selection is the SWIM capability bit (T-fix-a),
 *  recomputed locally by every node (region_teacher) — no registrar, no vote.
 *
 *  vocab_fp for the BYTE student is a CONSTANT (ST_VOCAB=256 raw bytes); we
 *  stamp a fixed sentinel and refuse a mismatch, so a future soft-target /
 *  foreign-keying teacher is rejected WITHOUT a wire bump (the MT_WIRE_VER_VOCAB
 *  discipline carried to the byte student).
 *
 *  Tier: kernel-side common TU (KDDS + p-fs + region). Built into the hosted
 *  kernels (boot/linux, boot/linux_x86_64) and Android; weak no-ops in
 *  student_stub.c keep bare-metal / student-less builds linking.
 */
#include "kernel.h"
#include "dtr.h"          /* CRADLE_TEACH_PKT / TOPIC / cradle_* decls          */
#include "kdds.h"
#include "drpc.h"
#include "region.h"
#include "pfs_dag.h"
#include "mind_snap.h"    /* pfs_dag_head_id */
#include "swarm_stop.h"   /* 0-14 S2: the bridge obeys the stop */

/* the ingest seam (cradle.c, student tier). Declared plainly so this kernel TU
 * need not pull student.h (which drops every kernel -I). On a build WITHOUT the
 * student (bare metal), the weak student_stub keeps the link green and this TU
 * is simply not driven (no baby -> no DMN student tick -> no pull). */
IMPORT int cradle_lesson_ingest(const UB *body, int len);
/* read-only ring length, for the [cradle-diag] ingest report (same tier). */
IMPORT int cradle_lesson_len(void);
/* the Arm-A "pulling rides the mesh" gate (cradle.c g_cradle_enabled). When a
 * node is `cradle off`, it must NOT pull lessons off the wire into its ring —
 * the OFF falsifier ("no teaching -> nothing learned, AND the ring stays empty").
 * cradle_poll_and_pull previously only LOOKED enabled because the ref-lag bug
 * blocked every pull; with the resolvable-seq fallback the pull now succeeds, so
 * the gate the flag was always meant to drive must be honoured here. */
IMPORT int cradle_get_enabled(void);

/* ------------------------------------------------------------------ */
/* [cradle-diag] — HOSTED-ONLY pull-path tracer (wave-cradle-diag)     */
/* ------------------------------------------------------------------ */
/* This TU is built ONLY into the hosted kernels (boot/linux,
 * boot/linux_x86_64) + Android; bare metal links the weak no-op in
 * student_stub.c and never sees this code. So getenv / console emit are safe
 * here and the bare-metal .text crown is byte-identical by construction.
 *
 * Enable: export PKERNEL_CRADLE_DIAG=1 before launching the student node.
 * Lines are uniquely greppable with the prefix "[cradle-diag] ". They are
 * EMITTED ONLY on a beacon-seen OR a state change (NOT on every empty 500ms
 * poll), so an idle student stays quiet. The harness greps them to pinpoint
 * the EXACT break in the beacon -> poll -> dag_read -> ingest chain. */
IMPORT void sio_send_frame(const UB *buf, INT size);
extern char *getenv(const char *);

static INT cd_diag = -1;            /* -1 = unread, 0 = off, 1 = on            */
static INT cd_diag_on(void)
{
    if (cd_diag < 0) {
        const char *v = getenv("PKERNEL_CRADLE_DIAG");
        cd_diag = (v && v[0] == '1') ? 1 : 0;
    }
    return cd_diag;
}

static void cd_puts(const char *s)
{
    INT n = 0; while (s[n]) n++;
    sio_send_frame((const UB *)s, n);
}

/* append an unsigned decimal to out at *k (out is generously sized by callers). */
static void cd_putdec(char *out, INT *k, UW v)
{
    char tmp[12]; INT t = 0;
    if (v == 0) { out[(*k)++] = '0'; return; }
    while (v > 0 && t < 12) { tmp[t++] = (char)('0' + v % 10); v /= 10; }
    while (t > 0) out[(*k)++] = tmp[--t];
}
static void cd_putstr(char *out, INT *k, const char *s)
{
    while (*s) out[(*k)++] = *s++;
}

/* the fixed byte-student fingerprint: "BYTE" ++ "256." ++ zero pad. Any teacher
 * stamping a different fp (e.g. a soft/foreign-keying one) is REFUSED. */
static const U1 CRADLE_BYTE_FP[MT_VOCAB_FP_LEN] = { 'B','Y','T','E','2','5','6','.' };

/* dtr.h redeclares the p-fs object-name width as CRADLE_REF_LEN (so it need not
 * pull pfs_dag.h). Pin it equal to the real PFS_NAME_MAX here, where pfs_dag.h
 * IS in scope — a future PFS_NAME_MAX change then fails to compile rather than
 * silently truncating the lesson body ref. */
_Static_assert(CRADLE_REF_LEN == PFS_NAME_MAX,
               "CRADLE_REF_LEN must track PFS_NAME_MAX");

/* ------------------------------------------------------------------ */
/* topic reservation (boot)                                            */
/* ------------------------------------------------------------------ */
static W   ct_topic_open = 0;
static W   ct_sub_h = -1;     /* the boot poll handle (reused by the task)    */
static W   ct_pub_h = -1;     /* lazily-opened publish handle                 */

void cradle_net_open(void)
{
    if (ct_topic_open) return;
    W h = kdds_open_poll_scoped(CRADLE_TEACH_TOPIC, KDDS_QOS_LATEST_ONLY,
                                KDDS_SCOPE_REGION);
    if (h >= 0) { ct_topic_open = 1; ct_sub_h = h; }
}

static W ct_pub_handle(void)
{
    if (ct_pub_h < 0)
        ct_pub_h = kdds_open_poll_scoped(CRADLE_TEACH_TOPIC,
                                         KDDS_QOS_LATEST_ONLY,
                                         KDDS_SCOPE_REGION);
    return ct_pub_h;
}

/* ------------------------------------------------------------------ */
/* teacher side — emit ONE lesson                                      */
/* ------------------------------------------------------------------ */

/* build a body ref (<= PFS_NAME_MAX = 16): "ct/<teacher>", one name per teacher
 * whose DAG versions are its lessons. The ref table has PFS_REF_MAX (16) slots
 * for the whole region and frees none: the name of older teachers, one per lesson
 * ("ct/<teacher>/<seq8>", ct_old_ref), took them all after 16 lessons. */
static UW ct_body_ref(U1 *out, pk_node_t teacher)
{
    UW k = 0;
    out[k++] = 'c'; out[k++] = 't'; out[k++] = '/';
    if (teacher >= 100) out[k++] = (U1)('0' + (teacher / 100) % 10);
    if (teacher >= 10)  out[k++] = (U1)('0' + (teacher / 10) % 10);
    out[k++] = (U1)('0' + teacher % 10);
    return k;
}
static UW ct_old_ref(U1 *out, pk_node_t teacher, UW seq)
{
    UW k = 0;
    out[k++] = 'c'; out[k++] = 't'; out[k++] = '/';
    if (teacher >= 10) out[k++] = (U1)('0' + (teacher / 10) % 10);
    out[k++] = (U1)('0' + teacher % 10);
    out[k++] = '/';
    /* up-to-8-digit seq, ascending emit, no leading zeros. */
    U1 tmp[10]; INT t = 0;
    if (seq == 0) tmp[t++] = '0';
    while (seq > 0 && t < 10 && k + (UW)t < PFS_NAME_MAX) {
        tmp[t++] = (U1)('0' + seq % 10); seq /= 10;
    }
    while (t > 0 && k < PFS_NAME_MAX) out[k++] = tmp[--t];
    return k;
}

/* file-static scratch — NEVER a task-stack local (the hosted-relay stack
 * lesson). cradle_teach_emit is driven from the teacher's shell/DMN, serialized. */
static CRADLE_TEACH_PKT ct_pub_pkt;

INT cradle_teach_emit(const UB *body, UW len)
{
    if (!body || len == 0 || len > CT_LESSON_MAX) return 0;
    if (drpc_my_node == 0xFF) return 0;             /* solo: no one to teach    */
    /* ONLY the NOCENTRAL-elected region teacher emits (T-fix-a). Every node
     * recomputes region_teacher() locally; a non-teacher stays silent. */
    if (region_teacher() != drpc_my_node) return 0;
    if (ct_pub_handle() < 0) return 0;

    /* the seq is the ref's own version number: refs are kept on disk and by the
     * peers, so it goes on after a reboot of the teacher (a counter here began at
     * 1 again, below every student's high-water). */
    UW seq = 0; U1 man[PFS_ID_LEN];
    U1 ref[PFS_NAME_MAX]; UW rl = ct_body_ref(ref, drpc_my_node);
    if (pfs_dag_save(ref, rl, body, len) != PFS_OK) return 0;
    if (!pfs_dag_head_id(ref, rl, man, &seq)) return 0;

    ct_pub_pkt.magic        = CRADLE_MAGIC;
    ct_pub_pkt.teacher_node = pk_node_v1(drpc_my_node);
    ct_pub_pkt.fmt          = LESSON_FMT_BYTE;
    ct_pub_pkt._pad0 = ct_pub_pkt._pad1 = 0;
    ct_pub_pkt.seq          = seq;
    ct_pub_pkt.body_len     = len;
    for (UW i = 0; i < PFS_NAME_MAX; i++) ct_pub_pkt.body_ref[i] = (i < rl) ? ref[i] : 0;
    for (UW i = 0; i < MT_VOCAB_FP_LEN; i++) ct_pub_pkt.vocab_fp[i] = CRADLE_BYTE_FP[i];

    (void)kdds_pub(ct_pub_h, &ct_pub_pkt, (W)sizeof ct_pub_pkt);
    return 1;
}

/* ------------------------------------------------------------------ */
/* student side — poll + pull (the strong cradle_poll_and_pull)        */
/* ------------------------------------------------------------------ */

/* per-teacher seen high-water: ingest a lesson only ONCE per (teacher,seq). */
static UW ct_seen_hw[DNODE_MAX];
static UB ct_hw_init = 0;
#if !defined(SWARM_STOP_NO_CRADLE_OBEY)
static UB ct_stop_said = 0;   /* 0-14 S2: the bridge said it is stopped (once per stop) */
#endif
/* file-static rx / body scratch — never the task stack. */
static CRADLE_TEACH_PKT ct_rx_pkt;
static UB ct_body_buf[CT_LESSON_MAX];

/* 1 iff fp matches the byte-student fingerprint. */
static INT ct_fp_ok(const U1 fp[MT_VOCAB_FP_LEN])
{
    for (INT i = 0; i < MT_VOCAB_FP_LEN; i++)
        if (fp[i] != CRADLE_BYTE_FP[i]) return 0;
    return 1;
}

/* Read the newest version of `ref` in (lo, hi] whose content is local into
 * ct_body_buf: the one the beacon names, or an earlier unseen one while that is
 * still on its way. Returns its length (its number in *seq) or 0. Own manifest
 * scratch: pfs_dag_read_at's belongs to the selfc supervisor task. */
static PFSD_MANIFEST ct_man;
static INT ct_read_version(const U1 *ref, UW rl, UW lo, UW hi, UW *seq)
{
    U1 id[PFS_ID_LEN];
    if (!pfs_dag_head_id(ref, rl, id, 0)) return 0;
    for (UW step = 0; step < PFS_REF_MAX; step++) {
        if (pfs_get(id, &ct_man, (UW)sizeof ct_man) != (INT)sizeof ct_man ||
            ct_man.magic != PFSD_MAN_MAGIC || ct_man.version != PFSD_VERSION ||
            ct_man.seq <= lo) return 0;
        if (ct_man.seq <= hi) {
            INT n = pfs_get(ct_man.content, ct_body_buf, CT_LESSON_MAX);
            if (n > 0 && n <= CT_LESSON_MAX) { *seq = ct_man.seq; return n; }
        }
        for (UW i = 0; i < PFS_ID_LEN; i++) id[i] = ct_man.prev[i];
    }
    return 0;
}

/* STRONG override of student_shell.c's weak cradle_poll_and_pull. Pull a newer
 * lesson into the student's ring; NO-OP-safe at every failure (no beacon, own
 * echo, stale seq, fp mismatch, body absent) — the ring is simply left as-is so
 * window() reads the fixture. Returns nothing (the DMN tick narrates). */
void cradle_poll_and_pull(void)
{
    if (!ct_hw_init) {
        for (INT i = 0; i < DNODE_MAX; i++) ct_seen_hw[i] = 0;
        ct_hw_init = 1;
    }
    INT diag = cd_diag_on();
    if (drpc_my_node == 0xFF) return;       /* solo: no mesh to pull from      */
    if (!cradle_get_enabled()) {            /* `cradle off`: do not ride the mesh */
        if (diag) cd_puts("[cradle-diag] poll: cradle off (gate closed, no pull)\r\n");
        return;
    }
#if !defined(SWARM_STOP_NO_CRADLE_OBEY)
    /* ROADMAP 0-14 S2 (swarm-stop.md "2c"): a stopped node takes no lesson
     * from the mesh either, the same as a teach (r3_incontext.c mt_rx). The
     * beacon is not read here, so the newest one is still there after a
     * resume. Said once per stop. Red with -DSWARM_STOP_NO_CRADLE_OBEY
     * ([stop-cradle] c1, c2). Found by `perm` (2-1): the one L1 path of a
     * stopped node with the net up. */
    if (swarm_stop_is_stopped()) {
        if (!ct_stop_said) {
            ct_stop_said = 1;
            cd_puts("[cradle] lesson bridge: stopped (no lesson is pulled until `stop resume`)\r\n");
        }
        return;
    }
    ct_stop_said = 0;
#endif
    if (!ct_topic_open) cradle_net_open();
    if (ct_sub_h < 0) {
        if (diag) cd_puts("[cradle-diag] poll: sub_h<0 (topic not open)\r\n");
        return;
    }

    /* LATEST_ONLY poll (timeout=0): get the newest beacon, if any. */
    W r = kdds_sub(ct_sub_h, &ct_rx_pkt, (W)sizeof ct_rx_pkt, 0);
    if (r < (W)sizeof ct_rx_pkt) return;    /* nothing new (quiet: no print)   */
    if (ct_rx_pkt.magic != CRADLE_MAGIC) {
        if (diag) cd_puts("[cradle-diag] poll: beacon=BAD-MAGIC\r\n");
        return;
    }

    /* a beacon arrived this cycle — narrate it (rate-limited: only on beacon). */
    UB org = ct_rx_pkt.teacher_node;
    if (diag) {
        char line[160]; INT k = 0;
        cd_putstr(line, &k, "[cradle-diag] poll: beacon=teacher=");
        cd_putdec(line, &k, (UW)org);
        cd_putstr(line, &k, " seq=");
        cd_putdec(line, &k, ct_rx_pkt.seq);
        cd_putstr(line, &k, "\r\n");
        line[k] = 0; cd_puts(line);
    }

    if (org == drpc_my_node) {              /* own echo: don't self-teach      */
        if (diag) cd_puts("[cradle-diag] reject: own-echo\r\n");
        return;
    }
    if (org >= DNODE_MAX) {
        if (diag) cd_puts("[cradle-diag] reject: org>=DNODE_MAX\r\n");
        return;
    }

    /* seq vs high-water + vocab_fp match (the gate the task calls out). */
    if (diag) {
        char line[160]; INT k = 0;
        cd_putstr(line, &k, "[cradle-diag] beacon seq=");
        cd_putdec(line, &k, ct_rx_pkt.seq);
        cd_putstr(line, &k, " hw=");
        cd_putdec(line, &k, ct_seen_hw[org]);
        cd_putstr(line, &k, " vocab_fp=");
        cd_putstr(line, &k, ct_fp_ok(ct_rx_pkt.vocab_fp) ? "ok" : "MISMATCH");
        cd_putstr(line, &k, "\r\n");
        line[k] = 0; cd_puts(line);
    }

    if (ct_rx_pkt.seq <= ct_seen_hw[org]) { /* already ingested                */
        if (diag) cd_puts("[cradle-diag] reject: seq<=hw (already ingested)\r\n");
        return;
    }
    if (ct_rx_pkt.fmt != LESSON_FMT_BYTE) { /* soft reserved (DEFERRED)        */
        if (diag) cd_puts("[cradle-diag] reject: fmt!=BYTE\r\n");
        return;
    }
    if (!ct_fp_ok(ct_rx_pkt.vocab_fp)) {    /* foreign keying: refuse          */
        if (diag) cd_puts("[cradle-diag] reject: vocab_fp MISMATCH\r\n");
        return;
    }

    UW blen = ct_rx_pkt.body_len;
    if (blen == 0 || blen > CT_LESSON_MAX) {
        if (diag) {
            char line[160]; INT k = 0;
            cd_putstr(line, &k, "[cradle-diag] reject: body_len=");
            cd_putdec(line, &k, blen);
            cd_putstr(line, &k, " out-of-range\r\n");
            line[k] = 0; cd_puts(line);
        }
        return;
    }

    /* pull the body by its content ref. */
    U1 ref[PFS_NAME_MAX];
    for (UW i = 0; i < PFS_NAME_MAX; i++) ref[i] = ct_rx_pkt.body_ref[i];
    UW rl = 0; while (rl < PFS_NAME_MAX && ref[rl]) rl++;
    UW pulled_seq = ct_rx_pkt.seq;          /* the seq actually resolved+ingested */
    U1 one[PFS_NAME_MAX]; UW ol = ct_body_ref(one, org);
    INT single = (rl == ol);                /* 0: an older teacher, one ref per lesson */
    for (UW i = 0; single && i < rl; i++) if (ref[i] != one[i]) single = 0;
    INT got;
    if (single) {
        got = ct_read_version(ref, rl, ct_seen_hw[org], ct_rx_pkt.seq, &pulled_seq);
        if (got > 0) blen = (UW)got;        /* an earlier lesson has its own length */
    } else {
        got = pfs_dag_read(ref, rl, ct_body_buf, CT_LESSON_MAX);
    }
    if (diag) {
        char line[160]; INT k = 0;
        cd_putstr(line, &k, "[cradle-diag] dag_read ref=");
        for (UW i = 0; i < rl && k < 140; i++) line[k++] = (char)ref[i];
        cd_putstr(line, &k, " rc=");
        cd_putdec(line, &k, (UW)got);
        cd_putstr(line, &k, " len=");
        cd_putdec(line, &k, blen);
        cd_putstr(line, &k, "\r\n");
        line[k] = 0; cd_puts(line);
    }
    if (got != (INT)blen) {
        /* The LATEST_ONLY beacon can OUTRUN the lossy/lagging region "pfs/ref"
         * gossip that binds ct/<t>/<seq> -> manifest: the NEWEST ref name is not
         * local yet (ref_find -> NOTFOUND) even though earlier seqs' refs — and
         * the identical content BLOCKS — already are. Fall back to the NEWEST
         * seq whose ref DOES resolve to the full body, scanning DOWN to the seen
         * high-water. Each ct/<t>/<seq> body is a valid, deterministic lesson
         * (identical here; hw-tracked so no dupes), so pulling the newest
         * resolvable one is correct. At most PFS_REF_MAX steps (no node holds
         * more refs): the seq comes from the wire and may be anything. */
        INT fb = 0;
        UW  tries = single ? 0 : PFS_REF_MAX;   /* ct_read_version looked already */
        for (UW s = ct_rx_pkt.seq; tries > 0 && s > ct_seen_hw[org]; s--, tries--) {
            U1 fref[PFS_NAME_MAX];
            UW frl = ct_old_ref(fref, org, s);
            INT fgot = pfs_dag_read(fref, frl, ct_body_buf, CT_LESSON_MAX);
            if (fgot == (INT)blen) {
                got = fgot; pulled_seq = s; fb = 1;
                if (diag) {
                    char line[160]; INT k = 0;
                    cd_putstr(line, &k, "[cradle-diag] fallback: pulled resolvable seq=");
                    cd_putdec(line, &k, s);
                    cd_putstr(line, &k, " (beacon seq=");
                    cd_putdec(line, &k, ct_rx_pkt.seq);
                    cd_putstr(line, &k, ")\r\n");
                    line[k] = 0; cd_puts(line);
                }
                break;
            }
        }
        if (!fb) {                          /* no resolvable seq yet: retry later */
            if (diag) cd_puts("[cradle-diag] reject: dag_read rc!=body_len (body not local yet)\r\n");
            return;
        }
    }

    /* feed the lesson into the student's ring (refuses too-small without
     * truncating; the ring then drives the next sleep's windows). */
    INT ing = cradle_lesson_ingest(ct_body_buf, (int)blen);
    /* advance to the seq actually ingested, or refused for good (< 0: the floor,
     * or too short): the beacon stays in the topic, and every poll would refuse,
     * and record, it again. 0 = deferred: pull it again at the next poll. */
    if (ing != 0)
        ct_seen_hw[org] = pulled_seq;
    if (diag) {
        char line[160]; INT k = 0;
        cd_putstr(line, &k, "[cradle-diag] ingest len=");
        cd_putdec(line, &k, blen);
        cd_putstr(line, &k, " -> ring_len=");
        cd_putdec(line, &k, (UW)cradle_lesson_len());
        if (ing <= 0) cd_putstr(line, &k, " (SKIPPED: ingest<=0)");
        cd_putstr(line, &k, "\r\n");
        line[k] = 0; cd_puts(line);
    }
}

/* ------------------------------------------------------------------ */
/* the student subscriber TASK (created in both hosted usermains)      */
/* ------------------------------------------------------------------ */
#define CRADLE_POLL_MS  500

void cradle_net_task(INT stacd, void *exinf)
{
    (void)stacd; (void)exinf;
    cradle_net_open();
    for (;;) {
        /* drive the pull on its own task cadence too (belt-and-suspenders with
         * the DMN-tick pull): a node whose baby is asleep between sleeps still
         * stages the newest lesson into the ring. cradle_poll_and_pull is the
         * SAME function the DMN tick calls — one transport, no duplicate. */
        cradle_poll_and_pull();
        tk_dly_tsk(CRADLE_POLL_MS);
    }
}
