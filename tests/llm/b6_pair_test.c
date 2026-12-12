/*
 * b6_pair_test.c - one arm of [b6-pair] (ROADMAP B6, step 4; design
 * research/b6-step4.md). student_shard_test.c's pair at tier M, lr B6_LR and
 * b6_curve_test.c's points and rulers. student.c is not changed.
 *
 * Mode shard: two M nodes of one seed. Node r walks the first 2*PN bytes of the
 * texts (W = 2*PN/32 windows) from window st_shard_start(r, 2, W), in order,
 * one SEQ window per optimiser step; every K steps both take the plain average
 * (st_round_merge: Adam restarted). At PN/2 and PN bytes a node (0.75 and
 * 1.5 MB) node 0 is evaluated on b1_held (and its halves) and gen_held, after
 * that step's merge. Built with -DB5S_NC_ZERO every node starts at window 0:
 * the arm `same` (the product today; build=nc_zero in the head).
 *
 * Mode solo: one M node, no merge, b6_curve_test's B6_SMOKE points (3, 6 and
 * 12 KB) with its [b6] point lines: DET-P compares them, digit for digit, with
 * b6_curve_test M-1 built with -DB6_SMOKE (the reason the step 3 copy's alone
 * and full may be compared with this tool's arms).
 *
 *   b6_pair_test <held.txt> <gen_held.txt> <train.txt> <seed> <shard|solo>
 *   exit 0 = ran. -DB6_SMOKE: 1/512 of the sizes (PN 3 KB, K 3).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../../arch/common/llm/student.h"

#ifndef ST_SHARD_MAX
#error "st_shard_start is not in student.h (B5 step 12)"
#endif

#define SEQ 32
#define LN2 0.69314718055994530942

#ifndef B6_LR
#define B6_LR 5e-4f
#endif

#ifdef B6_SMOKE
#define PN 3072L        /* bytes a node by the last point */
#define K 3
#else
#define PN 1572864L
#define K 1536
#endif
static const long PTS[] = { PN / 2, PN };
#define NPT 2
static const int SOLO[] = { 3072, 6144, 12288 };   /* b6_curve_test's B6_SMOKE points */
#define NSOLO 3

static uint8_t held[65536], gen[65536];
static int hn, gn;
static uint8_t *tr;
static long trn;
static float *lg;

static int slurp(const char *path, uint8_t *buf, int cap)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return -1; }
    int n = (int)fread(buf, 1, (size_t)cap, f);
    fclose(f);
    return n;
}

/* b6_curve_test.c's bpb: windows [w0, w1) of text t */
static double bpb(st_model *m, const uint8_t *t, int w0, int w1, int *wins, int *skipped)
{
    double s = 0.0; int got = 0, skip = 0;
    for (int w = w0; w < w1; w++) {
        int np = 0;
        float l = st_eval_loss(m, t + w * SEQ, SEQ, &np);
        if (np) { s += l; got++; } else skip++;
    }
    if (wins) *wins = got;
    if (skipped) *skipped = skip;
    return got ? s / got / LN2 : 0.0;
}

/* the four rulers of b6_curve_test, printed after `pre` */
static void point(st_model *m, const char *pre)
{
    int hw = hn / SEQ, wins = 0, skipped = 0, wa, wb, wg;
    double v = bpb(m, held, 0, hw, &wins, &skipped);
    double a = bpb(m, held, 0, hw / 2, &wa, NULL);
    double b = bpb(m, held, hw / 2, hw, &wb, NULL);
    double g = bpb(m, gen, 0, gn / SEQ, &wg, NULL);
    printf("%s bpb=%.4f held_a=%.4f held_b=%.4f gen=%.4f wins=%d skipped=%d\n",
           pre, v, a, b, g, wins, skipped);
    fflush(stdout);
}

static int start(int rank, int n, int w)
{
#if defined(B5S_NC_ZERO)
    (void)rank; (void)n; (void)w; return 0;
#else
    return st_shard_start(rank, n, w);
#endif
}

static void *blob(st_model *m, size_t *len)
{
    size_t cap = st_blob_size(m); void *b = malloc(cap);
    long n = b ? st_save(m, b, cap) : -1;
    if (n < 0) { printf("[b6p] FAIL save\n"); exit(1); }
    *len = (size_t)n; return b;
}

static int solo(uint32_t seed, float lr)
{
    if (trn < SOLO[NSOLO - 1]) { printf("[b6] FAIL the texts are %ld bytes\n", trn); return 2; }
    printf("[b6] solo seed=%u lr=%g\n", (unsigned)seed, (double)lr);
    st_model m;
    if (st_init_tier(&m, seed, ST_TIER_M) != 0) { printf("[b6] FAIL init\n"); return 1; }
    long k = 0; int next = 0;
    for (long o = 0; o + SEQ <= SOLO[NSOLO - 1] && next < NSOLO; o += SEQ) {
        ST_TRAIN_STEP(&m, tr + o, SEQ, lg, lr);
        k++;
        if (o + SEQ == SOLO[next]) {
            char pre[96];
            snprintf(pre, sizeof pre, "[b6] point U=%d k=%ld", SOLO[next], k);
            point(&m, pre);
            next++;
        }
    }
    st_free(&m);
    if (next != NSOLO) { printf("[b6] FAIL reached %d of %d points\n", next, NSOLO); return 1; }
    printf("[b6] done\n");
    return 0;
}

static int shard(uint32_t seed, float lr)
{
    long W = 2 * PN / SEQ, steps = PN / SEQ;
    if (trn < 2 * PN) { printf("[b6p] FAIL the texts are %ld bytes, %ld needed\n", trn, 2 * PN); return 2; }
    int s0 = start(0, 2, (int)W), s1 = start(1, 2, (int)W);
    if (s0 < 0 || s1 < 0) { printf("[b6p] FAIL st_shard_start refused W=%ld\n", W); return 1; }
#if defined(B5S_NC_ZERO)
    const char *build = "nc_zero";
#else
    const char *build = "plain";
#endif
    printf("[b6p] arm mode=shard seed=%u starts=%d,%d windows=%ld K=%d lr=%g build=%s held_windows=%d\n",
           (unsigned)seed, s0, s1, W, K, (double)lr, build, hn / SEQ);
    fflush(stdout);
    st_model a, b;
    if (st_init_tier(&a, seed, ST_TIER_M) != 0 || st_init_tier(&b, seed, ST_TIER_M) != 0) {
        printf("[b6p] FAIL init\n"); return 1;
    }
    uint32_t g = 0; int next = 0;
    for (long i = 0; i < steps; i++) {
        ST_TRAIN_STEP(&a, tr + ((s0 + i) % W) * SEQ, SEQ, lg, lr);
        ST_TRAIN_STEP(&b, tr + ((s1 + i) % W) * SEQ, SEQ, lg, lr);
        if ((i + 1) % K == 0) {
            g++;
            size_t la, lb; void *ba = blob(&a, &la), *bb = blob(&b, &lb);
            const void *pa[1] = { bb }, *pb[1] = { ba };
            size_t lla[1] = { lb }, llb[1] = { la }; uint32_t gs[1] = { g };
            if (st_round_merge(&a, g, pa, lla, gs, 1) != 1 || st_round_merge(&b, g, pb, llb, gs, 1) != 1) {
                printf("[b6p] FAIL merge refused at %u\n", (unsigned)g); return 1;
            }
            free(ba); free(bb);
        }
        if (next < NPT && (i + 1) * SEQ == PTS[next]) {
            char pre[96];
            snprintf(pre, sizeof pre, "[b6p] point U=%ld k=%ld merges=%u", PTS[next], i + 1, (unsigned)g);
            point(&a, pre);
            next++;
        }
    }
    st_free(&a); st_free(&b);
    if (next != NPT) { printf("[b6p] FAIL reached %d of %d points\n", next, NPT); return 1; }
    printf("[b6p] done\n");
    return 0;
}

/* B6 step 5 (research/b6-step5.md): n M nodes of one seed. Node r walks the
 * first n*PN bytes (W = n*PN/32 windows) from window st_shard_start(r, n, W);
 * every K steps ALL blobs are taken first, then each node merges the other
 * n-1 (others in rank order after itself, wrapping), so the merge is
 * symmetric. Node 0 is measured as in shard(). With n = 2 it does what
 * shard() does, step for step: DET-4 compares their [b6p] point lines. */
#define SHARDN_MAX 4
static int shardn(uint32_t seed, float lr, int n)
{
    long W = (long)n * PN / SEQ, steps = PN / SEQ;
    if (n < 2 || n > SHARDN_MAX) { printf("[b6p] FAIL n=%d\n", n); return 2; }
    if (trn < (long)n * PN) { printf("[b6p] FAIL the texts are %ld bytes, %ld needed\n", trn, (long)n * PN); return 2; }
    int s[SHARDN_MAX];
    char starts[64]; int sl = 0;
    for (int r = 0; r < n; r++) {
        s[r] = start(r, n, (int)W);
        if (s[r] < 0) { printf("[b6p] FAIL st_shard_start refused W=%ld\n", W); return 1; }
        sl += snprintf(starts + sl, sizeof starts - (size_t)sl, "%s%d", r ? "," : "", s[r]);
    }
#if defined(B5S_NC_ZERO)
    const char *build = "nc_zero";
#else
    const char *build = "plain";
#endif
    printf("[b6p] arm mode=shard%d seed=%u starts=%s windows=%ld K=%d lr=%g build=%s held_windows=%d\n",
           n, (unsigned)seed, starts, W, K, (double)lr, build, hn / SEQ);
    fflush(stdout);
    st_model m[SHARDN_MAX];
    for (int r = 0; r < n; r++)
        if (st_init_tier(&m[r], seed, ST_TIER_M) != 0) { printf("[b6p] FAIL init\n"); return 1; }
    uint32_t g = 0; int next = 0;
    for (long i = 0; i < steps; i++) {
        for (int r = 0; r < n; r++)
            ST_TRAIN_STEP(&m[r], tr + ((s[r] + i) % W) * SEQ, SEQ, lg, lr);
        if ((i + 1) % K == 0) {
            g++;
            void *bl[SHARDN_MAX]; size_t ln[SHARDN_MAX];
            for (int r = 0; r < n; r++) bl[r] = blob(&m[r], &ln[r]);   /* all first */
            for (int r = 0; r < n; r++) {
                const void *pp[SHARDN_MAX - 1]; size_t pl[SHARDN_MAX - 1]; uint32_t gs[SHARDN_MAX - 1];
                for (int j = 1; j < n; j++) {
                    int o = (r + j) % n;
                    pp[j - 1] = bl[o]; pl[j - 1] = ln[o]; gs[j - 1] = g;
                }
                if (st_round_merge(&m[r], g, pp, pl, gs, n - 1) != n - 1) {
                    printf("[b6p] FAIL merge refused at %u (node %d)\n", (unsigned)g, r); return 1;
                }
            }
            for (int r = 0; r < n; r++) free(bl[r]);
        }
        if (next < NPT && (i + 1) * SEQ == PTS[next]) {
            char pre[96];
            snprintf(pre, sizeof pre, "[b6p] point U=%ld k=%ld merges=%u", PTS[next], i + 1, (unsigned)g);
            point(&m[0], pre);
            next++;
        }
    }
    for (int r = 0; r < n; r++) st_free(&m[r]);
    if (next != NPT) { printf("[b6p] FAIL reached %d of %d points\n", next, NPT); return 1; }
    printf("[b6p] done\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 6) {
        fprintf(stderr, "usage: %s <held> <gen_held> <train> <seed> <shard|shard2|shard4|solo>\n", argv[0]);
        return 2;
    }
    hn = slurp(argv[1], held, sizeof held);
    gn = slurp(argv[2], gen, sizeof gen);
    if (hn < SEQ || gn < SEQ) return 2;
    FILE *f = fopen(argv[3], "rb");
    if (!f) { perror(argv[3]); return 2; }
    fseek(f, 0, SEEK_END); trn = ftell(f); fseek(f, 0, SEEK_SET);
    if (trn > 1L << 24) trn = 1L << 24;
    tr = (uint8_t *)malloc((size_t)trn);
    if (!tr || fread(tr, 1, (size_t)trn, f) != (size_t)trn) { fclose(f); return 2; }
    fclose(f);
    lg = (float *)malloc((size_t)SEQ * ST_VOCAB * sizeof(float));
    if (!lg) return 2;
    uint32_t seed = (uint32_t)strtoul(argv[4], NULL, 10);
    float lr = (float)(B6_LR);
    int rc;
    if (!strcmp(argv[5], "solo")) rc = solo(seed, lr);
    else if (!strcmp(argv[5], "shard")) rc = shard(seed, lr);
    else if (!strcmp(argv[5], "shard2")) rc = shardn(seed, lr, 2);
    else if (!strcmp(argv[5], "shard4")) rc = shardn(seed, lr, 4);
    else { printf("[b6p] FAIL mode %s\n", argv[5]); rc = 2; }
    free(lg); free(tr);
    return rc;
}
