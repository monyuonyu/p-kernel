/*
 * round_curve_test.c — one arm of [round2] (ROADMAP 0-4, second step; design
 * docs/architecture/30-module/research/numeric-rounding-step2.md). A copy of
 * b6_curve_test.c's plain mode (B6's tool is unchanged) with the points
 * U = 48, 96 and 192 KB: a student of one tier and seed learns the first U
 * bytes of the text once, one SEQ window per Adam step, and prints the bits
 * per byte on tests/llm/b1_held.txt (331 windows) at each point, 6 digits.
 * The build's rounding is the arm (run_round2.sh builds it four ways); the
 * head names the build (-DRC_BUILD=...) and the rate (-DRC_LR, default ST_LR;
 * the negative control halves it).
 *
 *   round_curve_test <held.txt> <train.txt> <tier 0|1> <seed> <Umax>   exit 0 = ran
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../../arch/common/llm/student.h"

#define SEQ 32
#define LN2 0.69314718055994530942

#ifndef RC_LR
#define RC_LR ST_LR
#endif
#ifndef RC_BUILD
#define RC_BUILD "unnamed"
#endif

#ifdef RC_SMOKE   /* seconds-long check: 1/16 of the points */
static const int US[] = { 3072, 6144, 12288 };
#else
static const int US[] = { 49152, 98304, 196608 };
#endif
#define NU ((int)(sizeof US / sizeof US[0]))

static uint8_t held[65536];

static int slurp(const char *path, uint8_t **buf, int cap)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return -1; }
    if (!*buf) *buf = (uint8_t *)malloc((size_t)cap);
    int n = *buf ? (int)fread(*buf, 1, (size_t)cap, f) : -1;
    fclose(f);
    return n;
}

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

int main(int argc, char **argv)
{
    if (argc != 6) {
        fprintf(stderr, "usage: %s <held> <train> <tier> <seed> <Umax>\n", argv[0]);
        return 2;
    }
    int tier = atoi(argv[3]), umax = atoi(argv[5]);
    uint32_t seed = (uint32_t)strtoul(argv[4], NULL, 10);
    uint8_t *hp = held, *tr = NULL;
    int hn = slurp(argv[1], &hp, sizeof held);
    int tn = slurp(argv[2], &tr, umax);
    if (hn < SEQ || tn < 0) return 2;
    int nu = 0;
    while (nu < NU && US[nu] <= umax) nu++;
    if (nu == 0 || US[nu - 1] != umax) { printf("[r2] FAIL Umax %d is not one of the points\n", umax); return 2; }
    if (tn < umax) { printf("[r2] FAIL the text is %d bytes, %d needed\n", tn, umax); return 2; }

    int hw = hn / SEQ;
    float lr = (float)(RC_LR);
    printf("[r2] arm build=%s tier=%s seed=%u lr=%g held_windows=%d\n", RC_BUILD,
           tier == 0 ? "S" : tier == 1 ? "M" : "?", (unsigned)seed, (double)lr, hw);
    fflush(stdout);

    st_model m;
    if (st_init_tier(&m, seed, tier) != 0) { printf("[r2] FAIL init tier %d\n", tier); return 1; }
    float *logits = (float *)malloc((size_t)SEQ * ST_VOCAB * sizeof(float));
    if (!logits) return 2;
    long k = 0;
    int next = 0;
    for (long o = 0; o + SEQ <= umax && next < nu; o += SEQ) {
        ST_TRAIN_STEP(&m, tr + o, SEQ, logits, lr);
        k++;
        if (o + SEQ == US[next]) {
            int wins = 0, skipped = 0;
            double v = bpb(&m, held, 0, hw, &wins, &skipped);
            printf("[r2] point U=%d k=%ld bpb=%.6f wins=%d skipped=%d\n", US[next], k, v, wins, skipped);
            fflush(stdout);
            next++;
        }
    }
    free(logits);
    st_free(&m);
    free(tr);
    if (next != nu) { printf("[r2] FAIL reached %d of %d points\n", next, nu); return 1; }
    printf("[r2] done\n");
    return 0;
}
