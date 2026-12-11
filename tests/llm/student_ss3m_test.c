/*
 * student_ss3m_test.c - [ss3m] the Fisher-weighted merge of research/ss3-merge.md
 * (Matena & Raffel arXiv:2111.09832 eq. 4 with lambda = 1/2, the true diagonal
 * Fisher of eq. 2: labels SAMPLED from the member's own predictions). Written
 * before the functions: on a tree without st_fisher_diag / st_merge_fisher the
 * build stops at the #error below, which run_ss3m.sh reports as RED. Lines
 * fixed in the design (§4) before the judgement seeds 471-478; the judge is
 * tests/llm/ss3m_check.py.
 *
 *   student_ss3m_test unit                                        F0
 *   student_ss3m_test <b1_held.txt> <train.txt> <seed> <U> <arm>  one arm of one seed
 *
 * Arms (the B5 step 12 pair of research/b5-shard.md: S, a common init, lr 3e-3,
 * the first U bytes of the B3 text, W = U/32 windows, member r from
 * st_shard_start(r, 2, W), Adam restarted after every merge):
 *   plain  STEPS steps a member, st_round_merge every K (the product's mean)
 *   tfis   the same, each member's F = st_fisher_diag over the ST_FISHER_NW
 *          windows it trained last, st_merge_fisher both ways
 *   tswap  negative: the same with the two F exchanged (a member's weights are
 *          weighted by the OTHER member's Fisher)
 *   pmore  plain with the compute of tfis (audit-277 note 2): STEPS_MORE steps,
 *          a merge every K_MORE (8 merges), = the 32 extra forward+backward
 *          passes x 8 merges the Fisher costs a member
 * The ruler is b1_held.txt (bits per byte), never used to choose. Build with
 * -DSS3M_NC_FLAT or -DSS3M_NC_SWAP (in student.c) for the unit's negatives.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../../arch/common/llm/student.h"

#ifndef ST_FISHER_NW
#error "st_fisher_diag / st_merge_fisher are not in student.h yet (research/ss3-merge.md)"
#endif

#define SEQ 32
#define STEPS 1536
#define K 192
#define STEPS_MORE 1792
#define K_MORE 224
#define LR 3e-3f
#define LN2 0.69314718055994530942

static uint8_t held[65536]; static int hn;
static uint8_t *tr; static long trn;
static float *lg;
static int fails;
static long nfb;

static void check(int ok, const char *id, const char *what)
{
    printf("  %s  [%s] %s\n", ok ? "PASS" : "FAIL", id, what);
    if (!ok) fails++;
}
static void *blob(st_model *m, size_t *len)
{
    size_t cap = st_blob_size(m); void *b = malloc(cap);
    long n = b ? st_save(m, b, cap) : -1;
    if (n < 0) { printf("  FAIL  [ss3m-io] save\n"); exit(1); }
    *len = (size_t)n; return b;
}
static int same_bytes(const void *a, const void *b, size_t n) { return memcmp(a, b, n) == 0; }
static size_t wbytes(const st_model *m) { return (size_t)m->n_params * sizeof(float); }
static void copy_model(st_model *dst, const st_model *src)
{
    memcpy(dst->w, src->w, wbytes(src)); memcpy(dst->mu, src->mu, wbytes(src));
    memcpy(dst->vu, src->vu, wbytes(src)); dst->adam_t = src->adam_t;
}
/* a few training steps so that w, mu, vu are not the init */
static void warm(st_model *m, const uint8_t *x, int steps)
{
    for (int i = 0; i < steps; i++) ST_TRAIN_STEP(m, x + (i % 4) * SEQ, SEQ, lg, LR);
}

/* F0 of the design */
static int unit(void)
{
    static uint8_t x[8 * SEQ];
    uint64_t r = 0x1234567ull;
    for (int i = 0; i < (int)sizeof x; i++) { r = r * 6364136223846793005ull + 1442695040888963407ull; x[i] = (uint8_t)("the cat sat on a mat. "[(r >> 33) % 22]); }
    lg = malloc(sizeof(float) * SEQ * ST_VOCAB);
    st_model a, b, c, t1, t2, t3;
    st_init_tier(&a, 5, ST_TIER_S); st_init_tier(&b, 5, ST_TIER_S); st_init_tier(&c, 5, ST_TIER_S);
    st_init_tier(&t1, 5, ST_TIER_S); st_init_tier(&t2, 5, ST_TIER_S); st_init_tier(&t3, 5, ST_TIER_S);
    warm(&a, x, 6); warm(&b, x + 4 * SEQ, 6); warm(&c, x + 2 * SEQ, 3);
    int np = a.n_params;
    size_t fb = sizeof(float) * (size_t)np;
    float *Fa = malloc(fb), *Fb = malloc(fb), *Fc = malloc(fb), *F2 = malloc(fb), *Z = calloc((size_t)np, sizeof(float));
    const uint8_t *wa[4] = { x, x + SEQ, x + 2 * SEQ, x + 3 * SEQ };
    const uint8_t *wb[4] = { x + 4 * SEQ, x + 5 * SEQ, x + 6 * SEQ, x + 7 * SEQ };

    /* st_fisher_diag */
    copy_model(&t1, &a);
    check(st_fisher_diag(&a, wa, 4, SEQ, 77, Fa) == ST_OK, "f0-fd-ok", "st_fisher_diag returns ST_OK");
    check(same_bytes(a.w, t1.w, fb) && same_bytes(a.mu, t1.mu, fb) && same_bytes(a.vu, t1.vu, fb) && a.adam_t == t1.adam_t,
          "f0-fd-pure", "it changes none of w, mu, vu, adam_t");
    int gz = 1; for (int i = 0; i < np; i++) if (a.g[i] != 0.0f) gz = 0;
    check(gz, "f0-fd-gzero", "the gradient accumulator is zero afterwards");
    int fin = 1, nz = 0; for (int i = 0; i < np; i++) { if (!(Fa[i] >= 0.0f && Fa[i] < 3.0e38f)) fin = 0; if (Fa[i] > 0.0f) nz++; }
    check(fin, "f0-fd-finite", "F is finite and non-negative");
    check(nz > np / 2, "f0-fd-nonzero", "more than half of F is positive");
    check(st_fisher_diag(&a, wa, 4, SEQ, 77, F2) == ST_OK && same_bytes(Fa, F2, fb), "f0-fd-det", "the same seed gives the same bytes");
    check(st_fisher_diag(&a, wa, 4, SEQ, 78, F2) == ST_OK && !same_bytes(Fa, F2, fb), "f0-fd-seed", "another seed samples other labels");
    /* the label is sampled, not the next byte: g^2 of the true labels differs */
    {
        for (int i = 0; i < np; i++) F2[i] = 0.0f;
        double *acc = calloc((size_t)np, sizeof(double));
        for (int j = 0; j < 4; j++) {
            st_zero_grad(&a); st_forward(&a, wa[j], SEQ, lg); st_backward(&a, wa[j], SEQ);
            for (int i = 0; i < np; i++) acc[i] += (double)a.g[i] * (double)a.g[i];
        }
        st_zero_grad(&a);
        int same = 1; for (int i = 0; i < np; i++) if ((float)acc[i] != Fa[i]) { same = 0; break; }
        check(!same, "f0-fd-sampled", "F is not the squared gradient of the true next bytes");
        free(acc);
    }
    check(st_fisher_diag(&a, wa, 0, SEQ, 1, F2) == ST_E_ARG && st_fisher_diag(&a, wa, 4, 1, 1, F2) == ST_E_ARG
          && st_fisher_diag(&a, wa, 4, ST_MAXSEQ + 1, 1, F2) == ST_E_ARG && st_fisher_diag(&a, NULL, 4, SEQ, 1, F2) == ST_E_ARG
          && st_fisher_diag(&a, wa, 4, SEQ, 1, NULL) == ST_E_ARG, "f0-fd-args", "nw < 1, seqlen out of [2, ST_MAXSEQ], NULL is ST_E_ARG");
    st_fisher_diag(&b, wb, 4, SEQ, 91, Fb);
    st_fisher_diag(&c, wa, 2, SEQ, 92, Fc);

    size_t la, lb, lc; void *ba = blob(&a, &la), *bb = blob(&b, &lb), *bc = blob(&c, &lc);

    /* F all zero = the plain mean of st_merge_cohort, to the byte (2 and 3 members) */
    {
        const void *p1[1] = { bb }; size_t l1[1] = { lb }; const float *z1[1] = { Z };
        copy_model(&t1, &a); copy_model(&t2, &a);
        int r1 = st_merge_cohort(&t1, p1, l1, 1), r2 = st_merge_fisher(&t2, Z, p1, l1, z1, 1);
        check(r1 == 1 && r2 == 1 && same_bytes(t1.w, t2.w, fb), "f0-zero-mean2", "F = 0 everywhere: st_merge_cohort's bytes (2 members)");
        const void *p2[2] = { bb, bc }; size_t l2[2] = { lb, lc }; const float *z2[2] = { Z, Z };
        copy_model(&t1, &a); copy_model(&t2, &a);
        r1 = st_merge_cohort(&t1, p2, l2, 2); r2 = st_merge_fisher(&t2, Z, p2, l2, z2, 2);
        check(r1 == 2 && r2 == 2 && same_bytes(t1.w, t2.w, fb), "f0-zero-mean3", "F = 0 everywhere: st_merge_cohort's bytes (3 members)");
    }
    /* the formula of eq. 4, and one-sided F */
    {
        const void *p1[1] = { bb }; size_t l1[1] = { lb }; const float *f1[1] = { Fb };
        copy_model(&t1, &a);
        int r1 = st_merge_fisher(&t1, Fa, p1, l1, f1, 1);
        int ok = r1 == 1, diff = 0;
        for (int i = 0; i < np; i++) {
            double s = (double)Fa[i] + (double)Fb[i];
            float want = s > 0 ? (float)(((double)Fa[i] * a.w[i] + (double)Fb[i] * b.w[i]) / s) : (a.w[i] + b.w[i]) / 2.0f;
            if (t1.w[i] != want) ok = 0;
            if (t1.w[i] != (a.w[i] + b.w[i]) / 2.0f) diff++;
        }
        check(ok, "f0-eq4", "every weight is (Fa wa + Fb wb) / (Fa + Fb), the mean where both F are 0");
        check(diff > np / 2, "f0-not-mean", "the result is not the plain mean for most weights");
        /* the real F is positive almost everywhere: zero it by hand where only
         * one member should count (i % 4 == 0: only B, 1: only A, 2: neither) */
        {
            float *Sa = malloc(fb), *Sb = malloc(fb);
            for (int i = 0; i < np; i++) {
                Sa[i] = (i % 4 == 0 || i % 4 == 2) ? 0.0f : Fa[i] + 1e-6f;
                Sb[i] = (i % 4 == 1 || i % 4 == 2) ? 0.0f : Fb[i] + 1e-6f;
            }
            const float *s1[1] = { Sb };
            copy_model(&t3, &a);
            int r3 = st_merge_fisher(&t3, Sa, p1, l1, s1, 1);
            int keep = r3 == 1, mean = 1;
            for (int i = 0; i < np; i++) {
                if (i % 4 == 0 && t3.w[i] != b.w[i]) keep = 0;
                if (i % 4 == 1 && t3.w[i] != a.w[i]) keep = 0;
                if (i % 4 == 2 && t3.w[i] != (a.w[i] + b.w[i]) / 2.0f) mean = 0;
            }
            check(keep, "f0-onesided", "a weight only one member has Fisher on keeps that member's value");
            check(mean, "f0-bothzero", "a weight neither member has Fisher on is the plain mean");
            free(Sa); free(Sb);
        }
        int adam = t1.adam_t == 0;
        for (int i = 0; i < np; i++) if (t1.mu[i] != 0.0f || t1.vu[i] != 0.0f) adam = 0;
        check(adam, "f0-adam", "Adam restarts (mu, vu, adam_t zero)");
        /* both directions give the same bytes */
        const void *p2[1] = { ba }; size_t l2[1] = { la }; const float *f2[1] = { Fa };
        copy_model(&t2, &b);
        int r2 = st_merge_fisher(&t2, Fb, p2, l2, f2, 1);
        check(r2 == 1 && same_bytes(t1.w, t2.w, fb), "f0-dir", "merge(A, {B}) and merge(B, {A}) are the same bytes");
    }
    /* refusals: the peer is skipped, the model byte-unchanged */
    {
        float *Fbad = malloc(fb);
        const void *p1[1] = { bb }; size_t l1[1] = { lb };
        memcpy(Fbad, Fb, fb); Fbad[np / 3] = 0.0f / 0.0f;
        const float *f1[1] = { Fbad };
        copy_model(&t1, &a);
        check(st_merge_fisher(&t1, Fa, p1, l1, f1, 1) == 0 && same_bytes(t1.w, a.w, fb) && same_bytes(t1.mu, a.mu, fb),
              "f0-peer-nan-f", "a peer whose F has a NaN is skipped (model byte-unchanged)");
        memcpy(Fbad, Fb, fb); Fbad[7] = -1.0f;
        copy_model(&t1, &a);
        check(st_merge_fisher(&t1, Fa, p1, l1, f1, 1) == 0 && same_bytes(t1.w, a.w, fb), "f0-peer-neg-f", "a peer whose F has a negative value is skipped");
        const float *fn[1] = { NULL };
        copy_model(&t1, &a);
        check(st_merge_fisher(&t1, Fa, p1, l1, fn, 1) == 0 && same_bytes(t1.w, a.w, fb), "f0-peer-null-f", "a peer without F is skipped");
        memcpy(Fbad, Fa, fb); Fbad[11] = 1.0f / 0.0f;
        const float *fg[1] = { Fb };
        copy_model(&t1, &a);
        check(st_merge_fisher(&t1, Fbad, p1, l1, fg, 1) == 0 && same_bytes(t1.w, a.w, fb), "f0-self-inf-f", "an own F with an Inf merges nothing");
        /* a peer with an Inf weight */
        copy_model(&t3, &b); t3.w[5] = 1.0f / 0.0f;
        size_t l3; void *b3 = blob(&t3, &l3);
        const void *p3[1] = { b3 }; size_t ll3[1] = { l3 };
        copy_model(&t1, &a);
        check(st_merge_fisher(&t1, Fa, p3, ll3, fg, 1) == 0 && same_bytes(t1.w, a.w, fb), "f0-peer-inf-w", "a peer with an Inf weight is skipped");
        /* a peer of another tier */
        st_model mm; st_init_tier(&mm, 5, ST_TIER_M);
        size_t lm; void *bm = blob(&mm, &lm);
        const void *pm[1] = { bm }; size_t llm[1] = { lm };
        copy_model(&t1, &a);
        check(st_merge_fisher(&t1, Fa, pm, llm, fg, 1) == 0 && same_bytes(t1.w, a.w, fb), "f0-peer-tier", "a peer of another tier is skipped");
        /* one bad peer among good ones: the good one still merges, as if alone */
        const void *pq[2] = { b3, bb }; size_t lq[2] = { l3, lb }; const float *fq[2] = { Fb, Fb };
        const float *fo[1] = { Fb };
        copy_model(&t1, &a); copy_model(&t2, &a);
        int r1 = st_merge_fisher(&t1, Fa, pq, lq, fq, 2), r2 = st_merge_fisher(&t2, Fa, p1, l1, fo, 1);
        check(r1 == 1 && r2 == 1 && same_bytes(t1.w, t2.w, fb), "f0-skip-one", "a skipped peer leaves the others' merge as it would be without it");
        check(st_merge_fisher(&t1, NULL, p1, l1, fo, 1) == ST_E_ARG && st_merge_fisher(&t1, Fa, p1, l1, fo, ST_COHORT_MAX + 1) == ST_E_ARG
              && st_merge_fisher(&t1, Fa, NULL, l1, fo, 1) == ST_E_ARG && st_merge_fisher(&t1, Fa, p1, l1, NULL, 1) == ST_E_ARG,
              "f0-args", "NULL own F, NULL arrays, count > ST_COHORT_MAX are ST_E_ARG");
        copy_model(&t1, &a);
        check(st_merge_fisher(&t1, Fa, p1, l1, fo, 0) == 0 && same_bytes(t1.w, a.w, fb) && same_bytes(t1.vu, a.vu, fb),
              "f0-none", "no peer: nothing merged, Adam kept");
        free(Fbad); free(b3); free(bm); st_free(&mm);
    }
    free(ba); free(bb); free(bc); free(Fa); free(Fb); free(Fc); free(F2); free(Z);
    st_free(&a); st_free(&b); st_free(&c); st_free(&t1); st_free(&t2); st_free(&t3);
    printf("[ss3m] unit %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}

static double bpb(st_model *m)
{
    double s = 0; int got = 0;
    for (int w = 0; (w + 1) * SEQ <= hn; w++) {
        int np = 0; float l = st_eval_loss(m, held + w * SEQ, SEQ, &np);
        if (np) { s += l; got++; }
    }
    return got ? s / got / LN2 : 0;
}
static const uint8_t *win(long w0, long W, long i) { return tr + ((w0 + i + W * 4) % W) * SEQ; }
static void step(st_model *m, long w0, long W, long i)
{
    ST_TRAIN_STEP(m, win(w0, W, i), SEQ, lg, LR);
}
/* the member's Fisher over the ST_FISHER_NW windows it trained last (step i
 * was the last), the sampling seed from the run seed, generation and rank */
static void fisher(st_model *m, long w0, long W, long i, uint32_t seed, uint32_t gen, int rank, float *F)
{
    const uint8_t *ws[ST_FISHER_NW];
    for (int j = 0; j < ST_FISHER_NW; j++) ws[j] = win(w0, W, i - j);
    uint64_t s = ((uint64_t)seed << 32) ^ ((uint64_t)gen << 1) ^ (uint64_t)rank;
    if (st_fisher_diag(m, ws, ST_FISHER_NW, SEQ, s, F) != ST_OK) { printf("  FAIL  [ss3m-io] st_fisher_diag refused at gen %u\n", (unsigned)gen); exit(1); }
}
/* mode 0 plain, 1 tfis, 2 tswap */
static double pair(uint32_t seed, long W, int s0, int s1, int mode, long steps, long k)
{
    st_model a, b; uint32_t gen = 0;
    st_init_tier(&a, seed, ST_TIER_S); st_init_tier(&b, seed, ST_TIER_S);
    float *Fa = NULL, *Fb = NULL;
    if (mode) { Fa = malloc(sizeof(float) * a.n_params); Fb = malloc(sizeof(float) * a.n_params); }
    for (long i = 0; i < steps; i++) {
        step(&a, s0, W, i); step(&b, s1, W, i);
        if ((i + 1) % k) continue;
        gen++;
        size_t la, lb; void *ba = blob(&a, &la), *bb = blob(&b, &lb);
        const void *pa[1] = { bb }, *pb[1] = { ba };
        size_t lla[1] = { lb }, llb[1] = { la };
        int ra, rb;
        if (mode == 0) {
            uint32_t gs[1] = { gen };
            ra = st_round_merge(&a, gen, pa, lla, gs, 1); rb = st_round_merge(&b, gen, pb, llb, gs, 1);
        } else {
            fisher(&a, s0, W, i, seed, gen, 0, Fa); fisher(&b, s1, W, i, seed, gen, 1, Fb);
            for (int j = 0; j < a.n_params; j++) if (Fa[j] == 0.0f && Fb[j] == 0.0f) nfb++;
            float *fa = mode == 2 ? Fb : Fa, *fbb = mode == 2 ? Fa : Fb;   /* tswap: each weighted by the other's F */
            const float *qa[1] = { fbb }, *qb[1] = { fa };
            ra = st_merge_fisher(&a, fa, pa, lla, qa, 1); rb = st_merge_fisher(&b, fbb, pb, llb, qb, 1);
        }
        if (ra != 1 || rb != 1) { printf("  FAIL  [ss3m-io] merge refused at gen %u\n", (unsigned)gen); exit(1); }
        if (memcmp(a.w, b.w, sizeof(float) * a.n_params)) { printf("  FAIL  [ss3m-io] the members differ after gen %u\n", (unsigned)gen); exit(1); }
        free(ba); free(bb);
    }
    double v = bpb(&a); st_free(&a); st_free(&b); free(Fa); free(Fb);
    return v;
}
int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "unit") == 0) return unit();
    if (argc < 6) { fprintf(stderr, "usage: %s unit | <b1_held.txt> <train.txt> <seed> <U> <plain|tfis|tswap|pmore>\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb"); if (!f) { perror(argv[1]); return 2; }
    hn = (int)fread(held, 1, sizeof held, f); fclose(f);
    f = fopen(argv[2], "rb"); if (!f) { perror(argv[2]); return 2; }
    fseek(f, 0, SEEK_END); trn = ftell(f); fseek(f, 0, SEEK_SET);
    tr = malloc((size_t)trn);
    if (!tr || fread(tr, 1, (size_t)trn, f) != (size_t)trn) { fclose(f); return 2; }
    fclose(f);
    uint32_t seed = (uint32_t)strtoul(argv[3], NULL, 10);
    long U = strtol(argv[4], NULL, 10);
    if (U < 2 * SEQ || U > trn) { fprintf(stderr, "U out of range\n"); return 2; }
    lg = malloc(sizeof(float) * SEQ * ST_VOCAB);
    long W = U / SEQ;
    int s0 = st_shard_start(0, 2, (int)W), s1 = st_shard_start(1, 2, (int)W);
    if (s0 < 0 || s1 < 0) { printf("  FAIL  [ss3m-io] st_shard_start refused W=%ld\n", W); return 1; }
    const char *arm = argv[5];
    double v;
    if (!strcmp(arm, "plain")) v = pair(seed, W, s0, s1, 0, STEPS, K);
    else if (!strcmp(arm, "tfis")) v = pair(seed, W, s0, s1, 1, STEPS, K);
    else if (!strcmp(arm, "tswap")) v = pair(seed, W, s0, s1, 2, STEPS, K);
    else if (!strcmp(arm, "pmore")) v = pair(seed, W, s0, s1, 0, STEPS_MORE, K_MORE);
    else { fprintf(stderr, "unknown arm %s\n", arm); return 2; }
    printf("[ss3m] seed %u U %ld arm %s bpb %.4f bothzero %ld\n", (unsigned)seed, U, arm, v, nfb);
    return 0;
}
