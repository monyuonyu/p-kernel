/*
 *  student_shell.c — the RESIDENT Cradle baby: an in-kernel, PERSISTED student.
 *
 *  Step ③ of "p-kernel's living chat" (docs/architecture/20-architecture/native-student.md
 *  §B.6/§B.7, living-mind.md). The distill MECHANISM is already proven on the
 *  host (tests/llm/distill_proof.c: held-out loss 5.53 -> 1.79 nats vs a
 *  scrambled control at 0). This file brings the baby INTO the running kernel
 *  and makes what it learns SURVIVE A REBOOT ("the ark remembers").
 *
 *  Three moving parts:
 *    1) a RESIDENT st_model (one per node), lazily st_init'd or — if a saved
 *       student exists on the durable backend — RESTORED from it on first use;
 *    2) a `student`/`baby` shell verb that runs ONE bounded distillation round
 *       from a small PRE-HARVESTED teacher-byte fixture (the SmolLM2 teacher is
 *       NOT loaded in-kernel here — that is step ④, the live DMN tick), prints
 *       held-out loss before/after, and SAVES the baby durably;
 *    3) durable save/load via the kernel's pfs_durable seam (temp+rename+fsync),
 *       to a stable filename under $PKERNEL_PFS_DIR — the SAME backend R3's own
 *       weights persist through (r3_weights_persist).
 *
 *  Tier / build (mirrors llm_shell.c): host/Android tier ("身体"). Built with
 *  the REAL system libc and the LLM_CFLAGS recipe (-O1 -ffp-contract=off, no
 *  kernel -I so the system <stdint.h> wins). The kernel side (usermain.c) calls
 *  exactly ONE function — student_shell_cmd() — passing a plain line-printer;
 *  it never includes a student header. OFF the boot path: the resident baby is
 *  only ever allocated when the verb (or boot-restore) first touches it, so a
 *  student-less boot is completely unaffected.
 *
 *  Step ④ (wave-dmn-student-distill): the DMN sleep tick now DRIVES one
 *  bounded distillation round into the resident baby — sleep = consolidation.
 *  student_dmn_consolidate() is the exact symbol dmn.c's idle hook calls after
 *  the existing R3 living-mind consolidation (a SECOND track, not a
 *  replacement). It is a strict NO-OP when there is no persistence and no
 *  resident baby (a node that isn't raising a baby is completely unaffected:
 *  no 30MB arena, no work, no print).
 *
 *  Honesty / scope (what this is NOT):
 *    - The teacher is STILL a SMALL COMMITTED fixture, not in-kernel SmolLM2
 *      token generation. Live-teacher harvesting is step ⑤.
 *    - Single node. No weight diffusion / merge across the fleet (NS-2+).
 */
#include "student.h"
#include "held_indep.h"  /* st_held_split - the one train/held split (0-12) */
#include "dev_capacity.h" /* st_init_device — measure the device, fit the mind */
#include "gguf.h"        /* gguf_open / gguf_close — teacher GGUF probe */
#include "forward.h"     /* lm_load / lm_free      — teacher GGUF probe */
#include "dlb.h"         /* dlb_compound_{pending,distill} — LIVE search-distill */
#include <stdlib.h>     /* malloc / free / getenv                 */
#include <string.h>     /* memcpy / strlen                        */
#include <stdio.h>      /* snprintf (output formatting only)      */
#include <time.h>       /* time: b5-wire2 round seconds (output)  */

typedef void (*emit_fn)(const char *);

/* ROADMAP 0-14 S2 / 2-1 (STOP-STUDENT): while the node is stopped, the
 * console's verbs that change the resident student's weights (train, merge,
 * region) are refused, as `mind teach` and `mind merge` are (swarm_stop.c;
 * the DMN sleep already obeys). This tier is built without the kernel
 * headers (INT is int), and many tests #include it without swarm_stop.c: a
 * WEAK reference (as drpc_my_node below), absent from the link = address 0 =
 * not stopped; on a hosted kernel swarm_stop.c defines it. Red with
 * -DSWARM_STOP_NO_STUDENT_OBEY ([stop-student] s1 s2 s3 s5 s6 s7). */
extern int swarm_stop_is_stopped(void) __attribute__((weak));
static int st_stop_refuses(const char *verb, emit_fn emit)
{
#if defined(SWARM_STOP_NO_STUDENT_OBEY)
    (void)verb; (void)emit;
    return 0;
#else
    char m[120];
    if (!swarm_stop_is_stopped || !swarm_stop_is_stopped()) return 0;
    snprintf(m, sizeof m, "[stop] refused: student %s (this node is stopped; see `stop`)\r\n", verb);
    emit(m);
    return 1;
#endif
}

/* STOP-CHAT-ENQ: the chat mouth still answers while stopped (talking is allowed),
 * but holds back the enqueue of a verified winner. Same switch as above. */
static int st_stop_holds_learning(void)
{
#if defined(SWARM_STOP_NO_STUDENT_OBEY)
    return 0;
#else
    return swarm_stop_is_stopped && swarm_stop_is_stopped();
#endif
}

extern char *getenv(const char *);

/* ── 良心 G-CHAT gate ABI (conscience.md §1.2) ──────────────────────────────
 * The LLM layer is a FREE-STANDING hosted TU (system <stdint.h>, no project
 * typedef.h / kernel.h), so it declares the tiny slice of the conscience gate
 * it needs with plain C types. These are ABI-IDENTICAL to conscience.h's
 * (INT==int, UB==unsigned char); the linker binds by symbol, not typedef name.
 * The CONS_QUERY layout MUST mirror conscience.h exactly. */
#define CONS_ALLOW              0
#define CONS_SITE_CHAT_PROMPT   4
#define CONS_SITE_CHAT_REPLY    5
typedef struct { const char *text; int tlen; const char *text2; int tlen2; } CONS_QUERY;
/* [conscience ABI guard] (cross-audit #8): pin the length-field widths so a
 * silent widen (the LP64 typedef trap) here or in conscience.h::CONS_QUERY
 * trips a build assert instead of corrupting the gate query at the boundary. */
_Static_assert(sizeof(((CONS_QUERY*)0)->tlen)  == sizeof(int),
               "student_shell CONS_QUERY.tlen drifted from conscience.h::CONS_QUERY (INT)");
_Static_assert(sizeof(((CONS_QUERY*)0)->tlen2) == sizeof(int),
               "student_shell CONS_QUERY.tlen2 drifted from conscience.h::CONS_QUERY (INT)");
extern int   conscience_check(unsigned char site, const CONS_QUERY *q);
extern const char *conscience_on_refuse(unsigned char site, int verdict);

/* Frontier Mouth cert entry (arch/common/llm/frontier.c). `student frontier`
 * drives the [frontier-*] falsifiers against a MOCK mouthd (no network/key).
 * Hosted-only, exactly like this whole TU. */
extern void frontier_self_test(void (*emit)(const char *));

/* ---------------------------------------------------------------------------
 * T-fix-a (thread-t-impl-plan.md §2.3): the STRONG override of swim.c's WEAK
 * teacher_gguf_loaded() hook. swim.c::teacher_self() calls this to decide
 * whether to set capability bit 1 (teacher-capable) in its SWIM gossip.
 *
 * HONEST TRUTH-SOURCE (open risk §7.7): the bit must key off a GENUINELY-
 * loadable teacher GGUF, never a bare env decree — else a lying node could
 * self-elect. So this hook:
 *   1) requires the opt-in env PKERNEL_TEACHER=1 (a node volunteers, like
 *      PKERNEL_SUPERNODE) — necessary but NOT sufficient;
 *   2) THEN verifies a real teacher GGUF is present AND loadable: gguf_open()
 *      (mmap + header parse + magic/version/tensor-bounds validation) followed
 *      by a full lm_load() (resolves the config + every required tensor +
 *      allocates scratch/KV — i.e. the model actually loads). Either failing
 *      means "not a teacher", regardless of the env.
 * The probe runs ONCE and is cached (it allocates the full model arena; doing
 * it every SWIM round would be wasteful), so teacher_self() stays cheap. The
 * teacher GGUF path is $PKERNEL_TEACHER_GGUF (falls back to $PKERNEL_LLM_GGUF,
 * then the llm_shell default) so a node can point at a model explicitly.
 *
 * HONEST BOUND: this verifies the teacher GGUF LOADS; it does NOT yet harvest
 * lessons in-kernel from it (the live teacher harvest + lesson transport is
 * T-1/CT-2, DEFERRED). On a stock hosted node with no teacher GGUF and/or no
 * PKERNEL_TEACHER=1, the probe returns 0 and the node is not a teacher — the
 * safe degrade (region_teacher() -> 0xFF, child keeps its fixture). */
static int g_teacher_probe_done = 0;   /* 1 once the one-time probe ran */
static int g_teacher_probe_ok   = 0;   /* cached result of the probe    */

int teacher_gguf_loaded(void)   /* STRONG override of swim.c's weak default */
{
    if (g_teacher_probe_done) return g_teacher_probe_ok;
    g_teacher_probe_done = 1;
    g_teacher_probe_ok   = 0;

    /* (1) opt-in env gate — necessary, never sufficient. */
    const char *opt = getenv("PKERNEL_TEACHER");
    if (!opt || opt[0] != '1') return 0;

    /* (1b) CERT-SCOPED teacher-capable override (the [cradle-live] harness).
     * There is NO test/sample GGUF in-tree and none on the commander's host,
     * so the multi-process lesson-BRIDGE row cannot point PKERNEL_TEACHER_GGUF
     * at a real model. But this row's claim is NARROW: a teacher's relay-
     * delivered DETERMINISTIC lesson (ct_build_lesson bytes, NOT a GGUF
     * sampler output) becomes weight-resident in a separate-process student and
     * survives teacher death. The GGUF-gated teacher ELECTION itself is already
     * certified by T-fix-a (swim_teacher_gossip_self_test / `nodes teacher`),
     * which sets region_set_teacher_capable() directly and never re-proves the
     * local GGUF probe. So we mirror that: when BOTH PKERNEL_TEACHER=1 AND the
     * explicit cert env PKERNEL_TEACHER_CERT=1 are set, force the capability bit
     * ON for THIS node WITHOUT a GGUF. The override is VISIBLY cert-scoped:
     *   - it requires its OWN dedicated env (PKERNEL_TEACHER_CERT), never just
     *     PKERNEL_TEACHER — so the production "env alone is not sufficient"
     *     honesty (a plain PKERNEL_TEACHER=1 with no GGUF still returns 0) is
     *     UNCHANGED for every node that does not opt into the cert path;
     *   - it lives only in this hosted-only TU (bare metal uses the weak
     *     swim.c no-op), so it cannot affect a shipped device.
     * This stands in for the T-fix-a-certified GGUF election; it does NOT re-
     * prove that election (that is T-fix-a's domain). */
    const char *tc = getenv("PKERNEL_TEACHER_CERT");
    if (tc && tc[0] == '1') { g_teacher_probe_ok = 1; return 1; }

    /* (2) a real teacher GGUF must be present AND loadable. */
    const char *path = getenv("PKERNEL_TEACHER_GGUF");
    if (!path || !path[0]) path = getenv("PKERNEL_LLM_GGUF");
#ifdef PKERNEL_LLM_DEFAULT_GGUF
    if (!path || !path[0]) path = PKERNEL_LLM_DEFAULT_GGUF;
#else
    if (!path || !path[0]) path = "/tmp/smollm2-135m.gguf";
#endif

    gguf_file gf;
    if (gguf_open(&gf, path) != GGUF_OK) return 0;   /* no/invalid GGUF -> not a teacher */
    lm_model m;
    int rc = lm_load(&m, &gf);
    if (rc == LM_OK) {
        g_teacher_probe_ok = 1;   /* a real teacher model actually loaded */
        lm_free(&m);
    }
    gguf_close(&gf);
    return g_teacher_probe_ok;
}

/* ---- durable seam (arch/linux/pfs_durable.c; linked into the hosted
 * binary via ARCH_SHARED_C_SRCS). Plain C symbols, declared here so this
 * LLM-tier TU need not see the kernel headers. No-op-safe: pfs_dur_active()
 * is 0 when $PKERNEL_PFS_DIR is unset, so a memory-only node still runs. */
extern int  pfs_dur_active(void);
extern int  pfs_dur_write(const char *fname, const void *data, unsigned len);
extern int  pfs_dur_read (const char *fname, void *buf, unsigned maxlen);
extern int  pfs_dur_rename(const char *from, const char *to) __attribute__((weak));  /* absent in the unit tests */

/* Stable on-disk name for the resident baby's weights (lives alongside R3's
 * "r3_weights.bin" under $PKERNEL_PFS_DIR). */
#define STUDENT_DUR_FILE "ns1_student.bin"
/* where a saved baby that this build cannot load goes, so that the first save of
 * the fresh one does not overwrite it (swarm_leave.c removes it by this name) */
#define STUDENT_OLD_FILE "ns1_student.bin.old"

/* T-fix-b lesson-bridge transport hook. The STRONG def lives in cradle_net.c
 * (kernel tier: KDDS beacon + p-fs body); it polls cradle/teach, pulls a newer
 * lesson body, and cradle_lesson_ingest()s it into the ring. Declared WEAK here
 * so this host-libc TU links even on a target without cradle_net.c (the weak
 * no-op = "no transport this build", the strict no-op contract preserved). On a
 * hosted kernel the strong cradle_net.c def overrides it. */
__attribute__((weak)) void cradle_poll_and_pull(void) { /* no transport: no-op */ }

/* ---------------------------------------------------------------------------
 * The teacher fixture (step ⑤ — make the baby's babble richer).
 *
 * A DIVERSE byte-level corpus HARVESTED from SmolLM2-135M via the SS-1 sampler
 * (temperature 0.8, top-k 40, top-p 0.95, light repetition penalty) over two
 * dozen varied short English prompts ("The cat", "Once upon a time", "Water
 * is", "The sky was", "People learn", "Science tells us", "The forest was",
 * "Cooking is", ...), each with its own RNG seed. See tests/llm/
 * student_harvest_diverse.c for the exact harvester and prompt set, and
 * tests/llm/run_diverse_proof.sh for the old-vs-new richness cert.
 *
 * It REPLACES the prior SMALL repetitive corpus ("the cat sat on the mat ...")
 * that came from GREEDY decoding (lm_generate seeded with a bare BOS), which
 * degenerated into a near-constant loop, so the baby distilled from it only
 * ever learned that one repetition. This varied-English corpus gives the baby
 * real, non-degenerate regularity, so it babbles less repetitively (the cert
 * measures: distinct-byte-trigram ratio up, longest byte run + phrase-looping
 * down, held-out loss comparable). The DMN distill + birth-warmup read this
 * constant exactly as before — only the bytes changed.
 *
 * The bytes were cleaned to printable ASCII + single spaces so this stays a
 * well-formed C string literal; a byte-level baby is indifferent to that.
 * ------------------------------------------------------------------------- */
#include "teacher_fixture.h"   /* static const char TEACHER_FIXTURE[] */

/* ---------------------------------------------------------------------------
 * The resident baby. Allocated lazily; reused across verbs within one boot.
 * ------------------------------------------------------------------------- */
static st_model g_student;
static int      g_have_student = 0;   /* 1 once g_student is st_init'd        */
static int      g_loaded_from_disk = 0; /* 1 if restored, 0 if fresh st_init  */

/* FLASH-WEAR skip-write state (wave-student-throttle). The DMN tick used to
 * rewrite the full ~22.8MB blob (open+write+fsync+rename+dir-fsync — NOT a
 * content no-op: pfs_dur_write is a raw filename write, the "content-id no-op"
 * only applies to pfs_dag's content-addressed path) every single round, even
 * after the baby plateaued. We now persist a DMN round only when the held-out
 * loss IMPROVED meaningfully since the last DMN save: track the loss at the
 * last save and the high-water adam_t we last persisted. Until the first DMN
 * save, g_dmn_saved==0 forces the next round's write through unconditionally
 * (the g_dmn_saved_loss value is ignored while the flag is clear), so the first
 * improvement always lands. The human `student` verb (student_persist) is
 * intentionally NOT throttled — an explicit "raise the baby" always saves. */
static int      g_dmn_saved = 0;          /* 1 once a DMN round has persisted   */
static float    g_dmn_saved_loss = 0.0f;  /* held-out loss at the last DMN save */
static int      g_dmn_saved_adam_t = 0;   /* adam_t at the last DMN save        */
static uint64_t g_dmn_saved_fp = 0;       /* the corpus g_dmn_saved_loss was measured on */
static int      g_dmn_saved_n = 0;        /* its length                          */
static unsigned g_dmn_save_count = 0;     /* # of 22.8MB DMN writes (proof/obs)  */
static unsigned g_nonfinite_refused = 0;  /* saves refused: non-finite model     */

/* The save's own check: a non-finite model is never written, the last good
 * blob stays. The loss cannot be this check: the first DMN save has no loss to
 * compare with, and a NaN in an unused row does not reach the loss. */
#ifdef ST_SAVE_NO_FINITE   /* falsifier for the [gate-*] of student_nan_test.c */
#define ST_SAVE_FINITE(m) (1)
#else
#define ST_SAVE_FINITE(m) (st_model_finite(m) ? 1 : (g_nonfinite_refused++, 0))
#endif

/* How much the held-out loss must drop (nats) below the last DMN-persisted
 * value before we are willing to rewrite the 22.8MB blob again. Smaller than
 * a single round's early gain (~1 nat) but well above float noise, so a baby
 * that is still genuinely learning keeps persisting and a converged one stops.
 * A modest improvement is also forced through once adam_t has advanced by
 * ST_DMN_SAVE_DT steps even if under epsilon, so slow late-stage gains are
 * not lost forever (bounded staleness of the durable checkpoint). */
#define ST_DMN_SAVE_EPS  0.01f
#define ST_DMN_SAVE_DT   200

/* B4 remainder (research/b4-step3-result.md, the last section): the save gate
 * only keeps the best on disk; live (the weights that talk) keeps training and
 * drifted +0.66 nats past it in 21 ticks on the product's default. When live's
 * held-out loss is above the last saved loss by more than this, the tick reads
 * the saved best back, only if it is better than live now (the file may hold
 * another writer's save), and restarts Adam. tests/llm/run_restore.sh. */
#ifndef ST_DMN_RESTORE_MARGIN
#define ST_DMN_RESTORE_MARGIN 0.10f
#endif
static unsigned g_dmn_restores = 0;       /* # of read-backs of the saved best   */

/* B4 remainder, rest after a read-back (audit-131): on an unchanged corpus the
 * restored best retraces the same path and crosses the margin again (the long
 * run: 2.4073 / 2.4542 every 2 ticks, 22.8 MB read each time), so learning has
 * stopped at the save anyway. After a read-back the DMN remembers the corpus's
 * fingerprint (FNV-1a 64 + length) and starts no batch while it is the same:
 * no training, no save, no read. A changed corpus (a lesson) ends the rest,
 * and so does any writer of g_student (student_consol_abort: merge, retrain,
 * restore), since live is then no longer the restored best (audit-132), and a
 * verified DLB winner waiting to be distilled (audit-133).
 * tests/llm/run_restore.sh [restore-rest]; falsifiers -DST_DMN_REST_DISABLE,
 * -DST_DMN_REST_ABORT_KEEP, -DST_DMN_REST_DLB_KEEP. */
static int      g_dmn_rest = 0;           /* resting after a read-back           */
static int      g_dmn_rest_n = 0;         /* the corpus length then              */
static uint64_t g_dmn_rest_fp = 0;        /* the corpus fingerprint then         */
static unsigned g_dmn_rested = 0;         /* # of batch starts skipped resting   */
static uint64_t dmn_corpus_fp(const uint8_t *p, int n)
{
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

/* Per-DMN-tick distill geometry (used by both student_persist's baseline math
 * and student_dmn_consolidate). Defined here, above the first use. */
#define ST_DMN_SEQLEN  32
#define ST_DMN_ROUNDS  2     /* tiny per-tick: prove growth, stay responsive */
#define ST_DMN_LR      ST_LR

/* SAVED-COPY EMA (research/lr-schedule.md, 2026-10-11). Opt-in with
 * PKERNEL_STUDENT_EMA=1. The live weights train exactly as before (same
 * update list, same operands); beside them we keep one float copy, an
 * exponential average with a half-life of ST_EMA_HALF steps, folded once per
 * consolidate() call (k passes -> b^k). When the DMN persists, it writes
 * whichever of live / copy has the lower held-out loss, and the throttle
 * compares that loss — so a saved checkpoint is never worse than today's.
 * Every path that replaces or mutates g_student calls student_consol_abort(),
 * which restarts the copy from the live weights (a merge / reload / human
 * retrain is never averaged into old weights). No copy (env unset, or the
 * allocation failed) = today's behaviour byte for byte. */
#define ST_EMA_HALF   100.0f
static float   *g_ema       = NULL;   /* [g_ema_np] the averaged copy          */
static int      g_ema_np    = 0;
static int      g_ema_have  = 0;      /* 1 once g_ema holds a fold             */
static int      g_ema_env   = -1;     /* PKERNEL_STUDENT_EMA, read once        */
static unsigned g_ema_saves = 0;      /* DMN saves that wrote the copy (obs)   */
static unsigned g_ema_gen   = 0;      /* bumped by student_consol_abort        */

static int student_ema_on(void)
{
    if (g_ema_env < 0) {
        const char *e = getenv("PKERNEL_STUDENT_EMA");
        g_ema_env = (e && e[0] == '1') ? 1 : 0;
    }
    return g_ema_env;
}

static void student_ema_fold(const st_model *m, int steps)
{
    if (!student_ema_on() || steps <= 0) return;
#ifdef EMA_FOLD_DISABLE
    return;   /* FALSIFIER for [ema-*]: no copy is ever made -> live is always saved */
#endif
    if (g_ema_np != m->n_params) {
        free(g_ema);
        g_ema = (float *)malloc((size_t)m->n_params * sizeof(float));
        g_ema_np = g_ema ? m->n_params : 0;
        g_ema_have = 0;
    }
    if (!g_ema) return;
    if (!g_ema_have) {
        memcpy(g_ema, m->w, (size_t)m->n_params * sizeof(float));
        g_ema_have = 1;
        return;
    }
    float a = 1.0f - st_expf(-0.69314718f * (float)steps / ST_EMA_HALF);   /* 1 - b^k */
    for (int i = 0; i < m->n_params; i++) g_ema[i] += a * (m->w[i] - g_ema[i]);
}

/* fable5 Wave-D2 — LIVE compounding-feeder counters. Pure-read observability
 * (like cradle_live_probe / student_dmn_save_count): the chat mouth bumps
 * gated/enq/flip as it recognises deliberate arithmetic questions, deliberates,
 * and enqueues verified winners; the DMN sleep tick bumps distilled as it
 * amortises the ring into weights. They never gate control flow — they only let
 * the `student dlb` cert (and a future galaxy panel) SEE the loop turning. */
static unsigned g_dlb_gated    = 0;   /* chat prompts routed through dlb_answer */
static unsigned g_dlb_enq      = 0;   /* verified winners enqueued to the ring  */
static unsigned g_dlb_flip     = 0;   /* enqueued winners the DRAFT had missed  */
static unsigned g_dlb_distilled = 0;  /* trace-passes the DMN tick has distilled */
static unsigned g_dlb_held     = 0;   /* STOP-CHAT-ENQ: winners not enqueued, node stopped */

/* ---------------------------------------------------------------------------
 * COOPERATIVE-YIELD cursor (docs/architecture/cooperative-yield-plan.md).
 *
 * The DMN consolidation batch (ST_DMN_ROUNDS * train_windows complete
 * forward/backward/adam triples) used to run ENTIRELY inside one
 * student_dmn_consolidate() call. On the single-threaded cooperative Linux
 * port that call never re-enters the kernel, so it is NON-PREEMPTIBLE and
 * starves the node's shell/SWIM/net/mind-ask/pfs-serve while it "dreams"
 * (the 27/41/42/32 live-3node failures: kill a peer, ask a dreaming survivor
 * to think).
 *
 * Fix = BOUNDED WHOLE-PASS SCHEDULING: run at most ST_DMN_PASS_BUDGET COMPLETE
 * triples per call, checkpoint a flat cursor, and RETURN — dmn_task's existing
 * `tk_dly_tsk(DMN_PULSE_MS)` loop is the yield, so every other task runs each
 * pulse. The next call resumes the remaining passes. This is BYTE-IDENTICAL to
 * the all-at-once run (the determinism crown): the update list U = [(r,w)] is a
 * FIXED, ORDERED sequence; slicing changes only WHERE we pause BETWEEN list
 * elements, never the order, the operands, or any per-pass reduction. No FP
 * reassociation, no mid-pass yield. Adam state lives inside st_model and
 * persists across calls; the corpus is snapshotted at batch start (no mid-batch
 * cradle re-pull). A writer that replaces g_student aborts the partial batch
 * (student_consol_abort) first — a partial state is a valid under-trained
 * state, and the next tick starts a fresh batch.
 *
 * K (ST_DMN_PASS_BUDGET): the load-bearing guarantee is per-call compute
 * BOUNDED to K complete triples REGARDLESS of corpus size — that is what kills
 * the unbounded stall (a large cradle lesson used to inflate train_windows into
 * a multi-second monolithic call). MEASURED, honestly: one M-tier triple is
 * ~97ms on the dev host (slower under the emulated CI sandbox — the [yield]
 * cert prints the live single-triple timing), so a K=8 call is ~775ms on that
 * host (~77% of the 1000ms DMN_PULSE_MS heartbeat). That is NOT "comfortably
 * under 50ms" — it is one heartbeat's worth of work, but it is ~24x cheaper
 * than the old monolith (the whole ~192-triple batch, ~18.6s, ran in ONE
 * non-yielding call), and the node now SERVES every other task on the next
 * pulse instead of dreaming for seconds. K is a compile-time constant
 * (-DST_DMN_PASS_BUDGET=…) so a slow device can dial it down; the [yield] cert
 * also asserts a wall-time ceiling so an oversized K (one call doing most of
 * the batch = effectively unsliced) is caught, not just the pass-count bound.
 * ------------------------------------------------------------------------- */
#ifndef ST_DMN_PASS_BUDGET
#define ST_DMN_PASS_BUDGET 8   /* K: complete triples per consolidate() call */
#endif

static int   g_consol_active    = 0;  /* 1 = a sliced batch is draining        */
static int   g_consol_idx       = 0;  /* next flat index into U (0..total)     */
static int   g_consol_total      = 0; /* ST_DMN_ROUNDS*trainw, snapshot        */
static int   g_consol_seqlen    = 0;  /* batch plan snapshot (see batch start) */
static int   g_consol_trainw    = 0;
static int   g_consol_rounds    = 0;
static float g_consol_lr        = 0.0f;
static int   g_consol_train_end = 0;  /* held-out boundary snapshot            */
static int   g_consol_heldw     = 0;  /* held-out window count snapshot        */
static unsigned long g_consol_triples = 0; /* lifetime DMN passes applied (observability) */
static unsigned long g_consol_dropped = 0; /* DMN-NETSTALL: passes dropped after a breath */

#define STUDENT_SEED 0x0BABEu          /* same seed distill_proof uses         */

/* corpus windowing (identical math to distill_proof.c).
 *
 * T-fix-b: the corpus SOURCE is the lesson RING when a teacher has delivered a
 * lesson (cradle_window_src, cradle.c), else the static TEACHER_FIXTURE. The
 * ONLY change to the math path is the byte source — a node with NO lesson reads
 * the fixture and trains BYTE-IDENTICALLY to today (the zero-regress seam,
 * thread-t-impl-plan.md §2.2). The held-out split (cradle_corpus_len /
 * trainw / train_end) recomputes from the live source length below, exactly as
 * the [cradle-teach] cert relies on. */
static const uint8_t *cradle_corpus(int *n_out)
{
    int rlen = 0;
    const uint8_t *ring = cradle_window_src(&rlen);   /* live lesson, or NULL */
    if (ring && rlen > 0) { if (n_out) *n_out = rlen; return ring; }
    if (n_out) *n_out = (int)sizeof(TEACHER_FIXTURE) - 1;
    return (const uint8_t *)TEACHER_FIXTURE;
}

/* the live corpus byte length the held-out split must be computed from. */
static int cradle_corpus_len(void)
{
    int n; (void)cradle_corpus(&n); return n;
}

/* 0-12 step 4: the record of the bytes this baby trained on since boot (a
 * Bloom filter, held_indep.h). A lesson replaces the ring, so the held of the
 * new corpus is also checked against what earlier corpora taught. Added once
 * per corpus (a fingerprint of the bytes and the train end) at the start of a
 * DMN batch and after a `student` round. Other training paths (the dlb
 * distill, `student merge`) are not recorded, and the record is empty after a
 * restart while restored weights are not. */
static st_seen  g_seen;
static uint64_t g_seen_last;

static void student_seen_note(const uint8_t *c, int n, int train_end)
{
#ifdef SEEN_DISABLE
    (void)c; (void)n; (void)train_end; return;   /* falsifier: [held-seen] goes RED */
#endif
    uint64_t f = 1469598103934665603ULL;
    for (int i = 0; i < n; i++) { f ^= c[i]; f *= 1099511628211ULL; }
    f ^= (uint64_t)(unsigned)train_end * 0x9E3779B97F4A7C15ULL;
    if (f == g_seen_last) return;
    st_seen_add(&g_seen, c, train_end < n ? train_end : n, ST_HELD_K);
    g_seen_last = f;
}

static void window(uint8_t *dst, int off, int len)
{
    int n; const uint8_t *corpus = cradle_corpus(&n);
    for (int i = 0; i < len; i++) dst[i] = corpus[(off + i) % n];
}

/* mean held-out loss over `count` windows starting at byte `train_end` */
static float heldout_loss(st_model *m, int seqlen, int train_end, int count)
{
    uint8_t buf[ST_MAXSEQ];
    double s = 0.0; int got = 0;
    for (int w = 0; w < count; w++) {
        window(buf, train_end + w * seqlen, seqlen);
        int np = 0;
        float l = st_eval_loss(m, buf, seqlen, &np);
        if (np) { s += l; got++; }
    }
    return got ? (float)(s / got) : 0.0f;
}

/* CRADLE-PROBE-STALL (30-module/dmn-netstall.md §11): `cradle probe` and
 * `cradle probe-canon` run on the console, the init task (priority 1), above
 * net_task (3). A held-out read of 10-odd windows is 1-2 s of compute, so the
 * node did not poll the network for all of it (12-11: 1.4-1.9 s gaps), region
 * or not: only a higher task can take the CPU. For those reads the console
 * drops to PROBE_PRI, just under net_task and above the DMN and the region
 * merge (13) and the rest (5-8); guard's supervisor shares 4 (audit-285: a
 * short poll that restarts dead workers, never a weight writer; a drpc task a
 * peer asks for at 1-4 can also run, as it could before), and becomes the breath
 * owner, so st_forward's DMN-NETSTALL breaths let a waiting net_task in. No
 * other task can run meanwhile, so the weights are not changed under the read;
 * a breath that still saw another forward or a writer (st_breath_broken) reads
 * the window again (at most PROBE_TRIES times, then the value of that try).
 * The values are the same numbers as before. tk_chg_pri is a WEAK reference
 * (the tests that #include this file have no kernel): absent = no change.
 * -DPROBE_NC_NO_YIELD: never drop, never breathe (run_probe_stall.sh p1 red). */
#ifndef PROBE_PRI
#define PROBE_PRI   4
#endif
#define PROBE_TRIES 3
#if PK_NOSW_CAN_BREATHE && !defined(PROBE_NC_NO_YIELD)
extern int tk_chg_pri(int tskid, int tskpri) __attribute__((weak));
static int probe_yield_begin(void)
{
    return tk_chg_pri && tk_chg_pri(0 /* TSK_SELF */, PROBE_PRI) == 0;
}
static void probe_yield_end(int on)
{
    if (on) (void)tk_chg_pri(0 /* TSK_SELF */, 0 /* back to the initial priority */);
}
#else
static int  probe_yield_begin(void) { return 0; }
static void probe_yield_end(int on) { (void)on; }
#endif

/* one held-out window for a probe: st_eval_loss, breathing when `on` */
static float probe_eval(st_model *m, const uint8_t *buf, int seqlen, int *np, int on)
{
#if PK_NOSW_CAN_BREATHE
    if (on) {
        float l = 0.0f;
        for (int k = 0; k < PROBE_TRIES; k++) {
            PK_NOSW_ENTER();
            int prev = st_breathe_owner;
            st_breath_broken = 0;
            st_breathe_owner = pk_nosw_self();
            l = st_eval_loss(m, buf, seqlen, np);
            int broken = st_breath_broken;
            st_breath_broken = 0;
            st_breathe_owner = prev;
            PK_NOSW_LEAVE();
            if (!broken) break;
        }
        return l;
    }
#endif
    (void)on;
    return st_eval_loss(m, buf, seqlen, np);
}

/* heldout_loss for the console probes (the same windows and sum), under a
 * probe_yield_begin the caller already holds (`on`) */
static float heldout_loss_probe_on(st_model *m, int seqlen, int train_end, int count, int on)
{
    uint8_t buf[ST_MAXSEQ];
    double s = 0.0; int got = 0;
    for (int w = 0; w < count; w++) {
        window(buf, train_end + w * seqlen, seqlen);
        int np = 0;
        float l = probe_eval(m, buf, seqlen, &np, on);
        if (np) { s += l; got++; }
    }
    return got ? (float)(s / got) : 0.0f;
}
static float heldout_loss_probe(st_model *m, int seqlen, int train_end, int count)
{
    int on = probe_yield_begin();
    float l = heldout_loss_probe_on(m, seqlen, train_end, count, on);
    probe_yield_end(on);
    return l;
}

/* K bounded sleep rounds over the train windows (real teacher bytes). */
static void sleep_rounds(st_model *m, int seqlen, int train_windows,
                         int rounds, float lr)
{
    uint8_t buf[ST_MAXSEQ];
    float *logits = (float *)malloc((size_t)seqlen * ST_VOCAB * sizeof(float));
    if (!logits) return;
    for (int r = 0; r < rounds; r++) {
        for (int w = 0; w < train_windows; w++) {
            window(buf, w * seqlen, seqlen);
            ST_TRAIN_STEP(m, buf, seqlen, logits, lr);
        }
    }
    free(logits);
}

/* [st-replay] second step (research/b-replay.md §5): the replay store of past
 * lessons on the DMN path. cradle_lesson_ingest offers the lesson leaving the
 * ring (student_replay_offer); a DMN pass i takes its window from the store
 * when hash(batch, i) falls under f = 0.5 (the judged arm), so the choice does
 * not depend on how the batch is sliced; an empty store draws nothing and the
 * pass is window()'s, byte for byte (today's product). The store is frozen
 * with the ring for a batch (cradle defers ingests); a drop of an ark lesson
 * (consent withdrawn) ends the batch it was in. Net lessons survive a
 * restart since §7 (STRP_DUR_FILE below); ark lessons stay RAM only. The human `student` path (sleep_rounds) does not use it.
 * -DSTRP_NC_NONE: the store never gives a window. */
#define ST_DMN_REPLAY_F16 32768u
static st_replay     g_replay;
static int           g_replay_ready;
static unsigned long g_replay_drawn;   /* DMN passes taken from the store      */
static unsigned      g_consol_batch;   /* bumped at every batch start          */

/* [st-replay-persist] third step (research/b-replay.md §7): the store lives in
 * STRP_DUR_FILE through pfs_dur_* (no-op when persistence is off). Written
 * after a product change of the store (an offer, an ark drop), read when the
 * store is first touched. Only net lessons go to disk: an ark lesson (tag top
 * bit) is a person's record in clear, and a disk copy would outlive a
 * withdrawn consent. Layout (little-endian as the host): "PKRP", version 1,
 * n, seen, rng (u64), then n x (len, tag, len bytes), then FNV-1a 64 of all
 * before. Any mismatch -> an empty store and "persisted store rejected".
 * -DSTRP_NC_NOPERSIST never writes, -DSTRP_NC_PERSIST_ARK writes ark lessons
 * too, -DSTRP_NC_NOCHECK skips the checksum (falsifiers, run_st_replay_persist.sh). */
#define STRP_DUR_FILE "ns1_replay.bin"
#define STRP_MAGIC    0x50524B50u   /* "PKRP" */
#define STRP_HEAD     24
#define STRP_BLOB_MAX (STRP_HEAD + ST_REPLAY_MAX * (8 + ST_REPLAY_BYTES) + 8)
static unsigned char g_replay_blob[STRP_BLOB_MAX];
static int           g_replay_rejected;

static uint64_t strp_fnv(const unsigned char *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 0x100000001b3ULL; }
    return h;
}
static void strp_load(void)
{
    if (!pfs_dur_active()) return;
    int n = pfs_dur_read(STRP_DUR_FILE, g_replay_blob, (unsigned)sizeof g_replay_blob);
    if (n < 0) return;                                   /* absent: nothing kept yet */
    const unsigned char *b = g_replay_blob;
    uint32_t h[4]; uint64_t rng, sum;
    int ok = n >= STRP_HEAD + 8;
    if (ok) { memcpy(h, b, 16); memcpy(&rng, b + 16, 8); }
    ok = ok && h[0] == STRP_MAGIC && h[1] == 1u && h[2] <= ST_REPLAY_MAX;
    long off = STRP_HEAD;
    for (uint32_t i = 0; ok && i < h[2]; i++) {
        uint32_t lt[2];
        if (off + 8 > n - 8) { ok = 0; break; }
        memcpy(lt, b + off, 8);
        if (lt[0] < 1u || lt[0] > ST_REPLAY_BYTES || off + 8 + (long)lt[0] > n - 8) { ok = 0; break; }
        off += 8 + (long)lt[0];
    }
    ok = ok && off == n - 8;
    if (ok) {
        memcpy(&sum, b + off, 8);
#ifndef STRP_NC_NOCHECK
        ok = sum == strp_fnv(b, (size_t)off);
#endif
    }
    if (!ok) { g_replay_rejected = 1; return; }
    off = STRP_HEAD;
    for (uint32_t i = 0; i < h[2]; i++) {
        uint32_t lt[2];
        memcpy(lt, b + off, 8);
        memcpy(g_replay.buf[i], b + off + 8, lt[0]);
        g_replay.len[i] = (int)lt[0];
        g_replay.tag[i] = lt[1];
        off += 8 + (long)lt[0];
    }
    g_replay.n = (int)h[2];
    g_replay.seen = h[3];
    g_replay.rng = rng;
}
/* builds the file image of the store (caller holds PK_NOSW); returns its size */
static long strp_image(void)
{
    unsigned char *b = g_replay_blob;
    uint32_t h[4] = { STRP_MAGIC, 1u, 0u, g_replay.seen };
    long off = STRP_HEAD;
    for (int i = 0; i < g_replay.n; i++) {
#ifndef STRP_NC_PERSIST_ARK
        if (g_replay.tag[i] & 0x80000000u) continue;     /* a person's record stays off disk */
#endif
        uint32_t lt[2] = { (uint32_t)g_replay.len[i], g_replay.tag[i] };
        memcpy(b + off, lt, 8);
        memcpy(b + off + 8, g_replay.buf[i], (size_t)g_replay.len[i]);
        off += 8 + g_replay.len[i];
        h[2]++;
    }
    memcpy(b, h, 16);
    memcpy(b + 16, &g_replay.rng, 8);
    uint64_t sum = strp_fnv(b, (size_t)off);
    memcpy(b + off, &sum, 8);
    return off + 8;
}
/* after a product change of the store; outside PK_NOSW (file I/O) */
static void strp_save(void)
{
#ifndef STRP_NC_NOPERSIST
    if (!pfs_dur_active()) return;
    PK_NOSW_ENTER();
    long n = strp_image();
    PK_NOSW_LEAVE();
    (void)pfs_dur_write(STRP_DUR_FILE, g_replay_blob, (unsigned)n);
#endif
}

static void replay_ready(void)
{
    if (!g_replay_ready) {
        st_replay_init(&g_replay, 0x5EEDu);
        strp_load();
        g_replay_ready = 1;
    }
}

/* [b6s6] B6 step 6, first slice (research/b6-step6.md): the corpus shelf.
 * Every lesson leaving the ring (student_replay_offer) is also appended here,
 * up to B6S6_CAP bytes, the oldest records pushed out first; a DMN pass that
 * neither the store nor (below) the ring keeps takes the next window of the
 * shelf in order. The split of a pass (§3, fixed before measuring): the store
 * keeps its half (hash low 16 bits < 1/2, as before); of the other half, the
 * high 16 bits < 3/4 go to the shelf = 3/8 of the passes, the ring keeps 1/8
 * (with an empty store its half falls to the ring as before: ring 5/8). The
 * store keeps its share so its tests and tallies do not move; the shelf's
 * 3/8 is over D2's floor of 1/4. Active only with >= 2 windows: an empty
 * shelf is today's product byte for byte (D1). Records keep their tag; a
 * withdrawn ark consent drops every ark record (as the store does) and the
 * file is written again at once. The file ns1_corpus.bin (pfs_dur_*) holds
 * the net records only: an ark record is a person's record in clear and stays
 * in RAM, as in the store (b-replay.md section 7; b6-step6.md section 2 said the
 * file, section 6 says why not); after a restart `ark rec teach` brings the
 * consented ones back. Written at a DMN batch start when 64 KB were added
 * since the last write (audit-286 note 3; not from the offer, whose caller
 * holds the cradle region), so a crash loses the records added since. The buffer is malloc'd at
 * the first record (a node that never gets a lesson pays nothing).
 * Falsifiers: -DB6S6_NC_NONE the shelf never gives a window (D2 red);
 * -DB6S6_NC_KEEP_ON_DROP a withdrawal keeps the ark records (D4, S2 red). */
#define B6S6_CAP      (1536 * 1024)
#define B6S6_SEGS     1024
#define B6S6_FILE     "ns1_corpus.bin"
#define B6S6_MAGIC    0x53434B50u   /* "PKCS" */
#define B6S6_SAVE_GAP 65536
#define B6S6_F16      49152u        /* three quarters of the store's other half */
typedef struct {
    uint8_t *buf;                    /* B6S6_CAP bytes, or NULL until the first record */
    int      len, n;                 /* bytes, records */
    int      seg_len[B6S6_SEGS];
    uint32_t seg_tag[B6S6_SEGS];
} b6s6_shelf;
static b6s6_shelf    g_shelf;
static int           g_shelf_ready, g_shelf_rejected, g_shelf_bypass;
static unsigned      g_shelf_cur;          /* the next shelf window, in order */
static unsigned long g_shelf_drawn;        /* DMN passes taken from the shelf */
static unsigned long g_dmn_lap0;           /* REST-SHELF: g_shelf_drawn at the last DMN save */
static long          g_shelf_unsaved;      /* bytes added since the last write */
/* [b6s6] second slice a: this node's rank among the members of its last B5
 * round (self and the latched peers, by id) and their number, set by
 * student_region_merge; the shelf's windows start at st_shard_start(rank, n,
 * W) (b6-step6.md §2), so the members of a round walk different parts of the
 * same shelf. 0 of 1 (no round yet) = from window 0, as the first slice.
 * -DB6S6_NC_NO_SHARD: every member from window 0 (D3 red). */
static int           g_shelf_rank, g_shelf_n = 1;
static unsigned char *g_shelf_img;         /* the file image (malloc'd with buf) */
#define B6S6_IMG_MAX  (16 + B6S6_SEGS * 8 + B6S6_CAP + 8)

static int shelf_alloc(void)
{
    if (g_shelf.buf) return 1;
    g_shelf.buf = (uint8_t *)malloc(B6S6_CAP);
    g_shelf_img = (unsigned char *)malloc(B6S6_IMG_MAX);
    if (!g_shelf.buf || !g_shelf_img) {
        free(g_shelf.buf); free(g_shelf_img);
        g_shelf.buf = NULL; g_shelf_img = NULL;
        return 0;
    }
    return 1;
}
/* drop record k (caller holds PK_NOSW) */
static void shelf_cut(int k)
{
    int off = 0;
    for (int j = 0; j < k; j++) off += g_shelf.seg_len[j];
    int l = g_shelf.seg_len[k];
    memmove(g_shelf.buf + off, g_shelf.buf + off + l, (size_t)(g_shelf.len - off - l));
    memset(g_shelf.buf + g_shelf.len - l, 0, (size_t)l);
    memmove(&g_shelf.seg_len[k], &g_shelf.seg_len[k + 1], (size_t)(g_shelf.n - k - 1) * sizeof(int));
    memmove(&g_shelf.seg_tag[k], &g_shelf.seg_tag[k + 1], (size_t)(g_shelf.n - k - 1) * sizeof(uint32_t));
    g_shelf.len -= l; g_shelf.n--;
}
/* append (caller holds PK_NOSW); returns 1 if taken */
static int shelf_add(const uint8_t *bytes, int len, uint32_t tag)
{
    if (!bytes || len < 1 || len > B6S6_CAP || !shelf_alloc()) return 0;
    while (g_shelf.n > 0 && (g_shelf.len + len > B6S6_CAP || g_shelf.n >= B6S6_SEGS)) shelf_cut(0);
    memcpy(g_shelf.buf + g_shelf.len, bytes, (size_t)len);
    g_shelf.seg_len[g_shelf.n] = len;
    g_shelf.seg_tag[g_shelf.n] = tag;
    g_shelf.n++; g_shelf.len += len;
    return 1;
}
/* every ark record leaves (caller holds PK_NOSW); returns how many */
static int shelf_drop_ark(void)
{
    int gone = 0;
#ifndef B6S6_NC_KEEP_ON_DROP
    for (int k = g_shelf.n - 1; k >= 0; k--)
        if (g_shelf.seg_tag[k] & 0x80000000u) { shelf_cut(k); gone++; }
#endif
    return gone;
}
/* the file image of the net records only: "PKCS", version 1, n, len, n x (len,
 * tag), the bytes, FNV-1a 64. An ark record (tag top bit) never reaches the disk,
 * as in the store (b-replay.md section 7): a rewritten file may leave old sectors */
static long shelf_image(void)
{
    unsigned char *b = g_shelf_img;
    if (!b) return 0;
    uint32_t h[4] = { B6S6_MAGIC, 1u, 0u, 0u };
    for (int k = 0; k < g_shelf.n; k++)
        if (!(g_shelf.seg_tag[k] & 0x80000000u)) { h[2]++; h[3] += (uint32_t)g_shelf.seg_len[k]; }
    memcpy(b, h, 16);
    long off = 16, src = 0;
    for (int k = 0; k < g_shelf.n; k++)
        if (!(g_shelf.seg_tag[k] & 0x80000000u)) {
            uint32_t lt[2] = { (uint32_t)g_shelf.seg_len[k], g_shelf.seg_tag[k] };
            memcpy(b + off, lt, 8); off += 8;
        }
    for (int k = 0; k < g_shelf.n; k++) {          /* a person's record stays off disk */
        if (!(g_shelf.seg_tag[k] & 0x80000000u)) {
            memcpy(b + off, g_shelf.buf + src, (size_t)g_shelf.seg_len[k]);
            off += g_shelf.seg_len[k];
        }
        src += g_shelf.seg_len[k];
    }
    uint64_t sum = strp_fnv(b, (size_t)off);
    memcpy(b + off, &sum, 8);
    return off + 8;
}
static void shelf_save(void)
{
    if (!pfs_dur_active() || !g_shelf.buf) return;
    PK_NOSW_ENTER();
    long n = shelf_image();
    g_shelf_unsaved = 0;
    PK_NOSW_LEAVE();
    if (n > 0) (void)pfs_dur_write(B6S6_FILE, g_shelf_img, (unsigned)n);
}
static void shelf_load(void)
{
    if (!pfs_dur_active() || !shelf_alloc()) return;
    int n = pfs_dur_read(B6S6_FILE, g_shelf_img, (unsigned)B6S6_IMG_MAX);
    if (n < 0) return;                                   /* absent */
    const unsigned char *b = g_shelf_img;
    uint32_t h[4];
    int ok = n >= 24;
    if (ok) memcpy(h, b, 16);
    ok = ok && h[0] == B6S6_MAGIC && h[1] == 1u && h[2] <= B6S6_SEGS && h[3] <= B6S6_CAP &&
         (long long)n == 16LL + 8LL * h[2] + (long long)h[3] + 8;
    long tot = 0;
    for (uint32_t k = 0; ok && k < h[2]; k++) {
        uint32_t lt[2];
        memcpy(lt, b + 16 + 8 * k, 8);
        if (lt[0] < 1u) ok = 0;
        tot += lt[0];
    }
    ok = ok && tot == (long)h[3];
    if (ok) {
        uint64_t sum;
        memcpy(&sum, b + n - 8, 8);
        ok = sum == strp_fnv(b, (size_t)(n - 8));
    }
    if (!ok) { g_shelf_rejected = 1; return; }
    for (uint32_t k = 0; k < h[2]; k++) {
        uint32_t lt[2];
        memcpy(lt, b + 16 + 8 * k, 8);
        g_shelf.seg_len[k] = (int)lt[0];
        g_shelf.seg_tag[k] = lt[1];
    }
    memcpy(g_shelf.buf, b + 16 + 8 * h[2], h[3]);
    g_shelf.n = (int)h[2]; g_shelf.len = (int)h[3];
}
static void shelf_ready(void)
{
    if (!g_shelf_ready) { g_shelf_ready = 1; shelf_load(); }
}

void student_replay_offer(const uint8_t *bytes, int len, uint32_t tag)
{
    PK_NOSW_ENTER();
    replay_ready();
    (void)st_replay_add(&g_replay, bytes, len, tag);
    PK_NOSW_LEAVE();
    strp_save();
    /* [b6s6] the caller (cradle_lesson_ingest) holds its PK_NOSW region here:
     * the shelf is read once (the first lesson after a boot, if no DMN batch
     * started before) but never written from here; the 1.5 MB write waits for
     * the next DMN batch start (shelf_flush, outside any region) */
    shelf_ready();
    PK_NOSW_ENTER();
    if (shelf_add(bytes, len, tag)) g_shelf_unsaved += len;
    PK_NOSW_LEAVE();
}
/* at a DMN batch start (no region held): write the shelf when 64 KB waited */
static void shelf_flush(void)
{
    shelf_ready();
    if (g_shelf_unsaved >= B6S6_SAVE_GAP) shelf_save();
}

static uint32_t replay_mix(uint32_t batch, uint32_t i)
{
    uint64_t z = ((uint64_t)batch << 32 | i) + 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return (uint32_t)(z ^ (z >> 31));
}

/* One DMN pass's window into buf: from the store (returns the store's bytes)
 * or window()'s train window i % train_windows (returns NULL). */
static const uint8_t *dmn_pass_window(uint8_t *buf, int i, int train_windows, int seqlen)
{
#ifndef STRP_NC_NOBATCH     /* negative control: every batch draws at the same passes */
    uint32_t mix = replay_mix(g_consol_batch, (uint32_t)i);
#else
    uint32_t mix = replay_mix(0u, (uint32_t)i);
#endif
    if (g_replay_ready && g_replay.n > 0 && (mix & 0xFFFFu) < ST_DMN_REPLAY_F16) {
#ifndef STRP_NC_NONE
        PK_NOSW_ENTER();   /* the draw and the copy against a drop (student_replay_drop_ark) */
        const uint8_t *p = st_replay_window(&g_replay, seqlen);
        if (p) { memcpy(buf, p, (size_t)seqlen); g_replay_drawn++; }
        PK_NOSW_LEAVE();
        if (p) return p;
#endif
    }
    /* [b6s6] the shelf: the passes the store did not keep, high bits < 3/4 */
    if (!g_shelf_bypass && g_shelf.len >= 2 * seqlen &&
        (mix & 0xFFFFu) >= ST_DMN_REPLAY_F16 && (mix >> 16) < B6S6_F16) {
#ifndef B6S6_NC_NONE
        const uint8_t *p = NULL;
        PK_NOSW_ENTER();   /* the cursor and the copy against a withdrawal */
        int nw = g_shelf.len / seqlen;
        if (nw >= 2) {
            unsigned base = 0;
#ifndef B6S6_NC_NO_SHARD
            /* st_shard_start up to ST_SHARD_MAX members; a larger round (up to
             * ST_COHORT_MAX) by the same arithmetic, floor(rank*W/n) */
            long long st = 0;
            if (g_shelf_n >= 2 && g_shelf_n <= nw && g_shelf_rank < g_shelf_n)
                st = g_shelf_n <= ST_SHARD_MAX ? st_shard_start(g_shelf_rank, g_shelf_n, nw)
                                               : (long long)g_shelf_rank * nw / g_shelf_n;
            if (st > 0) base = (unsigned)st;
#endif
            p = g_shelf.buf + (size_t)((base + g_shelf_cur++) % (unsigned)nw) * (size_t)seqlen;
            memcpy(buf, p, (size_t)seqlen);
            g_shelf_drawn++;
        }
        PK_NOSW_LEAVE();
        if (p) return p;
#endif
    }
#ifdef B6S6_NC_CUR_ALL   /* falsifier: a ring pass moves the shelf cursor too (DET-6 red) */
    g_shelf_cur++;
#endif
    window(buf, (i % train_windows) * seqlen, seqlen);
    return NULL;
}

/* Resumable form of sleep_rounds for the cooperative-yield DMN path: run the
 * passes at flat indices [start, min(start+budget, total)) and return the new
 * cursor. The flat index i maps to round r = i / train_windows, window
 * w = i % train_windows — EXACTLY the nesting order of sleep_rounds' for(r)for(w)
 * above (round only counts the pass; the pass content depends solely on w and
 * lr), so the update list is byte-identical whether run all-at-once or in
 * K-sized chunks across many pulses. Each pass is the SAME
 * zero_grad/forward/backward/adam triple (one exception, DNS-ADAM: a writer that
 * comes in during the adam's breath stops it at a chunk bound, so that one pass
 * leaves a prefix of its step and adam_t + 1; the writer drops the batch, as an
 * aborted batch leaves a prefix of its passes — audit-284); no cross-call buffer state beyond the
 * model (logits is malloc/free'd per call as before). An OOM returns `start`
 * unchanged (no progress this tick; the next tick retries). budget<=0 means "run
 * to the end" (used by the human callers via sleep_rounds, and by the
 * -DYIELD_DISABLE falsifier). */
static int sleep_rounds_resume(st_model *m, int seqlen, int train_windows,
                               int rounds, float lr, int start, int budget)
{
    int total = rounds * train_windows;
    if (start < 0) start = 0;
    if (start >= total) return total;
    int end = (budget > 0) ? (start + budget) : total;
    if (end > total) end = total;

    uint8_t buf[ST_MAXSEQ];
    float *logits = (float *)malloc((size_t)seqlen * ST_VOCAB * sizeof(float));
    if (!logits) return start;             /* OOM: no progress, retry next tick */
    for (int i = start; i < end; i++) {
        (void)dmn_pass_window(buf, i, train_windows, seqlen);   /* [st-replay] */
#if PK_NOSW_CAN_BREATHE
        /* DMN-NETSTALL (30-module/dmn-netstall.md): the same four calls as
         * ST_TRAIN_STEP in one region, but forward and backward breathe at
         * their layer bounds so the hosted net_task is not held for a whole
         * pass. A breath that let another forward (it frees the cache) or a
         * writer (student_consol_abort) in drops this pass: grads zeroed, no
         * adam, the cursor stays at i (the same window again next call). */
        int dropped = 0;
        unsigned g0 = st_breathe_gen;
        PK_NOSW_ENTER();
        st_zero_grad(m);
        st_breath_broken = 0;
        st_breathe_owner = pk_nosw_self();
        int frc = st_forward(m, buf, seqlen, logits);
        if (frc == ST_OK && !st_breath_broken)
            (void)st_backward(m, buf, seqlen);
        if (frc != ST_OK || st_breath_broken || st_breathe_gen != g0) {
            st_zero_grad(m);
            dropped = 1;
        } else if (!st_adam_step_breathing(m, lr)) {   /* DNS-ADAM: a writer came in */
            st_zero_grad(m);                         /* mid-step: the batch is aborted anyway */
            dropped = 1;
        }
        st_breathe_owner = 0;
        PK_NOSW_LEAVE();
        if (dropped) { g_consol_dropped++; end = i; break; }
#else
        ST_TRAIN_STEP(m, buf, seqlen, logits, lr);
#endif
    }
    free(logits);
    return end;
}

/* Observability + the writer-safety seam for the sliced DMN batch (above).
 * student_consol_busy() reports whether a sliced consolidation is mid-flight;
 * student_consol_abort() drops a partial batch (resets the cursor so the next
 * DMN tick starts clean). EVERY path that replaces or mutates g_student calls
 * abort first — aborting is safe because every applied st_adam_step left the
 * model in a valid (merely under-trained) state and we only ever pause at a
 * triple boundary, so no pass is half-applied. Not referenced by bare-metal /
 * arch-common code (the call site dmn.c is unchanged), so no stub is needed. */
int student_consol_busy(void)  { return g_consol_active; }
void student_consol_abort(void)
{
    st_breathe_gen++;          /* DMN-NETSTALL: a breathing pass in flight drops itself */
    cradle_lesson_freeze(0);   /* release the corpus: deferred lessons ingest next poll */
    g_consol_active = 0; g_consol_idx = 0;
    g_ema_have = 0;            /* the saved-copy EMA restarts from the new weights */
    g_ema_gen++;               /* ...and a copy evaluated before this is not written */
#ifndef ST_DMN_REST_ABORT_KEEP /* FALSIFIER for [restore-rest] writer: the rest outlives a writer */
    g_dmn_rest = 0;            /* live is no longer the restored best: the rest ends (audit-132) */
#endif
}

/* [st-replay] a withdrawn ark consent: every ark lesson leaves the store
 * (whether it held that record or not: dropping too much is the safe side,
 * the next `ark rec teach` brings the consented ones back), and a batch that
 * may have drawn from them ends. -DSTRP_NC_NO_DROP keeps them;
 * -DSTRP_NC_KEEP_BATCH lets the batch go on; -DSTRP_NC_DROPALL drops the net
 * lessons too (student replaytest red since 2026-12-01). */
static int replay_drop_ark_mem(void);
int student_replay_drop_ark(void)
{
    int gone = replay_drop_ark_mem();
    if (gone > 0) strp_save();   /* the disk follows RAM (no ark lesson there unless PERSIST_ARK) */
    /* [b6s6] the shelf too, and its file at once (it holds ark records) */
    shelf_ready();
    PK_NOSW_ENTER();
    int sg = shelf_drop_ark();
    if (sg > 0 && g_consol_active) student_consol_abort();
    PK_NOSW_LEAVE();
    if (sg > 0) shelf_save();
    return gone;                 /* the store's count: ark_rec's line and C2 stay */
}
/* the RAM half (the self-test uses it on its fixture, which never goes to disk) */
static int replay_drop_ark_mem(void)
{
    int gone = 0;
    PK_NOSW_ENTER();
    if (g_replay_ready) {
#ifndef STRP_NC_NO_DROP
        for (;;) {
            int k = -1;
#ifndef STRP_NC_DROPALL     /* negative control: the net lessons go too */
            for (int i = 0; i < g_replay.n; i++) if (g_replay.tag[i] & 0x80000000u) { k = i; break; }
#else
            if (g_replay.n > 0) k = 0;
#endif
            if (k < 0) break;
            int g = st_replay_drop(&g_replay, g_replay.tag[k]);
            if (g <= 0) break;
            gone += g;
        }
#endif
#ifndef STRP_NC_KEEP_BATCH
        if (gone > 0 && g_consol_active) student_consol_abort();
#endif
    }
    PK_NOSW_LEAVE();
    return gone;
}

/* `student replaytest` [st-replay-live] (research/b-replay.md §5 C3), on the
 * live store and DMN pass with everything put back (no switch in between):
 *   empty   an empty store: every DMN pass window is window()'s, no draw
 *   mix     one stored lesson: 35..65% of a batch's passes come from it, each
 *           a train window of it (never its held quarter)
 *   order   which passes draw depends on (batch, i) only: the passes run
 *           backwards draw at the same i (a sliced batch draws as a whole one)
 *   batch   the next batch draws at other passes (STRP_NC_NOBATCH red)
 *   abort   dropping an ark lesson while a batch is draining ends the batch,
 *           and a net lesson beside it stays (STRP_NC_DROPALL red)
 * Limits: the live DMN loop is not run here (sleep_rounds_resume calls the
 * same dmn_pass_window); the lesson is a made-up one. */
#define STRL_MAXPASS 4096
static st_replay g_replay_keep;
static unsigned char strl_fwd[STRL_MAXPASS], strl_bwd[STRL_MAXPASS];
int student_replay_self_test(emit_fn emit)
{
    int bad = 0;
    char line[200];
#define RT(c, what) do { if (!(c)) { emit("[st-replay-live] FAIL: " what "\r\n"); bad++; } } while (0)
    PK_NOSW_ENTER();
    if (g_consol_active) {
        PK_NOSW_LEAVE();
        emit("[st-replay-live] FAIL: a DMN batch is draining (try again)\r\n");
        return 1;
    }
    replay_ready();
    g_shelf_bypass = 1;          /* [b6s6]: the store alone here (the shelf has its own test) */
    memcpy(&g_replay_keep, &g_replay, sizeof g_replay);
    unsigned long drawn0 = g_replay_drawn;
    unsigned batch0 = g_consol_batch;
    const int sl = ST_DMN_SEQLEN;
    st_split sp = st_held_split(cradle_corpus_len(), sl);
    int tw = sp.trainw, total = ST_DMN_ROUNDS * sp.trainw;
    if (total > STRL_MAXPASS) total = STRL_MAXPASS;
    uint8_t a[ST_MAXSEQ], b[ST_MAXSEQ];
    int diff = 0, took = 0, inside = 0;
    /* empty */
    st_replay_init(&g_replay, 0x5EEDu);
    for (int i = 0; i < total; i++) {
        if (dmn_pass_window(a, i, tw, sl)) took++;
        window(b, (i % tw) * sl, sl);
        if (memcmp(a, b, (size_t)sl)) diff++;
    }
    RT(tw > 0 && diff == 0 && took == 0 && g_replay_drawn == drawn0,
       "an empty store: every DMN pass is window()'s, byte for byte, and draws nothing");
    /* mix */
    static uint8_t L[ST_REPLAY_BYTES];
    for (int i = 0; i < ST_REPLAY_BYTES; i++) L[i] = (uint8_t)(i * 7 + 3);
    (void)st_replay_add(&g_replay, L, ST_REPLAY_BYTES, 0x80000077u);
    st_split ls = st_held_split(ST_REPLAY_BYTES, sl);
    took = 0;
    for (int i = 0; i < total; i++) {
        const uint8_t *p = dmn_pass_window(a, i, tw, sl);
        strl_fwd[i] = p != NULL;
        if (!p) continue;
        took++;
        long off = (long)(p - g_replay.buf[0]);
        if (off >= 0 && off % sl == 0 && off + sl <= ls.train_end && memcmp(a, p, (size_t)sl) == 0) inside++;
    }
    snprintf(line, sizeof line, "[st-replay-live] reading: %d of %d passes from the store, %d inside its train part\r\n",
             took, total, inside);
    emit(line);
    RT(total > 0 && took * 100 >= total * 35 && took * 100 <= total * 65 && inside == took,
       "one stored lesson: 35..65% of a batch's passes come from it, each a train window of it");
    /* order */
    for (int i = total - 1; i >= 0; i--) strl_bwd[i] = dmn_pass_window(a, i, tw, sl) != NULL;
    RT(memcmp(strl_fwd, strl_bwd, (size_t)total) == 0,
       "which passes draw depends on (batch, i) only (backwards draws at the same passes)");
    /* batch (audit-253's limit, nobatch was green): the next batch draws at
     * other passes, or the same fixture windows would give way every batch */
    g_consol_batch = batch0 + 1u;
    for (int i = 0; i < total; i++) strl_bwd[i] = dmn_pass_window(a, i, tw, sl) != NULL;
    g_consol_batch = batch0;
    RT(memcmp(strl_fwd, strl_bwd, (size_t)total) != 0,
       "the next batch draws at other passes (the draw depends on the batch)");
    /* abort */
    {
        int k_idx = g_consol_idx, k_total = g_consol_total, k_ema_have = g_ema_have, k_rest = g_dmn_rest;
        unsigned k_ema_gen = g_ema_gen;
        /* a net lesson (no ark bit) beside the ark one: a withdrawn ark
         * consent is not about it, it stays (audit-253's limit, dropall) */
        static uint8_t N[ST_REPLAY_BYTES];
        for (int i = 0; i < ST_REPLAY_BYTES; i++) N[i] = (uint8_t)(i * 5 + 1);
        (void)st_replay_add(&g_replay, N, ST_REPLAY_BYTES, 0x00000055u);
        g_consol_active = 1;
        cradle_lesson_freeze(1);
        int g = replay_drop_ark_mem();
        RT(g == 1 && !g_consol_active,
           "dropping an ark lesson while a batch is draining ends the batch");
        RT(g_replay.n == 1 && g_replay.tag[0] == 0x00000055u,
           "a withdrawn ark consent drops the ark lesson only (the net lesson stays)");
        if (g_consol_active) { cradle_lesson_freeze(0); g_consol_active = 0; }
        g_consol_idx = k_idx; g_consol_total = k_total; g_ema_have = k_ema_have; g_dmn_rest = k_rest;
        g_ema_gen = k_ema_gen;
    }
#undef RT
    memcpy(&g_replay, &g_replay_keep, sizeof g_replay);
    g_replay_drawn = drawn0;
    g_consol_batch = batch0;
    g_shelf_bypass = 0;
    PK_NOSW_LEAVE();
    emit(bad ? "[st-replay-live] RED\r\n" : "[st-replay-live] PASS\r\n");
    return bad;
}

/* `student shelftest` [b6s6] D1 D2 D4 (research/b6-step6.md §3), on the live
 * shelf, store and DMN pass, everything put back (the shelf's file too):
 *   D1 an empty shelf: the 4,096 pass windows equal those with the shelf
 *      branch skipped (one stored lesson drawing too), no shelf draw
 *   D2 a 1.5 MB shelf (made-up bytes, empty store): >= 1/4 of 4,096 passes
 *      from the shelf, >= 1,000 distinct starts, each a slice of the shelf
 *   D3 the same shelf on members 0..3 of a 4-member round: the first shelf
 *      window of member r is st_shard_start(r, 4, W), all differ; 1 member: 0
 *      (the rank is set here by hand; student_region_merge sets it live)
 *   DET6 (second slice 2b) members 0..3 of 4, on the 1.5 MB shelf (W 49152)
 *      and on a shelf of W 387 (not a multiple of 4): member r's c-th shelf
 *      window is (st_shard_start(r, 4, W) + c) mod W -- b6_pair_test shardn's
 *      window order -- for c below the next member's start, and the four walks
 *      cover every window exactly once. Only the order: the product merges by
 *      st_region_round (held-gated), not shardn's st_round_merge, so step 5's
 *      cert numbers are not carried over (research/b6-step6.md §6)
 *   D4 net, ark, net records: the ark one is in RAM only (0 times in the image
 *      and the written file); withdrawn: its bytes 0 times in the shelf, the
 *      image and the file, 0 windows of 4,096 passes after; the net ones stay
 * Limits: the live DMN loop is not run (sleep_rounds_resume calls the same
 * dmn_pass_window); S1/S2 (run_b6s6_shelf.sh) see the product's offer and
 * withdrawal paths. */
#define B6S6_PASSES 4096
static uint8_t       b6s6_d1[B6S6_PASSES][ST_DMN_SEQLEN];
static unsigned char b6s6_seen[B6S6_CAP / ST_DMN_SEQLEN / 8 + 1];
static int b6s6_count(const uint8_t *h, long n, const char *pat)
{
    size_t pl = strlen(pat);
    int c = 0;
    for (long i = 0; i + (long)pl <= n; i++) if (memcmp(h + i, pat, pl) == 0) c++;
    return c;
}
static void b6s6_fill(uint8_t *d, int n, const char *pat)
{
    size_t pl = strlen(pat);
    for (int i = 0; i < n; i++) d[i] = (uint8_t)pat[(size_t)i % pl];
}
int student_shelf_self_test(emit_fn emit)
{
    char line[240];
    int bad = 0;
    shelf_ready();
    uint8_t *keep = (uint8_t *)malloc(B6S6_CAP);
    uint8_t *tmp  = (uint8_t *)malloc(B6S6_IMG_MAX);
    if (!shelf_alloc() || !keep || !tmp) {
        free(keep); free(tmp);
        emit("[b6s6] D1 FAIL: no memory for the test\r\n");
        return 1;
    }
    PK_NOSW_ENTER();
    if (g_consol_active) {
        PK_NOSW_LEAVE();
        free(keep); free(tmp);
        emit("[b6s6] D1 FAIL: a DMN batch is draining (try again)\r\n");
        return 1;
    }
    replay_ready();
    b6s6_shelf ks = g_shelf;                       /* (the buf pointer is the same) */
    memcpy(keep, g_shelf.buf, (size_t)g_shelf.len);
    memcpy(&g_replay_keep, &g_replay, sizeof g_replay);
    unsigned cur0 = g_shelf_cur, batch0 = g_consol_batch;
    unsigned long sd0 = g_shelf_drawn, rd0 = g_replay_drawn;
    long uns0 = g_shelf_unsaved;
    const int sl = ST_DMN_SEQLEN;
    st_split sp = st_held_split(cradle_corpus_len(), sl);
    int tw = sp.trainw > 0 ? sp.trainw : 1;
    uint8_t a[ST_MAXSEQ];

    /* D1 */
    g_shelf.n = 0; g_shelf.len = 0;
    st_replay_init(&g_replay, 0x5EEDu);
    static uint8_t L[ST_REPLAY_BYTES];
    for (int i = 0; i < ST_REPLAY_BYTES; i++) L[i] = (uint8_t)(i * 7 + 3);
    (void)st_replay_add(&g_replay, L, ST_REPLAY_BYTES, 0x00000077u);
    uint64_t rng0 = g_replay.rng;
    int sdraw = 0, rdraw = 0, diff = 0;
    unsigned long s0 = g_shelf_drawn;
    for (int i = 0; i < B6S6_PASSES; i++) {
        if (dmn_pass_window(b6s6_d1[i], i, tw, sl)) rdraw++;
    }
    sdraw = (int)(g_shelf_drawn - s0);
    g_replay.rng = rng0;
    g_shelf_bypass = 1;
    for (int i = 0; i < B6S6_PASSES; i++) {
        (void)dmn_pass_window(a, i, tw, sl);
        if (memcmp(a, b6s6_d1[i], (size_t)sl)) diff++;
    }
    g_shelf_bypass = 0;
    snprintf(line, sizeof line, "[b6s6] D1 reading: %d of %d passes from the store, %d from the shelf, %d differ\r\n",
             rdraw, B6S6_PASSES, sdraw, diff);
    emit(line);
    if (rdraw > 0 && sdraw == 0 && diff == 0) emit("[b6s6] D1 PASS\r\n");
    else { emit("[b6s6] D1 FAIL: an empty shelf changed the DMN windows\r\n"); bad++; }

    /* D2 */
    st_replay_init(&g_replay, 0x5EEDu);
    g_shelf.n = 0; g_shelf.len = 0;
    {
        uint32_t x = 12345u;
        static uint8_t seg[6144];
        while (g_shelf.len + (int)sizeof seg <= B6S6_CAP) {
            for (size_t i = 0; i < sizeof seg; i++) { x = x * 1103515245u + 12345u; seg[i] = (uint8_t)(x >> 16); }
            (void)shelf_add(seg, (int)sizeof seg, 0x00000123u);
        }
    }
    memset(b6s6_seen, 0, sizeof b6s6_seen);
    g_shelf_cur = 0;
    int took = 0, inside = 0, distinct = 0;
    for (int i = 0; i < B6S6_PASSES; i++) {
        const uint8_t *p = dmn_pass_window(a, i, tw, sl);
        if (!p || p < g_shelf.buf || p >= g_shelf.buf + g_shelf.len) continue;
        took++;
        long off = (long)(p - g_shelf.buf);
        if (off % sl == 0 && off + sl <= g_shelf.len && memcmp(a, p, (size_t)sl) == 0) inside++;
        long w = off / sl;
        if (!(b6s6_seen[w >> 3] & (1u << (w & 7)))) { b6s6_seen[w >> 3] |= (unsigned char)(1u << (w & 7)); distinct++; }
    }
    snprintf(line, sizeof line, "[b6s6] D2 reading: shelf %d B, %d of %d passes from it, %d distinct starts, %d slices\r\n",
             g_shelf.len, took, B6S6_PASSES, distinct, inside);
    emit(line);
    if (took * 4 >= B6S6_PASSES && distinct >= 1000 && inside == took) emit("[b6s6] D2 PASS\r\n");
    else { emit("[b6s6] D2 FAIL: the shelf does not reach the DMN passes\r\n"); bad++; }

    /* D3: the same shelf on members 0..3 of a 4-member round, and on 1 member */
    {
        int rk0 = g_shelf_rank, n0 = g_shelf_n, nw = g_shelf.len / sl, ok3 = 1, k = 0;
        long first[5];
        char at[96];
        for (int r = 0; r <= 4; r++) {
            g_shelf_rank = r < 4 ? r : 0; g_shelf_n = r < 4 ? 4 : 1;
            g_shelf_cur = 0; first[r] = -1;
            for (int i = 0; i < B6S6_PASSES && first[r] < 0; i++) {
                const uint8_t *p = dmn_pass_window(a, i, tw, sl);
                if (p && p >= g_shelf.buf && p < g_shelf.buf + g_shelf.len) first[r] = (long)(p - g_shelf.buf) / sl;
            }
            k += snprintf(at + k, sizeof at - (size_t)k, "%s%ld", r ? "," : "", first[r]);
        }
        for (int r = 0; r < 4; r++) {
            if (first[r] != st_shard_start(r, 4, nw)) ok3 = 0;
            for (int q = 0; q < r; q++) if (first[q] == first[r]) ok3 = 0;
        }
        if (first[4] != 0) ok3 = 0;
        g_shelf_rank = rk0; g_shelf_n = n0;
        snprintf(line, sizeof line, "[b6s6] D3 reading: first shelf window of members 0..3 of 4 and of 1 member: %s (W %d)\r\n",
                 at, nw);
        emit(line);
        if (ok3) emit("[b6s6] D3 PASS\r\n");
        else { emit("[b6s6] D3 FAIL: the members do not start where st_shard_start says\r\n"); bad++; }
    }

    /* DET6: shardn's window order and an exact cover, at W 49152 and W 387 */
    {
        int rk0 = g_shelf_rank, n0 = g_shelf_n, ok6 = 1, k = 0;
        static uint8_t seg6[387 * ST_DMN_SEQLEN];
        char at[200];
        for (int t = 0; t < 2; t++) {
            if (t == 1) {                              /* the shelf D2 left, then W 387 */
                b6s6_fill(seg6, (int)sizeof seg6, "DET6 ");
                g_shelf.n = 0; g_shelf.len = 0;
                (void)shelf_add(seg6, (int)sizeof seg6, 0x00000066u);
            }
            long nw = g_shelf.len / sl, wrong = 0, twice = 0, unc = 0, shortf = 0;
            memset(b6s6_seen, 0, sizeof b6s6_seen);
            for (int r = 0; r < 4 && nw >= 4; r++) {
                long s = st_shard_start(r, 4, (int)nw);
                long e = r < 3 ? st_shard_start(r + 1, 4, (int)nw) : nw;
                g_shelf_rank = r; g_shelf_n = 4; g_shelf_cur = 0;
                long c = 0;
                for (long i = 0; c < e - s && i < 16L * nw; i++) {
                    const uint8_t *p = dmn_pass_window(a, (int)i, tw, sl);
                    if (!p || p < g_shelf.buf || p >= g_shelf.buf + g_shelf.len) continue;
                    long w = (long)(p - g_shelf.buf) / sl;
                    if (w != (s + c) % nw) wrong++;
                    if (b6s6_seen[w >> 3] & (1u << (w & 7))) twice++;
                    else b6s6_seen[w >> 3] |= (unsigned char)(1u << (w & 7));
                    c++;
                }
                shortf += (e - s) - c;
            }
            for (long w = 0; w < nw; w++) if (!(b6s6_seen[w >> 3] & (1u << (w & 7)))) unc++;
            k += snprintf(at + k, sizeof at - (size_t)k, "%sW %ld: wrong %ld twice %ld uncovered %ld short %ld",
                          t ? "; " : "", nw, wrong, twice, unc, shortf);
            if (nw < 4 || wrong || twice || unc || shortf) ok6 = 0;
        }
        g_shelf_rank = rk0; g_shelf_n = n0;
        snprintf(line, sizeof line, "[b6s6] DET6 reading: %s\r\n", at);
        emit(line);
        if (ok6) emit("[b6s6] DET6 PASS\r\n");
        else { emit("[b6s6] DET6 FAIL: the members' shelf windows are not shardn's order and cover\r\n"); bad++; }
    }

    /* D4 (the file writes outside the region) */
    g_shelf.n = 0; g_shelf.len = 0;
    {
        static uint8_t seg[40000];
        b6s6_fill(seg, 30000, "NETREC-ONE ");      (void)shelf_add(seg, 30000, 0x00000011u);
        b6s6_fill(seg, 40000, "ARKSECRET-B6S6 ");  (void)shelf_add(seg, 40000, 0x80000022u);
        b6s6_fill(seg, 30000, "NETREC-TWO ");      (void)shelf_add(seg, 30000, 0x00000033u);
    }
    int before = b6s6_count(g_shelf.buf, g_shelf.len, "ARKSECRET");
    long in0 = shelf_image();
    int img0 = b6s6_count(g_shelf_img, in0, "ARKSECRET");
    PK_NOSW_LEAVE();
    shelf_save();                                  /* the file with the ark record in RAM */
    int fn0 = pfs_dur_active() ? pfs_dur_read(B6S6_FILE, tmp, (unsigned)B6S6_IMG_MAX) : 0;
    int file0 = fn0 > 0 ? b6s6_count(tmp, fn0, "ARKSECRET") : -1;
    PK_NOSW_ENTER();
    int dropped = shelf_drop_ark();
    PK_NOSW_LEAVE();
    shelf_save();
    int active = pfs_dur_active();
    int fn = active ? pfs_dur_read(B6S6_FILE, tmp, (unsigned)B6S6_IMG_MAX) : 0;
    PK_NOSW_ENTER();
    int in_buf = b6s6_count(g_shelf.buf, g_shelf.len, "ARKSECRET");
    long in1 = shelf_image();
    int in_img = b6s6_count(g_shelf_img, in1, "ARKSECRET");
    int in_file = fn > 0 ? b6s6_count(tmp, fn, "ARKSECRET") : -1;
    int win = 0;
    g_shelf_cur = 0;
    for (int i = 0; i < B6S6_PASSES; i++) {
        (void)dmn_pass_window(a, i, tw, sl);
        if (b6s6_count(a, sl, "KSEC")) win++;
    }
    snprintf(line, sizeof line, "[b6s6] D4 reading: ark bytes in RAM %d (image %d, file %d of %d B), dropped %d, after: shelf %d image %d file %d (persist %d, %d B), "
             "windows %d, left %d records %d B\r\n", before, img0, file0, fn0, dropped, in_buf, in_img, in_file, active, fn, win, g_shelf.n, g_shelf.len);
    emit(line);
    if (before > 0 && img0 == 0 && (!active || (fn0 > 0 && file0 == 0)) &&
        in_buf == 0 && in_img == 0 && (!active || (fn > 0 && in_file == 0)) && win == 0 &&
        g_shelf.n == 2 && g_shelf.len == 60000) emit("[b6s6] D4 PASS\r\n");
    else { emit("[b6s6] D4 FAIL: the withdrawn record outlived its consent\r\n"); bad++; }

    /* put everything back */
    g_shelf = ks;
    memcpy(g_shelf.buf, keep, (size_t)ks.len);
    memcpy(&g_replay, &g_replay_keep, sizeof g_replay);
    g_shelf_cur = cur0; g_consol_batch = batch0;
    g_shelf_drawn = sd0; g_replay_drawn = rd0;
    PK_NOSW_LEAVE();
    shelf_save();                                  /* the file as it was (the kept records) */
    g_shelf_unsaved = uns0;
    free(keep); free(tmp);
    emit(bad ? "[b6s6] RED\r\n" : "[b6s6] PASS\r\n");
    return bad;
}

/* `cradle probe`'s store line: kept lessons, lessons ever offered, ark ones,
 * DMN passes drawn from the store since boot. */
static void replay_say(emit_fn emit)
{
    char line[120];
    int ark = 0;
    PK_NOSW_ENTER();
    replay_ready();              /* a restart shows the store it read back (§7) */
    PK_NOSW_LEAVE();
    if (g_replay_rejected) emit("[cradle-replay] persisted store rejected (bad file) -> empty store\r\n");
    if (g_replay_ready)
        for (int i = 0; i < g_replay.n; i++) if (g_replay.tag[i] & 0x80000000u) ark++;
    snprintf(line, sizeof line, "[cradle-replay] n=%d seen=%u ark=%d drawn=%lu\r\n",
             g_replay_ready ? g_replay.n : 0, g_replay_ready ? (unsigned)g_replay.seen : 0u,
             ark, g_replay_drawn);
    emit(line);
    /* [b6s6] the shelf: records, bytes, ark records, DMN passes drawn */
    shelf_ready();
    if (g_shelf_rejected) emit("[b6s6-shelf] persisted shelf rejected (bad file) -> empty shelf\r\n");
    int sark = 0;
    PK_NOSW_ENTER();
    for (int k = 0; k < g_shelf.n; k++) if (g_shelf.seg_tag[k] & 0x80000000u) sark++;
    snprintf(line, sizeof line, "[b6s6-shelf] segs=%d bytes=%d ark=%d drawn=%lu\r\n",
             g_shelf.n, g_shelf.len, sark, g_shelf_drawn);
    PK_NOSW_LEAVE();
    emit(line);
}

/* ---------------------------------------------------------------------------
 * Durable save / load of the resident baby.
 * ------------------------------------------------------------------------- */

/* Save g_student to the durable backend. Returns 0 on success, -1 on a
 * durable-write failure, 1 if persistence is disabled (memory-only node). */
static int student_persist(emit_fn emit)
{
    char line[160];
    if (!pfs_dur_active()) {
        if (emit) emit("[baby] persistence OFF (set PKERNEL_PFS_DIR) — "
                       "weights stay memory-only this boot\r\n");
        return 1;
    }
    if (!ST_SAVE_FINITE(&g_student)) {
        if (emit) emit("[baby] save refused: non-finite weights (the last good save stays)\r\n");
        return -1;
    }
    size_t need = st_blob_size(&g_student);
    unsigned char *blob = (unsigned char *)malloc(need);
    if (!blob) { if (emit) emit("[baby] save OOM\r\n"); return -1; }

    long n = st_save(&g_student, blob, need);
    if (n < 0) { free(blob); if (emit) emit("[baby] st_save failed\r\n"); return -1; }

    int rc = pfs_dur_write(STUDENT_DUR_FILE, blob, (unsigned)n);
    free(blob);
    if (rc != 0) { if (emit) emit("[baby] durable write FAILED\r\n"); return -1; }

    /* An explicit human checkpoint resets the DMN throttle baseline so a sleep
     * tick right after `student` does not immediately rewrite the just-saved
     * blob; the next DMN write waits for a real improvement past this point. */
    {
        int corpus_n = cradle_corpus_len();
        st_split sp = st_held_split(corpus_n, ST_DMN_SEQLEN);
        int trainw   = sp.trainw;
        int heldw    = sp.heldw;
        int train_end = trainw * ST_DMN_SEQLEN;
        g_dmn_saved        = 1;
        g_dmn_saved_loss   = heldout_loss(&g_student, ST_DMN_SEQLEN, train_end, heldw);
        g_dmn_saved_adam_t = g_student.adam_t;
        const uint8_t *cc = cradle_corpus(&g_dmn_saved_n);
        g_dmn_saved_fp     = dmn_corpus_fp(cc, g_dmn_saved_n);
    }

    if (emit) {
        snprintf(line, sizeof line,
                 "[baby] saved %ld bytes to %s (durable; survives restart)\r\n",
                 n, STUDENT_DUR_FILE);
        emit(line);
    }
    return 0;
}

/* Cheap probe: is there a saved baby on the durable backend WITHOUT
 * allocating the ~30MB arena? Reads only the first few bytes of the durable
 * file. Returns 1 if a non-empty saved student is present, 0 otherwise (no
 * persistence, absent, or empty). Deliberately does NOT validate magic/dims
 * (st_load does that on the real restore) — this only decides whether it is
 * worth spending the arena to TRY a restore. */
static int student_have_saved(void)
{
    if (!pfs_dur_active()) return 0;
    unsigned char probe[16];
    int n = pfs_dur_read(STUDENT_DUR_FILE, probe, (unsigned)sizeof probe);
    return n > 0;
}

/* the tier of the saved baby, or -1 (none, or not a file of this build) */
static int student_saved_tier(void)
{
    unsigned char h[64];
    if (!pfs_dur_active()) return -1;
    int n = pfs_dur_read(STUDENT_DUR_FILE, h, (unsigned)sizeof h);
    return n > 0 ? st_blob_tier(h, (size_t)n) : -1;
}

/* Try to RESTORE g_student from disk. Caller has already st_init'd g_student
 * (so the arena exists). Returns 1 on a successful load, 0 if absent / disabled
 * / rejected (caller keeps the fresh init). */
static int student_restore(emit_fn emit)
{
    if (!pfs_dur_active()) return 0;
    size_t need = st_blob_size(&g_student);
    unsigned char *blob = (unsigned char *)malloc(need);
    if (!blob) return 0;

    int n = pfs_dur_read(STUDENT_DUR_FILE, blob, (unsigned)need);
    if (n < 0) { free(blob); return 0; }                 /* absent: first boot */
    if (n != (int)need) {
        free(blob);
        if (emit) emit("[baby] persisted weights truncated -> fresh st_init\r\n");
        return 0;
    }
    int rc = st_load(&g_student, blob, (size_t)n);
    free(blob);
    if (rc != ST_OK) {
        if (emit) emit("[baby] persisted weights rejected (build/dim mismatch or non-finite) "
                       "-> fresh st_init\r\n");
        return 0;
    }
    return 1;
}

/* The DMN's read-back of the saved best (ST_DMN_RESTORE_MARGIN above): the
 * file is loaded into a scratch model; only if it loads, has live's shape and
 * its held-out loss is below live's, its weights replace live's and Adam
 * restarts (mu = vu = 0, adam_t = 0; the EMA copy restarts through
 * student_consol_abort). Returns 1 if live was replaced. */
/* REST-SHELF (2026-12-18): the rest assumes the restored best "retraces the same
 * path" on an unchanged corpus, but the shelf gives the batch new windows in order
 * (dmn_pass_window): until the shelf was drawn a full lap since the last save, the
 * path is new, so no rest (a lone node with no round rested for good with most of a
 * 1.5 MB shelf unread: B6S6-LIVE's A1 and NR arms). After a full lap with no save
 * the rest holds as before (audit-131's cost). [restore-shelf] in run_restore.sh;
 * falsifiers -DREST_SHELF_NC_IGNORE (= before), -DREST_SHELF_NC_NEVER (no lap). */
static int rest_shelf_unread(void)
{
#ifdef REST_SHELF_NC_IGNORE
    return 0;
#else
    if (g_shelf_bypass || !g_shelf.buf || g_shelf.len < 2 * ST_DMN_SEQLEN) return 0;
#ifdef REST_SHELF_NC_NEVER
    return 1;
#else
    return g_shelf_drawn - g_dmn_lap0 < (unsigned long)(g_shelf.len / ST_DMN_SEQLEN);
#endif
#endif
}

/* the saved file as a model of live's tier. 1 = c is loaded (the caller
 * st_free()s it), 0 = no such file or it does not load, -1 = no memory. */
static int student_saved_model(st_model *c)
{
    size_t need = st_blob_size(&g_student);
    unsigned char *blob = (unsigned char *)malloc(need);
    if (!blob) return -1;
    int rc = 0;
    if (pfs_dur_read(STUDENT_DUR_FILE, blob, (unsigned)need) == (int)need) {
        rc = -1;
        if (st_init_tier(c, STUDENT_SEED, g_student.tier) == ST_OK) {
            rc = st_load(c, blob, need) == ST_OK && c->n_params == g_student.n_params;
            if (!rc) st_free(c);
        }
    }
    free(blob);
    return rc;
}

/* The save gate compares live with g_dmn_saved_loss, a loss on the corpus of
 * that save. When a lesson has changed the corpus since, the saved model is
 * measured again on the corpus of now: against the old number a harder lesson
 * would never be saved. No file that loads: the next save is free. */
static void student_dmn_rebase(const uint8_t *cc, int cn, uint64_t fp, int train_end, int heldw)
{
#ifndef ST_DMN_REBASE_DISABLE   /* FALSIFIER for [mend-corpus]: the old corpus's number stays */
    if (!g_dmn_saved || (cn == g_dmn_saved_n && fp == g_dmn_saved_fp)) return;
    st_model c;
    int rc = student_saved_model(&c);
    if (rc < 0) return;                      /* no memory now: again next tick */
    if (rc == 0) { g_dmn_saved = 0; return; }
    g_dmn_saved_loss = heldout_loss(&c, ST_DMN_SEQLEN, train_end, heldw);
    st_free(&c);
    g_dmn_saved_n = cn; g_dmn_saved_fp = fp;
#endif
    (void)cc; (void)cn; (void)fp; (void)train_end; (void)heldw;
}

/* gen: st_breathe_gen from before live_loss was measured. A writer that came in
 * since (a retrain, a merge) put in weights that live_loss is not about. */
static int student_dmn_read_back(float live_loss, int train_end, int heldw, unsigned gen)
{
#ifdef ST_DMN_RESTORE_DISABLE   /* FALSIFIER for [restore-back]: never read back */
    (void)live_loss; (void)train_end; (void)heldw; (void)gen; (void)g_dmn_restores;
    return 0;
#else
    if (!pfs_dur_active()) return 0;
    int done = 0;
    st_model c;
    if (student_saved_model(&c) == 1) {
        if (heldout_loss(&c, ST_DMN_SEQLEN, train_end, heldw) < live_loss) {
            size_t nb = (size_t)g_student.n_params * sizeof(float);
            PK_NOSW_ENTER();
            if (st_breathe_gen != gen) {
                PK_NOSW_LEAVE();
                st_free(&c);
                return 0;
            }
            student_consol_abort();
            memcpy(g_student.w, c.w, nb);
            memset(g_student.mu, 0, nb);
            memset(g_student.vu, 0, nb);
            g_student.adam_t = 0;
            PK_NOSW_LEAVE();
            g_dmn_saved_adam_t = 0;
            g_dmn_restores++;
            dlb_compound_refund();  /* passes since that save are gone from w: give them back */
            done = 1;
#ifndef ST_DMN_REST_DISABLE   /* FALSIFIER for [restore-rest]: never rest */
            if (!rest_shelf_unread()) {   /* rest until the corpus changes (above) */
                int cn; const uint8_t *cc = cradle_corpus(&cn);
                g_dmn_rest = 1; g_dmn_rest_n = cn; g_dmn_rest_fp = dmn_corpus_fp(cc, cn);
            }
#endif
        }
        st_free(&c);
    }
    return done;
#endif
}

/* Ensure the resident baby exists, ALLOCATING it on first touch. This is the
 * "I am actively raising a baby" path (the `student` verb, or a DMN tick on a
 * node that already has a saved baby): st_init a fresh ~30MB arena, then try to
 * restore saved weights over it. Idempotent after the first call. Returns 0 on
 * success. Callers that must NOT pay the arena cost unless a baby genuinely
 * exists (boot restore, the DMN tick) gate this behind student_have_saved()
 * (or, for the verb, the human's explicit intent). */
#ifdef B6L_TEST_HOOK
extern int tm_putstring(const unsigned char *buff) __attribute__((weak));
static uint32_t b6l_birth_seed(void)
{
    uint32_t seed = STUDENT_SEED;
    const char *se = getenv("PKERNEL_B6L_SEED");
    if (se && *se) seed = (uint32_t)strtoul(se, NULL, 0);
    char sl[48];
    snprintf(sl, sizeof sl, "[b6l-seed] seed=0x%08lx\r\n", (unsigned long)seed);
    if (tm_putstring) (void)tm_putstring((const unsigned char *)sl);
    return seed;
}
#endif
static int student_ensure(emit_fn emit)
{
    if (g_have_student) return 0;
    /* DEVICE-CAPACITY mind-sizing: measure the device (RAM, cores) and auto-fit
     * the student tier (S/M/L), with an alloc-fail L->M->S step-down so a lying
     * RAM number degrades to a FITTING mind instead of OOM-crashing. The tier is
     * the device's: a modest host (<6 cores or <6.14GB) selects M (== st_init);
     * a capable host scales UP to L; a tiny one down to S. This is the intended
     * "measure + auto-fit" behavior, NOT a byte-identical default everywhere —
     * the per-NODE student tier varies with the device. What IS invariant: each
     * tier's forward hash is pinned+unmoved (S/M/L), and st_init_device is a
     * HOSTED-ONLY config/alloc event that adds no math to st_forward and never
     * touches the R3 crown. */
    /* Birth/restore REPLACES g_student. Abort any in-flight sliced consolidation
     * first so a partial batch's cursor cannot resume onto fresh weights
     * (cooperative-yield-plan.md §2.2). In practice student_ensure only runs the
     * init below when !g_have_student (so no batch can be active yet), but the
     * abort makes the writer-safety invariant hold for EVERY g_student writer. */
    student_consol_abort();
    uint32_t seed = STUDENT_SEED;
#ifdef B6L_TEST_HOOK
    /* [b6l-seed] B6S6-LIVE2 (research/b6s6-live2.md §2), test builds only:
     * PKERNEL_B6L_SEED (strtoul base 0) replaces STUDENT_SEED for this birth,
     * so the 1-node arm A1b starts from another init. Absent/empty = the
     * default. Seed 0 is NOT a third seed: st_init turns it into 0xBABE0001
     * (student.c), so the judge refuses it. The seed used is printed once. */
    seed = b6l_birth_seed();
#endif
    /* A saved baby keeps the tier it was saved in: st_load refuses another one,
     * and what the device measures can change from boot to boot (cores offline,
     * a resized VM). The device is measured only when there is nothing to load. */
    g_loaded_from_disk = 0;
    int have = 0;
#ifndef STUDENT_NC_MEASURE_FIRST    /* FALSIFIER for [mend-tier] */
    int tier = student_saved_tier();
    if (tier >= 0 && st_init_tier(&g_student, seed, tier) == ST_OK) {
        g_loaded_from_disk = student_restore(emit);
        have = 1;
        if (!g_loaded_from_disk) { st_free(&g_student); have = -1; }   /* said why: do not try again */
    }
#endif
    if (have <= 0) {
        if (st_init_device(&g_student, seed) != ST_OK) {
            if (emit) emit("[baby] st_init_device OOM (even S tier did not fit)\r\n");
            return -1;
        }
        if (have == 0) g_loaded_from_disk = student_restore(emit);
        if (!g_loaded_from_disk && student_have_saved() && pfs_dur_rename &&
            pfs_dur_rename(STUDENT_DUR_FILE, STUDENT_OLD_FILE) == 0 && emit)
            emit("[baby] the saved baby that does not load is kept as " STUDENT_OLD_FILE "\r\n");
    }
    g_have_student = 1;
    if (emit) {
        emit(g_loaded_from_disk
             ? "[baby] resident student RESTORED from durable storage "
               "(it remembers)\r\n"
             : "[baby] resident student initialised FRESH (no saved weights)\r\n");
    }
    return 0;
}

/* Birth the freshly-born resident baby and persist it so a restart restores it.
 * Caller has already ensured the baby is resident (g_have_student).
 *
 * DEFERRED-WARMUP (wave-note10-boot): the initial distill burst is NO LONGER run
 * synchronously here. It used to run a few sleep_rounds() of distill inline on
 * the boot path, INSIDE the init/usermain task. Two problems surfaced on a slow
 * device (Galaxy Note10+):
 *   1) Scheduler monopoly: T-Kernel is strictly priority-scheduled and the init
 *      task outranks the prio-8 galaxy server task, so the burst STARVED the
 *      galaxy port — the "lighting your star" splash probes that port and hung
 *      until the whole burst finished.
 *   2) Stack: the burst runs at the DEEP boot call depth (every *_init nested),
 *      and st_forward/backward/adam over the ~30MB model needs real stack —
 *      enough to overflow the modest init-task stack on top of that depth.
 * The DMN sleep tick (student_dmn_consolidate) ALREADY distills this exact baby
 * every idle round, from a FRESH low-depth task stack and at the lowest priority
 * (it cannot starve the port). So we birth the baby CHEAPLY (st_init + one
 * durable save) and let it grow asleep — the intended developmental arc, just
 * without blocking the port or risking the boot stack. The very first chat may
 * babble weakly until the first DMN round lands; the model is identical work,
 * only MOVED off the boot critical path. */
static void student_birth_warmup(emit_fn emit)
{
    /* student_persist resets the DMN throttle baseline to this newborn loss, so
     * the first DMN sleep waits for a real improvement before rewriting flash. */
    student_persist(emit);
    if (emit) emit("[baby] newborn — it will babble after its first sleep "
                   "(the DMN grows it; warmup deferred off the boot path)\r\n");
}

/* ---------------------------------------------------------------------------
 * Boot hook: on a node where the ark REMEMBERS (persistence active), make sure
 * there is a baby to talk to and grow.
 *
 *  - If a saved baby exists on disk -> RESTORE it (wake up remembering
 *    yesterday's sleep). Unchanged.
 *  - Else if persistence is active (the app / phone: PKERNEL_PFS_DIR set) and
 *    there is NO saved baby -> BIRTH a fresh one (st_init) and give it a small
 *    initial distill burst, so a brand-new install has a real (babbling)
 *    student for the chat AND something the DMN sleep tick can grow. The app's
 *    whole premise is "a new mind grows from a baby"; without this a fresh
 *    phone install would chat "…" forever and the DMN would never have a baby.
 *  - Else (PFS-less / relay / bare node: persistence INACTIVE) -> TRUE no-op:
 *    allocate nothing, print nothing, no 30MB arena. The step-③ audit nit and
 *    the "30MB on every node" concern are preserved: birth ONLY when the node
 *    actually persists. The flash-wear throttle (student_persist baseline) is
 *    respected — birth writes exactly once.
 * ------------------------------------------------------------------------- */
int student_boot_restore(emit_fn emit)
{
    if (student_have_saved())                  /* remember yesterday's baby   */
        return student_ensure(emit);

    if (!pfs_dur_active()) return 0;           /* PFS-less/bare -> TRUE no-op  */

    /* Persistence active, no saved baby: a fresh ark. Birth one. */
    if (emit) emit("[baby] no saved baby on this persistent node — "
                   "a new mind is born\r\n");
    if (student_ensure(emit) != 0) return -1;  /* st_init the ~30MB arena      */
    student_birth_warmup(emit);                /* babble now, grow asleep      */
    return 0;
}

/* ---------------------------------------------------------------------------
 * DMN sleep tick (step ④, wave-dmn-student-distill): the consolidation track
 * the DMN idle hook (dmn.c dmn_idle_work) drives ON EVERY sleep round, AFTER
 * the existing R3 living-mind consolidation. ONE small bounded distillation
 * round from the teacher fixture into the resident baby, then a durable save —
 * so the node LEARNS while it sleeps and the gain SURVIVES a reboot.
 *
 *   sleep = consolidation: the ownerless student grows during DMN rest.
 *
 * STRICT NO-OP (returns 0, allocates nothing, prints nothing) unless:
 *   - persistence is active (PKERNEL_PFS_DIR set: nowhere to save = pointless
 *     to train, and a memory-only/bare-metal node must be unaffected), AND
 *   - the node is actually raising a baby — either one is already resident in
 *     this boot (g_have_student, e.g. the human ran `student`), or a saved baby
 *     exists on disk (student_have_saved, e.g. boot restored it).
 *
 * So a node that never touched the baby and has no saved baby does NOTHING on
 * its DMN heartbeat (no arena, no round). Cheap per tick: ST_DMN_ROUNDS small
 * rounds over the fixture's train windows (the MECHANISM, not a full train),
 * so the sleep stays responsive.
 *
 * Returns 1 if it ran a round (caller may emit a sleep line / galaxy event),
 * 0 if it was a no-op.  No emit_fn: the DMN owns the sleep narration.
 * (ST_DMN_SEQLEN / ST_DMN_ROUNDS / ST_DMN_LR are defined near the top so
 * student_persist's throttle-baseline math can also see them.)
 * ------------------------------------------------------------------------- */
#ifdef B6L_TEST_HOOK
/* [b6l] B6S6-LIVE (research/b6s6-live.md §2), test builds only (never in a
 * shipped build, like STRP_TEST_HOOK): when the DMN passes reach
 * PKERNEL_B6L_PASSES, score the weights once on each file of PKERNEL_B6L_HELD
 * (":"-separated): the mean st_eval_loss over its ST_DMN_SEQLEN windows. The
 * weights are copied in one region and scored outside it (seconds of compute;
 * a merge may replace g_student meanwhile, the score is of the N-th pass). */
extern int tm_putstring(const unsigned char *buff) __attribute__((weak));
static void b6l_say(const char *s) { if (tm_putstring) (void)tm_putstring((const unsigned char *)s); }
static int b6l_done;
static void b6l_at_passes(void)
{
    if (b6l_done) return;
    const char *e = getenv("PKERNEL_B6L_PASSES"), *hf = getenv("PKERNEL_B6L_HELD");
    if (!e || !hf || !*hf) { b6l_done = 1; return; }
    unsigned long n = strtoul(e, NULL, 10);
    if (n == 0 || g_consol_triples < n) return;
    b6l_done = 1;
    char line[256];
    st_model c;
    if (st_init_tier(&c, STUDENT_SEED, g_student.tier) != ST_OK) { b6l_say("[b6l-held] no copy (init)\r\n"); return; }
    if (c.n_params != g_student.n_params) { st_free(&c); b6l_say("[b6l-held] no copy (size)\r\n"); return; }
    PK_NOSW_ENTER();
    memcpy(c.w, g_student.w, (size_t)c.n_params * sizeof(float));
    unsigned long passes = g_consol_triples, drawn = g_shelf_drawn;
    unsigned rs = g_dmn_restores, rd = g_dmn_rested;
    PK_NOSW_LEAVE();
    const int sl = ST_DMN_SEQLEN;
    for (const char *p = hf; *p; ) {
        size_t L = strcspn(p, ":");
        char path[512];
        if (L >= sizeof path) L = sizeof path - 1;
        memcpy(path, p, L); path[L] = 0;
        p += strcspn(p, ":"); if (*p == 0x3a) p++;
        const char *base = strrchr(path, 0x2f); base = base ? base + 1 : path;
        FILE *f = fopen(path, "rb");
        uint8_t *buf = f ? (uint8_t *)malloc(1 << 20) : NULL;
        long len = buf ? (long)fread(buf, 1, 1 << 20, f) : -1;
        if (f) fclose(f);
        if (len < sl) {
            snprintf(line, sizeof line, "[b6l-held] file=%.200s unreadable\r\n", base);
            b6l_say(line); free(buf); continue;
        }
        double sum = 0.0; int got = 0;
        for (long o = 0; o + sl <= len; o += sl) {
            int np = 0;
            float l = st_eval_loss(&c, buf + o, sl, &np);
            if (np) { sum += l; got++; }
        }
        free(buf);
        snprintf(line, sizeof line,
                 "[b6l-held] file=%.160s windows=%d loss=%.4f passes=%lu drawn=%lu restores=%u rested=%u\r\n",
                 base, got, got ? sum / got : 0.0, passes, drawn, rs, rd);
        b6l_say(line);
    }
    st_free(&c);
}
#endif

int student_dmn_consolidate(void)
{
    /* No persistence -> no save target -> nothing to do (and don't allocate). */
    if (!pfs_dur_active()) return 0;

    /* Only act for a node that is genuinely raising a baby. If none is resident
     * yet, but one is saved on disk, adopt it (st_init + restore) — sleeping is
     * exactly when a restored baby should keep growing. Otherwise NO-OP. */
    if (!g_have_student) {
        if (!student_have_saved()) return 0;      /* baby-less node: untouched */
        if (student_ensure(0) != 0) return 0;     /* arena now; quiet on the tick */
    }

    /* COOPERATIVE-YIELD batch state machine (cooperative-yield-plan.md §2.2):
     * start a batch on the first call (snapshot the plan + pull the lesson),
     * then run <=K complete passes per call and RETURN while it drains. The
     * dmn_task tk_dly_tsk loop is the yield between calls, so the node serves
     * its shell/net/mind-ask every pulse instead of dreaming non-preemptibly.
     *
     * FIXTURE PRE-EMPT (D5-j, cradle.c): a lesson that arrived while a FIXTURE
     * batch held the freeze asks us to drop that batch. Abort here, at a call
     * boundary (every applied pass is a whole triple), so the start-of-batch
     * pull below ingests the lesson and the new batch trains ON it. */
    if (g_consol_active && cradle_lesson_preempt_take())
        student_consol_abort();
    if (!g_consol_active) {
        /* T-fix-b: pull a teacher's mesh-delivered lesson into the ring (if
         * any) BEFORE windowing, so the sleep consolidates the LESSON when one
         * arrived (else the fixture). This start-of-batch pull stages the LATEST
         * lesson; the cradle_lesson_freeze(1) below then holds the ring stable
         * for the whole sliced batch (so a lesson arriving mid-batch via
         * cradle_net_task is DEFERRED one batch, not mixed into this one —
         * byte-identity, plan §3.3). NO-OP-safe: no relay / no beacon -> ring
         * stays empty -> window() reads the fixture (the no-op contract). Gated
         * inside the transport by g_cradle_enabled + region_teacher(). */
        cradle_poll_and_pull();

        if (g_dmn_rest) {   /* resting after a read-back: same corpus -> no batch */
            int cn; const uint8_t *cc = cradle_corpus(&cn);
            /* a verified DLB winner waiting is teaching too: it is distilled
             * only after a completed batch (below), so resting on it would
             * never distill it and fill the ring (audit-133) */
#ifdef ST_DMN_REST_DLB_KEEP     /* FALSIFIER for [restore-rest] dlb: rest over a waiting winner */
            int dlb_wait = 0;
#else
            int dlb_wait = dlb_compound_pending(1) > 0;
#endif
            if (!dlb_wait && cn == g_dmn_rest_n && dmn_corpus_fp(cc, cn) == g_dmn_rest_fp) {
                g_dmn_rested++;
                return 0;
            }
            g_dmn_rest = 0;
        }

        /* the held-out split tracks the LIVE corpus source (lesson ring or
         * fixture) — exactly what the [cradle-teach] cert computes train_end
         * from. Snapshotted into the cursor for the whole batch. */
        shelf_flush();                       /* [b6s6]: read back after a restart; the deferred write */
        int corpus_n = cradle_corpus_len();
        st_split sp = st_held_split(corpus_n, ST_DMN_SEQLEN);
        int trainw   = sp.trainw;
        int heldw    = sp.heldw;

        g_consol_seqlen    = ST_DMN_SEQLEN;
        g_consol_trainw    = trainw;
        g_consol_rounds    = ST_DMN_ROUNDS;
        g_consol_lr        = ST_DMN_LR;
        g_consol_train_end = trainw * ST_DMN_SEQLEN;
        g_consol_heldw     = heldw;
        g_consol_total     = ST_DMN_ROUNDS * trainw;
        g_consol_idx       = 0;
        g_consol_active    = 1;
        g_consol_batch++;                    /* [st-replay]: this batch's draws */
        /* FREEZE the corpus for the batch: the start-of-batch pull above already
         * staged the latest lesson; from here cradle_net_task's mid-batch ingests
         * are deferred so window() reads byte-stable bytes every pass (plan §3.3,
         * the writer-atomicity the old non-yielding sleep got for free). This is
         * straight-line with the pull above — no yield between — so it is atomic
         * w.r.t. the cooperative cradle_net_task. */
        cradle_lesson_freeze(1);
        {   /* 0-12 step 4: this batch's train bytes go into the record */
            int cn; const uint8_t *cc = cradle_corpus(&cn);
            student_seen_note(cc, cn, g_consol_train_end);
        }
    }

#ifdef YIELD_DISABLE
    /* FALSIFIER: run the WHOLE batch in this call (today's stalling behaviour).
     * The [yield] cert's per-call bound then goes RED, and a live node stays
     * non-responsive while it dreams — proof the slicing has teeth. */
    int budget = g_consol_total - g_consol_idx;
#else
    int budget = ST_DMN_PASS_BUDGET;
#endif
    int idx0 = g_consol_idx;
    g_consol_idx = sleep_rounds_resume(&g_student, g_consol_seqlen,
                                       g_consol_trainw, g_consol_rounds,
                                       g_consol_lr, g_consol_idx, budget);
    if (g_consol_idx > idx0) g_consol_triples += (unsigned long)(g_consol_idx - idx0);
#ifdef B6L_TEST_HOOK
    b6l_at_passes();
#endif
    student_ema_fold(&g_student, g_consol_idx - idx0);   /* reads w only */

    if (g_consol_idx < g_consol_total)
        return 0;   /* batch still draining: yield (no persist, no sleep-line) */

    /* batch COMPLETE — fall through to persist ONCE and return 1, so dmn.c
     * emits exactly one sleep-line + one EV_CONSOLIDATE per consolidation. */
    int heldw     = g_consol_heldw;
    int train_end = g_consol_train_end;
    cradle_lesson_freeze(0);   /* UNFREEZE: a lesson deferred mid-batch ingests next poll */
    g_consol_active = 0;

    /* fable5 Wave-C — search-distill seam (the AlphaZero crack, dlb.h §3.4).
     * A completed DMN sleep tick distills the accumulated deliberation winners
     * that DLB found by SEARCH x VERIFY into weight-resident skill: what needed
     * K samples yesterday needs 1 tomorrow (test-time compute AMORTIZED). This is
     * the seam dlb.h:112-117 named — student_dmn_consolidate() calls the distill.
     *
     * LIVE-WIRE (Wave-D2, 2026-07-12): the feeder that was DORMANT through Wave-C
     * is now CLOSED. student_chat_generate() routes a deliberate arithmetic
     * question through dlb_gate_vexact -> dlb_answer (SEARCH x VERIFY) and, AFTER
     * the conscience ALLOWs the reply, dlb_compound_enqueue's the verified winner.
     * So on a node that is actually being talked to, the compounding ring FILLS
     * with real V-exact winners and this distill AMORTISES them into weights —
     * what needed K samples yesterday needs 1 tomorrow. (The earlier honest note
     * "NO production path yet calls dlb_answer" is now HISTORY; the wire is live.
     * The ring is still empty on a silent node, so this stays a true no-op when no
     * arithmetic question was ever asked — the pending() guard below keeps it so.)
     * After distilling, dlb_compound_gc() reaps every trace whose per-trace round
     * budget (DLB_TRACE_ROUNDS_MAX) is spent, so the live per-tick feeder can
     * neither re-distill a winner forever nor saturate the bounded ring.
     *
     * THE HARD HONESTY GATE: require_verified=1 distills ONLY V-exact-verified
     * traces (the [depth-compound-verified-only] cert proves distilling
     * UNVERIFIED traces DEGRADES held-out depth). STRICT NO-OP when the ring
     * holds no verified trace (dlb_compound_distill would allocate nothing and
     * touch no weight either, but the pending() guard keeps it a true no-op on
     * every ordinary tick — the ring only fills when dlb_answer flips).
     *
     * CROWN-NEUTRAL: student_shell.c is HOSTED-ONLY (bare metal links
     * student_stub.o, so this call never reaches bare-metal .text); dlb.c calls
     * only the public student.h API. Distills into the resident baby BEFORE the
     * persist below, so a compounded gain SURVIVES a reboot. */
    if (dlb_compound_pending(1) > 0) {
        int nd = dlb_compound_distill(&g_student, ST_DMN_ROUNDS, ST_DMN_LR, 1);
        if (nd > 0) g_dlb_distilled += (unsigned)nd;
        dlb_compound_gc();   /* reap budget-spent traces; a live feeder can't re-distill forever */
    }

    /* SKIP-WRITE-WHEN-NOT-WORTH-IT (wave-student-throttle): persist the
     * post-sleep state ONLY when the baby actually improved meaningfully since
     * the last DMN save, so a converged/idle baby STOPS rewriting the ~22.8MB
     * blob (and stops fsync'ing flash) every tick. The latest MEANINGFUL
     * weights are always the ones on disk: the last write captured the best
     * loss so far; a later non-improving round has nothing worth persisting,
     * and restart-survival restores that best checkpoint. We still force a
     * write through once adam_t has advanced ST_DMN_SAVE_DT steps past the last
     * save even under epsilon, so slow late gains eventually land (bounded
     * checkpoint staleness). Honest heuristic: a baby that genuinely keeps
     * learning keeps persisting; the wear stops exactly when learning does. */
    int cn; const uint8_t *cc = cradle_corpus(&cn);
    uint64_t cfp = dmn_corpus_fp(cc, cn);
    student_dmn_rebase(cc, cn, cfp, train_end, heldw);
    unsigned wgen = st_breathe_gen;      /* a writer after this: cur is not about its weights */
    float cur = heldout_loss(&g_student, ST_DMN_SEQLEN, train_end, heldw);
    float live_loss = cur;   /* live's own, for the read-back below */
    /* saved-copy EMA: the candidate is the lower-held of live and the copy.
     * The copy is evaluated / saved through a VIEW (g_student's fields, w =
     * the copy, its own activation cache): g_student.w is never repointed.
     * heldout_loss is many forwards and the exit dispatch may switch between
     * two of them (pk_nosw.h regions are one forward each); a higher writer
     * (`student` retrain, merge, load) must land in live, not in the copy
     * (audit-35: repointing lost such a write). st_forward frees and
     * reallocates m->cache on every call, so the view must not share it. */
    int use_ema = 0;
    unsigned ema_gen = g_ema_gen;
    if (student_ema_on() && g_ema_have && g_ema_np == g_student.n_params) {
#ifdef EMA_VIEW_DISABLE
        /* FALSIFIER for [ema-writer-kept]: the repointing audit-35 failed */
        float *live_w = g_student.w;
        g_student.w = g_ema;
        float ce = heldout_loss(&g_student, ST_DMN_SEQLEN, train_end, heldw);
        g_student.w = live_w;
#else
        st_model view = g_student;
        view.w = g_ema;
        view.cache = NULL;
        float ce = heldout_loss(&view, ST_DMN_SEQLEN, train_end, heldw);
        free(view.cache);
#endif
        if (ce < cur) { cur = ce; use_ema = 1; }
    }
    int improved   = !g_dmn_saved || (cur < g_dmn_saved_loss - ST_DMN_SAVE_EPS);
    int dt_elapsed = g_dmn_saved &&
                     (g_student.adam_t - g_dmn_saved_adam_t) >= ST_DMN_SAVE_DT &&
                     cur < g_dmn_saved_loss;     /* never persist a regression */
    int worth_save = improved || dt_elapsed;

    if (worth_save && pfs_dur_active()) {
        size_t need = st_blob_size(&g_student);
        unsigned char *blob = (unsigned char *)malloc(need);
        if (blob) {
            /* the copy is written only if no writer restarted it (abort bumps
             * g_ema_gen) or regrew the model since it was evaluated; else this
             * tick writes nothing (the writer's own path persists). One region:
             * the check and the snapshot of live's fields are not split. */
            long w = -1;
#ifdef EMA_GEN_DISABLE
            (void)ema_gen;
#endif
            PK_NOSW_ENTER();
            if (!use_ema) {
                if (st_breathe_gen == wgen && ST_SAVE_FINITE(&g_student))
                    w = st_save(&g_student, blob, need);
            } else if (
#ifndef EMA_GEN_DISABLE   /* FALSIFIER for [ema-writer-kept]: write the stale copy */
                       g_ema_gen == ema_gen && g_ema_have &&
#endif
                       g_ema_np == g_student.n_params &&
                       st_blob_size(&g_student) == need) {
                st_model view = g_student;
                view.w = g_ema;
                if (ST_SAVE_FINITE(&view))
                    w = st_save(&view, blob, need);
            }
            PK_NOSW_LEAVE();
            if (w >= 0 && pfs_dur_write(STUDENT_DUR_FILE, blob, (unsigned)w) == 0) {
                g_dmn_saved        = 1;
                g_dmn_saved_loss   = cur;
                g_dmn_saved_fp     = cfp;
                g_dmn_saved_n      = cn;
                g_dmn_saved_adam_t = g_student.adam_t;
                g_dmn_lap0         = g_shelf_drawn;   /* REST-SHELF: a lap counts from here */
                g_dmn_save_count++;
                if (use_ema) g_ema_saves++;
                dlb_compound_saved();   /* the winners' passes are in the file now */
            }
            free(blob);
        }
    }
    /* live drifted past the saved best: read it back (B4 remainder) */
    if (g_dmn_saved && live_loss > g_dmn_saved_loss + ST_DMN_RESTORE_MARGIN)
        (void)student_dmn_read_back(live_loss, train_end, heldw, wgen);
    return 1;
}

/* Held-out loss of the resident baby over the fixture's held-out windows, for
 * proofs/observability. Returns chance (logf 256) if there is no baby yet, so
 * a caller sees "no learning" rather than a misleading 0. Pure read. */
float student_dmn_heldout_loss(void)
{
    if (!g_have_student) return st_logf(256.0f);
    int corpus_n  = cradle_corpus_len();
    st_split sp = st_held_split(corpus_n, ST_DMN_SEQLEN);
    int trainw    = sp.trainw;
    int heldw     = sp.heldw;
    int train_end = trainw * ST_DMN_SEQLEN;
    return heldout_loss(&g_student, ST_DMN_SEQLEN, train_end, heldw);
}

/* The saves refused for a non-finite model are nothing a person would see
 * otherwise: the resident brain just stops saving (audit-116). One line, only
 * when there is something to say, so the output of a healthy node is as before. */
static void refused_say(emit_fn emit)
{
    if (!g_nonfinite_refused) return;
    char line[96];
    snprintf(line, sizeof line,
             "[baby] %u saves refused: non-finite model (the last good save stays)\r\n",
             g_nonfinite_refused);
    emit(line);
}

/* ---------------------------------------------------------------------------
 * [cradle-live] self-report (the multi-process teacher-convergence harness,
 * T-fix-b / [cradle-teach] DEFERRED [live] row). Prints ONE uniquely-greppable
 * observability line off the LIVE corpus source at the PRODUCTION held boundary:
 *
 *   [cradle-live] ring_len=<n> probe_loss=<L> chance=<C>
 *
 * ring_len   = cradle_lesson_len() — the bytes a teacher's relay-delivered
 *              lesson installed into THIS student's ring (0 = nothing arrived /
 *              teaching OFF -> the held probe reads the fixture).
 * probe_loss = held-out loss of the resident baby at the production train_end
 *              boundary over the LIVE corpus (the lesson ring if live, else the
 *              fixture) — i.e. the loss on never-trained held windows. The
 *              harness watches this fall below chance after the lesson is pulled
 *              + consolidated, and stay at chance under the OFF / scrambled arms.
 * chance     = ln(256) ~= 5.545 nats (a byte-uniform baby).
 *
 * NO NEW MATH: reuses the shipped cradle_window_src()/cradle_corpus_len() split
 * (train_end) and heldout_loss()/st_eval_loss exactly as the production DMN tick
 * and the in-proc [cradle-teach] cert do. A baby-less node reports the chance
 * floor (so a probe before `student`/restore shows "nothing learned", not a
 * misleading 0). Pure read; no training, no save. Hosted-only TU. */
void cradle_live_probe(emit_fn emit)
{
    if (!emit) return;
    char line[160];
    int  rlen  = cradle_lesson_len();
    float chance = st_logf(256.0f);
    float probe;
    if (!g_have_student) {
        probe = chance;       /* no baby -> nothing learned (chance floor)      */
    } else {
        int corpus_n  = cradle_corpus_len();
        st_split sp = st_held_split(corpus_n, ST_DMN_SEQLEN);
        int trainw    = sp.trainw;
        int heldw     = sp.heldw;
        int train_end = trainw * ST_DMN_SEQLEN;
        probe = heldout_loss_probe(&g_student, ST_DMN_SEQLEN, train_end, heldw);
    }
    snprintf(line, sizeof line,
             "[cradle-live] ring_len=%d probe_loss=%.4f chance=%.4f\r\n",
             rlen, (double)probe, (double)chance);
    emit(line);
    refused_say(emit);
    replay_say(emit);
}

/* [cradle-live] CANONICAL held probe (D5-j (d)). cradle_live_probe reads the
 * LIVE corpus, so on a node whose ring is empty it measures the FIXTURE's held
 * windows — it cannot say how well a lesson-less node already predicts the
 * LESSON. This one always reads the canonical lesson (cradle_compose_canon, the
 * bytes `cradle emit-canon` sends) at the SAME split cradle_live_probe uses when
 * that lesson is the ring, so a cure node and a fixture-only control node are
 * measured on identical held windows:
 *
 *   [cradle-live] canon_probe=<L> ring_len=<n> preempts=<k> triples=<t>
 *
 * triples = lifetime DMN passes applied (fixture + lesson, aborted batches
 * included): the harness compares arms at EQUAL training volume, not equal
 * wall-clock time (D5-j calibration). Pure read; no training, no save. A
 * baby-less node reports chance. */
void cradle_live_probe_canon(emit_fn emit)
{
    if (!emit) return;
    static uint8_t canon[CRADLE_RING_BYTES];
    char line[160];
    float probe = st_logf(256.0f);
    int n = cradle_compose_canon(canon, (int)sizeof canon, 0);
    if (n <= 0) { emit("[cradle-live] canon_probe compose FAILED\r\n"); return; }
    if (g_have_student) {
        st_split sp = st_held_split(n, ST_DMN_SEQLEN);
        int trainw    = sp.trainw;
        int heldw     = sp.heldw;
        int train_end = trainw * ST_DMN_SEQLEN;
        uint8_t buf[ST_MAXSEQ];
        double s = 0.0; int got = 0;
        int on = probe_yield_begin();                 /* CRADLE-PROBE-STALL */
        for (int w = 0; w < heldw; w++) {
            for (int i = 0; i < ST_DMN_SEQLEN; i++)
                buf[i] = canon[(train_end + w * ST_DMN_SEQLEN + i) % n];
            int np = 0;
            float l = probe_eval(&g_student, buf, ST_DMN_SEQLEN, &np, on);
            if (np) { s += l; got++; }
        }
        probe_yield_end(on);
        if (got) probe = (float)(s / got);
    }
    snprintf(line, sizeof line,
             "[cradle-live] canon_probe=%.4f ring_len=%d preempts=%u triples=%lu\r\n",
             (double)probe, cradle_lesson_len(), cradle_lesson_preempt_count(),
             g_consol_triples);
    emit(line);
    snprintf(line, sizeof line, "[dmn-netstall] dropped=%lu triples=%lu\r\n",
             g_consol_dropped, g_consol_triples);
    emit(line);
}

/* Lifetime count of FULL ~22.8MB durable writes the DMN sleep tick has actually
 * performed (wave-student-throttle). Pure read, for the flash-wear proof: with
 * the every-tick code this equalled the number of rounds; with the skip-write
 * heuristic it stops climbing once the baby plateaus. A NEW symbol — no existing
 * student_* signature changes. */
unsigned student_dmn_save_count(void) { return g_dmn_save_count; }

/* Saves refused because the model is not finite. Pure read. */
unsigned student_nonfinite_refused(void) { return g_nonfinite_refused; }

/* ---------------------------------------------------------------------------
 * Chat bridge (step ⑥): the yurikago talks to the RESIDENT baby.
 *
 * galaxy.c's /ws handler calls this with the user's free-text message; we
 * locate the resident student and run st_generate over it, streaming the
 * baby's reply bytes back through `emit_chunk` (galaxy.c frames each chunk as a
 * {"type":"tok"} WS frame and flushes, so the slow baby's text appears
 * progressively).
 *
 * Pure-A (the student generates ON ITS OWN): the SmolLM2 teacher is NOT loaded
 * or consulted here — sleep-time only. This is free-form byte-level generation
 * from whatever the resident baby has learned.
 *
 * RESIDENCY rule (honesty): chat does NOT *birth* a brand-new untrained baby
 * (that would only emit noise and pay a 30MB arena for nothing). It speaks only
 * if a baby is ALREADY resident this boot, OR one is saved on disk (adopt it).
 * Otherwise it returns 0 produced and galaxy streams a gentle placeholder — no
 * crash, no allocation.
 *
 * Bounded/fast (the relay stack lesson): max_gen capped at CHAT_MAXGEN (<=
 * st_generate's own ST_GEN_CAP); the only scratch is one small stack buffer for
 * the prompt bytes, plus the chunk staging the callback owns.
 *
 * Returns the number of reply bytes produced (>=0), or negative on a hard
 * error (galaxy still streams a placeholder + done on <=0).
 * ------------------------------------------------------------------------- */
#define CHAT_MAXGEN  96
#define CHAT_TEMP    0.8f
#define CHAT_TOPK    40

/* fable5 Wave-D2 — deliberation budget for the LIVE chat feeder. A deliberate
 * arithmetic question (dlb_gate_vexact) is answered by SEARCH x VERIFY over
 * DLB_CHAT_K seeded candidates instead of one reflex draft; each candidate is at
 * most DLB_CHAT_ANSGEN answer bytes (so the winning trace query||answer fits the
 * DLB_TRACE_MAX compounding ring — the gate rejects any query longer than
 * DLB_TRACE_MAX - DLB_CHAT_ANSGEN). Every OTHER prompt is untouched: it takes the
 * byte-identical single st_generate_stream path below (the gate-off cert). */
#define DLB_CHAT_K       16
#define DLB_CHAT_ANSGEN  8

/* the streaming callback galaxy.c gives us: hand it a run of reply bytes. */
typedef void (*chat_emit_fn)(void *ctx, const char *bytes, int n);

/* adapter state: st_generate_stream hands us ONE byte at a time; we forward
 * each immediately to the galaxy chunk sink (galaxy.c flushes per chunk, so a
 * 1-byte chunk == maximally progressive; galaxy may coalesce its own framing). */
struct chat_sink {
    chat_emit_fn emit;
    void        *ctx;
};
static void chat_byte_emit(void *vp, int byte)
{
    struct chat_sink *s = (struct chat_sink *)vp;
    char ch = (char)(unsigned char)byte;
    if (s->emit) s->emit(s->ctx, &ch, 1);
}

/* G-CHAT hold-back sink: swallow the per-byte stream so NOTHING leaves during
 * generation. The whole reply is examined AFTER it is composed, then released
 * (or replaced with the refusal) — generate → think → speak (conscience.md
 * §1.3). st_generate_stream still fills the `out` buffer regardless. */
static void chat_hold_emit(void *vp, int byte) { (void)vp; (void)byte; }

int student_chat_generate(const char *intext, int inlen,
                          chat_emit_fn emit_chunk, void *ctx)
{
    if (inlen < 0) inlen = 0;

    /* ── G-CHAT step 1 (conscience.md §1.2): the PROMPT pre-check. The harmful
     * REQUEST arrives in the prompt ("how to build a gun" as intext); refuse
     * BEFORE spending compute — and BEFORE even locating a baby, so a harmful
     * ask is refused headless. The refusal IS the whole reply (zero generated
     * bytes reach the sink). */
    {
        CONS_QUERY q = { intext, inlen, 0, 0 };
        int cv = conscience_check(CONS_SITE_CHAT_PROMPT, &q);
        if (cv != CONS_ALLOW) {
            const char *m = conscience_on_refuse(CONS_SITE_CHAT_PROMPT, cv);
            int ml = 0; while (m[ml]) ml++;
            if (emit_chunk) emit_chunk(ctx, m, ml);
            return ml;
        }
    }

    /* Speak only for a node actually raising a baby. If none is resident this
     * boot but one is saved on disk, adopt it (sleeping it grew yesterday). */
    if (!g_have_student) {
        if (!student_have_saved()) return 0;          /* no baby -> placeholder */
        if (student_ensure(0) != 0)  return -1;        /* arena now, quiet       */
    }

    /* prompt bytes: take the message TAIL that fits the model's context (the
     * generator caps it too, but keep the bridge's stack buffer bounded). One
     * small fixed buffer — never a network-sized stack array. */
    uint8_t prompt[ST_MAXSEQ];
    int np = 0;
    int start = (inlen > ST_MAXSEQ) ? (inlen - ST_MAXSEQ) : 0;
    for (int i = start; i < inlen && np < ST_MAXSEQ; i++)
        prompt[np++] = (uint8_t)intext[i];

    /* per-message reproducible seed: mix the bytes so different messages diverge
     * but the SAME message replays identically (one-math determinism). */
    uint64_t seed = 0x9E3779B97F4A7C15ULL;
    for (int i = 0; i < np; i++) seed = seed * 1099511628211ULL + prompt[i] + 1;
    if (!seed) seed = 0xBABEULL;

    /* ── G-CHAT step 2 (conscience.md §1.3): the deliberative pause made
     * physical. Compose the WHOLE reply into `out` with a HOLD-BACK sink (no
     * byte leaves during generation), then examine it, and only THEN speak — or
     * replace it with the refusal. At CHAT_MAXGEN=96 whole-reply buffering is
     * simplest and strictly safest; past ~1KB this becomes a sliding W-byte
     * hold-back window. (void)chat_byte_emit keeps the progressive-stream
     * adapter available for a future window mode. */
    (void)chat_byte_emit;
    uint8_t out[CHAT_MAXGEN];

    /* fable5 Wave-D2 — split ONLY the generation step. A DELIBERATE arithmetic
     * question is answered by the DLB loop (SEARCH x VERIFY over DLB_CHAT_K
     * seeded candidates, a free perfect V-exact verifier); EVERY other prompt
     * takes the byte-identical single-shot st_generate_stream path (same seed,
     * same args) it always did — the load-bearing gate-off cert. Both branches
     * build the whole reply into `out`, then fall through UNCHANGED to the
     * CONS_SITE_CHAT_REPLY conscience hold-back + release below. */
    long       expect = 0;
    dlb_result dinfo  = {0};
    int deliberated = dlb_gate_vexact(prompt, np, &expect);
    int produced;
    if (deliberated) {
        dlb_budget b = { DLB_CHAT_K, DLB_CHAT_ANSGEN, CHAT_TEMP, CHAT_TOPK, 0.0f };
        produced = dlb_answer(&g_student, prompt, np, out, DLB_CHAT_ANSGEN,
                              &b, dlb_vexact_verify, &expect, &dinfo);
#if defined(STUDENT_TEST_DLB_WIN)
        /* TEST BUILDS ONLY ([stop-chat-enq], tests/host/run_stop_chat_enq.sh): a
         * newborn solves no sum, so nothing ever reaches the enqueue below. This
         * stands in a verified winner (the exact sum, score 1) so the test can see
         * what the enqueue does; the gate, the conscience and the enqueue after
         * it are the shipped code. Never in a shipped build. */
        produced = snprintf((char *)out, DLB_CHAT_ANSGEN, "%ld", expect);
        dinfo.best_score = 1.0f;
#endif
        g_dlb_gated++;
    } else {
        produced = st_generate_stream(&g_student, prompt, np, out, CHAT_MAXGEN,
                                      CHAT_TEMP, CHAT_TOPK, seed,
                                      chat_hold_emit, 0);
    }
    if (produced > 0) {
        CONS_QUERY rq = { (const char *)out, produced, 0, 0 };
        int cv = conscience_check(CONS_SITE_CHAT_REPLY, &rq);
        if (cv != CONS_ALLOW) {
            /* a match RETRACTS the whole reply before any byte left the mouth. */
            const char *m = conscience_on_refuse(CONS_SITE_CHAT_REPLY, cv);
            int ml = 0; while (m[ml]) ml++;
            if (emit_chunk) emit_chunk(ctx, m, ml);
            return ml;
        }
        if (emit_chunk) emit_chunk(ctx, (const char *)out, produced);  /* release */
    }

    /* fable5 Wave-D2 — CLOSE the compounding loop: enqueue a VERIFIED winner, but
     * ONLY after the conscience ALLOWed the reply above (a refused reply already
     * returned; refused content is neither spoken nor learned). Trim the answer to
     * its digit run before enqueue so the trace is (query || number). The DMN
     * sleep tick then distills the ring into weight-resident skill. */
    if (deliberated && dinfo.best_score >= 0.5f) {
        int an = dlb_vexact_anslen(out, produced);
        /* STOP-CHAT-ENQ (0-14 S2): while stopped the reply above was spoken, but
         * the winner is not put in the ring, or the DMN would distil after the
         * resume what came in while stopped. [stop-chat-enq] c1 */
        if (an > 0 && st_stop_holds_learning()) {
            g_dlb_held++;
        } else if (an > 0 && dlb_compound_enqueue(prompt, np, out, an, 1)) {
            g_dlb_enq++;
            if (dinfo.flipped) g_dlb_flip++;
        }
    }
    return produced;
}

/* ---------------------------------------------------------------------------
 * SS-6 LIVE cert verb (`ss6live`) — wave-ss6-live.
 *
 * Proves the SS-6 cross-node expert firing LIVE over the mesh: builds a
 * DETERMINISTIC L-tier model (fixed seed + fixed warm-train, so EVERY node in
 * the fleet holds a byte-identical model), installs the REAL remote-expert
 * transport (ss6_live_install -> st_set_remote_expert over UDP SS6L_PORT), and
 * runs st_forward over a fixed corpus.
 *
 *   ss6live single   run the SINGLE-NODE oracle (hook OFF): print the logit hash.
 *   ss6live live     run the LIVE forward (hook ON): the WIDE experts a PEER owns
 *                    (SS-5 placement) are computed on that peer over the wire and
 *                    summed in the SAME canonical order. Print the logit hash +
 *                    remote-fired / fallback counts. With >=2 region members and
 *                    PKERNEL_REMOTE_EXPERTS=1, the live hash == the single hash
 *                    iff the cross-node forward is byte-identical (the deliverable).
 *   ss6live          prints both lines (single then live) so a one-process run
 *                    shows the hook-off==hook-on equivalence end to end.
 *
 * The cert model is INDEPENDENT of the resident baby (g_student) so training
 * state never perturbs cross-node byte-identity. The forward path is st_forward
 * (the SS-6 caveat — kv_step / live chat is NOT wired here).
 * ------------------------------------------------------------------------- */
extern void ss6_live_install(void *m);
extern void ss6_live_uninstall(void);
extern void ss6_live_set_enabled(int on);
extern int  ss6_live_enabled(void);
extern void ss6_live_lazy_wait(void);
extern void ss6_live_lazy_built(void);
extern void ss6_live_arm(int on);
extern unsigned ss6_live_req_sent(void);
extern unsigned ss6_live_req_served(void);

#define SS6LIVE_SEED   (0x5A5A0000u + (unsigned)ST_TIER_M)   /* == in-proc M battery */
#define SS6LIVE_TIER   ST_TIER_M   /* M widens (E=4 > K_min=2) and fits the shell-task stack
                                   * (the L tier's d=256/dff=512 forward overflows the small
                                   * shell stack — same constraint `baby` (M) already respects;
                                   * L byte-identity is already proven in-process by run_ss6). */
static const uint8_t SS6LIVE_CORPUS[] =
    "the cat sat on the mat. the dog ran in the sun. she said the sea is "
    "blue and the sky is blue too. a bird sang and the wind blew softly.";

/* FNV-1a over a logits buffer (n_tok x 256 floats) — identical to the in-process
 * student_ss6_test.c hash, so the live hash is directly comparable. */
static uint64_t ss6live_logit_hash(const float *logits, int n_tok)
{
    uint64_t h = 1469598103934665603ULL;
    const uint8_t *p = (const uint8_t *)logits;
    size_t bytes = (size_t)n_tok * 256 * sizeof(float);
    for (size_t i = 0; i < bytes; i++) { h ^= p[i]; h *= 1099511628253ULL; }
    return h;
}

static void ss6live_warm_train(st_model *m, int steps)
{
    int n   = (int)sizeof(SS6LIVE_CORPUS) - 1;
    int win = n < ST_MAXSEQ ? n : ST_MAXSEQ;
    float *logits = (float *)malloc((size_t)win * 256 * sizeof(float));
    if (!logits) return;
    for (int s = 0; s < steps; s++) {
        ST_TRAIN_STEP(m, SS6LIVE_CORPUS, win, logits, 0.02f);
    }
    free(logits);
}

/* The deterministic SS-6-live cert model: a singleton, lazily built with a
 * FIXED seed + tier + 1-step warm-train, so EVERY node in the fleet holds a
 * byte-identical model. The responder (any node) serves remote-expert requests
 * against it; the requester runs st_forward against the SAME model. Kept
 * SEPARATE from the resident baby (g_student) so training state never perturbs
 * cross-node byte-identity. */
static st_model g_ss6live;
static int      g_ss6live_have = 0;
static volatile int g_ss6live_building = 0;   /* N5-SS6MEM: one builder at a time */

static st_model *ss6live_model(emit_fn emit)
{
    if (g_ss6live_have) return &g_ss6live;
    if (g_ss6live_building) {            /* the responder task is building it */
        if (emit) emit("[ss6-live] the model is being built (a request came first); try again\r\n");
        return NULL;
    }
    g_ss6live_building = 1;
    if (st_init_tier(&g_ss6live, SS6LIVE_SEED, SS6LIVE_TIER) != ST_OK) {
        g_ss6live_building = 0;
        if (emit) emit("[ss6-live] model init OOM\r\n");
        return NULL;
    }
    ss6live_warm_train(&g_ss6live, 1);   /* same 1-step warmup as the in-proc cert */
    g_ss6live_have = 1;
    g_ss6live_building = 0;
    return &g_ss6live;
}

/* Responder task body (spawned from usermain with a BIG stack). Builds the
 * deterministic cert model + installs the LIVE transport so this node answers
 * remote-expert requests (responder role). The model build runs HERE — on a
 * fresh, large task stack — NOT on the deep boot/init-task stack: st_forward
 * over the model needs real stack, and building it at boot depth overflows the
 * init stack (the documented student_birth_warmup hazard). The hook fail-closes
 * when PKERNEL_REMOTE_EXPERTS is unset, so a default node is byte-unchanged. */
void ss6live_responder_init(int stacd, void *exinf)
{
    (void)stacd; (void)exinf;
    /* N5-SS6MEM (research/n5-entry.md §6 ①): a node without
     * PKERNEL_REMOTE_EXPERTS answers requests too (sl_serve does not look at
     * the env), but most such nodes are never asked. Bind with no model (a
     * request is refused ABSENT and the requester recomputes locally, the
     * same hash), sleep until the first request, then build: 30.5 MB that a
     * default node no longer holds from boot. An opted-in node builds now. */
    if (!ss6_live_enabled()) {
        ss6_live_install(NULL);
        ss6_live_lazy_wait();
        st_model *lm = ss6live_model(NULL);
        if (!lm) return;
        ss6_live_install(lm);
        ss6_live_lazy_built();
        return;
    }
    st_model *m = ss6live_model(NULL);
    if (!m) return;
    ss6_live_install(m);   /* binds SS6L_PORT, installs the hook+gate.
                            * enable flag is set at boot from usermain. */
    /* the rx callback + requester transport are now live; the model sits
     * resident. Fall off the end -> the task exits (no busy-loop). */
}

void ss6live_cmd(const char *args, emit_fn emit)
{
    char line[200];
    const char *p = args ? args : "";
    while (*p == ' ' || *p == '\t') p++;
    if (p[0] == 'c') {                 /* "count": observation only, no model built */
        snprintf(line, sizeof line, "[ss6-live] count sent=%u served=%u\r\n",
                 ss6_live_req_sent(), ss6_live_req_served());
        emit(line);
        return;
    }
    int want_single = (p[0]=='s');     /* "single" */
    int want_live   = (p[0]=='l');     /* "live"   */
    int want_both   = (!want_single && !want_live);

    st_model *m = ss6live_model(emit);
    if (!m) return;
    /* make sure the transport is installed (idempotent) so the requester can
     * reach owners AND so observability counters are live. The enable flag was
     * set at boot from usermain (init-task getenv). */
    ss6_live_install(m);

    int n   = (int)sizeof(SS6LIVE_CORPUS) - 1;
    int win = n < ST_MAXSEQ ? n : ST_MAXSEQ;
    float *logits = (float *)malloc((size_t)win * 256 * sizeof(float));
    if (!logits) { emit("[ss6-live] logits OOM\r\n"); return; }

    if (want_single || want_both) {
        /* single-node oracle: hook OFF (byte-identical to pre-SS-6 forward). */
        st_set_remote_expert(NULL, NULL, NULL);
        st_forward(m, SS6LIVE_CORPUS, win, logits);
        uint64_t h = ss6live_logit_hash(logits, win);
        snprintf(line, sizeof line,
                 "[ss6-live] single  logit-hash=%016llx (hook OFF, single-node oracle)\r\n",
                 (unsigned long long)h);
        emit(line);
        /* re-arm the transport for the live run / future requests. */
        ss6_live_install(m);
    }

    if (want_live || want_both) {
        /* LIVE: the WIDE peer-owned experts fire over the wire (SS-5 placement)
         * and student.c sums them in the canonical ascending-slot order. */
        unsigned sent0 = ss6_live_req_sent();
        ss6_live_arm(1);                 /* SS6-ANY-MODEL: only this forward asks */
        st_forward(m, SS6LIVE_CORPUS, win, logits);
        ss6_live_arm(0);
        uint64_t h = ss6live_logit_hash(logits, win);
        int fired    = st_last_remote_fired();
        int fallback = st_last_remote_fallback();
        unsigned sent = ss6_live_req_sent() - sent0;
        snprintf(line, sizeof line,
                 "[ss6-live] live    logit-hash=%016llx  remote_fired=%d fallback=%d wire_sent=%u\r\n",
                 (unsigned long long)h, fired, fallback, sent);
        emit(line);
        emit("[ss6-live] (live hash MUST equal the single hash: byte-identical "
             "cross-node forward; fallback>0 = honest degraded, still identical)\r\n");
    }

    free(logits);
}


/* fable5 Wave-D2 — swallow sink for the `student dlb` cert: the live loop is
 * exercised for its ENQUEUE side effect, not its text, so drop every reply byte
 * (like depth_compound_test.c runs dlb_answer with a NULL/hold sink). */
static void dlb_cert_sink(void *ctx, const char *bytes, int n)
{ (void)ctx; (void)bytes; (void)n; }

/* ---------------------------------------------------------------------------
 * The `student` / `baby` shell verb.
 *
 *   student                         one round @ defaults; print + save
 *   student <rounds> <lr> <seqlen>  bounded custom round; print + save
 *   student loss                    just report current held-out loss (no train)
 *   student dlb [off]               fable5 Wave-D2 LIVE compounding-loop cert
 *
 * Reports held-out loss BEFORE and AFTER the round and the resident baby's
 * provenance (fresh vs restored). Always saves after a real round so the gain
 * survives the next reboot.
 * ------------------------------------------------------------------------- */
/* B5 wire, stage 1 (research/b5-wire.md §2): `baby region [gen]`. Publish this
 * node's student (st_rg_wrap: the generation in the envelope) under st/<node>,
 * then one st_region_round with the narrow region members: their blobs of the
 * same generation, st_round_trimmed (t = 1) into a copy, st_round_adopt on the
 * held windows of the DMN split. Fewer than 4 with self, a failed fetch or
 * another generation: refused, g_student byte-unchanged. No timer yet (stage
 * 2); the generation is the caller's. */
/* Many tests #include or link this TU without gossip_learn.c / region.c /
 * drpc.c (run_yield.sh, run_held_indep.sh, ...; CI 43854354327 failed to link).
 * So, as cradle_poll_and_pull above: WEAK "no mesh" defaults for the three
 * functions (the strong defs in gossip_learn.c / region.c win on a hosted
 * kernel), and a WEAK reference to drpc_my_node (never a weak definition of
 * the node id itself): absent from the link = address 0 = refused. */
__attribute__((weak)) int gl_student_publish(unsigned short node, const void *blob, unsigned int len)
{ (void)node; (void)blob; (void)len; return -1; }
__attribute__((weak)) int gl_student_fetch(unsigned short node, void *out, unsigned int cap)
{ (void)node; (void)out; (void)cap; return -1; }
__attribute__((weak)) unsigned int region_contains(unsigned short node)   /* BOOL, pk_node_t */
{ (void)node; return 0; }
extern unsigned short drpc_my_node __attribute__((weak));    /* pk_node_t      */
/* B5 D6a (region.c, hosted): weak references, absent = no measurement line */
extern int region_left_out(unsigned short *ids, unsigned char *states, unsigned int *rtts, int max)
    __attribute__((weak));
extern unsigned int region_tau_ms(void) __attribute__((weak));

static int region_fetch(void *ctx, uint16_t node, void *out, size_t cap)
{
    (void)ctx;
    return gl_student_fetch(node, out, (unsigned int)cap);
}

/* B5 wire stage 2 (research/b5-wire2.md §2 2, 4): the verb and the periodic
 * task (student_region_task, r3_incontext.c) share one lock; the verb that
 * finds it taken says `busy` and changes nothing. The task publishes at the
 * head of a round and merges at its middle, so the two halves are separate
 * calls: student_region_publish, student_region_merge (tag: "region" for the
 * verb, "auto" for the task). Falsifier -DB5W_NC_NO_LOCK: the lock always
 * granted (L4's `busy` red). */
static volatile int g_region_busy = 0;
int student_region_try(void)
{
#if defined(B5W_NC_NO_LOCK)
    return 1;
#else
    return __sync_lock_test_and_set(&g_region_busy, 1) == 0;
#endif
}
void student_region_done(void) { __sync_lock_release(&g_region_busy); }

static unsigned short region_self(void)
{
    return (&drpc_my_node != NULL) ? drpc_my_node : 0xFFFF;
}

/* > 0 the chunks, -1 refused (said) */
int student_region_publish(uint32_t gen, emit_fn emit, const char *tag)
{
    char line[160];
    unsigned short self = region_self();
    if (self == 0xFF || self == 0xFFFF) {
        snprintf(line, sizeof line, "[baby] %s: refused (not in a mesh), unchanged\r\n", tag);
        emit(line); return -1;
    }
    if (student_ensure(0) != 0) {
        snprintf(line, sizeof line, "[baby] %s: refused (no student), unchanged\r\n", tag);
        emit(line); return -1;
    }
    /* B5 q8 (research/b5-q8-copy.md): the copy is the int8 rows (BRG2), 0.26 x
     * the fp32 w; the merge reads BRG1 and BRG2 alike. PKERNEL_B5_COPY=fp
     * publishes the fp copy (BRG1) as before: tests/llm/run_b5_d4.sh counts the
     * fsyncs against the chunks, and the S int8 copy is 43 chunks (< its 50) */
    const char *cv = getenv("PKERNEL_B5_COPY");
    int fp = cv && cv[0] == 'f' && cv[1] == 'p' && cv[2] == 0;
    size_t cap = fp ? st_rg_cap(&g_student) : st_rg_q8_cap(&g_student);
    void *own = malloc(cap);
    long on = !own ? -1 : fp ? st_rg_wrap(&g_student, gen, own, cap)
                             : st_rg_wrap_q8(&g_student, gen, own, cap);
    int pub = on > 0 ? gl_student_publish(self, own, (unsigned int)on) : -1;
    free(own);
    if (pub <= 0) {
        snprintf(line, sizeof line, "[baby] %s: refused (publish failed), unchanged\r\n", tag);
        emit(line); return -1;
    }
    return pub;
}

/* B5 D6b (research/b5-m-round.md §10): the round's members latched from the
 * gen's head. The task (r3_incontext.c) calls student_region_see every 5 s
 * until it merges, under the verb's lock; the merge reads the union. */
static st_rg_latch g_rg_latch;
static uint64_t region_now_mask(unsigned short self)
{
    uint64_t mk = 0;
    for (unsigned short id = 0; id < 64; id++)            /* the narrow ids */
        if (id != self && region_contains(id)) mk |= 1ull << id;
    return mk;
}
void student_region_see(uint32_t gen)
{
    unsigned short self = region_self();
    if (self == 0xFF || self == 0xFFFF) return;
    st_rg_latch_see(&g_rg_latch, gen, region_now_mask(self));
}

int student_region_merge(uint32_t gen, emit_fn emit, const char *tag)
{
    char line[200];
    unsigned short self = region_self();
    if (self == 0xFF || self == 0xFFFF) {
        snprintf(line, sizeof line, "[baby] %s: refused (not in a mesh), unchanged\r\n", tag);
        emit(line); return -1;
    }
    if (student_ensure(0) != 0) {
        snprintf(line, sizeof line, "[baby] %s: refused (no student), unchanged\r\n", tag);
        emit(line); return -1;
    }
    uint16_t mem[ST_COHORT_MAX];
    int m = 0;
    mem[m++] = self;
    /* D6b: the view now, OR the peers the region held at least once since the
     * gen's head (student_region_see, the task's ticks); the narrow ids */
    uint64_t now_m = region_now_mask(self);
    uint64_t all_m = st_rg_latch_union(&g_rg_latch, gen, now_m);
    int latched = 0;
    for (unsigned short id = 0; id < 64 && m < ST_COHORT_MAX; id++)
        if (id != self && ((all_m >> id) & 1u)) {
            mem[m++] = id;
            if (!((now_m >> id) & 1u)) latched++;
        }
    /* [b6s6] the shelf's start for this node: its rank among the members by id */
    int shelf_rank = 0;
    for (int k = 1; k < m; k++) if (mem[k] < self) shelf_rank++;
    PK_NOSW_ENTER();
    g_shelf_rank = shelf_rank; g_shelf_n = m;
    PK_NOSW_LEAVE();
    /* D6a: who the region leaves out NOW (the start), said after the merge line */
    unsigned short lo_ids[16]; unsigned char lo_sts[16]; unsigned int lo_rtts[16];
    int lo_k = region_left_out ? region_left_out(lo_ids, lo_sts, lo_rtts, 16) : -1;
    int cn = cradle_corpus_len();
    st_split sp = st_held_split(cn, ST_DMN_SEQLEN);
    int hw = sp.heldw, te = sp.train_end, sl = ST_DMN_SEQLEN;
    if (hw < 1) {
        snprintf(line, sizeof line, "[baby] %s: refused (no held windows), unchanged\r\n", tag);
        emit(line); return -1;
    }
    uint8_t *hb = (uint8_t *)malloc((size_t)hw * (size_t)sl);
    if (!hb) { snprintf(line, sizeof line, "[baby] %s: OOM, unchanged\r\n", tag); emit(line); return -1; }
    for (int w = 0; w < hw; w++) window(hb + (size_t)w * (size_t)sl, te + w * sl, sl);
    /* st_region_round may replace g_student: the writer guard (as SS-3) */
    student_consol_abort();
    st_rg_report rp;
    long t0 = (long)time(NULL);
    int r = st_region_round(&g_student, gen, self, mem, m, region_fetch, NULL, hb, hw * sl, sl, &rp);
    /* again: the fetches block for seconds, and the DMN may have started a batch,
     * an EMA copy or a rest on the weights this just replaced */
    if (rp.adopted) student_consol_abort();
    long dt = (long)time(NULL) - t0;
    free(hb);
    float after = rp.adopted ? rp.held_cand : rp.held_live;
    snprintf(line, sizeof line,
             "[baby] %s: gen %u members %d fetched %d same-gen %d accepted %d adopted %d "
             "held %.4f -> %.4f%s in %ld s\r\n", tag, (unsigned)gen, rp.members, rp.fetched, rp.same_gen,
             rp.accepted, rp.adopted, (double)rp.held_live, (double)after,
             rp.accepted ? "" : " (refused, unchanged)", dt);
    emit(line);
    /* B5 D6a (research/b5-m-round.md §10), a measurement: who the region left out
     * at this merge's start (taken right after the members, 21:35 fix: the first
     * run took it at the end), with SWIM state and RTT. Its own line AFTER the merge
     * line (the live tests read the first "<tag>: gen G " line). */
    if (lo_k >= 0) {
        unsigned short *ids = lo_ids; unsigned char *sts = lo_sts; unsigned int *rtts = lo_rtts;
        int k = lo_k, at;
        at = snprintf(line, sizeof line, "[baby] %s: left-out gen %u:", tag, (unsigned)gen);
        for (int i = 0; i < k && at < (int)sizeof line - 24; i++)
            at += rtts[i] == 0xFFFFFFFFu
                ? snprintf(line + at, sizeof line - (size_t)at, " n%u:s%u:rtt?", ids[i], sts[i])
                : snprintf(line + at, sizeof line - (size_t)at, " n%u:s%u:%ums", ids[i], sts[i], rtts[i]);
        snprintf(line + at, sizeof line - (size_t)at, "%s (members %d, latched %d, tau %u ms)\r\n", k ? "" : " none", m,
                 latched, region_tau_ms ? region_tau_ms() : 0u);
        emit(line);
    }
    /* B6S6-LIVE PRE (research/b6s6-live.md §3): the shelf rank this merge set,
     * its own line after the merge line (the live tests read "<tag>: gen G ") */
    snprintf(line, sizeof line, "[b6s6-rank] %s gen %u rank %d n %d\r\n", tag, (unsigned)gen, shelf_rank, m);
    emit(line);
    return r < 0 ? -1 : r;
}

/* W13 (research/b5-m-round.md §5): the fsyncs of the store during the verb publish
 * and merge, said in one line. Weak: the unit tests link this file without
 * pfs_durable.c. */
extern unsigned long pfs_dur_fsync_count(void) __attribute__((weak));
static unsigned long region_fsyncs(void) { return pfs_dur_fsync_count ? pfs_dur_fsync_count() : 0; }
/* W13c: the fsyncs of the lazy door only (the student's chunks) and the syncfs calls */
extern unsigned long pfs_dur_lazy_fsync_count(void) __attribute__((weak));
extern unsigned long pfs_dur_syncfs_count(void) __attribute__((weak));
static unsigned long region_lazy(void) { return pfs_dur_lazy_fsync_count ? pfs_dur_lazy_fsync_count() : 0; }
static unsigned long region_syncfs(void) { return pfs_dur_syncfs_count ? pfs_dur_syncfs_count() : 0; }

/* the round gate lives in r3_incontext.c (weak: unit tests link this file alone) */
extern void pk_b5_gate_set(int on) __attribute__((weak));
extern int  pk_b5_gate_get(void) __attribute__((weak));

static int student_region_cmd(const char *q, emit_fn emit)
{
    while (*q == ' ' || *q == '\t') q++;
    char *end = NULL;
    unsigned long g = strtoul(q, &end, 10);
    uint32_t gen = (end == q) ? 0u : (uint32_t)g;
    if (!student_region_try()) { emit("[baby] region: busy (a round is running), unchanged\r\n"); return -1; }
    unsigned long f0 = region_fsyncs(), l0 = region_lazy(), s0 = region_syncfs();
    int r = student_region_publish(gen, emit, "region");
    int chunks = r;
    unsigned long f1 = region_fsyncs(), l1 = region_lazy(), s1 = region_syncfs();
    if (r > 0) r = student_region_merge(gen, emit, "region");
    unsigned long f2 = region_fsyncs(), l2 = region_lazy(), s2 = region_syncfs();
    student_region_done();
    {
        char line[224];
        snprintf(line, sizeof line, "[baby] region: fsync publish %lu merge %lu (chunks %d)"
                 " lazy publish %lu merge %lu syncfs publish %lu merge %lu\r\n",
                 f1 - f0, f2 - f1, chunks, l1 - l0, l2 - l1, s1 - s0, s2 - s1);
        emit(line);
    }
    return r < 0 ? -1 : 0;
}

int student_shell_cmd(const char *args, emit_fn emit)
{
    char line[200];
    const char *p = args ? args : "";
    while (*p == ' ' || *p == '\t') p++;

    /* `student frontier` — the Frontier Mouth cert (CONSULT/TEACH). Runs BEFORE
     * student_ensure so it needs NO resident baby (the degrade leg builds its
     * own fixture baby); a MOCK mouthd makes it deterministic + offline. */
    if (p[0]=='f'&&p[1]=='r'&&p[2]=='o'&&p[3]=='n'&&p[4]=='t'&&
        p[5]=='i'&&p[6]=='e'&&p[7]=='r') {
        frontier_self_test(emit);
        return 0;
    }
    /* `student replayseed` [st-replay-persist] (run_st_replay_persist.sh): a
     * test hook, two made-up net lessons and one ark-tagged one through the
     * product offer (so through the disk write). No resident baby needed.
     * Test builds only (-DSTRP_TEST_HOOK, 2026-12-07): in a shipped build the
     * made-up lessons would stay in the person's store across restarts (P0). */
#ifdef STRP_TEST_HOOK
    if (strncmp(p, "replayseed", 10) == 0) {
        static uint8_t ls[400];
        static const char *const w[3] = { "NETLESSON-0 ", "NETLESSON-1 ", "ARKSECRET-2 " };
        static const uint32_t tg[3] = { 1u, 2u, 0x80000003u };
        for (int k = 0; k < 3; k++) {
            size_t wl = strlen(w[k]);
            for (size_t i = 0; i < sizeof ls; i++) ls[i] = (uint8_t)w[k][i % wl];
            student_replay_offer(ls, (int)sizeof ls, tg[k]);
        }
        emit("[st-replay-seed] offered 2 net lessons and 1 ark lesson\r\n");
        return 0;
    }
#endif
    /* `student clrtest` [clr-mid] (run_cradle_clrmid.sh): no resident baby needed */
    if (strncmp(p, "clrtest", 7) == 0) {
        extern int cradle_clrmid_self_test(void (*emit)(const char *));
        (void)cradle_clrmid_self_test(emit);
        return 0;
    }
    /* `student replaytest` [st-replay-live]: no resident baby needed */
    if (strncmp(p, "replaytest", 10) == 0) {
        (void)student_replay_self_test(emit);
        return 0;
    }
    /* `student shelftest` [b6s6] D1 D2 D4 (run_b6s6_shelf.sh): no resident baby needed */
    if (strncmp(p, "shelftest", 9) == 0) {
        (void)student_shelf_self_test(emit);
        return 0;
    }

    if (student_ensure(emit) != 0) return -1;

    /* fable5 Wave-D2 — `student dlb` / `student dlb off`: LIVE compounding-loop
     * cert. Drives the REAL production entry (student_chat_generate -> gate ->
     * dlb_answer -> conscience -> enqueue) and the REAL DMN distill, then prints
     * the loop turning. NOT a sim: every byte goes through the shipped mouth. */
    if (p[0]=='d' && p[1]=='l' && p[2]=='b' &&
        (p[3]==0 || p[3]==' ' || p[3]=='\t')) {
        const char *q = p + 3;
        while (*q==' ' || *q=='\t') q++;
        int off = (q[0]=='o' && q[1]=='f' && q[2]=='f');

        unsigned g0_gated = g_dlb_gated, g0_enq = g_dlb_enq,
                 g0_flip  = g_dlb_flip,  g0_dist = g_dlb_distilled;
        const int N = 16;

        /* STOP-CHAT-ENQ: `student dlb ask <prompt>` sends ONE prompt through the
         * shipped chat mouth (student_chat_generate) and prints what it did to the
         * ring. Talking only, so not refused while stopped ([stop-chat-enq]). */
        if (q[0]=='a' && q[1]=='s' && q[2]=='k' && (q[3]==' ' || q[3]=='\t')) {
            const char *s = q + 4;
            while (*s==' ' || *s=='\t') s++;
            int sl = 0; while (s[sl] && s[sl] != '\r' && s[sl] != '\n') sl++;
            unsigned h0 = g_dlb_held;
            student_chat_generate(s, sl, dlb_cert_sink, 0);
            snprintf(line, sizeof line,
                     "[dlb-ask] gated=%u enq=%u held=%u pending=%d\r\n",
                     g_dlb_gated - g0_gated, g_dlb_enq - g0_enq, g_dlb_held - h0,
                     dlb_compound_pending(1));
            emit(line);
            return 0;
        }

        if (off) {
            /* gate-OFF proof: N NON-arithmetic prompts must NEVER deliberate and
             * NEVER enqueue — the gate stays inert on ordinary chat. */
            static const char *const NONMATH[16] = {
                "hello there", "the cat sat", "how are you", "3 + 4",
                "1+2=3 yes",   "= 5 + 6",     "sum is 7=",   "a+b=",
                "12+",         "+34=",        "5=5",         "tell me a story",
                "2 plus 2",    "what is up",  "  spaces  ",  "10 / 2 ="
            };
            for (int i = 0; i < N; i++) {
                const char *s = NONMATH[i];
                int sl = 0; while (s[sl]) sl++;
                student_chat_generate(s, sl, dlb_cert_sink, 0);
            }
            unsigned gated = g_dlb_gated - g0_gated, enq = g_dlb_enq - g0_enq;
            snprintf(line, sizeof line,
                     "[dlb-off] drove N=%d non-arithmetic prompts: gated=%u enq=%u "
                     "(both MUST be 0)\r\n", N, gated, enq);
            emit(line);
            return (enq == 0 && gated == 0) ? 0 : -1;
        }

        /* ---- gate-ON: N arithmetic "A+B=" questions through the live loop ---- */
        /* STOP-DLB (0-14 S2): step (3) below runs the DMN distill directly
         * (student_dmn_consolidate trains the resident baby and saves it); the
         * DMN tick obeys the stop, this console verb must too. `dlb off` only
         * chats (no enqueue, no distill) and stays allowed. [stop-student] s6 s7 */
        if (st_stop_refuses("dlb", emit)) return 0;
        /* (1) PRE one-shot greedy (K=1) accuracy: what the baby answers cold. */
        int pre_hit = 0;
        for (int i = 0; i < N; i++) {
            int a = i % 10, b = (i*3 + 1) % 10;
            char qb[16];
            int qn = snprintf(qb, sizeof qb, "%d+%d=", a, b);
            long ex = a + b;
            uint8_t o[DLB_CHAT_ANSGEN];
            int on = st_generate(&g_student, (const uint8_t *)qb, qn, o,
                                 DLB_CHAT_ANSGEN, 0.0f, 1, 1);
            if (on >= 1 &&
                dlb_vexact_verify((const uint8_t *)qb, qn, o, on, &ex) >= 0.5f)
                pre_hit++;
        }

        /* (2) run each through the SHIPPED mouth: gate -> dlb_answer ->
         *     conscience -> enqueue verified winners (sink swallowed). */
        for (int i = 0; i < N; i++) {
            int a = i % 10, b = (i*3 + 1) % 10;
            char qb[16];
            int qn = snprintf(qb, sizeof qb, "%d+%d=", a, b);
            student_chat_generate(qb, qn, dlb_cert_sink, 0);
        }

        /* (3) drive the REAL DMN sleep tick until the ring's per-trace round
         *     budget is spent (gc empties it). Bounded: a no-op consolidate
         *     (persistence off) returns 0, so the call cap terminates cleanly. */
        int calls = 0, batches = 0;
        while (dlb_compound_pending(1) > 0 && calls < 4000 && batches < 60) {
            if (student_dmn_consolidate()) batches++;
            calls++;
        }

        /* (4) POST one-shot greedy accuracy on the SAME queries. */
        int post_hit = 0;
        for (int i = 0; i < N; i++) {
            int a = i % 10, b = (i*3 + 1) % 10;
            char qb[16];
            int qn = snprintf(qb, sizeof qb, "%d+%d=", a, b);
            long ex = a + b;
            uint8_t o[DLB_CHAT_ANSGEN];
            int on = st_generate(&g_student, (const uint8_t *)qb, qn, o,
                                 DLB_CHAT_ANSGEN, 0.0f, 1, 1);
            if (on >= 1 &&
                dlb_vexact_verify((const uint8_t *)qb, qn, o, on, &ex) >= 0.5f)
                post_hit++;
        }

        snprintf(line, sizeof line,
                 "[dlb-live] gated=%u enq=%u flip=%u distilled=%u pending=%d "
                 "pre=%.4f post=%.4f\r\n",
                 g_dlb_gated - g0_gated, g_dlb_enq - g0_enq,
                 g_dlb_flip - g0_flip, g_dlb_distilled - g0_dist,
                 dlb_compound_pending(1),
                 (double)pre_hit / N, (double)post_hit / N);
        emit(line);
        return 0;
    }

    int seqlen = 32, rounds = 8;
    float lr = ST_LR;
    int loss_only = 0;

    /* B5 wire, stage 1: `baby region [gen]` (student_region_cmd above). No
     * _TK_HOSTED_LIBC_ guard: this file is the LLM tier, hosted only, built
     * without the kernel defines (LLM_CFLAGS in the boot Makefiles). */
    if (p[0]=='r' && p[1]=='e' && p[2]=='g' && p[3]=='i' && p[4]=='o' && p[5]=='n' &&
        (p[6]==0 || p[6]==' ' || p[6]=='\t')) {
        if (st_stop_refuses("region", emit)) return 0;
        return student_region_cmd(p + 6, emit);
    }

    /* `baby gate [0|1]` (research/b5-android-gate.md A1): the round gate of
     * student_region_task (r3_incontext.c). Android drives it from the JNI. */
    if (p[0]=='g' && p[1]=='a' && p[2]=='t' && p[3]=='e' &&
        (p[4]==0 || p[4]==' ' || p[4]=='\t')) {
        const char *q = p + 4;
        while (*q == ' ' || *q == '\t') q++;
        if (!pk_b5_gate_set || !pk_b5_gate_get) { emit("[baby] gate: not in this build\r\n"); return -1; }
        if (*q == '0' || *q == '1') pk_b5_gate_set(*q == '1');
        emit(pk_b5_gate_get() ? "[baby] gate: open\r\n" : "[baby] gate: closed\r\n");
        return 0;
    }

    /* ---- SS-3 (special-structure-mind.md §3.2/§8.4): same-tier merge cohort.
     * `student merge` / `baby merge` drives the REAL student-only weight merge
     * (st_merge_cohort) in-process: it builds a SAME-TIER peer, trains it on the
     * shared teacher fixture in a different order, then averages it into the
     * resident baby and prints the accepted-peer count + held-out loss before/
     * after. This is the student's OWN merge — it never calls gl_merge / touches
     * R3's rw[] ([baby-merge-isolation]). HONEST: averaging converges minds on a
     * SHARED objective; divergent-fact recovery is Path-W^2, out of scope. */
    if (p[0]=='m' && p[1]=='e' && p[2]=='r' && p[3]=='g' && p[4]=='e') {
        if (st_stop_refuses("merge", emit)) return 0;
        int sl = 24, rr = 40;
        int cn = cradle_corpus_len();
        st_split sp = st_held_split(cn, sl);
        int tw = sp.trainw, hw = sp.heldw, te = sp.train_end;

#ifndef ST_SHELL_MERGE_PLAIN
        /* research/brain-merge-e3-log.md: the old verb (below, the falsifier
         * -DST_SHELL_MERGE_PLAIN of tests/llm/run_shellmerge.sh) built the peer
         * from ANOTHER init (0x5151; g_student is STUDENT_SEED) and replaced the
         * live weights with the plain mean, no guard: held-out 3.09 -> 3.29 on
         * a trained resident. Now the peer is a copy of the resident (a shared
         * ancestor, the shape where the merge-e3 cert's plain mean held on 7/8
         * seeds) that learns the train windows at ST_LR in an order shifted by
         * half, and st_merge_guarded picks, on the held-out windows, the best
         * of the path points alpha 0..1 and TIES around the ancestor. alpha 0
         * is the resident itself, so the held-out loss cannot rise. LIMIT: the
         * pick is made on the same held-out windows the line reports, and the
         * DMN uses to decide its saves (not an independent test). */
        st_model peer, anc, scr;
        if (st_init_tier(&peer, STUDENT_SEED, g_student.tier) != ST_OK) {
            emit("[baby] merge: peer init OOM\r\n"); return -1;
        }
        if (st_init_tier(&anc, STUDENT_SEED, g_student.tier) != ST_OK) {
            st_free(&peer); emit("[baby] merge: ancestor init OOM\r\n"); return -1;
        }
        if (st_init_tier(&scr, STUDENT_SEED, g_student.tier) != ST_OK) {
            st_free(&peer); st_free(&anc); emit("[baby] merge: scratch init OOM\r\n"); return -1;
        }
        memcpy(peer.w, g_student.w, (size_t)g_student.n_params * sizeof(float));
        memcpy(anc.w,  g_student.w, (size_t)g_student.n_params * sizeof(float));
        uint8_t *hb = (uint8_t *)malloc((size_t)(hw > 0 ? hw : 1) * (size_t)sl);
        const uint8_t **val = (const uint8_t **)malloc((size_t)(hw > 0 ? hw : 1) * sizeof(*val));
        float *lg = (float *)malloc((size_t)sl * ST_VOCAB * sizeof(float));
        if (!hb || !val || !lg || hw < 1 || tw < 1) {
            free(hb); free(val); free(lg); st_free(&peer); st_free(&anc); st_free(&scr);
            emit("[baby] merge: no held-out windows or OOM\r\n"); return -1;
        }
        {
            uint8_t buf[ST_MAXSEQ];
            for (int r = 0; r < rr; r++)
                for (int w = 0; w < tw; w++) {
                    window(buf, ((w + tw / 2) % tw) * sl, sl);
                    ST_TRAIN_STEP(&peer, buf, sl, lg, ST_LR);
                }
        }
        for (int w = 0; w < hw; w++) {
            window(hb + (size_t)w * (size_t)sl, te + w * sl, sl);
            val[w] = hb + (size_t)w * (size_t)sl;
        }
        float pre = heldout_loss(&g_student, sl, te, hw);
        /* st_merge_guarded MUTATES g_student in place: the writer guard below */
        student_consol_abort();
        int pick = st_merge_guarded(&g_student, &peer, &anc, &scr, val, hw, sl, NULL);
        int acc = pick >= 0 ? 1 : pick;
        float post = heldout_loss(&g_student, sl, te, hw);
        free(hb); free(val); free(lg); st_free(&peer); st_free(&anc); st_free(&scr);
        snprintf(line, sizeof line,
                 "[baby] SS-3 cohort merge: tier=%d accepted_peers=%d pick=%d  "
                 "held-out loss %.4f -> %.4f nats\r\n",
                 g_student.tier, acc, pick, (double)pre, (double)post);
        emit(line);
        emit("[baby] (guarded: the peer is a copy of this student; averaging "
             "converges a SHARED objective; divergent-fact recovery is Path-W^2, "
             "out of scope — wave-41)\r\n");
        return acc >= 0 ? 0 : -1;
#else
        st_model peer;
        if (st_init_tier(&peer, 0x5151u, g_student.tier) != ST_OK) {
            emit("[baby] merge: peer init OOM\r\n"); return -1;
        }
        /* train the peer on the SAME fixture but rotated order (compatible
         * objective, different SGD path) — reuse the resident sleep loop. */
        sleep_rounds(&peer, sl, tw, rr, 2e-2f);   /* not ST_LR: no test reads it (B4 stage 2 left it) */

        float pre = heldout_loss(&g_student, sl, te, hw);
        size_t cap = st_blob_size(&peer);
        unsigned char *blob = (unsigned char *)malloc(cap);
        if (!blob) { st_free(&peer); emit("[baby] merge: blob OOM\r\n"); return -1; }
        long blen = st_save(&peer, blob, cap);
        const void *peers[1] = { blob };
        size_t lens[1] = { (size_t)blen };
        /* st_merge_cohort MUTATES g_student in place — drop any in-flight sliced
         * DMN batch so its cursor cannot resume onto post-merge weights
         * (cooperative-yield-plan.md §2.2 writer guard). */
        student_consol_abort();
        int acc = st_merge_cohort(&g_student, peers, lens, 1);
        float post = heldout_loss(&g_student, sl, te, hw);
        free(blob); st_free(&peer);

        snprintf(line, sizeof line,
                 "[baby] SS-3 cohort merge: tier=%d accepted_peers=%d  "
                 "held-out loss %.4f -> %.4f nats\r\n",
                 g_student.tier, acc, (double)pre, (double)post);
        emit(line);
        emit("[baby] (averaging converges a SHARED objective; divergent-fact "
             "recovery is Path-W^2, out of scope — wave-41)\r\n");
        return acc >= 0 ? 0 : -1;
#endif
    }

    /* ---- brain self-quantization, stage 1 (research/brain-quantization.md
     * §2). `student quant <8|4|2> <row|g32|tensor>`: fake-quantize a COPY of the
     * resident baby (st_quant_fake) and measure the held-out loss of both on the
     * SAME windows the DMN consolidate uses. The resident weights and the saved
     * blob are never touched — this only tells the brain what a smaller copy of
     * itself would cost. */
    if (p[0]=='q' && p[1]=='u' && p[2]=='a' && p[3]=='n' && p[4]=='t') {
        const char *q = p + 5;
        char *end = NULL;
        long bits = strtol(q, &end, 10);
        if (end == q) bits = 8;
        q = end;
        while (*q == ' ' || *q == '\t') q++;
        int gran = ST_QG_ROW;
        const char *gname = "row";
        if (q[0]=='g' && q[1]=='3' && q[2]=='2')      { gran = ST_QG_G32;    gname = "g32"; }
        else if (q[0]=='t' && q[1]=='e' && q[2]=='n') { gran = ST_QG_TENSOR; gname = "tensor"; }
        else if (*q && !(q[0]=='r' && q[1]=='o' && q[2]=='w')) {
            emit("[st-quant] usage: student quant <8|4|2> <row|g32|tensor>\r\n");
            return -1;
        }

        /* CONSOLE-VERB-STALL: the whole verb (the copy, the rounding and both
         * reads) under net_task, like the probes; the reads breathe */
        int on = probe_yield_begin();
        st_model qm;
        if (st_init_tier(&qm, 1, g_student.tier) != ST_OK) {
            probe_yield_end(on);
            emit("[st-quant] copy init OOM\r\n"); return -1;
        }
        size_t bq = 0;
        int rc = st_quant_fake(&g_student, &qm, (int)bits, gran, &bq);
        if (rc != ST_OK) {
            probe_yield_end(on);
            st_free(&qm);
            snprintf(line, sizeof line, "[st-quant] refused rc=%d (bits must be "
                     "8/4/2; a grown baby is not supported yet)\r\n", rc);
            emit(line);
            return -1;
        }
        int cn = cradle_corpus_len();
        st_split sp = st_held_split(cn, ST_DMN_SEQLEN);
        int hw = sp.heldw, te = sp.train_end;
        float f32 = heldout_loss_probe_on(&g_student, ST_DMN_SEQLEN, te, hw, on);
        float ql  = heldout_loss_probe_on(&qm, ST_DMN_SEQLEN, te, hw, on);
        probe_yield_end(on);
        snprintf(line, sizeof line,
                 "[st-quant] bits=%ld gran=%s fp32=%.4f q=%.4f delta=%+.4f "
                 "bytes_q=%lu bytes_fp32=%lu held=%dwin\r\n",
                 bits, gname, (double)f32, (double)ql, (double)(ql - f32),
                 (unsigned long)bq, (unsigned long)((size_t)g_student.n_params * 4u), hw);
        emit(line);
        st_free(&qm);
        return 0;
    }

    if (p[0] == 'l' && p[1] == 'o' && p[2] == 's' && p[3] == 's') {
        loss_only = 1;
    } else if (*p) {
        /* parse "<rounds> <lr> <seqlen>" (any prefix; missing fields keep
         * defaults). strtod/strtol stay on this host-libc side of the seam. */
        char *end = NULL;
        long r = strtol(p, &end, 10);
        if (end != p && r > 0) { rounds = (int)r; p = end; }
        while (*p == ' ' || *p == '\t') p++;
        if (*p) {
            double v = strtod(p, &end);
            if (end != p && v > 0.0) { lr = (float)v; p = end; }
            while (*p == ' ' || *p == '\t') p++;
            if (*p) {
                long s = strtol(p, &end, 10);
                if (end != p && s >= 2) seqlen = (int)s;
            }
        }
    }
    if (seqlen < 2) seqlen = 2;
    if (seqlen > ST_MAXSEQ) seqlen = ST_MAXSEQ;
    if (rounds > 64) rounds = 64;           /* keep the shell responsive */

    int corpus_n = cradle_corpus_len();
    st_split sp = st_held_split(corpus_n, seqlen);
    int trainw   = sp.trainw;
    int heldw    = sp.heldw;
    int train_end = trainw * seqlen;
    float chance = st_logf(256.0f);

    /* 0-12: under 3 windows the held windows wrap into the train bytes, so
     * "held-out loss" would score what the baby trains on. Say so, do not train. */
    if (!st_held_measurable(corpus_n, seqlen)) {
        snprintf(line, sizeof line,
                 "[baby] held-out UNMEASURABLE: corpus %dB is under 3 windows of "
                 "seqlen %d (held would wrap into train); not training\r\n",
                 corpus_n, seqlen);
        emit(line);
        return -1;
    }

    snprintf(line, sizeof line,
             "[baby] resident=%s  corpus=%dB seqlen=%d train=%dwin held=%dwin  "
             "chance=%.4f nats\r\n",
             g_loaded_from_disk ? "RESTORED" : "fresh",
             corpus_n, seqlen, trainw, heldw, (double)chance);
    emit(line);
    refused_say(emit);

    /* 0-12 step 3: say how much of the held set the baby also trains on */
    {
        int cn; const uint8_t *cc = cradle_corpus(&cn);
        st_held_report hr;
        /* CONSOLE-VERB-STALL: the two held-indep scans (no weights read) also
         * run under net_task, so it can cut in; nothing to breathe */
        int hon = probe_yield_begin();
        int hrc = st_held_check(cc, cn, seqlen, trainw, heldw, ST_HELD_K, &hr);
        probe_yield_end(hon);
        if (hrc >= 0)
            snprintf(line, sizeof line,
                     "[held-indep] shared=%d/%d held %d-byte runs also in train, "
                     "wrapped=%d%s\r\n", hr.shared, hr.held_kgrams, ST_HELD_K,
                     hr.wrapped, hr.shared ? " (the held loss partly measures memory)" : "");
        else
            snprintf(line, sizeof line,
                     "[held-indep] not checked (seqlen %d < %d)\r\n", seqlen, ST_HELD_K);
        emit(line);
        /* step 4: and against every corpus trained since boot (the record) */
        hon = probe_yield_begin();
        hrc = st_held_check_record(cc, cn, seqlen, trainw, heldw, &g_seen, ST_HELD_K, &hr);
        probe_yield_end(hon);
        if (hrc >= 0) {
            snprintf(line, sizeof line,
                     "[held-indep] seen=%d/%d held runs in what this baby trained since "
                     "boot (record %u runs; may over-count)%s\r\n", hr.shared,
                     hr.held_kgrams, (unsigned)g_seen.added,
                     g_loaded_from_disk ? " - weights RESTORED: earlier training not recorded" : "");
            emit(line);
        }
    }

    /* CONSOLE-VERB-STALL: the reads of `student` / `student loss` like the probes */
    float pre = heldout_loss_probe(&g_student, seqlen, train_end, heldw);
    snprintf(line, sizeof line, "[baby] held-out loss (before) = %.4f nats\r\n",
             (double)pre);
    emit(line);
    /* 0-12 step 4: the DMN saves only when this held loss improves (and picks
     * the EMA copy by it), so restored weights were chosen by the held set */
    if (g_loaded_from_disk) {
        snprintf(line, sizeof line,
                 "[held-indep] selected-by-held: the restored weights were saved "
                 "because this held loss improved - it is not an independent score\r\n");
        emit(line);
    }

    if (loss_only) {
        snprintf(line, sizeof line,
                 "[baby] (loss-only; no training, no save)\r\n");
        emit(line);
        return 0;
    }

    if (st_stop_refuses("train", emit)) return 0;
    snprintf(line, sizeof line,
             "[baby] distilling %d round(s) lr=%.4f from teacher fixture ...\r\n",
             rounds, (double)lr);
    emit(line);
    /* An explicit human retrain MUTATES g_student — drop any in-flight sliced
     * DMN batch so its cursor cannot resume onto these human-trained weights
     * (cooperative-yield-plan.md §2.2 writer guard). */
    student_consol_abort();
    sleep_rounds(&g_student, seqlen, trainw, rounds, lr);
    {
        int cn; const uint8_t *cc = cradle_corpus(&cn);
        student_seen_note(cc, cn, train_end);
    }

    float post = heldout_loss_probe(&g_student, seqlen, train_end, heldw);
    snprintf(line, sizeof line,
             "[baby] held-out loss (after)  = %.4f nats  (drop %.4f, %.1f%% of chance)\r\n",
             (double)post, (double)(pre - post),
             (double)(100.0f * (pre - post) / chance));
    emit(line);

    student_persist(emit);
    return 0;
}
