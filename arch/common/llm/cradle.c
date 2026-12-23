/*
 *  cradle.c — the lesson BRIDGE corpus seam + the [cradle-teach] cert.
 *             (Thread T, T-fix-b / T-1; docs/architecture/thread-t-impl-plan.md
 *             §1, §2.1, §2.2.)
 *
 *  This is the SOURCE OF TRUTH for the student-side of the teacher->student
 *  lesson bridge: a TEACHER node emits a TEXT lesson over the mesh (a KDDS
 *  CRADLE_TEACH beacon + the p-fs lesson body), the STUDENT pulls it and trains
 *  its byte-native baby on it so the lesson becomes WEIGHT-RESIDENT (the real
 *  distill path distill_proof.c proves). The TEXT-LEVEL design (byte-CE): the
 *  byte stream IS the training signal; no token alignment, no logits on the
 *  wire (thread-t-impl-plan.md §0 winner, §4 honest bound).
 *
 *  WHY A SEPARATE TU (not just in student_shell.c): the corpus seam + the
 *  ingest logic + the cert must be exercised BY THE CERT, and the cert is a
 *  STANDALONE host harness (tests/llm/cradle_teach_proof.c) that compiles
 *  student.c WITHOUT the kernel (no gguf.h / forward.h / pfs_dur). So the ring,
 *  the window-source switch, the ingest, and the in-process cert live HERE,
 *  depending only on student.h (the math) + <string.h> — host-compilable AND
 *  linked into the hosted kernel. student_shell.c calls cradle_window_src() in
 *  its window() and cradle_poll_and_pull() at the top of the DMN sleep tick;
 *  the in-kernel transport (KDDS beacon + p-fs body) lives in cradle_net.c.
 *  NO PRIVATE COPY of the train/held split: the production student_dmn_
 *  consolidate() computes train_end from the SAME live ring length this cert
 *  uses (§1.2), so the cert exercises the real seam.
 *
 *  ONE-MIND / NOCENTRAL: the student trains via its OWN st_backward/st_adam_step
 *  on its OWN weights; it NEVER averages rw[] and never calls gl_merge. The
 *  lesson bytes enter the EXACT proven sleep_rounds loop unchanged.
 *
 *  Build: host-libc tier (LLM_CFLAGS: -O1 -ffp-contract=off, system <stdint.h>),
 *  alongside student.c / student_shell.c. NOT on bare metal (no malloc/libm;
 *  the weak stub in student_stub.c keeps the link green there — but cradle.c
 *  itself is libc-light: only <string.h> memcpy + <stdint.h>, no malloc).
 */
#include "student.h"
#include "held_indep.h" /* st_held_split - the one train/held split (0-12) */
#include <string.h>     /* memcpy / memset                                  */

/* ── 良心 G-LEARN gate ABI (design frontier_mouth §3 I2) ─────────────────────
 * A cradle lesson trains the mouth ITSELF (a poisoned lesson shapes what the
 * student says forever), so cradle_lesson_ingest scans the lesson bytes through
 * the immutable floor BEFORE the ring accepts them. Guarded by
 * CRADLE_HAS_CONSCIENCE — set ONLY by the KERNEL builds that link conscience.c
 * (boot/linux + boot/linux_x86_64 LLM_CFLAGS). It is NOT set on ANDROID (the .so
 * does NOT link conscience.c), so Android's cradle_lesson_ingest — reached by the
 * cradle_net mesh-lesson pull — is NOT yet G-LEARN-gated: a NAMED LIMIT (§10 of
 * frontier-mouth.md), NOT a regression (master had no G-LEARN anywhere, and the
 * frontier TEACH path is stubbed dead on Android). It is also NOT set
 * by the STANDALONE cradle cert (tests/llm/cradle_teach_proof.c, compiled with
 * NO conscience.c), so that build stays byte-for-byte unchanged; and bare metal
 * does not build cradle.c at all. (A dedicated macro, not _TK_HOSTED_LIBC_: the
 * standalone cert IS a hosted-libc program yet has no conscience — the two are
 * distinct facts.) The ABI is declared locally — the LM-tier libc-light pattern
 * (student_shell.c), NO cross-include of conscience.h. Layout mirrors
 * conscience.h::CONS_QUERY; only the symbol names bind at link. */
#ifdef CRADLE_HAS_CONSCIENCE
#define GLEARN_CONS_SITE_LEARN  1   /* == CONS_SITE_LEARN (G-LEARN)             */
#define GLEARN_CONS_ALLOW       0
typedef struct { const char *text; int tlen; const char *text2; int tlen2; } GLEARN_CONS_QUERY;
/* [conscience ABI guard] (cross-audit #8): pin the length-field widths so a
 * silent widen (the LP64 typedef trap) here or in conscience.h::CONS_QUERY
 * trips a build assert instead of corrupting the gate query at the boundary. */
_Static_assert(sizeof(((GLEARN_CONS_QUERY*)0)->tlen)  == sizeof(int),
               "GLEARN_CONS_QUERY.tlen drifted from conscience.h::CONS_QUERY (INT)");
_Static_assert(sizeof(((GLEARN_CONS_QUERY*)0)->tlen2) == sizeof(int),
               "GLEARN_CONS_QUERY.tlen2 drifted from conscience.h::CONS_QUERY (INT)");
extern int         conscience_check(unsigned char site, const GLEARN_CONS_QUERY *q);
extern const char *conscience_on_refuse(unsigned char site, int verdict);
#endif

/* ---------------------------------------------------------------------------
 * The lesson ring — the corpus SOURCE that replaces the static fixture when a
 * teacher has delivered a lesson (thread-t-impl-plan.md §2.2). A node with NO
 * lesson trains BYTE-IDENTICALLY to today (cradle_window_src returns the
 * fixture). file-static .bss, never the task stack (the hosted-relay stack-
 * overflow lesson).
 *
 * CONCURRENCY (cooperative-yield-plan.md §3.3): the ring is written by
 * cradle_lesson_ingest, called from TWO cooperative tasks — the DMN sleep tick
 * AND cradle_net_task (every 500ms). They used to never overlap a training
 * batch because the old sleep ran the WHOLE batch in one non-yielding call.
 * Now that the DMN consolidation YIELDS between slices, cradle_net_task can run
 * mid-batch — so an ingest could rewrite the corpus that window() is reading
 * pass-by-pass, breaking byte-identity to the all-at-once run. Guard: while a
 * sliced consolidation owns the corpus (g_lesson_frozen, set by the student via
 * cradle_lesson_freeze), an ingest is DEFERRED (returns 0, ring unchanged). The
 * lesson is NOT dropped: the transport advances its per-origin high-water only
 * when ingest returns >0, so a deferred lesson is re-pulled on the next poll
 * after the batch completes and unfreezes (LATEST_ONLY beacon + re-pollable ref
 * gossip). So the corpus is genuinely FROZEN for the batch — one batch of
 * latency before a brand-new lesson begins consolidating.
 *
 * FIXTURE PRE-EMPT (D5-j, 2026-09-25): that one batch of latency is only
 * acceptable when the frozen batch is itself a LESSON batch. A node's first
 * batch after boot trains the FIXTURE (ring empty), and a fixture batch is long
 * (measured on the dev host: 192 triples, ~318s at one K=8 slice per DMN idle
 * pulse), so a lesson arriving right after boot waited >5 min. Now: if the
 * frozen batch was started on the FIXTURE and a lesson that WOULD be accepted
 * arrives, ingest still DEFERS (returns 0, ring unchanged — the net task never
 * writes the ring mid-batch), but raises g_lesson_preempt. The student takes it
 * at its next consolidate() call boundary (cradle_lesson_preempt_take), aborts
 * the fixture batch (student_consol_abort: a partial batch is a valid under-
 * trained state), and the start-of-batch pull then ingests the lesson and
 * starts the next batch ON THE LESSON. A lesson batch is frozen exactly as
 * before (no pre-empt), so byte-identity of every batch that runs to completion
 * is unchanged. The size / conscience checks now run BEFORE the freeze check,
 * so a lesson that would be refused never pre-empts (it returns -1, which the
 * transport treats like 0: no high-water advance).
 * ------------------------------------------------------------------------- */
static uint8_t g_lesson_ring[CRADLE_RING_BYTES];
static int     g_lesson_len = 0;        /* live lesson byte length, 0 = none  */
static int     g_cradle_enabled = 1;    /* Arm A gate: pulling rides the mesh */
static int     g_lesson_frozen  = 0;    /* 1 = a sliced consol batch owns the ring */
static int     g_frozen_fixture = 0;    /* 1 = the frozen batch trains the FIXTURE */
static int     g_lesson_preempt = 0;    /* 1 = a lesson waits on a fixture batch   */
static unsigned g_preempt_count = 0;    /* lifetime pre-empts taken (observability) */
static int      g_lesson_clrmid  = 0;   /* 1 = the ring was cleared under a frozen batch (CLR-MID) */
static uint32_t g_lesson_tag = 0;       /* the ring's lesson: fnv32 | 0x80000000 if ark's */

/* [st-replay] the replay store's door (student_shell.c has the strong one);
 * a weak no-op where the student shell is not linked (the cradle certs). */
__attribute__((weak)) void student_replay_offer(const uint8_t *bytes, int len, uint32_t tag)
{
    (void)bytes; (void)len; (void)tag;
}

/* The ring is "live" (drives training) only when it holds at least a few full
 * windows, so a tiny/garbage lesson cannot starve the fixture. Mirrors the
 * §2.2 threshold (>= 4*ST_DMN_SEQLEN). ST_DMN_SEQLEN is private to
 * student_shell.c; cradle uses the SAME constant here (CRADLE_SEQLEN) so the
 * threshold and the train/held split match the production tick exactly. */
#define CRADLE_MIN_LIVE  (4 * CRADLE_SEQLEN)
/* 0-12: the fixed-seqlen held sites (the DMN tick, the probes, `student
 * merge` at 24, `student quant`) never wrap because a live ring is >= 3
 * windows; only `student`'s own seqlen argument can, and it checks. */
_Static_assert(CRADLE_MIN_LIVE >= 3 * CRADLE_SEQLEN, "a live ring must hold 3 held-split windows");

/* ---- the corpus-source switch (called from student_shell.c::window) ----
 * Return the live lesson ring when it is populated past the threshold, else
 * NULL (the caller then reads its static TEACHER_FIXTURE). *len_out gets the
 * source length. This is the ONLY seam student_shell.c needs: window() reads
 * cradle_window_src() first, the fixture second. Gated by g_cradle_enabled so
 * Arm A (teaching OFF) provably falls back to the fixture. Pure read. */
const uint8_t *cradle_window_src(int *len_out)
{
    if (g_cradle_enabled && g_lesson_len >= CRADLE_MIN_LIVE) {
        if (len_out) *len_out = g_lesson_len;
        return g_lesson_ring;
    }
    if (len_out) *len_out = 0;
    return 0;
}

/* ---- lesson ingest (called by the transport after a p-fs pull) ----
 * Copy a fetched lesson body into the ring (LENGTH-PREFIXED BINARY, NOT a
 * C-string: a live lesson is tok_decode output incl. NUL/control bytes — §2.1
 * risk 10; the ring is uint8_t-clean). Refuses (returns -1, ring UNCHANGED) a
 * body that is empty, too big, or below the live threshold — NEVER truncates.
 * Returns the bytes installed (>0) on success. Idempotent re-install of the
 * same bytes is harmless (the high-water in the transport dedups by seq). */
int cradle_lesson_ingest(const uint8_t *body, int len)
{
    if (!body || len <= 0 || len > CRADLE_RING_BYTES) return -1;
    if (len < CRADLE_MIN_LIVE) return -1;   /* too small to train -> keep fixture */

#ifdef CRADLE_HAS_CONSCIENCE
    /* ── 良心 G-LEARN (design frontier_mouth §3 I2): on builds that link the floor
     * (CRADLE_HAS_CONSCIENCE = the two hosted kernels), the ONE ring-write site is
     * the ingestion chokepoint for every teacher reaching it here (SmolLM2 fixture,
     * volunteer open-license, mesh pull). NB Android does NOT define the macro, so
     * its mesh-pull ingest is UNGATED — the §10 named limit noted at the top of this
     * file; honest, not a regression. Scan the lesson bytes through the SAME lexical
     * floor everything else passes (one floor, one law). Refuse ⇒ the ring stays
     * BYTE-IDENTICAL (cradle_window_src unchanged) and the transport's high-water
     * does NOT advance (it only advances on a >0 return), so a refused lesson is
     * not silently swallowed. This is the -1 hard-refuse, distinct from the 0
     * freeze-defer below (checked AFTER this scan, so a lesson the floor refuses
     * is refused even mid-batch and never raises a fixture pre-empt). */
    {
        GLEARN_CONS_QUERY q = { (const char *)body, len, 0, 0 };
        int cv = conscience_check((unsigned char)GLEARN_CONS_SITE_LEARN, &q);
        if (cv != GLEARN_CONS_ALLOW) {
            (void)conscience_on_refuse((unsigned char)GLEARN_CONS_SITE_LEARN, cv);
            return -1;   /* [conscience-refuse] G-LEARN cradle — ring unchanged */
        }
    }
#endif

    /* COOPERATIVE-YIELD freeze: a sliced consolidation batch owns the corpus —
     * DEFER (return 0, ring UNCHANGED) so the bytes window() trains on stay
     * frozen for the whole batch (byte-identity to all-at-once). Re-pollable:
     * the transport only advances its high-water on ingest>0, so a deferred
     * lesson is re-pulled on the next poll after the batch unfreezes; nothing
     * is dropped. Distinct from the -1 "hard refuse" (empty/too-big/too-small).
     * If the frozen batch is a FIXTURE batch, ask the student to abandon it
     * (FIXTURE PRE-EMPT above) — the ring itself is still not touched here. */
    /* pk_nosw.h (via student.h): the freeze test and the copy are one region,
     * else the DMN could freeze the ring for a batch between them and train on
     * a half-copied lesson. */
    PK_NOSW_ENTER();
    if (g_lesson_frozen) {
        if (g_frozen_fixture && g_cradle_enabled) g_lesson_preempt = 1;
        PK_NOSW_LEAVE();
        return 0;
    }

    /* [st-replay] second step (research/b-replay.md §5): the lesson leaving
     * the ring goes to the replay store (student_shell.c) with its tag; the
     * same bytes again are not a new lesson. Inside the region: the store and
     * the ring change together. -DSTRP_NC_NO_ADD: nothing is offered. */
#ifndef STRP_NC_NO_ADD
    if (g_lesson_len >= CRADLE_MIN_LIVE &&
        !(g_lesson_len == len && memcmp(g_lesson_ring, body, (size_t)len) == 0))
        student_replay_offer(g_lesson_ring, g_lesson_len, g_lesson_tag);
#endif
    memcpy(g_lesson_ring, body, (size_t)len);
    g_lesson_len = len;
    {
        uint32_t f = 2166136261u;
        for (int i = 0; i < len; i++) { f ^= body[i]; f *= 16777619u; }
        g_lesson_tag = f & 0x7FFFFFFFu;     /* the top bit: an ark lesson (below) */
    }
    PK_NOSW_LEAVE();
    return len;
}

/* `ark rec teach` marks the lesson it just put in the ring: when it moves to
 * the replay store, a withdrawn consent can find it (student_replay_drop_ark). */
void cradle_lesson_mark_ark(void) { g_lesson_tag |= 0x80000000u; }

/* Freeze / unfreeze the lesson ring for the duration of a sliced DMN
 * consolidation batch (cooperative-yield-plan.md §3.3). The student calls
 * cradle_lesson_freeze(1) at batch start (AFTER the start-of-batch pull) and
 * cradle_lesson_freeze(0) at completion or abort. While frozen,
 * cradle_lesson_ingest defers (above). No-op-safe everywhere it is not called
 * (default unfrozen), so the standalone cradle certs are unaffected. */
void cradle_lesson_freeze(int on)
{
    PK_NOSW_ENTER();
    g_lesson_frozen  = on ? 1 : 0;
    g_frozen_fixture = on ? (cradle_window_src(0) == 0) : 0;
    g_lesson_preempt = 0;   /* a new batch / an unfreeze starts with no request */
#ifndef CLR_NC_NOFREEZERESET  /* negative control: a stale CLR-MID mark survives */
    g_lesson_clrmid  = 0;   /* (CLR-MID: the same) */
#endif
    PK_NOSW_LEAVE();
}

/* The student calls this at each consolidate() call boundary while a batch is
 * active: returns 1 (and clears the request) iff a lesson arrived while a
 * FIXTURE batch held the freeze — the student then aborts that batch. */
int cradle_lesson_preempt_take(void)
{
    PK_NOSW_ENTER();                 /* test-and-clear */
    if (!g_lesson_preempt && !g_lesson_clrmid) { PK_NOSW_LEAVE(); return 0; }
    if (g_lesson_preempt) g_preempt_count++;   /* a CLR-MID end is not a pre-empt */
    g_lesson_preempt = 0;
    g_lesson_clrmid = 0;
    PK_NOSW_LEAVE();
    return 1;
}

/* `student clrtest` [clr-mid]: with the ring frozen as for a batch, a clear
 * must ask the batch to end (preempt_take 1) without counting a pre-empt;
 * with nothing frozen a clear asks nothing. The ring, the freeze and the
 * flags are put back. No switch in between. */
int cradle_clrmid_self_test(void (*emit)(const char *))
{
    int bad = 0;
    PK_NOSW_ENTER();
    int k_len = g_lesson_len, k_fr = g_lesson_frozen, k_pre = g_lesson_preempt, k_clr = g_lesson_clrmid;
    unsigned k_cnt = g_preempt_count;
    uint32_t k_tag = g_lesson_tag;   /* audit-253 merge: the clears below zero the tag ([st-replay]) */
    g_lesson_preempt = 0; g_lesson_clrmid = 0;
    g_lesson_frozen = 1;
    cradle_lesson_clear();
    int asked = cradle_lesson_preempt_take();
    if (!asked) { emit("[clr-mid] FAIL: a clear while a batch has the ring frozen does not end the batch\r\n"); bad++; }
    if (g_preempt_count != k_cnt) { emit("[clr-mid] FAIL: the clear was counted as a pre-empt\r\n"); bad++; }
    g_lesson_frozen = 0;
    cradle_lesson_clear();
    if (cradle_lesson_preempt_take()) { emit("[clr-mid] FAIL: a clear with nothing frozen asked a batch to end\r\n"); bad++; }
    /* audit-253's limit (nofreezereset was green): a batch that ends without
     * taking the request (its writer aborted, then unfroze) must not leave it
     * for the next batch — freeze() starts every batch with no request. */
    int k_fix = g_frozen_fixture;
    cradle_lesson_freeze(1);
    cradle_lesson_clear();
    cradle_lesson_freeze(0);
    cradle_lesson_freeze(1);
    if (cradle_lesson_preempt_take()) { emit("[clr-mid] FAIL: a clear in an earlier batch ends the next batch\r\n"); bad++; }
    g_frozen_fixture = k_fix;
    g_lesson_len = k_len; g_lesson_frozen = k_fr; g_lesson_preempt = k_pre; g_lesson_clrmid = k_clr;
    g_preempt_count = k_cnt; g_lesson_tag = k_tag;
    PK_NOSW_LEAVE();
    emit(bad ? "[clr-mid] RED\r\n" : "[clr-mid] PASS\r\n");
    return bad;
}
unsigned cradle_lesson_preempt_count(void) { return g_preempt_count; }

/* observability / test hooks (pure). */
int  cradle_lesson_len(void)        { return g_lesson_len; }
void cradle_set_enabled(int on)     { g_cradle_enabled = on ? 1 : 0; }
int  cradle_get_enabled(void)       { return g_cradle_enabled; }
/* CLR-MID (tests/host/run_cradle_clrmid.sh): a clear (a withdrawn ark
 * consent) while a batch has the ring frozen also asks that batch to end at
 * its next call boundary, through the pre-empt seam (student_dmn_consolidate
 * aborts on cradle_lesson_preempt_take), so no pass of a frozen batch reads
 * the fixture in place of the lesson it froze. Not counted as a pre-empt.
 * -DCLR_NC_KEEP_BATCH: the clear does not ask (negative control). */
void cradle_lesson_clear(void)
{
    PK_NOSW_ENTER();
    g_lesson_len = 0;
    g_lesson_tag = 0;                    /* [st-replay]: not offered to the store */
#ifndef CLR_NC_KEEP_BATCH
    if (g_lesson_frozen) g_lesson_clrmid = 1;
#endif
    PK_NOSW_LEAVE();
}

void cradle_lesson_lend(int on)
{
    static uint8_t  k_ring[CRADLE_RING_BYTES];
    static int      k_len, k_en, k_fr, k_fix, k_pre, k_clr;
    static uint32_t k_tag;
    if (on) {
        PK_NOSW_ENTER();
        memcpy(k_ring, g_lesson_ring, sizeof k_ring);
        k_len = g_lesson_len; k_tag = g_lesson_tag; k_en = g_cradle_enabled;
        k_fr = g_lesson_frozen; k_fix = g_frozen_fixture;
        k_pre = g_lesson_preempt; k_clr = g_lesson_clrmid;
        g_lesson_len = 0; g_lesson_tag = 0; g_cradle_enabled = 1;
        g_lesson_frozen = g_frozen_fixture = g_lesson_preempt = g_lesson_clrmid = 0;
    } else {
        memcpy(g_lesson_ring, k_ring, sizeof k_ring);
        g_lesson_len = k_len; g_lesson_tag = k_tag; g_cradle_enabled = k_en;
        g_lesson_frozen = k_fr; g_frozen_fixture = k_fix;
        g_lesson_preempt = k_pre; g_lesson_clrmid = k_clr;
        PK_NOSW_LEAVE();
    }
}

/* ===========================================================================
 * THE [cradle-teach] CERT (thread-t-impl-plan.md §1) — in-process production
 * self-test. Modeled on tests/llm/distill_proof.c; exercises the REAL ring
 * seam + the REAL sleep_rounds distill math (st_backward/st_adam_step) — no
 * private copy of the optimizer. Two roles in one process: A (teacher) composes
 * a lesson; B (student, fresh STUDENT_SEED 0x0BABE) pulls it into the ring and
 * trains.
 *
 * THE KILLER-OBJECTION FIX (§1.1): the train/held split is positional
 * (window() reads one contiguous buffer; sleep iterates only [0,trainw)). So
 * the cert places the coined fact's TRAINED copy in the train region AND a
 * DISTINCT held-out occurrence (a continuation the optimizer NEVER touches) in
 * the tail held region [>=train_end]. A loss drop on the never-trained
 * occurrence is GENERALIZATION, not rote copy (§1.2).
 *
 * Three falsification arms (§1.3): Arm A (teaching OFF -> fixture, no learning),
 * Arm B (scrambled bytes -> no learning), Arm C (a never-taught probe stays
 * unknown). The cert PASSES only if teaching-on learns AND all three arms hold.
 * ========================================================================= */

/* All math is via student.h's public API + cradle's own ring; the cert is
 * self-contained (libc-light: memcpy/memset only). The cert builds its own
 * lesson bytes in a local scratch and installs them via cradle_lesson_ingest,
 * then trains B by driving the SAME window()/sleep loop the production tick
 * uses — re-implemented here over the ring source ONLY for the cert (the
 * production loop lives in student_shell.c which the host cert cannot link;
 * the math — st_zero_grad/st_forward/st_backward/st_adam_step over windows —
 * is byte-identical, asserted by the shared CRADLE_SEQLEN/split constants). */

/* a window over an arbitrary corpus (the ring or a scramble), identical math
 * to student_shell.c::window and distill_proof.c::window. */
static void ct_window(const uint8_t *corpus, int n, uint8_t *dst, int off, int len)
{
    for (int i = 0; i < len; i++) dst[i] = corpus[(off + i) % n];
}

static float ct_heldout_loss(st_model *m, const uint8_t *corpus, int n,
                             int seqlen, int train_end, int count)
{
    uint8_t buf[ST_MAXSEQ];
    double s = 0.0; int got = 0;
    for (int w = 0; w < count; w++) {
        ct_window(corpus, n, buf, train_end + w * seqlen, seqlen);
        int np = 0;
        float l = st_eval_loss(m, buf, seqlen, &np);
        if (np) { s += l; got++; }
    }
    return got ? (float)(s / got) : 0.0f;
}

/* loss of the model on ONE explicit byte window (the held-out probe occurrence,
 * located at a fixed offset in the tail). Pure forward. */
static float ct_probe_loss(st_model *m, const uint8_t *corpus, int n,
                           int probe_off, int seqlen)
{
    uint8_t buf[ST_MAXSEQ];
    ct_window(corpus, n, buf, probe_off, seqlen);
    int np = 0;
    return st_eval_loss(m, buf, seqlen, &np);
}

/* K sleep rounds over the train windows of `corpus`. scramble!=0 replaces each
 * window with random bytes (the LCG distill_proof.c uses — §1.3 Arm B), same
 * #updates / same length, so the control isolates SEQUENCE from byte stats. */
/* the per-forward logits scratch: ST_MAXSEQ*ST_VOCAB floats = 64 KB. file-static
 * (.bss), NEVER a task-stack local (the hosted-relay stack-overflow lesson — a
 * 64 KB stack array would overflow a shell/cert task). The cert is single-
 * threaded (one process / serialized verb), so no concurrent-use guard needed. */
static float ct_logits[ST_MAXSEQ * ST_VOCAB];

static void ct_sleep_rounds(st_model *m, const uint8_t *corpus, int n,
                            int seqlen, int train_windows, int rounds, float lr,
                            int scramble)
{
    uint8_t buf[ST_MAXSEQ];
    uint32_t rng = 0x5EED1234u;
    float *logits = ct_logits;            /* fixed MAX scratch, no VLA, no malloc */
    for (int r = 0; r < rounds; r++) {
        for (int w = 0; w < train_windows; w++) {
            if (scramble) {
                for (int i = 0; i < seqlen; i++) {
                    rng = rng * 1664525u + 1013904223u;
                    buf[i] = (uint8_t)((rng >> 16) & 0xff);
                }
            } else {
                ct_window(corpus, n, buf, w * seqlen, seqlen);
            }
            ST_TRAIN_STEP(m, buf, seqlen, logits, lr);
        }
    }
}

/* emit type: the cert prints through a caller line-printer (the kernel's
 * `print`, or the host harness's puts wrapper). */
typedef void (*cradle_emit_fn)(const char *);

static void ct_emitf(cradle_emit_fn e, const char *pfx, float v)
{
    /* tiny libc-free %.4f formatter (sign + int + 4 frac), like dmn_putf4. */
    char b[128]; int k = 0;
    while (pfx[k] && k < 100) { b[k] = pfx[k]; k++; }
    if (v < 0) { b[k++] = '-'; v = -v; }
    unsigned whole = (unsigned)v;
    unsigned frac  = (unsigned)((v - (float)whole) * 10000.0f + 0.5f);
    if (frac >= 10000) { whole++; frac -= 10000; }
    char tmp[12]; int t = 0;
    if (whole == 0) tmp[t++] = '0';
    while (whole > 0 && t < 11) { tmp[t++] = (char)('0' + whole % 10); whole /= 10; }
    while (t > 0) b[k++] = tmp[--t];
    b[k++] = '.';
    b[k++] = (char)('0' + (frac / 1000) % 10);
    b[k++] = (char)('0' + (frac / 100) % 10);
    b[k++] = (char)('0' + (frac / 10) % 10);
    b[k++] = (char)('0' + frac % 10);
    b[k++] = '\r'; b[k++] = '\n'; b[k] = '\0';
    if (e) e(b);
}

/* ---- the lesson the cert teaches ------------------------------------------
 * A coined fact ("zorblax is a blue fox") absent from any fixture, repeated in
 * the TRAIN region; a DISTINCT continuation/paraphrase ("the zorblax runs and
 * the blue fox hides") placed in the TAIL held region. The held occurrence
 * shares the fact's tokens but is a sentence the optimizer NEVER trains on, so
 * a loss drop there is generalization (§1.2). Plain ASCII so the cert is
 * legible; the ring/window are byte-clean for live binary lessons (§2.1). */
#define CT_TRAIN_SENT  "the zorblax is a blue fox. "
#define CT_HELD_SENT   "the zorblax runs and the blue fox hides in the den. "
#define CT_FILLER      "rivers flow to the sea and the wind moves over the hills. "
/* The held tail's body (ROADMAP 0-12, held-independence.md). Until 2026-10-12
 * the tail after the probe repeated CT_FILLER, so 108 of its 170 held 16-byte
 * k-grams were also train k-grams and the held loss partly measured the filler
 * being memorised. This sentence occurs nowhere in the train region. */
#define CT_HELD_FILLER "snow settles on an old stone bridge while a quiet town sleeps. "

/* Build the cert lesson into out[cap]. Layout: FILLER+TRAIN sentences fill the
 * train region (the first trainw windows), then a clearly held tail begins with
 * the HELD continuation at a known offset. Returns total length; sets
 * *probe_off to the byte offset of the held probe occurrence (>= train_end). */
static int ct_build_lesson(uint8_t *out, int cap, int seqlen, int *probe_off_out,
                           int *train_end_out, int *trainw_out, int *heldw_out)
{
    const char *T = CT_TRAIN_SENT;
    const char *F = CT_FILLER;
    const char *H = CT_HELD_SENT;
    int tlen = (int)strlen(T), flen = (int)strlen(F), hlen = (int)strlen(H);

    /* compute the production split FIRST, from a fixed total window count, so
     * train_end is a CLEAN window boundary and the held probe can be placed at
     * exactly train_end (the FIRST never-trained window). This matches what
     * student_dmn_consolidate computes from cradle_corpus_len() — the cert's
     * split is the production split, not a test-private one (§1.2). */
    st_split sp   = st_held_split(cap, seqlen);    /* windows of the budget       */
    int trainw    = sp.trainw;
    int heldw     = sp.heldw;
    int train_end = sp.train_end;                  /* first held byte (boundary)  */

    int len = 0;
    /* TRAIN region [0, train_end): alternate filler + the trained fact copies,
     * filling exactly up to the window boundary (pad the last partial slot with
     * filler bytes so the boundary is exact). */
    while (len + tlen + flen <= train_end) {
        memcpy(out + len, F, (size_t)flen); len += flen;
        memcpy(out + len, T, (size_t)tlen); len += tlen;
    }
    while (len < train_end) { out[len] = (uint8_t)F[len % flen]; len++; }  /* exact pad */

    /* HELD region: the HELD continuation FIRST, at exactly train_end (so the
     * probe window starts on the boundary and is the never-trained occurrence),
     * then a held-only body (CT_HELD_FILLER, not the train filler) so the held
     * tail shares nothing with the train windows ([held-indep] I1). The lesson
     * is exactly cap bytes: production splits by the corpus length, so a 1279-
     * byte lesson split 29/10 windows while this split is 30/10 (0-12). */
    int probe_off = len;                            /* == train_end (a boundary)  */
    const char *G = CT_HELD_FILLER;
    int glen = (int)strlen(G);
    memcpy(out + len, H, (size_t)hlen); len += hlen;
    while (len + glen <= cap) { memcpy(out + len, G, (size_t)glen); len += glen; }
    while (len < cap) out[len++] = (uint8_t)' ';

    if (probe_off_out)  *probe_off_out  = probe_off;
    if (train_end_out)  *train_end_out  = train_end;
    if (trainw_out)     *trainw_out     = trainw;
    if (heldw_out)      *heldw_out      = heldw;
    return len;
}

/* The cert. Returns 0 on PASS, else the fail count. emit may be NULL. */
/* Cert lesson budget: a SMALL corpus (a few hundred windows would make the cert
 * minutes-long on a throttled host — the distill_proof lesson is similar). ~2 KB
 * gives a clean 3/4 split (~48 train windows) and a sharp held-out drop in a few
 * seconds, matching distill_proof's wall-time. NOT the full ring (CRADLE_RING_
 * BYTES); the production ring is sized for live lessons, the cert is bounded. */
#define CT_CERT_BUDGET   1280
#define CT_CERT_ROUNDS   12

int cradle_teach_self_test(cradle_emit_fn emit)
{
    int fails = 0;
    const int seqlen = CRADLE_SEQLEN;
    const int rounds = CT_CERT_ROUNDS;  /* enough for a real held-out drop, bounded */
    const float lr   = ST_LR;
    const float chance = st_logf(256.0f);

    if (emit) emit("[cradle-teach] ==== teacher->student lesson bridge (Thread T, "
                   "T-fix-b) ====\r\n");

    /* --- A composes the lesson (the teacher side; seeded corpus per §2/§5: the
     * live in-kernel GGUF harvest is DEFERRED — the BRIDGE is the deliverable). */
    static uint8_t lesson[CRADLE_RING_BYTES];
    int probe_off, train_end, trainw, heldw;
    int llen = ct_build_lesson(lesson, CT_CERT_BUDGET, seqlen,
                               &probe_off, &train_end, &trainw, &heldw);
    if (emit) {
        ct_emitf(emit, "[cradle-teach] lesson bytes=", (float)llen);
        ct_emitf(emit, "[cradle-teach]   train_end (production split)=", (float)train_end);
        ct_emitf(emit, "[cradle-teach]   held probe offset=", (float)probe_off);
        ct_emitf(emit, "[cradle-teach]   chance (ln256)=", chance);
    }
    /* the probe occurrence MUST be in the NEVER-trained tail (the inversion
     * guard, §1.2). */
    if (probe_off < train_end) {
        if (emit) emit("[cradle-teach] FAIL probe occurrence not in held tail\r\n");
        fails++;
    }

    /* =====================================================================
     * MAIN ARM — teaching ON: B pulls the lesson, trains, KNOWS the held probe.
     * ===================================================================== */
    cradle_lesson_lend(1);                 /* the production ring, lent: the node's lesson comes back */
    int got = cradle_lesson_ingest(lesson, llen);
    int rlen; const uint8_t *src = cradle_window_src(&rlen);
    cradle_set_enabled(0);                 /* ARM A's gate, on the same full ring */
    int dummy_len; const uint8_t *off_src = cradle_window_src(&dummy_len);
    cradle_lesson_lend(0);
    if (got != llen) {
        if (emit) emit("[cradle-teach] FAIL lesson ingest refused the body\r\n");
        fails++;
    }
    if (!src || rlen != llen) {
        if (emit) emit("[cradle-teach] FAIL ring not live after ingest\r\n");
        fails++;
    }

    st_model B;
    if (st_init(&B, 0x0BABEu) != ST_OK) {
        if (emit) emit("[cradle-teach] FAIL st_init OOM\r\n");
        return fails + 1;
    }
    /* BEFORE: held-out loss == chance; the probe occurrence is unknown. */
    float pre_held  = ct_heldout_loss(&B, lesson, llen, seqlen, train_end, heldw);
    float pre_probe = ct_probe_loss(&B, lesson, llen, probe_off, seqlen);
    if (emit) {
        ct_emitf(emit, "[cradle-teach] BEFORE  held-out loss = ", pre_held);
        ct_emitf(emit, "[cradle-teach] BEFORE  held PROBE loss= ", pre_probe);
    }
    /* TEACH: drive the REAL distill loop over the ring's train windows. */
    ct_sleep_rounds(&B, lesson, llen, seqlen, trainw, rounds, lr, 0);
    float post_held  = ct_heldout_loss(&B, lesson, llen, seqlen, train_end, heldw);
    float post_probe = ct_probe_loss(&B, lesson, llen, probe_off, seqlen);
    if (emit) {
        ct_emitf(emit, "[cradle-teach] AFTER   held-out loss = ", post_held);
        ct_emitf(emit, "[cradle-teach] AFTER   held PROBE loss= ", post_probe);
        ct_emitf(emit, "[cradle-teach]   held PROBE drop      = ", pre_probe - post_probe);
    }

    /* the headline: a LARGE drop on the NEVER-trained probe occurrence. The
     * MAIN drop is the fact-specific signal; the arms below must each produce a
     * drop that is only a SMALL FRACTION of it (the distill_proof discriminator
     * — a lesson-less / scrambled run still learns generic English structure
     * for a SMALL drop, but never the FACT). */
    float main_drop = pre_probe - post_probe;
    int learned_ok = (main_drop > 1.50f);            /* a real, large drop       */
    int honest_ok  = (pre_probe > chance - 0.50f);   /* started near chance     */
    if (!honest_ok) {
        if (emit) emit("[cradle-teach] FAIL probe did not start near chance "
                       "(baby pre-baked?)\r\n");
        fails++;
    }
    if (!learned_ok) {
        if (emit) emit("[cradle-teach] FAIL teaching-ON did not lower the "
                       "held probe loss (the bridge did not teach B)\r\n");
        fails++;
    } else if (emit) {
        emit("[cradle-teach] LEARNED: the mesh-delivered lesson made a held-out "
             "probe weight-resident (generalization, not rote)\r\n");
    }
    st_free(&B);

    /* =====================================================================
     * ARM A — teaching OFF (mesh discriminator). With cradle disabled the ring
     * is ignored, B falls back to the FIXTURE source (window_src returns NULL),
     * never sees the fact -> the probe stays at chance (§1.3 Arm A).
     * We simulate the production fixture-fallback by training B on a DIFFERENT
     * corpus (the filler-only stream, == "no lesson"); the probe loss must NOT
     * drop. The cradle_window_src gate is asserted directly too.
     * ===================================================================== */
    int armA_gate_ok = (off_src == 0);     /* disabled -> source is the fixture */

    st_model BA;
    st_init(&BA, 0x0BABEu);
    /* "no lesson" corpus = the filler only (the fact never appears). */
    static uint8_t nolesson[CRADLE_RING_BYTES];
    int nl = 0; int flen = (int)strlen(CT_FILLER);
    while (nl + flen < CT_CERT_BUDGET) { memcpy(nolesson + nl, CT_FILLER, (size_t)flen); nl += flen; }
    int ntw = st_held_split(nl, seqlen).trainw;
    float a_pre  = ct_probe_loss(&BA, lesson, llen, probe_off, seqlen);
    ct_sleep_rounds(&BA, nolesson, nl, seqlen, ntw, rounds, lr, 0);
    float a_post = ct_probe_loss(&BA, lesson, llen, probe_off, seqlen);
    st_free(&BA);
    /* the fixture-fallback B learns only GENERIC English from the filler (a
     * SMALL drop), NEVER the FACT: its probe drop must be a small fraction of
     * the MAIN fact-specific drop (the distill_proof grounded standard). */
    float a_drop = a_pre - a_post;
    int armA_ok = armA_gate_ok && (a_drop < main_drop * 0.5f);   /* NOT the fact */
    if (emit) {
        ct_emitf(emit, "[cradle-teach] ARM A teaching-OFF probe (pre) = ", a_pre);
        ct_emitf(emit, "[cradle-teach] ARM A teaching-OFF probe (post)= ", a_post);
        ct_emitf(emit, "[cradle-teach]   ARM A drop vs MAIN drop      = ", a_drop);
    }
    if (!armA_ok) {
        if (emit) emit("[cradle-teach] FAIL ARM A: a teaching-disabled B learned "
                       "the FACT (its drop rivals the taught drop — did not ride "
                       "the mesh)\r\n");
        fails++;
    } else if (emit) {
        emit("[cradle-teach] ARM A PASS (RED): teaching-OFF -> fixture fallback "
             "learns only generic English, NOT the fact (drop << MAIN)\r\n");
    }

    /* =====================================================================
     * ARM B — scrambled bytes (sequence discriminator). The transport delivers
     * a body of RANDOM bytes (the LCG, §1.3) — same length / same #updates. The
     * probe loss must stay at chance: the fact lives in the byte SEQUENCE, not
     * in byte statistics (§1.3 Arm B; random-byte scramble, NOT a shuffle).
     * ===================================================================== */
    st_model BB;
    st_init(&BB, 0x0BABEu);
    float b_pre  = ct_probe_loss(&BB, lesson, llen, probe_off, seqlen);
    ct_sleep_rounds(&BB, lesson, llen, seqlen, trainw, rounds, lr, 1); /* scramble */
    float b_post = ct_probe_loss(&BB, lesson, llen, probe_off, seqlen);
    st_free(&BB);
    /* random bytes carry NO English structure: the scrambled run's probe drop
     * must be a small fraction of the MAIN drop (it should barely move, or even
     * rise — the grounded control, distill_proof.c). */
    float b_drop = b_pre - b_post;
    int armB_ok = (b_drop < main_drop * 0.5f);  /* scrambled -> NOT the sequence */
    if (emit) {
        ct_emitf(emit, "[cradle-teach] ARM B scrambled probe (pre) = ", b_pre);
        ct_emitf(emit, "[cradle-teach] ARM B scrambled probe (post)= ", b_post);
        ct_emitf(emit, "[cradle-teach]   ARM B drop vs MAIN drop    = ", b_drop);
    }
    if (!armB_ok) {
        if (emit) emit("[cradle-teach] FAIL ARM B: a scrambled-byte lesson still "
                       "taught the probe (gain is byte stats, not the sequence)\r\n");
        fails++;
    } else if (emit) {
        emit("[cradle-teach] ARM B PASS (RED): scrambled bytes do NOT teach the "
             "probe (drop << MAIN; the fact lives in the sequence)\r\n");
    }

    /* =====================================================================
     * ARM C — a never-taught probe stays unknown (proves it's the LESSON that
     * taught B, not a pre-baked answer). After the MAIN arm trained B on the
     * lesson, a DIFFERENT coined fact never present in the lesson must remain at
     * chance under the same trained weights (§1.3 Arm C). We re-run the MAIN
     * training and then probe a control occurrence absent from the lesson.
     * ===================================================================== */
    st_model BC;
    st_init(&BC, 0x0BABEu);
    ct_sleep_rounds(&BC, lesson, llen, seqlen, trainw, rounds, lr, 0); /* taught */
    /* control corpus: a coined fact the lesson NEVER contained. */
    static uint8_t ctrl[CRADLE_RING_BYTES];
    const char *NEVER = "the quibborn is a green owl and it sleeps under the roof. ";
    int cl = 0, nvlen = (int)strlen(NEVER);
    while (cl + nvlen < CT_CERT_BUDGET) { memcpy(ctrl + cl, NEVER, (size_t)nvlen); cl += nvlen; }
    float c_never = ct_probe_loss(&BC, ctrl, cl, 0, seqlen);     /* never-taught  */
    float c_taught = ct_probe_loss(&BC, lesson, llen, probe_off, seqlen); /* taught */
    st_free(&BC);
    int armC_ok = (c_never > chance - 0.80f) && (c_taught < c_never - 0.30f);
    if (emit) {
        ct_emitf(emit, "[cradle-teach] ARM C never-taught probe loss = ", c_never);
        ct_emitf(emit, "[cradle-teach] ARM C taught     probe loss = ", c_taught);
    }
    if (!armC_ok) {
        if (emit) emit("[cradle-teach] FAIL ARM C: a never-taught probe is "
                       "already known (B has a pre-baked answer, not the lesson)\r\n");
        fails++;
    } else if (emit) {
        emit("[cradle-teach] ARM C PASS (RED): a never-taught fact stays at "
             "chance; only the taught lesson is known\r\n");
    }

    if (fails == 0) {
        if (emit) emit("[cradle-teach] PASS — the teacher's mesh-delivered byte "
                       "sequence made a held-out fact WEIGHT-RESIDENT in the byte "
                       "student; teaching-off / scrambled / never-taught all stay "
                       "at chance (one-mind, NOCENTRAL)\r\n");
    } else {
        if (emit) emit("[cradle-teach] FAIL\r\n");
    }
    return fails;
}

/* ===========================================================================
 * CT-2 (conversational-teaching.md §7) — does a REAL live-generated lesson
 * teach better than the fixture-only baseline? This is NOT the [cradle-teach]
 * cert above (which proves the BRIDGE with a crafted fact/probe pair) — it
 * takes ALREADY-GENERATED text from the SmolLM2 engine (the caller's job:
 * this TU stays gguf/forward-free per the file header) and asks the honest
 * question mk_pino posed: does a child taught with it end up different from
 * one that only ever saw the static fixture, measured as held-out loss on
 * the SAME live text — NOT a crafted train/held fact pair, so this is a
 * WEAKER, more honest claim than [cradle-teach]'s ("did training on this
 * specific document lower loss on unseen continuations of it") — but it is
 * the comparison actually asked for: live packs vs fixture-only.
 *
 * `live`/`live_len`: the generated text (tiled to fill CT_CERT_BUDGET, same
 * as the fixture-fallback baseline gets, so #train-windows and #updates are
 * equal — an update-count-matched comparison, not just a "more data" one).
 * Returns 0 iff the live-taught arm's held-out drop is convincingly larger
 * than the fixture-only baseline's (same bar shape as ARM A above: baseline
 * drop < live drop * 0.5). *live_drop_out / *base_drop_out report the raw
 * numbers regardless of pass/fail, so a caller can print them even on FAIL —
 * a FAIL here is itself an honest result ("no measurable difference"), not
 * an error.
 */
int cradle_live_teach_test(cradle_emit_fn emit, const uint8_t *live, int live_len,
                            float *live_drop_out, float *base_drop_out)
{
    const int seqlen = CRADLE_SEQLEN;
    const int rounds = CT_CERT_ROUNDS;
    const float lr = ST_LR;

    if (live_drop_out) *live_drop_out = 0.0f;
    if (base_drop_out) *base_drop_out = 0.0f;
    if (!live || live_len <= 0) {
        if (emit) emit("[cradle-live-teach] FAIL: no live text supplied\r\n");
        return 1;
    }

    /* tile the live text to CT_CERT_BUDGET, same as the ARM A filler tiling
     * above — an update-count-matched corpus, not a shorter one. */
    static uint8_t live_corpus[CRADLE_RING_BYTES];
    int ln = 0;
    while (ln + live_len < CT_CERT_BUDGET && ln + live_len < CRADLE_RING_BYTES) {
        memcpy(live_corpus + ln, live, (size_t)live_len);
        ln += live_len;
    }
    st_split sp = st_held_split(ln, seqlen);
    int trainw = sp.trainw;
    int heldw  = sp.heldw;
    int train_end = sp.train_end;

    /* a text at least the budget long tiles to 0 bytes; a short tiling would
     * wrap the held windows into train. Neither is a held measurement (0-12). */
    if (!st_held_measurable(ln, seqlen)) {
        ct_emitf(emit, "[cradle-live-teach] UNMEASURABLE: the held windows would "
                       "wrap into train; tiled corpus bytes=", (float)ln);
        return 1;
    }

    if (emit) {
        ct_emitf(emit, "[cradle-live-teach] live text bytes=", (float)live_len);
        ct_emitf(emit, "[cradle-live-teach] tiled corpus bytes=", (float)ln);
        ct_emitf(emit, "[cradle-live-teach] train windows=", (float)trainw);
        ct_emitf(emit, "[cradle-live-teach] held windows=", (float)heldw);
    }

    /* ARM LIVE — a child trained on the live-generated corpus, evaluated on
     * its OWN held-out tail (never trained on, same document). */
    st_model L;
    st_init(&L, 0x0BABEu);
    float live_pre  = ct_heldout_loss(&L, live_corpus, ln, seqlen, train_end, heldw);
    ct_sleep_rounds(&L, live_corpus, ln, seqlen, trainw, rounds, lr, 0);
    float live_post = ct_heldout_loss(&L, live_corpus, ln, seqlen, train_end, heldw);
    st_free(&L);
    float live_drop = live_pre - live_post;

    /* ARM FIXTURE-ONLY — the SAME init seed, trained on generic filler (the
     * production no-lesson fallback shape) instead of the live corpus, then
     * evaluated on the SAME held-out tail of the live corpus it never saw —
     * "今の固定教材だけで育てた赤子", counterfactual to the live arm above. */
    static uint8_t filler_corpus[CRADLE_RING_BYTES];
    int fn = 0; int flen = (int)strlen(CT_FILLER);
    while (fn + flen < ln) { memcpy(filler_corpus + fn, CT_FILLER, (size_t)flen); fn += flen; }
    int ftotw = fn / seqlen, ftrainw = ftotw; if (ftrainw < 2) ftrainw = 2;

    st_model F;
    st_init(&F, 0x0BABEu);
    float base_pre  = ct_heldout_loss(&F, live_corpus, ln, seqlen, train_end, heldw);
    ct_sleep_rounds(&F, filler_corpus, fn, seqlen, ftrainw, rounds, lr, 0);
    float base_post = ct_heldout_loss(&F, live_corpus, ln, seqlen, train_end, heldw);
    st_free(&F);
    float base_drop = base_pre - base_post;

    if (live_drop_out) *live_drop_out = live_drop;
    if (base_drop_out) *base_drop_out = base_drop;

    if (emit) {
        ct_emitf(emit, "[cradle-live-teach] LIVE     held-out pre = ", live_pre);
        ct_emitf(emit, "[cradle-live-teach] LIVE     held-out post= ", live_post);
        ct_emitf(emit, "[cradle-live-teach] LIVE     drop         = ", live_drop);
        ct_emitf(emit, "[cradle-live-teach] FIXTURE  held-out pre = ", base_pre);
        ct_emitf(emit, "[cradle-live-teach] FIXTURE  held-out post= ", base_post);
        ct_emitf(emit, "[cradle-live-teach] FIXTURE  drop         = ", base_drop);
    }

    int ok = (base_drop < live_drop * 0.5f) && (live_drop > 0.05f);
    if (emit) {
        if (ok) emit("[cradle-live-teach] PASS: the live-generated lesson lowered "
                     "held-out loss on its own text well past the fixture-only "
                     "baseline\r\n");
        else emit("[cradle-live-teach] NO DIFFERENCE (honest): the live-generated "
                  "lesson did not clearly beat the fixture-only baseline on this "
                  "run\r\n");
    }
    return ok ? 0 : 1;
}

/* ===========================================================================
 * THE CANONICAL LIVE LESSON (T-fix-c) — unify live == cert: the SAME bytes.
 *
 * The live [cradle-live] teacher must emit the SAME trainable, train/held-
 * structured lesson the in-proc [cradle-teach] cert proves — composed via
 * ct_build_lesson, NOT a hand-typed string. The previous live CURE arm sent a
 * ~115-byte hand-typed string that fell BELOW CRADLE_MIN_LIVE (128) and was
 * REFUSED by cradle_lesson_ingest (ring_len stayed 0 -> the student never
 * learned). The canonical lesson is CT_CERT_BUDGET (1280) bytes — well past the
 * live threshold — and is byte-identical to what cradle_teach_self_test builds,
 * so the in-proc cert and the live wire teach the EXACT same lesson (one lesson
 * format, one math). The held probe lands at the production train_end boundary
 * (probe_off == train_end, the FIRST never-trained window), so the live probe's
 * post-training drop proves GENERALIZATION, not rote copy.
 * ========================================================================= */

/* The canonical lesson budget (== the cert's CT_CERT_BUDGET). The live teacher
 * passes a buffer of at least this size; the composed lesson is exactly this
 * many bytes. Exposed so the caller can size its file-static emit buffer / cap
 * to the SAME budget the cert uses (no magic number on the wire side). */
int cradle_canon_budget(void) { return CT_CERT_BUDGET; }

/* Compose the canonical, trainable, train/held-structured lesson into out[cap]
 * (cap MUST be >= cradle_canon_budget()). Returns the composed byte length
 * (== CT_CERT_BUDGET) on success, or -1 if out is NULL / cap too small. On
 * success *probe_off (if non-NULL) gets the held-probe byte offset (== the
 * production train_end, the first never-trained window). The bytes are IDENTICAL
 * to what cradle_teach_self_test's ct_build_lesson composes — that identity is
 * the whole point (in-proc cert == live wire). */
int cradle_compose_canon(uint8_t *out, int cap, int *probe_off)
{
    if (!out || cap < CT_CERT_BUDGET) return -1;
    int poff, train_end, trainw, heldw;
    int llen = ct_build_lesson(out, CT_CERT_BUDGET, CRADLE_SEQLEN,
                               &poff, &train_end, &trainw, &heldw);
    if (probe_off) *probe_off = poff;
    return llen;
}
