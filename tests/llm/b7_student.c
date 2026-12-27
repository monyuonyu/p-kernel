/*
 * b7_student.c - a student of student.c as a B7 student (#54): the logp and
 * gen that tests/llm/b7_conv.py's M1..M3 ask for, over stdin/stdout, one line
 * a request. student.c is not changed. No learning: the weights are a fresh
 * st_init_tier (tier, seed) or a blob saved by st_save.
 *
 *   b7_student <S|M|L> <seed> [blob]        (temp 0.8, top_k 40: the chat's)
 *   requests (bytes in hex, lower case):
 *     L <ctx> <cont>         -> "L <sum of ln p(cont | ctx)>"  (%.9g)
 *     G <ctx> <seed> <maxb>  -> "G <the bytes made>"           (st_generate)
 *     S <path>               -> "S <bytes written>"            (st_save)
 *     Q                      -> exit 0
 *   an error -> "E <why>" (a context over ST_MAXSEQ is an error, never cut)
 *
 * -DB7W_NC_SHIFT: L reads the logits of the byte itself, not of the one
 * before it (the off-by-one the self-test W3 must turn red).
 * -DB7W_NC_NOLOAD: the blob is read but never given to st_load (the self-test
 * W6 must turn red).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "../../arch/common/llm/student.h"

#define LINE (8 * ST_MAXSEQ + 64)

static st_model g_m;
static float g_logits[ST_MAXSEQ * ST_VOCAB];

static int unhex(const char *s, uint8_t *out, int cap)
{
    int n = 0;
    if (s[0] == '-' && s[1] == 0)
        return 0;              /* "-" = no bytes */
    while (s[0] && s[1]) {
        unsigned v;
        if (n >= cap || sscanf(s, "%2x", &v) != 1)
            return -1;
        out[n++] = (uint8_t)v;
        s += 2;
    }
    return s[0] ? -1 : n;
}

static void puthex(const uint8_t *b, int n)
{
    if (n == 0)
        fputs("-", stdout);
    for (int i = 0; i < n; i++)
        printf("%02x", b[i]);
}

static int do_logp(const char *hc, const char *hk)
{
    uint8_t buf[ST_MAXSEQ];
    int nc = unhex(hc, buf, ST_MAXSEQ);
    if (nc < 1) {
        puts(nc < 0 ? "E context is not hex or over the window" : "E an empty context");
        return 0;
    }
    int nk = unhex(hk, buf + nc, ST_MAXSEQ - nc);
    if (nk < 1) {
        puts(nk < 0 ? "E continuation is not hex or over the window" : "E an empty continuation");
        return 0;
    }
    int n = nc + nk;
    if (st_forward(&g_m, buf, n, g_logits) < 0) {
        puts("E st_forward");
        return 0;
    }
    double sum = 0.0;
    for (int t = nc; t < n; t++) {
#ifdef B7W_NC_SHIFT
        const float *row = g_logits + (size_t)t * ST_VOCAB;
#else
        const float *row = g_logits + (size_t)(t - 1) * ST_VOCAB;  /* row t-1 predicts byte t */
#endif
        double mx = row[0];
        for (int v = 1; v < ST_VOCAB; v++)
            if (row[v] > mx)
                mx = row[v];
        double z = 0.0;
        for (int v = 0; v < ST_VOCAB; v++)
            z += exp((double)row[v] - mx);
        sum += (double)row[buf[t]] - mx - log(z);
    }
    printf("L %.9g\n", sum);
    return 0;
}

static int do_gen(const char *hc, const char *hs, const char *hm)
{
    uint8_t ctx[ST_MAXSEQ], out[128];
    int nc = unhex(hc, ctx, ST_MAXSEQ);
    unsigned long long seed = strtoull(hs, 0, 10);
    int maxb = atoi(hm);
    if (nc < 1 || maxb < 1 || maxb > 96) {
        puts("E bad G");
        return 0;
    }
    if (nc + maxb > ST_MAXSEQ) {
        puts("E context and answer over the window");
        return 0;
    }
    int k = st_generate(&g_m, ctx, nc, out, maxb, 0.8f, 40, (uint64_t)seed);
    if (k < 0) {
        puts("E st_generate");
        return 0;
    }
    fputs("G ", stdout);
    puthex(out, k);
    putchar('\n');
    return 0;
}

static int do_save(const char *path)
{
    size_t cap = st_blob_size(&g_m);
    void *b = malloc(cap);
    long n = b ? st_save(&g_m, b, cap) : -1;
    FILE *f = n > 0 ? fopen(path, "wb") : 0;
    if (!f || fwrite(b, 1, (size_t)n, f) != (size_t)n) {
        puts("E save");
        if (f)
            fclose(f);
        free(b);
        return 0;
    }
    fclose(f);
    free(b);
    printf("S %ld\n", n);
    return 0;
}

static int load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    void *b = n > 0 ? malloc((size_t)n) : 0;
#ifdef B7W_NC_NOLOAD
    int ok = b && fread(b, 1, (size_t)n, f) == (size_t)n;
#else
    int ok = b && fread(b, 1, (size_t)n, f) == (size_t)n && st_load(&g_m, b, (size_t)n) == 0;
#endif
    fclose(f);
    free(b);
    return ok ? 0 : -1;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fputs("usage: b7_student <S|M|L> <seed> [blob]\n", stderr);
        return 2;
    }
    int tier = !strcmp(argv[1], "S") ? ST_TIER_S : !strcmp(argv[1], "M") ? ST_TIER_M
             : !strcmp(argv[1], "L") ? ST_TIER_L : -1;
    if (tier < 0) {
        fprintf(stderr, "unknown tier '%s' (S, M or L)\n", argv[1]);
        return 2;
    }
    if (st_init_tier(&g_m, (uint32_t)strtoul(argv[2], 0, 10), tier) != 0) {
        fputs("init failed\n", stderr);
        return 1;
    }
    if (argc > 3 && load(argv[3]) != 0) {
        fprintf(stderr, "can not load %s\n", argv[3]);
        return 1;
    }
    static char line[LINE];
    while (fgets(line, sizeof line, stdin)) {
        char a[LINE], b[LINE], c[32], d[32];
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == 'Q')
            break;
        if (line[0] == 'L' && sscanf(line + 1, "%s %s", a, b) == 2)
            do_logp(a, b);
        else if (line[0] == 'G' && sscanf(line + 1, "%s %31s %31s", a, c, d) == 3)
            do_gen(a, c, d);
        else if (line[0] == 'S' && sscanf(line + 1, "%s", a) == 1)
            do_save(a);
        else
            puts("E unknown request");
        fflush(stdout);
    }
    st_free(&g_m);
    return 0;
}
