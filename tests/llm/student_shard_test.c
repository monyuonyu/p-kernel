/*
 * student_shard_test.c - [b5-shard] B5 step 12 (research/b5-shard.md): the
 * swarm's win over one node is bounded by what the extra data is worth, so
 * the members of a round learn DIFFERENT windows of the corpus: member `rank`
 * of `n` starts at st_shard_start(rank, n, windows). Written before the
 * function: on a tree without it the build stops at the #error below, which
 * run_b5_shard.sh reports as RED. Lines fixed in the design before the
 * judgement seeds; the judge is tests/llm/b5_shard_check.py.
 *
 *   student_shard_test unit                                  Z0: the function's cases
 *   student_shard_test <b1_held.txt> <train.txt> <seed> <U>  one seed's arms
 *
 * Arms (S, common init, lr 3e-3 as steps 2-11, fixed compute STEPS steps a
 * node, the first U bytes of the B3 text, W = U/32 windows, a merge every K
 * steps with st_round_merge = the plain average, Adam restarted):
 *   alone   one node, all U, STEPS steps from window 0 (the honest lone node:
 *           the same corpus and the same compute a member has)
 *   shard   two members, member r walks windows from st_shard_start(r, 2, W)
 *   same    two members, both from window 0 = the product today (one shared
 *           fixture or one broadcast lesson, the same init, the same order)
 *   full    one node, all U, 2*STEPS steps (the two members' compute; a reading)
 * The ruler is b1_held.txt (bits per byte), never used to choose. Build with
 * -DB5S_NC_ZERO for the negative control (every rank starts at 0).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../../arch/common/llm/student.h"

#ifndef ST_SHARD_MAX
#error "st_shard_start is not in student.h yet (B5 step 12, research/b5-shard.md)"
#endif

#define SEQ 32
#define STEPS 1536
#define K 192
#define LR 3e-3f
#define LN2 0.69314718055994530942

static uint8_t held[65536]; static int hn;
static uint8_t *tr; static long trn;
static float *lg;
static int fails;

static void check(int ok, const char *id, const char *what)
{
    printf("  %s  [%s] %s\n", ok ? "PASS" : "FAIL", id, what);
    if (!ok) fails++;
}
static int start(int rank, int n, int w)
{
#if defined(B5S_NC_ZERO)
    (void)rank; (void)n; (void)w; return 0;
#else
    return st_shard_start(rank, n, w);
#endif
}
static int unit(void)
{
    check(start(0, 2, 3072) == 0, "z0-r0", "rank 0 of 2 starts at window 0");
    check(start(1, 2, 3072) == 1536, "z0-r1", "rank 1 of 2 starts half way");
    check(start(2, 3, 3072) == 2048, "z0-r2", "rank 2 of 3 starts at 2/3");
    check(start(7, 8, 3073) == 2688, "z0-floor", "floor(rank*W/n) with W not a multiple of n");
    check(start(0, 1, 5) == 0, "z0-solo", "a lone node starts at 0");
    check(start(ST_SHARD_MAX - 1, ST_SHARD_MAX, 1 << 20) == (int)(((long long)(ST_SHARD_MAX - 1) << 20) / ST_SHARD_MAX), "z0-max", "n = ST_SHARD_MAX, no overflow at 2^20 windows");
    check(start(1, 3, 2) == ST_E_ARG, "z0-few", "fewer windows than members is ST_E_ARG");
    check(start(-1, 2, 64) == ST_E_ARG, "z0-neg", "a negative rank is ST_E_ARG");
    check(start(2, 2, 64) == ST_E_ARG, "z0-rank", "rank >= n is ST_E_ARG");
    check(start(0, 0, 64) == ST_E_ARG, "z0-n0", "n < 1 is ST_E_ARG");
    check(start(0, ST_SHARD_MAX + 1, 64) == ST_E_ARG, "z0-nmax", "n > ST_SHARD_MAX is ST_E_ARG");
    check(start(0, 2, 0) == ST_E_ARG, "z0-w0", "no windows is ST_E_ARG");
    int d = 1;
    for (int n = 2; n <= ST_SHARD_MAX; n++)
        for (int r = 1; r < n; r++) if (start(r, n, 4096) <= start(r - 1, n, 4096)) d = 0;
    check(d, "z0-order", "the starts strictly grow with the rank (distinct shards)");
    printf("[b5-shard] unit %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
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
static void step(st_model *m, long w0, long W, long i)
{
    long o = ((w0 + i) % W) * SEQ;
    ST_TRAIN_STEP(m, tr + o, SEQ, lg, LR);
}
static void *blob(st_model *m, size_t *len)
{
    size_t cap = st_blob_size(m); void *b = malloc(cap);
    long n = b ? st_save(m, b, cap) : -1;
    if (n < 0) { printf("  FAIL  [b5s-io] save\n"); exit(1); }
    *len = (size_t)n; return b;
}
/* two members from windows s0, s1, the plain average every K steps */
static double pair(uint32_t seed, long W, int s0, int s1)
{
    st_model a, b; uint32_t gen = 0;
    st_init_tier(&a, seed, ST_TIER_S); st_init_tier(&b, seed, ST_TIER_S);
    for (long i = 0; i < STEPS; i++) {
        step(&a, s0, W, i); step(&b, s1, W, i);
        if ((i + 1) % K) continue;
        gen++;
        size_t la, lb; void *ba = blob(&a, &la), *bb = blob(&b, &lb);
        const void *pa[1] = { bb }, *pb[1] = { ba };
        size_t lla[1] = { lb }, llb[1] = { la }; uint32_t gs[1] = { gen };
        if (st_round_merge(&a, gen, pa, lla, gs, 1) != 1 || st_round_merge(&b, gen, pb, llb, gs, 1) != 1) {
            printf("  FAIL  [b5s-io] merge refused at gen %u\n", (unsigned)gen); exit(1);
        }
        free(ba); free(bb);
    }
    double v = bpb(&a); st_free(&a); st_free(&b);
    return v;
}
static double one(uint32_t seed, long W, long steps)
{
    st_model a; st_init_tier(&a, seed, ST_TIER_S);
    for (long i = 0; i < steps; i++) step(&a, 0, W, i);
    double v = bpb(&a); st_free(&a);
    return v;
}
int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "unit") == 0) return unit();
    if (argc < 5) { fprintf(stderr, "usage: %s unit | <b1_held.txt> <train.txt> <seed> <U>\n", argv[0]); return 2; }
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
    int s0 = start(0, 2, (int)W), s1 = start(1, 2, (int)W);
    if (s0 < 0 || s1 < 0) { printf("  FAIL  [b5s-io] st_shard_start refused W=%ld\n", W); return 1; }
    double alone = one(seed, W, STEPS);
    double shard = pair(seed, W, s0, s1);
    double same = pair(seed, W, 0, 0);
    double full = one(seed, W, 2L * STEPS);
    printf("[b5s] seed %u U %ld E %.3f starts %d %d alone %.4f shard %.4f same %.4f full %.4f\n",
           (unsigned)seed, U, (double)STEPS / (double)W, s0, s1, alone, shard, same, full);
    return 0;
}
