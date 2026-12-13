/* tests/host/ark_reshare_test.c - H5 of 30-module/ark-handover.md §5 and the
 * numbers of §1/§3 (arch/common/ark_reshare.c, with ark_shamir.c and the AEAD of
 * ark_crypto.c). One line per check id:
 *   [arkr-plan]   peers 0-2 refused (E_FEW); 3 -> n3 k2, 4 -> n4 k3, 5 -> n5 k3,
 *                 9 -> n5 k3
 *   [arkr-need]   split again when alive < k+1: k3 alive 4 no, 3 and 2 yes;
 *                 k2 alive 3 no, 2 yes
 *   [arkr-h5]     5 custodians, version 1 sealed with K; 3 die, split again over
 *                 4 with K', version 2 sealed with K'. Every k-subset of the OLD
 *                 shares (and all five) opens version 1 (§4: old versions stay
 *                 readable) and none opens version 2; every k-subset of the new
 *                 shares opens version 2; epoch 1 -> 2
 *   [arkr-same]   a fresh key equal to the current K, or all zero, is refused
 *                 (E_KEY) and the set is left as it was
 *   [arkr-args]   NULLs, peers 2 on a live set (E_FEW, set unchanged), bad k/alive
 * Falsifiers (run_ark_reshare.sh nc):
 *   -DARKR_NC_REUSE_KEY (split again keeps K) [arkr-h5] [arkr-same]
 *   -DARKR_NC_NEED_AT_K (alive < k)            [arkr-need]
 *   -DARKR_NC_K_HALF    (k = n/2)              [arkr-plan] [arkr-h5] (h5 checks k 3)
 * Output "SUMMARY: <n> FAIL". */
#include <stdio.h>
#include <string.h>
#include "ark_reshare.h"
#include "ark_shamir.h"
#include "ark_crypto.h"

static int fails;
static void check(int ok, const char *what)
{
    printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    fails += !ok;
}

static const uint8_t NONCE1[12] = {1}, NONCE2[12] = {2};
static const uint8_t AAD[] = "self/rec";
static const uint8_t PT1[] = "version 1: before the split again";
static const uint8_t PT2[] = "version 2: after the split again!";
#define PLEN (sizeof PT1)

static void coef_fill(uint8_t *c, int k, uint8_t seed)
{
    for (int i = 0; i < (k - 1) * ARKR_KEY_LEN; i++) c[i] = (uint8_t)(seed + 37 * i + 1);
}

static int popcount(unsigned v) { int c = 0; while (v) { c += v & 1; v >>= 1; } return c; }

/* combine the shares picked by mask (bit i = share i at x=i+1) and try to open */
static int opens(const uint8_t sh[][ARKR_KEY_LEN], unsigned mask, const uint8_t *ct,
                 const uint8_t tag[16], const uint8_t nonce[12], const uint8_t *want)
{
    uint8_t xs[ARKR_N_MAX], key[ARKR_KEY_LEN], pt[PLEN];
    const uint8_t *p[ARKR_N_MAX];
    int m = 0;
    for (int i = 0; i < ARKR_N_MAX; i++)
        if (mask & (1u << i)) { xs[m] = (uint8_t)(i + 1); p[m] = sh[i]; m++; }
    if (ark_shamir_combine(xs, p, m, ARKR_KEY_LEN, key) != ARKS_OK) return 0;
    if (arkc_aead_open(key, nonce, AAD, sizeof AAD, ct, PLEN, tag, pt) != 0) return 0;
    return memcmp(pt, want, PLEN) == 0;
}

int main(void)
{
    char line[240];
    int n, k, ok;

    /* [arkr-plan] */
    {
        static const int want[10][2] = { {-1,-1},{-1,-1},{-1,-1},{3,2},{4,3},{5,3},{5,3},{5,3},{5,3},{5,3} };
        ok = 1;
        for (int p = 0; p <= 9; p++) {
            n = k = -1;
            int r = arkr_plan(p, &n, &k);
            if (want[p][0] < 0) ok &= (r == ARKR_E_FEW && n == -1 && k == -1);
            else ok &= (r == ARKR_OK && n == want[p][0] && k == want[p][1]);
        }
        check(ok, "[arkr-plan] peers 0-2 refused; 3->n3k2, 4->n4k3, 5..9->n5k3");
    }

    /* [arkr-need] */
    ok = arkr_need(4, 3) == 0 && arkr_need(3, 3) == 1 && arkr_need(2, 3) == 1
      && arkr_need(3, 2) == 0 && arkr_need(2, 2) == 1;
    check(ok, "[arkr-need] split again when alive < k+1 (k3: 4 no, 3/2 yes; k2: 3 no, 2 yes)");

    /* [arkr-h5] */
    {
        arkr_set s;
        uint8_t K1[ARKR_KEY_LEN], K2[ARKR_KEY_LEN], coef[(ARKR_N_MAX - 1) * ARKR_KEY_LEN];
        uint8_t ct1[PLEN], ct2[PLEN], tag1[16], tag2[16];
        uint8_t old[ARKR_N_MAX][ARKR_KEY_LEN];
        memset(&s, 0, sizeof s);
        memset(K1, 0x11, sizeof K1); K1[0] = 0x5A;
        memset(K2, 0x22, sizeof K2); K2[0] = 0xA5;
        coef_fill(coef, 3, 7);
        int r1 = arkr_reshare(&s, 5, K1, coef);
        int n1 = s.n, k1 = s.k; uint32_t e1 = s.epoch;
        arkc_aead_seal(s.key, NONCE1, AAD, sizeof AAD, PT1, PLEN, ct1, tag1);
        memcpy(old, s.share, sizeof old);
        int need = arkr_need(2, s.k);                       /* 3 of 5 died */
        coef_fill(coef, 3, 91);
        int r2 = arkr_reshare(&s, 4, K2, coef);
        arkc_aead_seal(s.key, NONCE2, AAD, sizeof AAD, PT2, PLEN, ct2, tag2);

        int old_v1 = 0, old_v2 = 0, subsets_old = 0, new_v2 = 0, subsets_new = 0;
        for (unsigned m = 1; m < (1u << 5); m++) {
            if (popcount(m) != k1 && m != 0x1F) continue;
            subsets_old++;
            old_v1 += opens((const uint8_t (*)[ARKR_KEY_LEN])old, m, ct1, tag1, NONCE1, PT1);
            old_v2 += opens((const uint8_t (*)[ARKR_KEY_LEN])old, m, ct2, tag2, NONCE2, PT2);
        }
        for (unsigned m = 1; m < (1u << 4); m++) {
            if (popcount(m) != s.k) continue;
            subsets_new++;
            new_v2 += opens((const uint8_t (*)[ARKR_KEY_LEN])s.share, m, ct2, tag2, NONCE2, PT2);
        }
        ok = r1 == ARKR_OK && n1 == 5 && k1 == 3 && e1 == 1 && need == 1
          && r2 == ARKR_OK && s.n == 4 && s.k == 3 && s.epoch == 2
          && subsets_old == 11 && old_v1 == 11 && old_v2 == 0
          && subsets_new == 4 && new_v2 == 4;
        snprintf(line, sizeof line,
                 "[arkr-h5] old shares open v1 %d/%d, v2 %d/%d; new shares open v2 %d/%d; epoch %u",
                 old_v1, subsets_old, old_v2, subsets_old, new_v2, subsets_new, (unsigned)s.epoch);
        check(ok, line);
    }

    /* [arkr-same] */
    {
        arkr_set s, before;
        uint8_t K1[ARKR_KEY_LEN], Z[ARKR_KEY_LEN], coef[(ARKR_N_MAX - 1) * ARKR_KEY_LEN];
        memset(&s, 0, sizeof s);
        memset(K1, 0x33, sizeof K1);
        memset(Z, 0, sizeof Z);
        coef_fill(coef, 3, 3);
        ok = arkr_reshare(&s, 5, K1, coef) == ARKR_OK;
        memcpy(&before, &s, sizeof s);
        coef_fill(coef, 3, 44);
        ok &= arkr_reshare(&s, 5, K1, coef) == ARKR_E_KEY && memcmp(&s, &before, sizeof s) == 0;
        ok &= arkr_reshare(&s, 5, Z, coef) == ARKR_E_KEY && memcmp(&s, &before, sizeof s) == 0;
        arkr_set e; memset(&e, 0, sizeof e);
        ok &= arkr_reshare(&e, 5, Z, coef) == ARKR_E_KEY && e.epoch == 0;
        check(ok, "[arkr-same] the current K or an all-zero key is refused, set unchanged");
    }

    /* [arkr-args] */
    {
        arkr_set s, before;
        uint8_t K1[ARKR_KEY_LEN], K2[ARKR_KEY_LEN], coef[(ARKR_N_MAX - 1) * ARKR_KEY_LEN];
        memset(&s, 0, sizeof s);
        memset(K1, 0x44, sizeof K1);
        memset(K2, 0x55, sizeof K2);
        coef_fill(coef, 3, 5);
        ok = arkr_reshare(&s, 4, K1, coef) == ARKR_OK;
        memcpy(&before, &s, sizeof s);
        ok &= arkr_reshare(&s, 2, K2, coef) == ARKR_E_FEW && memcmp(&s, &before, sizeof s) == 0;
        ok &= arkr_reshare(NULL, 5, K2, coef) == ARKR_E_ARG;
        ok &= arkr_reshare(&s, 5, NULL, coef) == ARKR_E_ARG;
        ok &= arkr_reshare(&s, 5, K2, NULL) == ARKR_E_ARG && memcmp(&s, &before, sizeof s) == 0;
        ok &= arkr_plan(5, NULL, &k) == ARKR_E_ARG && arkr_plan(5, &n, NULL) == ARKR_E_ARG;
        ok &= arkr_need(-1, 3) == ARKR_E_ARG && arkr_need(3, 1) == ARKR_E_ARG
           && arkr_need(3, ARKR_N_MAX + 1) == ARKR_E_ARG;
        check(ok, "[arkr-args] NULLs, peers 2 on a live set (E_FEW, unchanged), bad alive/k");
    }

    printf("SUMMARY: %d FAIL\n", fails);
    return fails ? 1 : 0;
}
