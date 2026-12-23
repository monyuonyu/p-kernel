/*
 *  student.h — the Cradle baby: a from-scratch, organism-native MoE student.
 *
 *  NS-1 (docs/architecture/20-architecture/native-student.md §A.2/§B.6, the FIRST HEARTBEAT):
 *  a THIRD network — NOT R3's rw[] (key->value single-token classifier), NOT
 *  the dtr sensor body (4ch->3class) — but a white-paper baby that LEARNS to
 *  predict the next RAW BYTE from a teacher (SmolLM2-135M, run via forward.c).
 *
 *  Decided architecture (native-student.md §A.2, the "born small" baby):
 *    - vocab     = 256 RAW BYTES          (mergeless tokenizer, no OOV; §A.5)
 *    - E         = 4 experts, top-k = 2   (MoE sparse firing; §A.1/§A.2)
 *    - d_model   = 128
 *    - n_layers  = 4
 *  Per layer: RMSNorm -> causal self-attention (residual) -> RMSNorm -> MoE
 *  SwiGLU FFN (residual). Final RMSNorm -> output projection -> 256 logits.
 *
 *  Honesty / scope:
 *    - Single node. NO distribution (NS-2), NO vocab growth, NO weight
 *      diffusion / merge (NS-2+). ONE frontier: does the baby LEARN.
 *    - It has its OWN libc-free forward AND its OWN libc-free, GRAD-CHECKED
 *      backward (it does NOT call dtr_train_batch — LM-4 V.0 rule: the slow
 *      layer is the baby's OWN weights). reused only the *math style*.
 *    - libc-light: <stdint.h>/<stddef.h> + a single host malloc/free for the
 *      weight/scratch arena; ALL transcendental math is self-contained here
 *      (one-math rule, wave-49: build -O1 -ffp-contract=off).
 *    - Attention is SINGLE-HEAD (head_dim == d_model). The doc lists heads as a
 *      later growth lever; NS-1 keeps one head so the analytic backward stays
 *      grad-checkable end-to-end. Honestly noted, not hidden.
 */
#ifndef PKERNEL_LLM_STUDENT_H
#define PKERNEL_LLM_STUDENT_H

/* NS-1 carries its own version (modver registry; compatibility.md): the
 * Cradle baby (organism-native MoE student) contract.
 *   v1 = the born-small baby (256-byte vocab, E=4 top-2, d=128, 4 layers) with
 *        its own libc-free grad-checked forward+backward. NO positional
 *        encoding, ST_MAXSEQ=64 context.
 *   v2 = SCALE-WALL rung C1 (scale_wall_design.md §8, [ctx-carry]): RoPE
 *        positional encoding + ST_MAXSEQ 64->256 (context CARRY — a fact told
 *        >=96 bytes back can be USED in the completion). This is a GENERATIONAL
 *        SUCCESSION, not an upgrade: RoPE is parameter-free and the window is a
 *        cache dim, so n_params/dims are UNCHANGED — a v1 blob would silently
 *        LOAD into a v2 (new-math) model and a v1 peer could merge into a v2
 *        cohort (cross-generation Path-W corruption, §9). NS_STUDENT_VER is
 *        therefore LOAD-BEARING: st_load / st_blob_tier_ok REFUSE across
 *        versions (the [gen-cohort-island] arm). Old babies are not translated
 *        — a v2 baby is REBORN and re-distilled (compat/evolution law). */
#define NS_STUDENT_VER  2

#include <stdint.h>
#include <stddef.h>

/* ---- the baby's decided dimensions (native-student.md §A.2) ----
 *
 * SS-2 (special-structure-mind.md §3.2): the four model dims D/DFF/L/E are now
 * TIER-SELECTABLE at runtime (S/M/L) instead of compile-time fixed. They live
 * in a const tier table (student.c) and are copied into st_model by st_init
 * from a tier byte. The DEFAULT tier is M, whose values are EXACTLY the legacy
 * NS-1/SS-1 dims below — so the M-tier model is BYTE-IDENTICAL to the pre-SS-2
 * baby ([m-identical] cert). V (byte vocab) and K_min stay FIXED across tiers.
 *
 * ST_DMODEL/ST_NLAYER/ST_NEXPERT/ST_DFF are KEPT as the M-tier (== legacy)
 * values so existing callers, the persistence header, and the SS-1 KMAX wiring
 * read the same numbers as before. The L-tier (max) values are ST_*_MAX, which
 * bound EVERY stack scratch array (the [no-vla] gate, §3.2): a scratch array is
 * NEVER sized by the runtime m->* value, always by the fixed ST_*_MAX.         */
#define ST_VOCAB    256   /* raw bytes — mergeless, OOV-free (FIXED all tiers) */
#define ST_DMODEL   128   /* == ST_D_M : the default (M) tier d_model           */
#define ST_NLAYER   4     /* == ST_L_M : the default (M) tier layer count       */
#define ST_NEXPERT  4     /* == ST_E_M : the default (M) tier expert count      */
#define ST_TOPK     2     /* K_min — the floor firing width (FIXED all tiers)   */
#define ST_DFF      256   /* == ST_DFF_M : default (M) per-expert SwiGLU hidden */
/* C1 (NS v2): the context window widens 64->256 so a conversational fact told
 * dozens of bytes back is INSIDE the window (the [ctx-carry] cert). It is a
 * cache/scratch dim ONLY (KV plane, attn scratch, forward cache) — it does NOT
 * change n_params or the o_* weight offsets, so the blob byte-layout is
 * unchanged (the succession is carried by NS_STUDENT_VER, not by size). Every
 * stack scratch bound to ST_MAXSEQ (aw[], ctxbuf[]) auto-tracks it; no VLA.   */
#define ST_MAXSEQ   256   /* training/eval context cap (FIXED all tiers; C1)    */

/* ---- the three tiers (SS-2, §3.2) ----
 * Discrete {D, DFF, L, E} dim-sets selected at st_init from a tier byte. NOT
 * arbitrary runtime dims (that re-opens VLAs + makes every node pair a merge-
 * island). M is EXACTLY today's baby. S is smaller (weak device), L larger
 * (strong device). K_min=ST_TOPK and V=ST_VOCAB are tier-invariant. The merge
 * cohort is the tier (SS-3): S averages with S, L with L — never across tiers. */
#define ST_TIER_S   0
#define ST_TIER_M   1     /* DEFAULT — byte-identical to the pre-SS-2 student   */
#define ST_TIER_L   2
#define ST_TIER_DEFAULT  ST_TIER_M
#define ST_NTIER    3

/* S tier — small (weak device): half the width, fewer experts/layers. */
#define ST_D_S      64
#define ST_DFF_S    128
#define ST_L_S      2
#define ST_E_S      2

/* M tier — EXACTLY today's dims (the running model; do NOT change). */
#define ST_D_M      ST_DMODEL   /* 128 */
#define ST_DFF_M    ST_DFF      /* 256 */
#define ST_L_M      ST_NLAYER   /* 4   */
#define ST_E_M      ST_NEXPERT  /* 4   */

/* L tier — large (strong device): wider, deeper, more experts. */
#define ST_D_L      256
#define ST_DFF_L    512
#define ST_L_L      6
#define ST_E_L      8

/* The MAX (== L-tier) values. EVERY stack scratch array sized by a dim binds to
 * these fixed constants ([no-vla]); the malloc'd arena/cache may size by the
 * runtime m->* (heap, bounded). _Static_assert (student.c) pins MAX == L tier. */
#define ST_D_MAX    ST_D_L
#define ST_DFF_MAX  ST_DFF_L
#define ST_L_MAX    ST_L_L
#define ST_E_MAX    ST_E_L

/* ---- adaptive top-K (SS-1, special-structure-mind.md §4) ----
 * Firing width is now a DETERMINISTIC function of (weights, bytes): an easy
 * token (one expert dominates the router gate -> big margin) fires K_min
 * experts; a hard/ambiguous token (flat gate -> small margin) widens toward
 * K_MAX = E. The hardness signal is the ROUTER MARGIN gate[top1]-gate[topj]
 * (the cheapest order-stable signal under -ffp-contract=off — no new
 * transcendental, so (weights,bytes) -> identical K on every target).
 *
 * [no-vla] DISCIPLINE: K is now a RUNTIME value, so every scratch array that
 * was sized by K is bound to the FIXED maximum ST_KMAX (= E). Never a VLA.   */
#define ST_KMIN     ST_TOPK     /* floor: always fire at least this many        */
/* SS-2: the FIXED scratch ceiling is the L-tier expert count (ST_E_MAX), so the
 * per-token K scratch is bound to a compile-time constant across ALL tiers (no
 * VLA). The RUNTIME widening ceiling is the model's own m->nexpert (<= ST_KMAX),
 * applied in router_pick — an easy token fires K_min, a hard one widens toward
 * the resident model's expert count, never past ST_KMAX.                       */
#define ST_KMAX     ST_E_MAX    /* ceiling: at most all L-tier experts (bounded) */
/* Margin threshold (in router-logit nats). While the gap from top1 to the
 * next candidate is BELOW this, the token is "ambiguous" and we admit that
 * expert. Larger THETA -> more tokens widen. A compile-time const so the
 * widening is one-math deterministic across targets (wave-49).
 *
 * 0.30 chosen by a THETA sweep on the NS-1 teacher fixture (run_ss1.sh): it
 * widens a measurable amount on hard tokens (mean firing width ~2.1, ambiguous
 * tokens -> up to K_MAX) WITHOUT regressing held-out loss vs fixed K=2 — the
 * [no-loss-regression] gate. Aggressive THETA (>=0.5) over-widens the tiny
 * baby during early training and DOES regress (honest: the win is small until
 * the baby is bigger; the MECHANISM is what ships here). A fixed-K=2 build is
 * recovered with -DST_K_THETA=0.0f (the router then never widens). */
#ifndef ST_K_THETA
#define ST_K_THETA  0.30f
#endif

/* Return codes. */
#define ST_OK      0
#define ST_E_OOM (-1)
#define ST_E_ARG (-2)
#define ST_E_BREATH (-3)  /* DMN-NETSTALL: a breath let another forward or a writer in */
/* DMN-NETSTALL (30-module/dmn-netstall.md, student.c above cache_get) */
extern volatile unsigned st_cache_epoch;
extern volatile unsigned st_breathe_gen;
extern int st_breathe_owner;
extern volatile int st_breath_broken;

/*
 *  The baby. All weights live in one contiguous arena (`w`) so the grad-check
 *  can perturb any scalar by index and the optimizer can step uniformly. The
 *  matching gradient arena (`g`) and Adam moments (`mu`,`vu`) are parallel.
 */
typedef struct {
    int   n_params;     /* total trainable scalars                          */
    float *w;           /* [n_params]  weights                              */
    float *g;           /* [n_params]  gradient accumulator                 */
    float *mu;          /* [n_params]  Adam 1st moment                      */
    float *vu;          /* [n_params]  Adam 2nd moment                      */
    int    adam_t;      /* Adam timestep                                    */

    /* ---- SS-2 runtime dims (set by st_init from a tier byte) ----
     * The forward/backward/router/adam loops + the o_* offsets read THESE
     * (runtime), never the legacy #defines. Every stack scratch array stays
     * bound to ST_*_MAX (fixed) so these runtime dims never produce a VLA.
     * tier is one of ST_TIER_S/M/L; M (default) reproduces the legacy dims
     * exactly (the [m-identical] cert). d<=ST_D_MAX, dff<=ST_DFF_MAX,
     * nlayer<=ST_L_MAX, nexpert<=ST_E_MAX (st_init enforces / clamps).        */
    int    tier;        /* ST_TIER_S / _M / _L                              */
    int    d;           /* d_model   (== ST_D_<tier>)                       */
    int    dff;         /* expert SwiGLU hidden (== ST_DFF_<tier>)          */
    int    nlayer;      /* layer count (== ST_L_<tier>)                     */
    int    nexpert;     /* expert count E (== ST_E_<tier>; K_MAX ceiling)   */

    /* offsets into w[] for each named weight family (set by st_init). */
    int o_embed;        /* [VOCAB][D]                                       */
    int o_attn_norm;    /* [L][D]                                           */
    int o_wq, o_wk, o_wv, o_wo;   /* each [L][D][D]                         */
    int o_ffn_norm;     /* [L][D]                                           */
    int o_router;       /* [L][E][D]                                        */
    int o_w1, o_w3;     /* each [L][E][DFF][D]  (SwiGLU gate/up)            */
    int o_w2;           /* [L][E][D][DFF]       (SwiGLU down)               */
    int o_out_norm;     /* [D]                                              */
    int o_out;          /* [VOCAB][D]  (untied output head)                 */

    /* ---- SS-4 function-preserving expert growth (ss4-function-preserving-
     * growth-plan.md §1.3) ----
     * Per-expert liveness mask, nexpert-sized, separate heap block (NOT in the
     * weight arena — it is not a trainable scalar). 1 = a real, selectable
     * expert; 0 = a DEAD (grown-but-not-resurrected) expert whose effective
     * router logit is forced to -inf in router_pick so it is PROVABLY never in
     * the chosen top-K set, for EVERY input. The DEAD expert's router row + W2
     * are also zeroed (defense-in-depth), but the alive mask is THE load-bearing
     * exactness mechanism (a 0 logit alone can still be admitted by the
     * margin-widening router). When `alive` is NULL (the default for every
     * pre-SS-4 / never-grown model) router selection is BYTE-IDENTICAL to the
     * pre-SS-4 path (the all-alive case) — the [grow-noop-identity] gate. */
    int8_t *alive;      /* [nexpert] liveness mask, or NULL == all-alive     */

    /* forward activation cache (sized for MAXSEQ; reused per backward). */
    void *cache;        /* opaque st_cache *                                */
    void *mem;          /* the single malloc'd arena base (st_free frees)   */
} st_model;

/* Allocate + LCG-seed all weights (small-random embed/out, He-ish linears,
 * RMSNorm gains = 1). 0 on success. This is the DEFAULT-tier (M) entry point:
 * st_init(m,seed) == st_init_tier(m,seed,ST_TIER_DEFAULT), so every existing
 * caller (boot/birth/chat) keeps the byte-identical M baby — 0.9.x behaviour is
 * unchanged. */
int  st_init(st_model *m, uint32_t seed);

/* SS-2: tier-selectable init. `tier` is ST_TIER_S / _M / _L; an out-of-range
 * tier clamps to ST_TIER_DEFAULT (fail-safe, never undersizes the arena). The
 * model's d/dff/nlayer/nexpert are set from the const tier table; n_params and
 * the o_* offsets are computed from THOSE runtime dims. The same LCG seed +
 * same tier reproduces the same weights deterministically. Returns 0 / ST_E_*. */
int  st_init_tier(st_model *m, uint32_t seed, int tier);
void st_free(st_model *m);

/* Forward a sequence of `n` raw bytes (each 0..255). Writes per-position
 * next-byte logits into logits[n*VOCAB] (row t = logits after byte t).
 * Caches activations for a subsequent st_backward. Returns 0/negative. */
int  st_forward(st_model *m, const uint8_t *bytes, int n, float *logits);

/* Mean next-byte cross-entropy loss over a sequence (predict byte t+1 from
 * prefix 0..t). Pure forward, NO cache mutation needed for eval. Returns loss
 * in nats; writes the per-call token count to *n_pred if non-NULL. */
float st_eval_loss(st_model *m, const uint8_t *bytes, int n, int *n_pred);

/* C1 [ctx-carry] hook: mean next-byte CE (nats) over ONLY the target bytes at
 * positions [t0, t1) — i.e. predicting bytes[t] from the prefix 0..t-1, for t
 * in [t0,t1). Pure forward (one st_forward, reads the softmax cache). Lets the
 * cert score just the ANSWER span so the A(d) metric measures whether a DISTANT
 * in-context fact is used, not global fluency. t0>=1 (position 0 predicts from
 * nothing). Returns the mean CE over the span, 0 if the span is empty/invalid.
 * Also writes an FNV-1a of the answer-position logit ROWS into *row_fnv (if
 * non-NULL) so the cert can prove the answer logits DO/ DO-NOT depend on a
 * distant byte (the window mechanism proof — order-stable, libc-free). */
float st_span_ce(st_model *m, const uint8_t *bytes, int n, int t0, int t1,
                 uint64_t *row_fnv);

/* ---- generation (step ⑥, the chat mouth) ----
 * Feed `prompt` (n_prompt raw bytes) as context, then autoregressively sample
 * up to max_gen next bytes into out[] (byte-level, 256 vocab, OOV-free). temp
 * + top_k sampling with a seeded, libc-free xorshift RNG (reproducible; built
 * -O1 -ffp-contract=off). temp<=0 is greedy. The running context is CAPPED at
 * ST_MAXSEQ and max_gen is clamped to an internal ~96-byte cap (bounded/fast).
 * `out` must have room for max_gen bytes. Returns the count produced, or a
 * negative ST_E_* on bad args / OOM. */
int  st_generate(st_model *m, const uint8_t *prompt, int n_prompt,
                 uint8_t *out, int max_gen, float temp, int top_k, uint64_t seed);

/* Streaming variant: identical sampling, but each produced byte is also handed
 * to emit(ctx, byte) AS IT IS GENERATED, so the caller can flush it
 * progressively (the slow baby's reply appears as it thinks). `out` still
 * receives the full sequence. emit may be NULL (== st_generate). */
int  st_generate_stream(st_model *m, const uint8_t *prompt, int n_prompt,
                        uint8_t *out, int max_gen, float temp, int top_k,
                        uint64_t seed, void (*emit)(void *, int), void *ctx);

/* Accumulate the gradient of the mean next-byte cross-entropy of `bytes`
 * (length n) into m->g (which the caller zeroed). Must follow an st_forward on
 * the SAME bytes. Returns the loss it differentiated. */
float st_backward(st_model *m, const uint8_t *bytes, int n);

/* One Adam step using the accumulated m->g, then zero m->g. */
void st_adam_step(st_model *m, float lr);
/* DNS-ADAM: the same step in chunks; the breath owner breathes between them and
 * stops (returns 0, st_breath_broken = 1) when a writer came in. 1 = all stepped. */
#ifndef ST_ADAM_CHUNK
#define ST_ADAM_CHUNK 65536
#endif
int  st_adam_step_breathing(st_model *m, float lr);

/* Zero the gradient accumulator. */
void st_zero_grad(st_model *m);

/* One training pass: zero_grad, forward, backward, adam on `bytes` (length n),
 * logits = caller scratch [n * ST_VOCAB]. backward reads the cache the forward
 * just left in m, so on the hosted x86_64 build (which may switch tasks at any
 * instruction) the four calls are ONE no-switch region (pk_nosw.h): another
 * task's forward on m in between would replace that cache. Elsewhere the region
 * macros are empty and this is the same four calls as before. */
#include "../include/pk_nosw.h"

/* The rate the student learns at (the DMN, the `student` verb, both cradle
 * certs, the B1 held-text cert and b2_curve). 1e-3 with Adam's eps 1e-8 since
 * stage 3 of research/b4-numerics.md was green (b4-step3-result.md: H1-H3 8/8
 * on seeds 73-76). -DST_LR=3e-3f -DST_ADAM_EPS=0.015625f builds stage 1, the
 * old default. */
#ifndef ST_LR
#define ST_LR 1e-3f
#endif
#define ST_TRAIN_STEP(m, bytes, n, logits, lr) do {                           \
        PK_NOSW_ENTER();                                                      \
        st_zero_grad(m);                                                      \
        st_forward((m), (bytes), (n), (logits));                              \
        st_backward((m), (bytes), (n));                                       \
        st_adam_step((m), (lr));                                              \
        PK_NOSW_LEAVE();                                                      \
    } while (0)

/* Grad-check: analytic gradient (one forward+backward on `bytes`) vs central
 * finite differences over a strided spread of every weight family. Returns the
 * max relative error. (`stride` picks the spread; eps the FD step.) */
float st_grad_check(st_model *m, const uint8_t *bytes, int n, int stride, float eps);

/* ---- persistence (pure serialization; file IO lives a tier up) ---- */

/* Exact byte size of a saved student for THIS build (header + w + Adam
 * moments + timestep). Use to size the durable buffer. */
size_t st_blob_size(const st_model *m);

/* Serialize the trainable state (w + mu + vu + adam_t) into buf[cap].
 * Returns bytes written, or negative (ST_E_ARG) when cap is too small. */
long st_save(const st_model *m, void *buf, size_t cap);

/* Load a saved blob into m (already st_init'd to the SAME build — st_load
 * reuses its arena). Verifies magic/version/dims; refuses any mismatch, and a
 * NaN or Inf in w, mu or vu. m is unchanged on a refusal.
 * Returns ST_OK on success, negative on reject. */
int  st_load(st_model *m, const void *buf, size_t len);

/* ---- SS-3 same-tier merge cohorts (special-structure-mind.md §3.2, §8.4) ----
 *
 * The student is NEVER folded into R3's fleet crown (gl_merge of rw[]); it has
 * its OWN, isolated, student-only weight merge so heterogeneous tiers can never
 * threaten the R3 collective ([baby-merge-isolation]). The merge cohort is the
 * TIER: S averages with S, M with M, L with L — a cross-tier blob is REFUSED by
 * construction (an honest island; the only cross-tier bridge is distillation,
 * out of scope here).
 *
 * st_blob_tier_ok: return 1 iff `buf` is a well-formed student blob whose
 * tier/dims/n_params/vocab EXACTLY match the resident model `m` (the SAME fail-
 * closed predicate st_load uses, factored out so the merge can REFUSE a peer
 * blob WITHOUT mutating m). 0 (refused) on any mismatch/short buffer. Pure
 * read; does not touch m. */
int  st_blob_tier_ok(const st_model *m, const void *buf, size_t len);
/* the tier a blob's header (its first 40 bytes) names, or -1 (not a blob of
 * this build): what to st_init_tier before st_load. */
int  st_blob_tier(const void *buf, size_t len);

/* st_merge_cohort: average the WEIGHTS (w[]) of `into` with `count` SAME-TIER
 * peer student blobs, folding the plain (uniform) mean back into into->w[]. The
 * resident model `into` is itself a cohort member: the mean is over {into} U the
 * accepted peers, so a single-peer merge is the 2-way average (into + peer)/2.
 *
 * HONESTY (Path-W, memory moment_2026_06_12_wave41_one_mind): naive weight-
 * averaging is the MECHANISM, and it CONVERGES two minds toward a SHARED /
 * compatible objective. It is LOSSY for two minds that learned DIFFERENT facts
 * (one fact survives, one decays toward chance) — union-replay / Fisher recovery
 * of divergent facts is Path-W² and OUT OF SCOPE here. This merges weights, not
 * memories.
 *
 * Determinism / one-math (wave-49): the reduction is a fixed CANONICAL order
 * (into first, then peers in ASCENDING index), a plain sum then a single divide
 * by the accepted count — no reassociated sums, no new transcendental, no libc
 * math. So merge(A,B) is byte-identical to merge(B,A) up to the accepted-set
 * being the same set, and the result is identical across arches under
 * -O1 -ffp-contract=off.
 *
 * Tier guard (islands by construction): each peer blob is checked with
 * st_blob_tier_ok BEFORE it is summed; a peer of a DIFFERENT tier/shape is
 * SILENTLY SKIPPED (not coerced) — never mixed in. If NO peer is accepted the
 * model is left BYTE-UNCHANGED (the [ss3-cohort-island] guarantee). The Adam
 * moments mu[]/vu[] are RESET to 0 and adam_t to 0 after a successful merge
 * (averaging foreign optimizer state is meaningless; the merged model resumes
 * Adam fresh — the standard FedAvg choice, honestly noted).
 *
 * Finite guard (research/b5-region-rounds.md G4): a peer with a NaN or Inf in
 * its w[] is skipped like a peer of another tier. If `into` is not finite, or a
 * sum overflows, nothing is merged: returns 0, model BYTE-UNCHANGED. The peers'
 * Adam moments are not read, so they are not checked. count > ST_COHORT_MAX is
 * ST_E_ARG. A finite merge is bit for bit what it was.
 *
 * peer_blobs[i] / peer_lens[i] describe peer i's serialized st_save() blob.
 * It MUST NOT call gl_merge/gl_merge_w and MUST NOT touch R3's rw[]
 * (the [baby-merge-isolation] tripwire). Returns the number of peers ACCEPTED
 * (0..count), or negative ST_E_ARG on bad args. */
#define ST_COHORT_MAX 64
int  st_merge_cohort(st_model *into,
                     const void *const *peer_blobs, const size_t *peer_lens,
                     int count);

/* st_round_merge (B5, research/b5-region-rounds.md): one round's average. gens[k]
 * is the generation peer k started its round from (the blob has no field for
 * it, the caller carries it). Only peers of generation `gen` go to
 * st_merge_cohort; none accepted leaves the model BYTE-UNCHANGED, as do its
 * finite checks. Returns the peers accepted, or negative ST_E_*.             */
int  st_round_merge(st_model *into, uint32_t gen,
                    const void *const *peer_blobs, const size_t *peer_lens,
                    const uint32_t *gens, int count);

/* st_fisher_diag (research/ss3-merge.md §2): the true diagonal Fisher of m
 * (Matena & Raffel arXiv:2111.09832 eq. 2) over nw windows of seqlen bytes:
 * for each window, st_forward, a label per position SAMPLED from m's own
 * prediction (xorshift64* from `seed`, st_expf; never the next byte), the
 * one-hot into st_backward_soft, g^2 added in double. F[n_params] gets the sum
 * (float). w, mu, vu and adam_t are not changed; g is zero afterwards. The
 * same (m, windows, seed) gives the same bytes. Returns ST_OK, ST_E_ARG (NULL,
 * nw < 1, seqlen outside [2, ST_MAXSEQ]) or ST_E_OOM. Hosted only.
 *
 * st_merge_fisher: the Fisher-weighted average (eq. 4, lambda equal) of
 * {into} U the accepted peers: w_i = sum F_ki w_ki / sum F_ki in double, the
 * sums own first then peers ascending (merge(A, {B}) and merge(B, {A}) are the
 * same bytes). A weight whose F is 0 in every member is st_merge_cohort's
 * plain mean, to the byte. f_self is into's F, peer_f[k] peer k's. A peer is
 * skipped as in st_merge_cohort (tier, a non-finite w) and when its F is NULL,
 * not finite or negative; an own F like that, or into not finite, merges
 * nothing (returns 0). No peer accepted leaves into BYTE-UNCHANGED. Adam
 * restarted. Returns the peers accepted, ST_E_ARG on bad args. Cert-only
 * negatives: -DSS3M_NC_FLAT (every F ignored = st_merge_cohort),
 * -DSS3M_NC_SWAP (each member weighted by the next member's F). Hosted only. */
#define ST_FISHER_NW 32   /* the windows a member's Fisher reads (design §2) */
int  st_fisher_diag(st_model *m, const uint8_t *const *wins, int nw, int seqlen,
                    uint64_t seed, float *F);
int  st_merge_fisher(st_model *into, const float *f_self,
                     const void *const *peer_blobs, const size_t *peer_lens,
                     const float *const *peer_f, int count);

/* st_merge_trimmed (B5 step 5, research/b5-step5-design.md): like
 * st_merge_cohort (the same tier, finite and overflow checks, Adam restarted)
 * but each weight is the coordinate-wise trimmed mean of {into} U the accepted
 * peers: drop the t lowest and t highest values, average the rest (Yin et al.,
 * arXiv:1803.01498). Order independent to the byte (a total order with -0
 * before +0, the middle summed ascending). Fewer than 2t+2 members after the
 * checks is a refusal: returns 0, model BYTE-UNCHANGED (never the mean).
 * t < 1 or count > ST_COHORT_MAX is ST_E_ARG. Returns the peers accepted.
 * Hosted only (student.c is not in the bare-metal builds).
 * st_round_trimmed: the same with st_round_merge's generation filter.        */
int  st_merge_trimmed(st_model *into, const void *const *peer_blobs,
                      const size_t *peer_lens, int count, int t);
int  st_round_trimmed(st_model *into, uint32_t gen,
                      const void *const *peer_blobs, const size_t *peer_lens,
                      const uint32_t *gens, int count, int t);

/* st_merge_trust (B5 step 6, research/b5-step6-design.md): own-anchored trust
 * in the form of FLTrust (Cao et al., arXiv:2012.13995 v3, eqs 2-5). prev is
 * this node's model of the previous round (same tier, else ST_E_ARG). With
 * g0 = into - prev and gj = peer_j - prev: TS_j = ReLU(cos(gj, g0)), gj scaled
 * to |g0|, into = prev + sum TS_j gj' / sum TS_j (g0 itself not in the sum).
 * Sums in double, the peers in the order of their weight bytes (any order of
 * peer_blobs gives the same bytes). Peers pass the tier and finite checks of
 * st_merge_cohort. Refused (returns 0, into BYTE-UNCHANGED, never the own
 * model alone): no peer accepted, into or prev not finite, |g0| = 0, every TS
 * 0, or a result not finite. Adam restarted. ts_out[k] (may be NULL) gets
 * peer k's TS (0 when not accepted). Returns the peers accepted. Hosted only. */
int  st_merge_trust(st_model *into, const st_model *prev,
                    const void *const *peer_blobs, const size_t *peer_lens,
                    int count, float *ts_out);

/* st_merge_trust_prev (B5 step 7, research/b5-step7-design.md): st_merge_trust
 * with peer_prev[k] = the blob peer k sent the previous round, as the receiver
 * kept it (peer_prev_lens[k] its length; the array or an entry may be NULL).
 * With it TS_k = ReLU(cos(peer_k - peer_prev_k, g0)); the merge still moves
 * toward peer_k (gj = peer_k - prev scaled to |g0|). A NULL entry, or one of
 * another tier or not finite, is step 6's TS (from gj): peer_prev NULL gives
 * st_merge_trust's bytes. Hosted only. */
int  st_merge_trust_prev(st_model *into, const st_model *prev,
                         const void *const *peer_blobs, const size_t *peer_lens,
                         const void *const *peer_prev, const size_t *peer_prev_lens,
                         int count, float *ts_out);

/* st_merge_trust_echo (B5 step 8, research/b5-step8-design.md):
 * st_merge_trust_prev, and a peer whose destination gj = peer_k - prev has
 * c_k = cos(gj, g0) >= ST_ECHO_TAU gets TS 0: an echo of the receiver's own
 * update (the mimic of Karimireddy et al. arXiv:2006.09365 §3.2 turned on the
 * receiver itself). c_k is always measured on gj, with or without peer_prev.
 * Every peer an echo (every TS 0) is a refusal (0, into BYTE-UNCHANGED). With
 * no echo the bytes are st_merge_trust_prev's. c_out[k] (may be NULL) gets
 * c_k (-2 when not accepted). -DB5S8_NO_ECHO: no cut (step 7, NC1);
 * -DB5S8_TAU_LOW: tau 0.1 (NC2). Hosted only. */
#if defined(B5S8_TAU_LOW)
#define ST_ECHO_TAU 0.1
#else
#define ST_ECHO_TAU 0.9
#endif
int  st_merge_trust_echo(st_model *into, const st_model *prev,
                         const void *const *peer_blobs, const size_t *peer_lens,
                         const void *const *peer_prev, const size_t *peer_prev_lens,
                         int count, float *ts_out, float *c_out);

/* st_merge_trust_group (B5 step 10, research/b5-step10-design.md):
 * st_merge_trust_echo, and then one voice per group of same-direction peers:
 * among the peers still trusted (TS > 0 after the echo cut), a and b with
 * cos(g_a, g_b) >= ST_GROUP_TAU (g = peer - prev, the destinations) are
 * joined, transitively; in each group only the member with the smallest |g|
 * (the one nearest to the receiver; equal |g|: the first in weight-byte
 * order) keeps its TS, the others get TS 0. With no group the bytes are
 * st_merge_trust_echo's. -DB5S10_GROUP_FAR: the largest |g| is kept (NC1);
 * -DB5S10_TG_LOW: tau 0.5 (NC2). Hosted only. */
#if defined(B5S10_TG_LOW)
#define ST_GROUP_TAU 0.5
#else
#define ST_GROUP_TAU 0.95
#endif
int  st_merge_trust_group(st_model *into, const st_model *prev,
                          const void *const *peer_blobs, const size_t *peer_lens,
                          const void *const *peer_prev, const size_t *peer_prev_lens,
                          int count, float *ts_out, float *c_out);

/* st_round_adopt (B5 step 2, research/b5-step2.md): the round's average is
 * made in a copy `cand`; it replaces `live` (w, mu, vu, adam_t) only if cand
 * is finite and its mean loss over the non-overlapping `seq` windows of
 * bytes[0..n) is lower than live's. Otherwise live is BYTE-UNCHANGED.
 * Returns 1 adopted, 0 kept, or ST_E_ARG (NULL, other tier, no window).
 * *live_loss / *cand_loss (may be NULL) get the two losses (cand's is +Inf
 * when it was not finite).                                                   */
int  st_round_adopt(st_model *live, st_model *cand, const uint8_t *bytes,
                    int n, int seq, float *live_loss, float *cand_loss);

/* st_round_outer (B5 step 11, research/b5-outer.md §2): the round's merge
 * `cand` read as an outer gradient d = anchor - cand (anchor = the node's live
 * w at the start of the round) with Nesterov momentum (DiLoCo, arXiv:2311.08105
 * v3 Alg. 1 and Sec. 3.1). Per element, in double, stored as float:
 *   mom = mu*mom + d;  cand.w = anchor - lr*(d + mu*mom).
 * lr 1, mu 0 is the plain merge. Only cand->w and mom are written; Adam's
 * moments are not touched. Returns 1 done; 0 refused (a non-finite input or
 * result: cand and mom BYTE-UNCHANGED); ST_E_ARG (NULL, lr outside (0, 2],
 * mu outside [0, 1)). Not wired into st_region_round: it goes there only
 * when the product rule P of the design holds. Hosted only.               */
#define ST_OUTER_LR 0.7f
#define ST_OUTER_MU 0.9f
int  st_round_outer(st_model *cand, const float *anchor, float *mom, float lr, float mu);

/* st_shard_start (B5 step 12, research/b5-shard.md §3): the first window of
 * member `rank` of a round of `n` members over `windows` windows, so that the
 * members learn different parts of a corpus: floor(rank*windows/n), in 64-bit
 * (no overflow for windows up to INT_MAX). ST_E_ARG when n < 1, n >
 * ST_SHARD_MAX (7 peers and self), rank outside [0, n) or windows < n.
 * Not called by the product (rule P of the design). Hosted only.          */
#define ST_SHARD_MAX 8
int  st_shard_start(int rank, int n, int windows);

/* st_region_round (B5 wire, stage 1, research/b5-wire.md): one round of the
 * resident student with its region. A peer's blob is an envelope of ST_RG_HDR
 * bytes (magic ST_RG_MAGIC, the round's generation, the st_save length, 0)
 * and then the st_save bytes (st_rg_wrap). For each member other than `self`
 * the blob comes from fetch() (the transport, gl_student_fetch in the node);
 * a failed fetch, another magic, a length that does not match, or another
 * generation is not counted. The peers that are left go to st_round_trimmed
 * (t = 1) on a copy of live; a refusal there (fewer than 4 with live) leaves
 * live BYTE-UNCHANGED, never the mean. The copy replaces live only through
 * st_round_adopt on bytes[0..n) (the node's held windows). Returns 1 adopted,
 * 0 kept or refused, ST_E_ARG. rep (may be NULL): members counts self, same_gen
 * counts self, accepted the peers st_round_trimmed took. Falsifiers:
 * -DB5W_NC_MEAN (st_round_merge instead), -DB5W_NC_NO_GATE (every candidate
 * replaces live), -DB5W_NC_NO_GEN (the generation is not read). Hosted only.
 * Stage 2 (research/b5-wire2.md §2 5, 6): the members are de-duplicated and
 * put in id order (st_rg_peers, rep->members counts them once); a round
 * fetches at most ST_RG_PEERS_MAX peers, from gen * ST_RG_PEERS_MAX round the
 * list (st_rg_pick); every peer buffer is had before the first fetch and one
 * that is not refuses the whole round (live byte-unchanged). Falsifiers
 * -DB5W_NC_NO_LEN (the envelope's length not checked), -DB5W_NC_NO_DEDUP,
 * -DB5W_NC_NO_CAP. st_rg_test_fail_alloc(nth): the next round's nth peer
 * buffer fails (one-shot, the unit's W10).                                   */
#define ST_RG_MAGIC 0x31475242u   /* "BRG1" little-endian */
#define ST_RG_PEERS_MAX 7
#define ST_RG_HDR   16
typedef int (*st_rg_fetch_fn)(void *ctx, uint16_t node, void *out, size_t cap);
typedef struct {
    int   members, fetched, same_gen, accepted, adopted;
    float held_live, held_cand;   /* the gate's two losses (0 when no gate ran) */
} st_rg_report;
size_t st_rg_cap(const st_model *m);
long   st_rg_wrap(const st_model *m, uint32_t gen, void *buf, size_t cap);
int    st_region_round(st_model *live, uint32_t gen, uint16_t self,
                       const uint16_t *members, int count,
                       st_rg_fetch_fn fetch, void *ctx,
                       const uint8_t *bytes, int n, int seq, st_rg_report *rep);
int    st_rg_peers(const uint16_t *members, int count, uint16_t self, uint16_t *out);
int    st_rg_pick(const uint16_t *peers, int m, uint32_t gen, uint16_t *out);
void   st_rg_test_fail_alloc(int nth);
void   st_rg_test_fail_grow(void);   /* B5 q8 4: the next round's first BRG1 buffer can not grow (one-shot) */
size_t st_rg_test_bytes(void);   /* research/b5-recv-mem.md Q5: the last round's peak bytes */
/* B5 q8 2 (research/b5-recv-mem.md §2): a round keeps of each peer the blob
 * header and w (st_rg_w_size), all the merge reads, and fetches into one
 * buffer of at most ST_RG_FETCH_MAX: publish refuses a copy of more than
 * GL_ST_MAXCHUNK (8192) chunks of 4096 B, so a longer one can not arrive.
 * Falsifier -DB5R_NC_FULL_PEER: each peer buffer the whole blob again (Q5). */
#define ST_RG_FETCH_MAX (8192u * 4096u + ST_RG_HDR)
size_t st_rg_w_size(const st_model *m);
/* B5 q8 (research/b5-q8-copy.md): the region copy as int8 rows. st_rg_wrap_q8
 * writes the envelope with magic ST_RG_MAGIC2 ("BRG2") and a payload of the
 * ST_BLOB_HDR, each st_quant_fake matrix row by row (an fp32 scale = absmax /
 * 127, then the row as int8, round half away from zero, clamp -128..127), the
 * fp32 remainder (the norms and the router) in w order, and adam_t; no Adam
 * moments. Opened (st_rg_q8_open) it is the st_save bytes of a model whose w
 * is st_quant_fake(8, ST_QG_ROW) byte for byte, mu = vu = 0 (Q0).
 * st_region_round reads BRG1 and BRG2 alike (a swarm in the middle of the
 * change); an old receiver does not count BRG2 (one merge partner less).
 * st_rg_q8_cap: the envelope + payload size (M 0.27 x its w). A model with a
 * weight that is not finite is not wrapped (ST_E_ARG). Falsifier (cert only)
 * -DB5Q_NC_INT2T: the copy is the int2 per-tensor grid in the same rows.     */
#define ST_RG_MAGIC2 0x32475242u  /* "BRG2" little-endian */
size_t st_rg_q8_cap(const st_model *m);
long   st_rg_wrap_q8(const st_model *m, uint32_t gen, void *buf, size_t cap);
long   st_rg_q8_open(const st_model *live, const void *q, size_t n, void *out, size_t cap);
/* B5 D6b (research/b5-m-round.md §10): the round's members are every narrow
 * peer (id < 64, a bit each) the region held at least once from the head of the
 * gen to the merge's start, not only the view at the start (a loaded box's RTT
 * crosses tau 50 ms and back). st_rg_latch_see ORs `now` into the latch of
 * `gen` (another gen clears it first); st_rg_latch_union is now | the marks of
 * `gen` (another gen: now only). A peer that left for good is dropped by its
 * fetch (gave up), as before. Falsifier -DB5W_NC_NO_LATCH: the union is now
 * only (the D4 form; W14 red). A zeroed latch is empty.                       */
typedef struct { uint32_t gen; int set; uint64_t seen; } st_rg_latch;
void     st_rg_latch_see(st_rg_latch *l, uint32_t gen, uint64_t now);
uint64_t st_rg_latch_union(const st_rg_latch *l, uint32_t gen, uint64_t now);

/* ---- brain self-quantization, stage 1 (research/brain-quantization.md §2) ----
 *
 * st_quant_fake: "fake-quantize" the MATRICES of `src` into `dst` — symmetric
 * absmax round-to-nearest (RTN) to `bits` in {8,4,2}, then IMMEDIATELY dequantize
 * back to fp32, so dst runs the unchanged fp32 forward but carries exactly the
 * values an int<bits> copy would hold. Per group: s = absmax/qmax (qmax =
 * 2^(bits-1)-1), q = clamp(round(w/s), -qmax-1, qmax), w_hat = q*s. So every
 * element obeys |w - w_hat| <= s/2 (the [st-quant] cert's gate C).
 *
 * Quantized: embed, wq/wk/wv/wo, w1/w3/w2, out (99.8% of the M baby). Kept fp32
 * (copied verbatim): the RMSNorm gains and the router (tiny, and the router's
 * top-K margin is what widens firing — rounding it changes WHICH experts fire).
 * `gran`: ST_QG_ROW (one scale per output row — mv() is [out][in] row-major),
 * ST_QG_G32 (one per 32 contiguous inputs of a row), ST_QG_TENSOR (one per 2-D
 * matrix, per layer/expert).
 *
 * dst must be st_init_tier'd to the SAME tier/n_params as src (else ST_E_ARG);
 * its w[] is overwritten, its Adam moments are zeroed, src is NOT touched. If
 * src carries an SS-4 alive mask it is copied. Rounding is own code (no libc
 * math, one-math under -O1 -ffp-contract=off). Returns ST_OK / ST_E_*; writes
 * the packed size an int<bits> blob of w would need (int payload + one fp32
 * scale per group + the fp32 remainder) to *bytes_q if non-NULL.
 *
 * Negative controls (cert only): -DST_QUANT_NOOP copies w unchanged;
 * -DST_QUANT_BADSCALE uses s/4 (clips). Neither is ever a shipped build.     */
#define ST_QG_ROW     0
#define ST_QG_G32     1
#define ST_QG_TENSOR  2
int  st_quant_fake(const st_model *src, st_model *dst, int bits, int gran,
                   size_t *bytes_q);

/* ---- brain self-quantization, stage 2: GPTQ (research/brain-quant-gptq.md) ----
 * st_quant_gptq: the st_quant_fake ST_QG_ROW grid (row scale = absmax of the
 * ORIGINAL row / qmax), but each matrix is rounded column by column and the
 * rounding error of a column is spread over the columns not yet rounded
 * (Frantar et al., arXiv:2210.17323, Algorithm 1), with H = sum x x^T of the
 * matrix's inputs over a forward of `calib` (ncalib bytes, windows of `seq`),
 * lambda = 1% of the mean diagonal. Experts: H over the positions routed to
 * them (none -> plain RTN). embed is RTN (a lookup, not a product).
 * Stage 3 (research/brain-quant-gptq-seq.md): H is re-collected before each
 * stage from the forward of the copy being built (embed and the earlier stages
 * already quantized): per layer qkv -> wo -> w1,w3 -> w2, then out. Variants:
 * -DST_GPTQ_NOSEQ (stage 2: every H from src's fp32 forward),
 * -DST_GPTQ_BLOCKSEQ (one stage per layer, the paper's §5 form).
 * Same contract as st_quant_fake otherwise. Controls (cert only):
 * -DST_GPTQ_NOCOMP no error feedback; -DST_GPTQ_WRONG_H wo with a_in's H.
 * st_quant_layer_obj: sum over those matrices (embed excluded) of
 * ||W x - Wq x||^2 over the inputs of src's forward of calib (the objective
 * GPTQ minimizes). Negative on error.                                        */
int    st_quant_gptq(const st_model *src, st_model *dst, int bits,
                     const uint8_t *calib, int ncalib, int seq, size_t *bytes_q);
double st_quant_layer_obj(const st_model *src, const st_model *q,
                          const uint8_t *calib, int ncalib, int seq);
/* st_quant_gptq_mix (stage 4, research/brain-quant-embed.md): st_quant_gptq
 * with embed at bits_embed (RTN, ST_QG_ROW; 0 = kept fp32) and out at bits_out
 * (GPTQ), every other matrix at bits; H is collected through the embed as it
 * is held. bits, bits_out in {8,4,2}, bits_embed in {8,4,2,0}. With all three
 * equal it is byte-identical to st_quant_gptq. Controls (cert only):
 * -DST_QMIX_SWAP (embed and out bits swapped), -DST_QMIX_EMB8 (embed 8 bit),
 * -DST_QMIX_EMBH2 (H collected through a 2-bit embed).                       */
int    st_quant_gptq_mix(const st_model *src, st_model *dst, int bits,
                         int bits_embed, int bits_out,
                         const uint8_t *calib, int ncalib, int seq, size_t *bytes_q);
/* st_quant_class_obj (stage 3, research/brain-quant-gptq-seq.md §2): the same
 * objective per matrix class, but computed straight from the input vectors of
 * src's fp32 forward of calib (sum_t ||(W - Wq) x_t||^2, no H table; separate
 * code from what st_quant_gptq calibrates with, so a wrong H shows). out[] in
 * the ST_QC_* order. ST_OK / ST_E_*.                                         */
#define ST_QC_WQ  0
#define ST_QC_WK  1
#define ST_QC_WV  2
#define ST_QC_WO  3
#define ST_QC_W1  4
#define ST_QC_W3  5
#define ST_QC_W2  6
#define ST_QC_OUT 7
#define ST_QC_N   8
int    st_quant_class_obj(const st_model *src, const st_model *q,
                          const uint8_t *calib, int ncalib, int seq,
                          double out[ST_QC_N]);

/* ---- stage 5 (research/brain-quant-alloc.md): the node places the bits ----
 * st_quant_gptq_bits: st_quant_gptq_mix with the 4 attention matrices
 * (wq wk wv wo) at bits_attn as well; bits_embed, bits_attn, bits_out may be 3
 * (the same row grid, qmax 3). bits in {8,4,2}, bits_attn/bits_out in
 * {8,4,3,2}, bits_embed in {8,4,3,2,0}. With bits_attn == bits it is
 * byte-identical to st_quant_gptq_mix.
 * st_quant_fisher: F[i] = mean over the windows of calib of g_i^2 (the
 * gradient of one window's loss; the empirical Fisher, standing in for
 * HAWQ-V2's Hutchinson trace, arXiv:1911.03852 eq. 2.11). F: n_params doubles.
 * st_quant_omega: sum over the matrices of mean(F over the matrix) *
 * ||RTN_b(W) - W||^2 (row grid, b the matrix's bits in the placement).
 * st_quant_alloc_pick: the index of the smallest omega of n.
 * st_quant_copy_kl: mean KL(a || b) per position over the windows of win
 * (nats); the copy-drift gate accepts b for a when it is <= ST_QGATE_KL.
 * Controls (cert only): -DST_QALLOC_INVERT (pick the largest omega),
 * -DST_QALLOC_FLATFISHER (every F = 1).                                       */
#define ST_QGATE_KL 0.05
int    st_quant_gptq_bits(const st_model *src, st_model *dst, int bits,
                          int bits_embed, int bits_attn, int bits_out,
                          const uint8_t *calib, int ncalib, int seq, size_t *bytes_q);
int    st_quant_fisher(const st_model *src, const uint8_t *calib, int ncalib,
                       int seq, double *F);
double st_quant_omega(const st_model *src, const double *F, int bits,
                      int bits_embed, int bits_attn, int bits_out);
int    st_quant_alloc_pick(const double *omega, int n);
/* stage 6 (research/brain-quant-alloc-el.md): sum over every quantized element
 * of F_i * (RTN_b(W)_i - W_i)^2, the same matrices and bits as st_quant_omega
 * (element-wise instead of the matrix's mean F). -1 on bad arguments. */
double st_quant_omega_el(const st_model *src, const double *F, int bits,
                         int bits_embed, int bits_attn, int bits_out);
double st_quant_copy_kl(st_model *a, st_model *b, const uint8_t *win, int nwin,
                        int seq);

/* ---- one-bit delta, stage 1 (research/delta-quant.md, ROADMAP 1-6) ----
 * st_delta_sign: rebuild `ft` from `base` + a 1-bit delta (BitDelta,
 * arXiv 2402.10193 eq. 1, alpha at its L2-optimal start, no alpha training):
 * for each MATRIX (the st_quant_fake set), D = ft - base, dst = base +
 * alpha * sign(D), alpha = mean |D| over that matrix. The rest (RMSNorm gains,
 * router) is copied from ft at fp32. base, ft, dst: same tier/n_params; dst
 * distinct from both. mode ST_DQ_SIGN is the method; ST_DQ_RANDSIGN (same
 * alpha, sign from a fixed xorshift — is there information in the signs?) and
 * ST_DQ_ZERO (alpha = 0, the matrices stay at base — does the delta matter?)
 * are the cert's negative controls. *bytes (if non-NULL): what the delta
 * would cost on the wire = 1 bit per matrix element + one fp32 alpha per
 * matrix + the fp32 remainder. sign(0) is +1. Returns ST_OK / ST_E_ARG.    */
#define ST_DQ_SIGN      0
#define ST_DQ_RANDSIGN  1
#define ST_DQ_ZERO      2
/* post-hoc (added after stage 1's pre-registered gates went red): an element
 * whose delta is exactly 0 (a byte the corpus never shows: its embed / out
 * row gets no gradient) stays at base instead of base + alpha; alpha = mean
 * |D| over the nonzero elements. Costs a zero mask (*bytes counts 2 bits). */
#define ST_DQ_TERNARY   3
int  st_delta_sign(const st_model *base, const st_model *ft, st_model *dst,
                   int mode, size_t *bytes);

/* ---- smarter merge, stage 1 (research/brain-merge.md §2) ----
 *
 * st_merge_barrier: evaluate the LINEAR path theta(alpha) = (1-alpha)*a +
 * alpha*b at alpha = k/(ST_MERGE_NALPHA-1) on `n` windows of `seqlen` bytes
 * (mean st_eval_loss), writing each point to curve[ST_MERGE_NALPHA] if
 * non-NULL. Returns the barrier height max_alpha L(alpha) - (L(0)+L(1))/2
 * (Frankle et al. 2020's instability, on loss). `scratch` must be st_init'd
 * to the same tier; a and b are not modified. Returns a negative value on bad
 * args (mismatched tiers / n<1).
 *
 * st_merge_guarded: merge `peer` into `into` by picking, on the caller's
 * VALIDATION windows, the best of ST_MERGE_NALPHA+1 candidates: the linear
 * path points alpha = 0..1 (alpha=0 is `into` itself, 1 is `peer`) and
 * TIES-Merging (Yadav et al. 2023) around `init` — task vectors
 * tau = theta - init, keep each tau's top 20% magnitudes, elect the sign of
 * the summed trimmed taus per parameter, average only the agreeing ones,
 * theta = init + tau_m (lambda = 1). Ties in loss go to the lower index, so
 * the result is deterministic. Adam state of `into` is reset (as in
 * st_merge_cohort). Because the parents are candidates, the child is never
 * worse than the worse parent ON THE VALIDATION WINDOWS; generalisation is
 * the cert's job (disjoint test windows). A parent with a NaN or Inf in w[] is
 * refused (ST_E_ARG, nothing written), the loss cannot be trusted to show it.
 * Returns the chosen index
 * (0..ST_MERGE_NALPHA-1 = alpha points, ST_MERGE_NALPHA = TIES), or negative.
 * cand_loss[ST_MERGE_NALPHA+1] (optional) receives each candidate's
 * validation loss (-1 for candidates not tried).
 * -DST_MERGE_PLAIN_ONLY (cert negative control) restricts it to alpha = 0.5.
 * Premise (research/brain-merge-e3.md 4, -log.md): the two parents share the
 * init and learned with the same rate and Adam form. On the judgement seeds
 * 107-114 (2 parents, tier S, 40 rounds) the plain mean stayed at or below the
 * worse parent on 7/8 at the product ST_LR with eps 1e-8, but went above it on
 * 7/8 at 3e-3 with eps 1e-8 (6/8 held at 3e-3 with eps 1/64), and parents from
 * different inits were +1.17..+1.55 above (seen seeds). The guard keeps the
 * child no worse than `into` on `val` either way; outside the premise the
 * candidates other than alpha 0 are just unlikely to win.
 * Hosted-only (student.c is not linked into bare metal).                    */
#define ST_MERGE_NALPHA 5
float st_merge_barrier(const st_model *a, const st_model *b, st_model *scratch,
                       const uint8_t *const *wins, int n, int seqlen,
                       float *curve);
int   st_merge_guarded(st_model *into, const st_model *peer,
                       const st_model *init, st_model *scratch,
                       const uint8_t *const *val, int n, int seqlen,
                       float *cand_loss);

/* ---- smarter merge, stage 3: by distillation (research/brain-merge-distill.md)
 *
 * st_backward_soft: st_backward with a soft target. q[(n-1)*ST_VOCAB] holds,
 * for each position t < n-1, the distribution the next byte should have; the
 * gradient at the logits is (p - q)/(n-1) instead of (p - onehot)/(n-1).
 * Returns the mean -sum q log p. Must follow an st_forward on the same bytes.
 *
 * st_merge_distill: merge `peer` into `into` (FedDF, arXiv:2006.07242 §3):
 * (1) st_merge_guarded picks a candidate on `val`; the child starts from
 * that pick (start = ST_DISTILL_START_PICK, stage 3) or from `init`, the
 * common ancestor (ST_DISTILL_START_INIT, stage 3b); (2) the teacher is the
 * mean of the two parents' logits, temperature 1; (3) `steps` Adam steps
 * (lr) of KL(teacher || child) on the xfer windows, in order, wrapping;
 * (4) the child's `val` loss is checked every ST_DISTILL_EVAL steps and the
 * best weights seen are kept, the guarded pick included, so the child is
 * never worse on `val` than the guarded pick. `peer`'s weights are not
 * changed (its activation cache is used). `init` and `scratch` as in
 * st_merge_guarded. Adam state of `into` is reset. Deterministic. Returns the
 * guarded pick (>= 0) or negative ST_E_*. stats (optional) as below.
 * Cert-only negative control: -DST_DISTILL_ONE_TEACHER (teacher = into).
 * Hosted-only.                                                             */
#define ST_DISTILL_EVAL 10
#define ST_DISTILL_START_PICK 0
#define ST_DISTILL_START_INIT 1
/* stage 7 (research/brain-merge-swa.md §2): start from `init` like
 * ST_DISTILL_START_INIT, but do not keep the VAL-best: return the mean of the
 * weights at every ST_DISTILL_EVAL-th step after steps/2 (SWA, arXiv:1803.05407
 * Alg. 1; summed in double, in order = deterministic) if its `val` loss is
 * lower than the guarded pick's, else the guarded pick (best_step 0).
 * best_step = steps when the mean is returned. Cert-only negative control:
 * -DST_DISTILL_SWA_FIRST (average the first half instead).                 */
#define ST_DISTILL_START_INIT_SWA 2
typedef struct {
    int   init_pick;    /* st_merge_guarded's candidate index              */
    int   best_step;    /* 0 = the guarded pick was kept                   */
    float val_before;   /* val loss of the guarded pick                    */
    float val_after;    /* val loss of the returned child                  */
    int   n_avg;        /* START_INIT_SWA: points averaged (else 0)        */
    int   n_out;        /* stage 8, START_INIT_SWA: elements of the mean   *
                         * outside [min, max] of the averaged points (+-   *
                         * 1e-6 x max(1, |mean|)); -1 = not checked        */
} st_distill_stats;
float st_backward_soft(st_model *m, const uint8_t *bytes, int n, const float *q);
int   st_merge_distill(st_model *into, st_model *peer, const st_model *init,
                       st_model *scratch, const uint8_t *const *xfer, int nx,
                       const uint8_t *const *val, int nv, int seqlen,
                       int steps, float lr, int start,
                       st_distill_stats *stats);
/* st_merge_distill_sel (stage 4, research/brain-merge-select.md): run
 * st_merge_distill from both starts (pick with steps_pick/lr_pick, init with
 * steps_init/lr_init, each on a copy of `into` as it is now) and return the
 * child with the lower `val` loss (ties keep pick). The merging device does
 * not know whether the parents saw the same data, so it does not branch on
 * that. Returns the guarded pick or negative ST_E_*. Hosted-only.
 * Cert-only negative controls: -DST_DISTILL_SEL_INVERT (keep the higher val),
 * -DST_DISTILL_SEL_PICK / -DST_DISTILL_SEL_INIT (always that start).       */
typedef struct {
    st_distill_stats pick, init;
    int chose_init;     /* 1 = the returned child came from start=init     */
} st_distill_sel_stats;
int   st_merge_distill_sel(st_model *into, st_model *peer, const st_model *init,
                           st_model *scratch, const uint8_t *const *xfer, int nx,
                           const uint8_t *const *val, int nv, int seqlen,
                           int steps_pick, float lr_pick,
                           int steps_init, float lr_init,
                           st_distill_sel_stats *stats);
/* st_merge_distill_sel_swa (stage 7): st_merge_distill_sel with the init
 * arm run as ST_DISTILL_START_INIT_SWA. Same arguments, same choice by VAL,
 * same negative controls. Hosted-only.                                     */
int   st_merge_distill_sel_swa(st_model *into, st_model *peer, const st_model *init,
                               st_model *scratch, const uint8_t *const *xfer, int nx,
                               const uint8_t *const *val, int nv, int seqlen,
                               int steps_pick, float lr_pick,
                               int steps_init, float lr_init,
                               st_distill_sel_stats *stats);

/* ---- firing-width observability (SS-1) ----
 * Read-only: the number of experts the LAST st_forward fired on its FINAL
 * (most recent) token, final layer — the "answer token" firing width. This is
 * the amoeba organ-ring's usage signal (heavy task -> wider region) that the
 * UI/observability will later read. NOT wired to galaxy in this wave. Returns
 * 0 before any forward. Deterministic in (weights, bytes). */
int  st_last_fire_width(void);
/* Mean firing width across ALL (layer, token) experts of the last st_forward,
 * scaled by 1000 (integer, libc-free): e.g. 2500 == mean 2.5 experts. Lets the
 * observability layer see the whole forward's sparsity, not just one token. */
int  st_last_fire_width_mean_milli(void);
/* Copy the chosen expert ids of the LAST forward's final-token final layer into
 * out[max] (the "answer token"); returns the count written (== firing width,
 * <= max). Lets a cert assert the SAME bytes select the IDENTICAL experts. */
int  st_last_fire_experts(int *out, int max);

/* ---- SS-4 function-preserving expert growth (ss4-function-preserving-growth-
 * plan.md §1) ----
 *
 * Grow the resident student's expert count m->nexpert from its current value up
 * to `e_new` (e_new in [m->nexpert, ST_E_MAX]) by ADDING DEAD experts. This is
 * the EXACTLY function-preserving growth event (§1.3, summary verdict): the
 * output of st_forward is BYTE-IDENTICAL for EVERY input after the grow, ε = 0.
 *
 * Mechanism (each new expert e' in [E_old, e_new), every layer):
 *   - router row  := 0      (gate logit gt[e'] = Σ 0·fin = exact 0 for all in)
 *   - W2 (down)   := 0      (eo[e'] = Σ 0·eh = exact 0, regardless of W1/W3)
 *   - alive[e']   := 0      (router_pick forces its effective logit to -inf, so
 *                            it is PROVABLY never in the chosen top-K set ⇒ nk
 *                            and every other tw[j] are bit-unchanged) — THIS is
 *                            the exactness mechanism; the two zeroings are
 *                            redundant defense-in-depth.
 *   - W1/W3       := clone of the busiest incumbent (a latent warm-start for a
 *                    later, SEPARATE, deliberately-ε resurrection step; it
 *                    contributes NOTHING while W2=0 + alive=0).
 *
 * The growth is a RUNTIME heap event: it reshards the malloc'd weight/Adam arena
 * to the new strides (incumbent blocks copied verbatim; new slots DEAD-init),
 * sets m->nexpert/n_params, and reallocates the nexpert-sized alive[] mask. It
 * does NOT touch the static R3 rw[] crown (a different network / TU; §5) and
 * NEVER introduces a runtime-sized stack array (all scratch stays bound to
 * ST_*_MAX; §3.2). Incumbent Adam moments are RETAINED at their new strides; the
 * new slots' moments start at 0 (FedAvg-style, §1.1 step 4).
 *
 * e_new == m->nexpert is a legal no-op (the [grow-noop-identity] gate). Returns
 * ST_OK, or ST_E_ARG (e_new < nexpert or > ST_E_MAX), or ST_E_OOM. A grown model
 * forms a DISTINCT (tier, nexpert) merge-cohort by construction — st_blob_tier_ok
 * already refuses a blob whose n_expert differs ([grow-cohort], §3.2/§4). */
int  st_grow_experts(st_model *m, int e_new);

/* TEST HOOK (SS-1): run the REAL adaptive router-margin selection on a
 * caller-supplied gate-logit vector of length ST_NEXPERT. Writes the chosen
 * expert ids into chosen[ST_NEXPERT] (first nk valid) and returns the firing
 * width nk (ST_TOPK..ST_NEXPERT). Lets a cert exercise the margin-widening on
 * a CRAFTED flat vs peaked gate without depending on training luck. This calls
 * the exact production selection (no logic duplicated). */
int  st_router_pick_width(const float *gate, int *chosen);

/* C1 RoPE toggle (test hook): default ON == the C1 model. The [ctx-carry] cert
 * flips it OFF to build a NoPE twin for the printed (NOT gated) RoPE-vs-NoPE
 * side-by-side (§8). Affects both st_forward and the KV path consistently. */
void st_rope_set_enabled(int on);
int  st_rope_get_enabled(void);

/* libc-free math, exposed for the test's hand-checks / reuse. */
float st_expf(float x);
float st_logf(float x);          /* NaN and +-Inf give -69, the floor */
float st_rsqrtf(float x);

/* 1 if every weight and Adam moment is finite, else 0 */
int st_model_finite(const st_model *m);

/* ---------------------------------------------------------------------------
 * Thread T — the lesson BRIDGE corpus seam (T-fix-b / T-1; cradle.c).
 *
 * A TEACHER node delivers a TEXT lesson over the mesh; the STUDENT pulls it and
 * trains its baby on it (the g_lesson_ring corpus source -> the real distill
 * path). cradle.c owns the ring + the ingest + the in-process [cradle-teach]
 * cert; student_shell.c's window() reads cradle_window_src() FIRST (the live
 * lesson) and its static TEACHER_FIXTURE second — a node with NO lesson trains
 * byte-identically to today. The shared geometry constants live HERE so cradle.c
 * and student_shell.c compute the SAME train/held split the cert relies on. */
#define CRADLE_RING_BYTES  6144   /* lesson ring cap (>= 4096 body + headroom)  */
#define CRADLE_SEQLEN      32     /* == ST_DMN_SEQLEN (the production tick win)  */

/* The corpus-source switch: returns the live lesson ring (and its length in
 * *len_out) when populated past the live threshold, else NULL (the caller reads
 * its TEACHER_FIXTURE). Gated by cradle_set_enabled (Arm A). Pure read. */
const uint8_t *cradle_window_src(int *len_out);

/* Install a fetched lesson body into the ring (length-prefixed binary; refuses
 * empty/too-big/too-small without truncating). Returns bytes installed or -1.
 * Called by the transport (cradle_net.c) after a p-fs pull. */
int  cradle_lesson_ingest(const uint8_t *body, int len);

/* Freeze the lesson ring for the duration of a sliced DMN consolidation batch
 * (cooperative-yield-plan.md §3.3): while frozen, cradle_lesson_ingest DEFERS
 * (returns 0, ring unchanged) so the corpus window() trains on is byte-stable
 * for the whole batch. The student drives this around its batch; default is
 * unfrozen, so any caller that never touches it is unaffected. */
void cradle_lesson_freeze(int on);

/* FIXTURE PRE-EMPT (D5-j): 1 (and clears) iff a lesson that would be accepted
 * arrived while a batch that started on the FIXTURE held the freeze. The
 * student then aborts that batch so the next one starts on the lesson. A
 * lesson batch never raises it. preempt_count = lifetime takes (observability). */
int      cradle_lesson_preempt_take(void);
unsigned cradle_lesson_preempt_count(void);

/* The CANONICAL live lesson (T-fix-c): unify live == cert. cradle_canon_budget()
 * returns the cert's CT_CERT_BUDGET (== the composed length). cradle_compose_canon
 * composes into out[cap] (cap >= cradle_canon_budget()) the SAME trainable, train/
 * held-structured lesson the [cradle-teach] cert proves (via the static
 * ct_build_lesson) — byte-identical to the in-proc cert's lesson, so the live wire
 * teaches the EXACT lesson the cert certifies. Returns the composed length
 * (== CT_CERT_BUDGET) or -1 (NULL out / cap too small); *probe_off (if non-NULL)
 * gets the held-probe offset (== the production train_end). The live teacher verb
 * emits cradle_compose_canon() bytes instead of a short hand-typed string. */
int  cradle_canon_budget(void);
int  cradle_compose_canon(uint8_t *out, int cap, int *probe_off);

/* observability / test hooks (pure). */
int  cradle_lesson_len(void);
void cradle_set_enabled(int on);    /* 0 = teaching OFF (Arm A): fixture only  */
int  cradle_get_enabled(void);
void cradle_lesson_clear(void);
/* lend(1): a cert gets an empty, enabled, unfrozen ring and no other task runs
 * until lend(0) puts the node's own lesson, switch and batch flags back. Keep
 * the stretch short; it does not nest. */
void cradle_lesson_lend(int on);
/* [st-replay] second step (research/b-replay.md §5): `ark rec teach` marks its
 * lesson; the ring hands a leaving lesson to the replay store (weak no-op in
 * cradle.c, the store in student_shell.c); a withdrawn ark consent drops every
 * ark lesson from the store (returns how many) and ends a batch it was in. */
void cradle_lesson_mark_ark(void);
void student_replay_offer(const uint8_t *bytes, int len, uint32_t tag);
int  student_replay_drop_ark(void);

/* The [cradle-teach] cert (thread-t-impl-plan.md §1): an in-process 2-node demo
 * where A teaches a lesson, B pulls + trains, and B then KNOWS a held-out probe
 * it was NEVER directly trained on (generalization, weight-resident). Three
 * falsification arms (teaching-off / scrambled / never-taught) each go RED.
 * `emit` is a line-printer (may be NULL). Returns 0 on PASS, else fail count. */
int  cradle_teach_self_test(void (*emit)(const char *));

/* CT-2 (conversational-teaching.md §7): does REAL live-generated teacher text
 * (caller-supplied — this TU stays gguf/forward-free) beat the fixture-only
 * baseline on held-out loss over its OWN tail? Weaker claim than the crafted
 * fact/probe cert above (no engineered generalization pair), but the actual
 * comparison mk_pino asked for: live packs vs fixture-only, update-count-
 * matched. `live`/`live_len` = already-generated text (e.g. llm_generate_text
 * output); `*live_drop_out`/`*base_drop_out` report the raw held-out-loss
 * drops even on FAIL (a FAIL here is an honest "no measurable difference",
 * not an error). Returns 0 iff the live arm's drop clearly beats the
 * baseline's (< half). `emit` may be NULL. */
int  cradle_live_teach_test(void (*emit)(const char *), const uint8_t *live,
                            int live_len, float *live_drop_out, float *base_drop_out);

/* [cradle-live] self-report (the multi-process teacher-convergence harness, the
 * T-fix-b DEFERRED [live] row): prints ONE uniquely-greppable observability line
 *   [cradle-live] ring_len=<n> probe_loss=<L> chance=<C>
 * computed off the LIVE corpus source at the PRODUCTION held boundary (reuses
 * cradle_window_src / cradle_corpus_len / heldout_loss — NO new math). Pure read
 * (no training, no save). Hosted-only (lives in student_shell.c). emit prints. */
void cradle_live_probe(void (*emit)(const char *));

/* ---- KV cache (wave-kv-cache): incremental generation ----
 * st_generate caches per-layer per-position K/V across generation steps so a
 * NEW token computes only its OWN position's q/k/v and attends over the CACHED
 * k/v of prior positions (O(1) new position vs O(nctx) recompute). This is the
 * st_generate path ONLY; st_forward / st_backward / training are UNCHANGED.
 *
 * The cached generation is BYTE-IDENTICAL to the no-cache recompute (same
 * logits, same sampled bytes, same FNV hash, both arches, -O1 -ffp-contract=
 * off): caching changes WHAT is recomputed, never the reduction/rounding order
 * of any single position's attention sum. The cache is bounded to ST_MAXSEQ
 * positions sized at the MAX (L) tier dims (heap, no VLA, no growth).
 *
 * These are TEST/observability hooks (NOT a generation-API change — st_generate
 * keeps its exact signature). st_kv_set_enabled flips the cached vs recompute
 * path so a cert can run BOTH and assert byte-identical; the per-step logit FNV
 * proves the LOGITS (not just the sampled bytes) match. Caching is ON by
 * default (the point: chat speed). */
void     st_kv_set_enabled(int on);     /* 1 = KV cache (default), 0 = recompute */
int      st_kv_get_enabled(void);
void     st_gen_logit_hash_reset(void); /* reset the per-step logit FNV-1a       */
uint64_t st_gen_logit_hash(void);       /* FNV-1a over every step's sampled row   */

/* ---- SS-6: cross-node expert firing with local fallback ----
 * special-structure-mind.md §5 + §8 item 7. The F4 capstone for the
 * conversational mind: "複数ノードをまたぐ一回の forward".
 *
 * The student is MoE. When the SS-1 adaptive router WIDENS K beyond K_min on
 * a HARD token, the EXTRA experts (slots j >= K_min) that SS-5 placement says
 * live on a PEER node may be computed REMOTELY — the peer runs that expert's
 * SwiGLU on the [D] input vector (tiny on the wire, ~D floats) and returns its
 * [D] output, which is summed into moe[] EXACTLY as the single-node forward
 * would (CRITIQUE GATE #3: a FIXED canonical reduction order; remote == single-
 * node BIT-FOR-BIT). The local K_min experts ALWAYS run locally.
 *
 * SURVIVAL CONTRACT (mirror of dtk_infer / dkva): a remote expert fires ONLY
 * when (a) the router widened (hard token) AND (b) a peer hosts that expert
 * (SS-5) AND (c) FULL-degrade with >= 2 region members. Each remote call has a
 * hard timeout; on timeout / absent peer the expert is RECOMPUTED LOCALLY
 * (never stall a token — lose the WIDTH, not correctness). The forward then
 * reports an honest `degraded(k/n)` width.
 *
 * The transport is provided by the CALLER via a callback (the kernel wires it
 * to a DRPC remote-expert call; the in-process cert wires it to a second
 * st_model / a stub). student.c owns the GATING, the canonical SUM, and the
 * fallback; it does NOT invent a new transport. */

/* Compute ONE expert's [D] SwiGLU output for a peer. Inputs: the layer index,
 * the global expert id (== chosen expert id in [0,nexpert)), the f_in[D]
 * rmsnorm'd input vector, and the tier dims d/dff. On SUCCESS, fill out[d] with
 * the expert's down-projection output (the SAME math student.c computes
 * locally) and return 0. On timeout / absent / refused, return < 0 (student.c
 * then recomputes that expert LOCALLY). `ctx` is the caller's opaque handle. */
typedef int (*st_remote_expert_fn)(int layer, int expert_id,
                                   const float *fin, int d, int dff,
                                   float *out, void *ctx);

/* Decide whether chosen-expert slot j (the j-th fired expert this token, with
 * expert id `expert_id`) is ELIGIBLE to fire remotely. The kernel's predicate
 * is: j >= K_min AND !st_expert_is_local(expert_id) AND degrade==FULL AND
 * region members >= 2. The cert supplies an explicit predicate so it can drive
 * BOTH the equiv path (remote succeeds) and the fallback path (remote refuses).
 * Return non-zero to attempt the remote call, 0 to keep it local. */
typedef int (*st_remote_gate_fn)(int layer, int j, int kmin, int expert_id,
                                  void *ctx);

/* Install the remote-expert transport + gating predicate (NULL clears, the
 * single-node default). When EITHER is NULL, st_forward is byte-IDENTICAL to
 * the pre-SS-6 single-node forward (every expert local). Set ONLY around the
 * generation path; training/backward MUST run with the hook clear (the remote
 * path does not cache e_g/e_u/e_h for the backward). */
void st_set_remote_expert(st_remote_expert_fn fn, st_remote_gate_fn gate,
                          void *ctx);

/* SS-6 observability (read-only, set by the LAST st_forward):
 *  - st_last_remote_fired(): how many expert outputs this forward took from a
 *    REMOTE peer (0 on the single-node path).
 *  - st_last_remote_fallback(): how many remote attempts TIMED OUT / were
 *    refused and were recomputed locally (the honest degraded count).
 * Both are deterministic in (weights, bytes, gate). */
int st_last_remote_fired(void);
int st_last_remote_fallback(void);

/* The EXACT per-expert SwiGLU a peer must run for a remote expert (special-
 * structure-mind.md §5): out[d] = w2_e . (silu(w1_e.fin) * (w3_e.fin)),
 * UNWEIGHTED (the router weight is applied by st_forward's canonical sum). The
 * kernel's DRPC remote-expert handler and any in-process stub call THIS so the
 * remote [D] output is bit-identical to the local MoE branch — that bit-
 * identity is what makes a remote forward == a single-node forward. Returns
 * ST_OK or ST_E_ARG on bad args. No model mutation, no cache writes. */
int st_expert_forward_ref(const st_model *m, int layer, int expert_id,
                          const float *fin, float *out);

/* ---- DMOE-A: distributed-MoE expert BANK (distributed_moe_design.md) --------
 * The successor of SS-5 (placement) + SS-6 (remote firing). SS-6 shares WORK
 * (every node holds every expert; fallback = recompute locally). DMOE inverts
 * exactly that one clause: an expert you can ROUTE TO but do NOT HOLD, whose
 * fallback is honest WIDTH degradation, never local recompute. That is what
 * turns "adding a node adds FLOPs" into "adding a node adds CAPACITY".
 *
 * Split of responsibility (the crown-neutral boundary): the BANK is a separate
 * hosted TU (arch/common/llm/dmoe_bank.c) that owns residency, the version pin,
 * the remote transport, and dmoe_experts_reachable(). student.c owns ONLY the
 * joint routing math + the honest degrade ladder — the two pure functions §2.1
 * calls "which expert fires" and "sum the survivors". When NO bank is installed
 * (the default, and every existing cert) st_forward is BYTE-IDENTICAL to the
 * pre-DMOE student: the [dmoe-bank-empty-identity] gate.
 *
 * The candidate space the router scores grows to floor+bank; the FIRED width
 * stays <= ST_KMAX (only the candidate space grows, §3.1). */
#define ST_DMOE_FLEET_MAX  32                          /* bank slots (global xid) */
#define ST_DMOE_CAND_MAX   (ST_E_MAX + ST_DMOE_FLEET_MAX)  /* 8 + 32 = 40 cands   */

/* Score the nbank REPLICATED bank router rows against the [D] rmsnorm'd input at
 * `layer`, writing up to `cap` bank logits into out[]. A bank expert with NO
 * reachable ver-current owner is scored -inf (<= -1e29f) so router_pick never
 * selects it (the SS-4 never-admit mechanism, so a LOST expert honestly drops
 * capacity instead of routing into a black hole). Returns the count written. */
typedef int (*st_dmoe_score_fn)(int layer, const float *fin, int d,
                                float *out, int cap, void *ctx);

/* Materialize bank slot `bslot`'s [D] SwiGLU output at `layer` into out[d] —
 * LOCALLY if this node holds the blocks, else over the mesh from an HRW owner
 * whose ver matches the requester's pin (§2.3). Returns 0 (out filled) or <0
 * (no reachable ver-current owner within budget -> student.c DROPS the expert
 * from this token's softmax sum: honest width loss, deterministic in the
 * failure set, §4.2). NEVER recomputes locally what it does not hold — that is
 * the exact clause DMOE inverts from SS-6. */
typedef int (*st_dmoe_fire_fn)(int layer, int bslot, const float *fin, int d,
                               float *out, void *ctx);

/* Install/clear the bank. nbank in [0, ST_DMOE_FLEET_MAX]. EITHER fn NULL or
 * nbank==0 => the bank is INACTIVE and st_forward is byte-identical to the
 * pre-DMOE forward. Set ONLY around the generation/eval path; training runs
 * bank-inactive (the remote path caches no e_g/e_u/e_h — the SS-6 backward law
 * kept verbatim: st_backward fail-closes on any remote/bank fire). */
void st_dmoe_install(st_dmoe_score_fn score, st_dmoe_fire_fn fire,
                     int nbank, void *ctx);

/* DMOE observability (read-only, set by the LAST st_forward):
 *  - st_last_bank_fired()   : bank-expert [D] outputs summed this forward
 *  - st_last_bank_dropped() : bank experts SELECTED but with no reachable owner
 *                             within budget, dropped from the softmax sum — the
 *                             honest degraded count. degraded(k/n): k = dropped,
 *                             n = fired+dropped.
 * Both are deterministic in (weights, bytes, fleet view, failure set). */
int st_last_bank_fired(void);
int st_last_bank_dropped(void);

/* ---- [st-replay] a store of past lessons (research/b-replay.md) ------------
 * The lesson ring holds ONE lesson and the next one overwrites it. The store
 * keeps COPIES of up to ST_REPLAY_MAX past lessons, chosen by reservoir
 * sampling (each lesson of the whole life is kept with the same chance
 * ST_REPLAY_MAX/seen), and hands back a training window from one of them.
 * Only the train part of a lesson (st_held_split's first 3/4 windows) is ever
 * handed back, so a lesson's held windows stay unseen. Hosted only, no caller
 * yet (the first stage is the tool and its judgement, tests/llm/run_st_replay.sh).
 * drop(tag) forgets every copy of one lesson (consent withdrawn, rule 11).
 * The struct is plain data the tests read: n kept, buf/len/tag per kept
 * lesson (slots 0..n-1, order not meaningful), seen = lessons ever offered. */
#define ST_REPLAY_MAX   16
#define ST_REPLAY_BYTES 6144   /* = CRADLE_RING_BYTES, one lesson */
typedef struct {
    uint8_t  buf[ST_REPLAY_MAX][ST_REPLAY_BYTES];
    int      len[ST_REPLAY_MAX];
    uint32_t tag[ST_REPLAY_MAX];
    int      n;
    uint32_t seen;
    uint64_t rng;              /* xorshift64*, from the seed */
} st_replay;

/* Empty store; the same seed and the same calls give the same windows. */
void st_replay_init(st_replay *r, uint32_t seed);
/* Offer one lesson (copied). len in 1..ST_REPLAY_BYTES, else ST_E_ARG and
 * nothing changes. When full, the lesson replaces a random kept one with
 * chance ST_REPLAY_MAX/seen, else it is not kept; both return ST_OK. */
int st_replay_add(st_replay *r, const uint8_t *bytes, int len, uint32_t tag);
/* Forget every kept lesson with this tag. Returns how many (0 if none), or
 * ST_E_ARG for NULL. seen is not lowered (the reservoir's count of offers). */
int st_replay_drop(st_replay *r, uint32_t tag);
/* A train window of seqlen bytes: a kept lesson that has a train part (at
 * least 2 windows) chosen uniformly, then one of its train windows uniformly.
 * NULL when there is none (empty store, only short lessons, bad args). The
 * pointer is into r->buf and is valid until the next add/drop/init. */
const uint8_t *st_replay_window(st_replay *r, int seqlen);

#endif /* PKERNEL_LLM_STUDENT_H */
