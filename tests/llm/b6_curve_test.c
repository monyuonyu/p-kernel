/*
 * b6_curve_test.c — one arm of [b6-data] (ROADMAP B6, first step; design
 * research/b6-entry.md). A copy of b3_curve_test.c (B3's test is unchanged)
 * with the points U = 1.5, 3 and 6 MB and the modes below.
 *
 * A student of one tier and seed learns the texts (b3_gen.py -> b3_filter.py
 * -> b3_prep.py, one file) one SEQ window per optimiser step, in order
 * (SEQ 32 as B1..B3; lr B6_LR, ST_LR since step 2, 3e-3 in step 1). At each point up to Umax it prints the bits
 * per byte on the independent held text tests/llm/b1_held.txt (331 windows;
 * also its halves held_a, held_b) and on gen_held (teacher texts kept out of
 * training), evaluating inside the one training run.
 *
 * Modes:
 *   plain   the first U bytes of the texts, once
 *   rep4    the first 1.5 MB repeated until U (4 times at 6 MB: as many steps
 *           as plain, a quarter of the unique bytes; a reading)
 *   freeze  plain up to 1.5 MB, then no more steps: the later points are the
 *           same model evaluated again (the negative control NC1)
 * Printed once per arm: held64 = the trained positions whose 64-byte run is
 * also in b1_held (0 after the filter's q5).
 *
 *   b6_curve_test <held.txt> <gen_held.txt> <train.txt> <tier 0|1> <seed>
 *                 <plain|rep4|freeze> <Umax>          exit 0 = ran
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "../../arch/common/llm/student.h"

#define SEQ 32
#define RUN 64
#define LN2 0.69314718055994530942

/* step 2 (research/b6-step2.md): the product rate ST_LR (1e-3, Adam eps 1e-8).
 * Step 1 ran at 3e-3, a pair the product never uses; -DB6_LR=... picks another */
#ifndef B6_LR
#define B6_LR ST_LR
#endif

#ifdef B6_SMOKE   /* seconds-long check of the modes (not the cert): 1/512 of the points */
static const int US[] = { 3072, 6144, 12288 };
#else
static const int US[] = { 1572864, 3145728, 6291456 };
#endif
#define NU ((int)(sizeof US / sizeof US[0]))

static uint8_t held[65536], gen[65536];

static int slurp(const char *path, uint8_t **buf, int cap)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return -1; }
    if (!*buf) *buf = (uint8_t *)malloc((size_t)cap);
    int n = *buf ? (int)fread(*buf, 1, (size_t)cap, f) : -1;
    fclose(f);
    return n;
}

/* bpb over windows [w0, w1) of text t */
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

static uint64_t h64(const uint8_t *p)
{
    uint64_t h = 1469598103934665603ULL;
    for (int i = 0; i < RUN; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* trained positions whose 64-byte run is also somewhere in the held text */
static long held64(const uint8_t *s, long sn, int hn)
{
    int nh = hn - RUN + 1;
    if (nh < 1 || sn < RUN) return 0;
    uint64_t *hs = (uint64_t *)malloc((size_t)nh * sizeof *hs);
    if (!hs) return -1;
    for (int i = 0; i < nh; i++) hs[i] = h64(held + i);
    qsort(hs, (size_t)nh, sizeof *hs, cmp_u64);
    long hit = 0;
    for (long o = 0; o + RUN <= sn; o++) {
        uint64_t h = h64(s + o);
        if (!bsearch(&h, hs, (size_t)nh, sizeof *hs, cmp_u64)) continue;
        for (int i = 0; i < nh; i++)   /* confirm the bytes (hash hits are rare) */
            if (memcmp(held + i, s + o, RUN) == 0) { hit++; break; }
    }
    free(hs);
    return hit;
}

int main(int argc, char **argv)
{
    if (argc != 8) {
        fprintf(stderr, "usage: %s <held> <gen_held> <train> <tier> <seed> <plain|rep4|freeze> <Umax>\n", argv[0]);
        return 2;
    }
    int tier = atoi(argv[4]), umax = atoi(argv[7]);
    uint32_t seed = (uint32_t)strtoul(argv[5], NULL, 10);
    const char *mode = argv[6];
    int rep = !strcmp(mode, "rep4"), freeze = !strcmp(mode, "freeze");
    if (!rep && !freeze && strcmp(mode, "plain")) { printf("[b6] FAIL mode %s\n", mode); return 2; }
    uint8_t *hp = held, *gp = gen, *tr = NULL;
    int hn = slurp(argv[1], &hp, sizeof held);
    int gn = slurp(argv[2], &gp, sizeof gen);
    int tn = slurp(argv[3], &tr, 1 << 24);
    if (hn < SEQ || gn < SEQ || tn < 0) return 2;
    int nu = 0;
    while (nu < NU && US[nu] <= umax) nu++;
    if (nu == 0 || US[nu - 1] != umax) { printf("[b6] FAIL Umax %d is not one of the points\n", umax); return 2; }
    /* the bytes the arm trains on: rep4 and freeze only ever see the first 1.5 MB */
    int need = (rep || freeze) ? US[0] : umax;
    if (tn < need) { printf("[b6] FAIL the texts are %d bytes, %d needed\n", tn, need); return 2; }

    int hw = hn / SEQ;
    long sn = umax;
    uint8_t *s = (uint8_t *)malloc((size_t)sn);
    if (!s) return 2;
    if (rep) {
        for (long o = 0; o < sn; o++) s[o] = tr[o % US[0]];
    } else {
        memcpy(s, tr, (size_t)(freeze ? US[0] : umax));
        if (freeze) memset(s + US[0], 0, (size_t)(sn - US[0]));  /* never trained on */
    }
    long trained = freeze ? US[0] : sn;

    float lr = (float)(B6_LR);
    printf("[b6] arm tier=%s seed=%u mode=%s held64=%ld held_windows=%d lr=%g\n",
           tier == 0 ? "S" : tier == 1 ? "M" : "?", (unsigned)seed, mode,
           held64(s, trained, hn), hw, (double)lr);
    fflush(stdout);

    st_model m;
    if (st_init_tier(&m, seed, tier) != 0) { printf("[b6] FAIL init tier %d\n", tier); return 1; }
    float *logits = (float *)malloc((size_t)SEQ * ST_VOCAB * sizeof(float));
    if (!logits) return 2;
    long k = 0;
    int next = 0;
    for (long o = 0; o + SEQ <= sn && next < nu; o += SEQ) {
        if (o + SEQ <= trained) {
            ST_TRAIN_STEP(&m, s + o, SEQ, logits, lr);
            k++;
        }
        if (o + SEQ == US[next]) {
            int wins = 0, skipped = 0, wa, wb, wg;
            double v = bpb(&m, held, 0, hw, &wins, &skipped);
            double a = bpb(&m, held, 0, hw / 2, &wa, NULL);
            double b = bpb(&m, held, hw / 2, hw, &wb, NULL);
            double g = bpb(&m, gen, 0, gn / SEQ, &wg, NULL);
            printf("[b6] point U=%d k=%ld bpb=%.4f held_a=%.4f held_b=%.4f gen=%.4f wins=%d skipped=%d\n",
                   US[next], k, v, a, b, g, wins, skipped);
            fflush(stdout);
            next++;
        }
    }
    free(logits);
    st_free(&m);
    free(s);
    free(tr);
    if (next != nu) { printf("[b6] FAIL reached %d of %d points\n", next, nu); return 1; }
    printf("[b6] done\n");
    return 0;
}
