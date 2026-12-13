/* tests/host/ark_shamir_test.c - H1 of 30-module/ark-handover.md §5 and the parts
 * under it (arch/common/ark_shamir.c). One line per check id:
 *   [arks-gf]      GF(2^8): the FIPS-197 §4.2 products (57*83=c1, 57*13=fe), 1 is
 *                  the unit, every a != 0 has exactly one inverse
 *   [arks-h1-k]    n = 3..5, every k in 2..n: every k-subset of the shares gives K
 *                  back (32 bytes), in the given order and reversed
 *   [arks-h1-km1]  the same n, k: no (k-1)-subset gives K back
 *   [arks-len1]    a 1-byte secret, n=5 k=3, every 3-subset
 *   [arks-args]    refused: k < 2, k > n, n > 255, len 0, NULLs, x = 0, a repeated
 *                  x, m < 1; a refused split writes nothing
 * Falsifiers (run_ark_shamir.sh nc): -DARKS_NC_LOW_DEGREE (degree k-2) reddens
 * [arks-h1-km1]; -DARKS_NC_X_BY_INDEX (combine takes x = position+1, not xs)
 * reddens [arks-h1-k] and [arks-len1]; -DARKS_NC_GF_NO_REDUCE (no reduction by 0x11B) reddens
 * [arks-gf]. Output "SUMMARY: <n> FAIL". */
#include <stdio.h>
#include <string.h>
#include "ark_shamir.h"

static int fails;
static void check(int ok, const char *what)
{
    printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    fails += !ok;
}

static uint64_t rs = 0x9E3779B97F4A7C15ull;
static uint8_t rnd8(void)
{
    rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17;
    return (uint8_t)(rs >> 24);
}

#define LEN 32
#define NMAX 5

/* every subset of {0..n-1} of size m: calls f(idx, m) for each; returns the
 * number of subsets for which f said 1 and writes the count of subsets to *all */
static int g_n, g_k;
static uint8_t g_secret[LEN], g_shares[NMAX * LEN];
static size_t g_len;

static int combine_is_secret(const int *idx, int m, int reversed)
{
    uint8_t xs[NMAX], out[LEN];
    const uint8_t *sh[NMAX];
    for (int i = 0; i < m; i++) {
        int j = reversed ? idx[m - 1 - i] : idx[i];
        xs[i] = (uint8_t)(j + 1);
        sh[i] = g_shares + (size_t)j * g_len;
    }
    if (ark_shamir_combine(xs, sh, m, g_len, out) != ARKS_OK) return 0;
    return memcmp(out, g_secret, g_len) == 0;
}

/* over all m-subsets of n: count how many give the secret (both orders must) */
static void subsets(int n, int m, int *hit, int *all)
{
    int idx[NMAX];
    for (int i = 0; i < m; i++) idx[i] = i;
    *hit = 0; *all = 0;
    for (;;) {
        (*all)++;
        if (combine_is_secret(idx, m, 0) && combine_is_secret(idx, m, 1)) (*hit)++;
        int i = m - 1;
        while (i >= 0 && idx[i] == n - m + i) i--;
        if (i < 0) break;
        idx[i]++;
        for (int j = i + 1; j < m; j++) idx[j] = idx[j - 1] + 1;
    }
}

static int split_fresh(int n, int k, size_t len)
{
    uint8_t coef[(NMAX - 1) * LEN];
    g_n = n; g_k = k; g_len = len;
    for (size_t b = 0; b < len; b++) g_secret[b] = rnd8();
    for (size_t b = 0; b < (size_t)(k - 1) * len; b++) coef[b] = rnd8();
    return ark_shamir_split(g_secret, len, n, k, coef, g_shares);
}

int main(void)
{
    char line[200];

    /* [arks-gf] */
    {
        int ok = ark_gf256_mul(0x57, 0x83) == 0xC1 && ark_gf256_mul(0x57, 0x13) == 0xFE &&
                 ark_gf256_mul(0x83, 0x57) == 0xC1;
        int unit = 1, inv = 1;
        for (int a = 0; a < 256; a++) {
            if (ark_gf256_mul((uint8_t)a, 1) != a) unit = 0;
            if (a == 0) continue;
            int c = 0;
            for (int b = 1; b < 256; b++) c += ark_gf256_mul((uint8_t)a, (uint8_t)b) == 1;
            if (c != 1) inv = 0;
        }
        snprintf(line, sizeof line, "[arks-gf] FIPS-197 products %s, unit %s, one inverse each %s",
                 ok ? "yes" : "NO", unit ? "yes" : "NO", inv ? "yes" : "NO");
        check(ok && unit && inv, line);
    }

    /* [arks-h1-k] and [arks-h1-km1] */
    {
        int kbad = 0, kmbad = 0, kall = 0, kmall = 0, splitbad = 0;
        for (int n = 3; n <= 5; n++)
            for (int k = 2; k <= n; k++)
                for (int rep = 0; rep < 4; rep++) {
                    if (split_fresh(n, k, LEN) != ARKS_OK) { splitbad++; continue; }
                    int hit, all;
                    subsets(n, k, &hit, &all);
                    kbad += all - hit; kall += all;
                    subsets(n, k - 1, &hit, &all);
                    kmbad += hit; kmall += all;
                }
        snprintf(line, sizeof line, "[arks-h1-k] every k-subset gives K back: %d of %d subsets failed, %d splits refused",
                 kbad, kall, splitbad);
        check(kbad == 0 && splitbad == 0 && kall > 0, line);
        snprintf(line, sizeof line, "[arks-h1-km1] no (k-1)-subset gives K back: %d of %d subsets did",
                 kmbad, kmall);
        check(kmbad == 0 && kmall > 0 && splitbad == 0, line);
    }

    /* [arks-len1] */
    {
        int bad = 0, hit = 0, all = 0;
        for (int rep = 0; rep < 16; rep++) {
            if (split_fresh(5, 3, 1) != ARKS_OK) { bad++; continue; }
            int h, a;
            subsets(5, 3, &h, &a);
            hit += h; all += a;
        }
        snprintf(line, sizeof line, "[arks-len1] 1-byte secrets: %d of %d subsets, %d splits refused", hit, all, bad);
        check(bad == 0 && all > 0 && hit == all, line);
    }

    /* [arks-args] */
    {
        uint8_t s[LEN] = {1}, coef[(NMAX - 1) * LEN] = {0}, sh[NMAX * LEN], out[LEN];
        memset(sh, 0xAA, sizeof sh);
        int ok = 1;
        ok &= ark_shamir_split(s, LEN, 3, 1, coef, sh) == ARKS_E_ARG;
        ok &= ark_shamir_split(s, LEN, 3, 4, coef, sh) == ARKS_E_ARG;
        ok &= ark_shamir_split(s, LEN, 256, 3, coef, sh) == ARKS_E_ARG;
        ok &= ark_shamir_split(s, 0, 3, 2, coef, sh) == ARKS_E_ARG;
        ok &= ark_shamir_split(NULL, LEN, 3, 2, coef, sh) == ARKS_E_ARG;
        ok &= ark_shamir_split(s, LEN, 3, 2, NULL, sh) == ARKS_E_ARG;
        ok &= ark_shamir_split(s, LEN, 3, 2, coef, NULL) == ARKS_E_ARG;
        int untouched = 1;
        for (size_t i = 0; i < sizeof sh; i++) untouched &= sh[i] == 0xAA;
        const uint8_t *p[3] = { sh, sh + LEN, sh + 2 * LEN };
        uint8_t x0[3] = { 0, 1, 2 }, xd[3] = { 1, 2, 1 }, xg[3] = { 1, 2, 3 };
        ok &= ark_shamir_combine(x0, p, 3, LEN, out) == ARKS_E_ARG;
        ok &= ark_shamir_combine(xd, p, 3, LEN, out) == ARKS_E_ARG;
        ok &= ark_shamir_combine(xg, p, 0, LEN, out) == ARKS_E_ARG;
        ok &= ark_shamir_combine(xg, p, 3, 0, out) == ARKS_E_ARG;
        ok &= ark_shamir_combine(NULL, p, 3, LEN, out) == ARKS_E_ARG;
        ok &= ark_shamir_combine(xg, NULL, 3, LEN, out) == ARKS_E_ARG;
        ok &= ark_shamir_combine(xg, p, 3, LEN, NULL) == ARKS_E_ARG;
        ok &= ark_shamir_split(s, LEN, 3, 2, coef, sh) == ARKS_OK;      /* and a good one passes */
        ok &= ark_shamir_combine(xg, p, 3, LEN, out) == ARKS_OK;
        snprintf(line, sizeof line, "[arks-args] bad arguments refused %s, refused split wrote nothing %s",
                 ok ? "yes" : "NO", untouched ? "yes" : "NO");
        check(ok && untouched, line);
    }

    printf("SUMMARY: %d FAIL\n", fails);
    return fails ? 1 : 0;
}
