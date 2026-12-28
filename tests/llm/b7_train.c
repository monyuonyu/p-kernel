/*
 * b7_train.c - B7's learning step (research/b7-learn1.md §3): train a student
 * of student.c on a text the way the product's `baby <rounds> <lr> <seqlen>`
 * does (student_shell.c sleep_rounds: st_held_split, the train windows w *
 * seqlen read with wrap, ST_TRAIN_STEP each, `rounds` times), and save the
 * weights with st_save (the bytes of ns1_student.bin). student.c is not
 * changed and nothing here reads the B7 bundle.
 *
 *   b7_train <S|M|L> <seed> <text> <rounds> <lr> <seqlen> <out.blob>
 *   prints  "T corpus <n> train <w> held <h> before <nats> after <nats> windows <k>"
 *
 * Under 3 windows the held set would wrap into the train bytes: refused, as
 * the product's baby refuses (st_held_measurable), exit 3.
 * -DB7T_NC_NOSTEP: the Adam step is skipped (the weights stay the birth's; the
 * self-test L2 must turn red).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../../arch/common/llm/student.h"
#include "../../arch/common/llm/held_indep.h"

static st_model g_m;
static uint8_t *g_c;
static int g_n;

static void window(uint8_t *dst, int off, int len)
{
    for (int i = 0; i < len; i++)
        dst[i] = g_c[(off + i) % g_n];
}

static double held(int seqlen, int train_end, int count)
{
    uint8_t buf[ST_MAXSEQ];
    double s = 0.0;
    int got = 0;
    for (int w = 0; w < count; w++) {
        int np = 0;
        window(buf, train_end + w * seqlen, seqlen);
        float l = st_eval_loss(&g_m, buf, seqlen, &np);
        if (np) {
            s += l;
            got++;
        }
    }
    return got ? s / got : 0.0;
}

static int read_all(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    g_c = n > 0 ? malloc((size_t)n) : 0;
    int ok = g_c && fread(g_c, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    g_n = ok ? (int)n : 0;
    return ok ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc != 8) {
        fputs("usage: b7_train <S|M|L> <seed> <text> <rounds> <lr> <seqlen> <out.blob>\n", stderr);
        return 2;
    }
    int tier = !strcmp(argv[1], "S") ? ST_TIER_S : !strcmp(argv[1], "M") ? ST_TIER_M
             : !strcmp(argv[1], "L") ? ST_TIER_L : -1;
    int rounds = atoi(argv[4]);
    float lr = (float)strtod(argv[5], 0);
    int seqlen = atoi(argv[6]);
    if (tier < 0 || rounds < 1 || !(lr > 0.0f) || seqlen < 2 || seqlen > ST_MAXSEQ) {
        fputs("bad tier, rounds, lr or seqlen\n", stderr);
        return 2;
    }
    if (read_all(argv[3]) != 0) {
        fprintf(stderr, "can not read %s\n", argv[3]);
        return 1;
    }
    if (!st_held_measurable(g_n, seqlen)) {
        fprintf(stderr, "corpus %d B is under 3 windows of %d: not training\n", g_n, seqlen);
        return 3;
    }
    if (st_init_tier(&g_m, (uint32_t)strtoul(argv[2], 0, 0), tier) != 0) {
        fputs("init failed\n", stderr);
        return 1;
    }
    st_split sp = st_held_split(g_n, seqlen);
    int train_end = sp.trainw * seqlen;
    double pre = held(seqlen, train_end, sp.heldw);
    uint8_t buf[ST_MAXSEQ];
    float *logits = malloc((size_t)seqlen * ST_VOCAB * sizeof(float));
    if (!logits)
        return 1;
    long k = 0;
    for (int r = 0; r < rounds; r++) {
        for (int w = 0; w < sp.trainw; w++) {
            window(buf, w * seqlen, seqlen);
#ifdef B7T_NC_NOSTEP
            st_zero_grad(&g_m);
            st_forward(&g_m, buf, seqlen, logits);
            st_backward(&g_m, buf, seqlen);
#else
            ST_TRAIN_STEP(&g_m, buf, seqlen, logits, lr);
#endif
            k++;
        }
    }
    free(logits);
    double post = held(seqlen, train_end, sp.heldw);
    if (!st_model_finite(&g_m)) {
        fputs("non-finite weights: not saved\n", stderr);
        return 4;
    }
    size_t cap = st_blob_size(&g_m);
    void *b = malloc(cap);
    long n = b ? st_save(&g_m, b, cap) : -1;
    FILE *f = n > 0 ? fopen(argv[7], "wb") : 0;
    if (!f || fwrite(b, 1, (size_t)n, f) != (size_t)n) {
        fputs("save failed\n", stderr);
        return 1;
    }
    fclose(f);
    free(b);
    printf("T corpus %d train %d held %d before %.6f after %.6f windows %ld\n",
           g_n, sp.trainw, sp.heldw, pre, post, k);
    st_free(&g_m);
    free(g_c);
    return 0;
}
