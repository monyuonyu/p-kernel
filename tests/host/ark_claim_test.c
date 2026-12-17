/* tests/host/ark_claim_test.c - 4c first slice of 30-module/ark-handover.md §8
 * (arch/common/ark_claim.c on ark_depo.c, ark_shamir.c and the key box of
 * ark_crypto.c). Written before the code. One line per check id:
 *   [arkc-give]   every AKSG opens with the heir's secret key only (not with the
 *                 custodian's, not after a byte of the wrap is flipped) and gives
 *                 x, k, epoch, heir public back; no block holds an 8-byte window of
 *                 a share or of the heir key; bad arguments leave the block untouched
 *   [arkc-k]      n 3..5: every k-subset of the taken shares gives the heir key
 *                 (used = that subset); all n give it with used = the first k
 *   [arkc-few]    k-1 shares, and k with one x twice, are E_FEW with the key zero
 *   [arkc-forged] the heir public key rewritten in every AKSS header (audit-290):
 *                 the custodians open them and give them, recover says MISMATCH,
 *                 never OK; the key out is zero
 *   [arkc-bad]    one custodian's share is wrong (n5 k3): all five give the heir
 *                 key, used leaves the wrong one out; the wrong one with two good
 *                 ones only is MISMATCH
 *   [arkc-mix]    two deposits of the same key (epoch 1 and 2): one share of each
 *                 is MISMATCH; one of epoch 1 and two of epoch 2 give the key from
 *                 the two; shares of two heir keys A, B (x1 x2 each): A, the first
 *                 matching subset; A x1 with B x2 only is E_FEW (no claim has k)
 *   [arkc-epoch]  (ARK-RECOVER-EPOCH) k old shares of A (epoch 1) before k new of B
 *                 (epoch 2): arkd_recover_for with B gives B, with A gives A, with a
 *                 key nobody claims E_FEW, with NULL A (as arkd_recover)
 *   [arkc-args]   NULLs, m < 0, m > ARKD_GOT_MAX are E_ARG; m 0 is E_FEW
 * Falsifiers (run_ark_claim.sh nc):
 *   -DARKC_NC_NOCHECK (the first k distinct x combined, the public key not
 *                      compared)                  [arkc-bad] [arkc-forged] [arkc-mix]
 *   -DARKC_NC_FIRSTK  (compared, but only the first subset tried)
 *                                                 [arkc-bad] [arkc-mix]
 *   -DARKC_NC_ANY_PUB (arkd_recover_for ignores want_pub)   [arkc-epoch]
 * Output "SUMMARY: <n> FAIL". */
#include <stdio.h>
#include <string.h>
#include "ark_claim.h"
#include "ark_depo.h"
#include "ark_crypto.h"

static int fails;
static void check(int ok, const char *what)
{
    printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    fails += !ok;
}

#define NP 5
static uint8_t sk[NP][32];
static arkd_peer pe[NP];
static const uint16_t IDS[NP] = { 3, 8, 11, 20, 26 };
static uint8_t hsk[32], hpub[32];                 /* the heir person's X25519 key */

static void key_fill(uint8_t k[32], uint8_t seed)
{
    for (int b = 0; b < 32; b++) k[b] = (uint8_t)(seed * 29 + 5 * b + 3);
    k[0] &= 248; k[31] = (uint8_t)((k[31] & 127) | 64);
}
static void init(void)
{
    for (int i = 0; i < NP; i++) { key_fill(sk[i], (uint8_t)(10 + i)); pe[i].node = IDS[i]; arkc_x25519_base(pe[i].pub, sk[i]); }
    key_fill(hsk, 77); arkc_x25519_base(hpub, hsk);
}
static int sk_of(uint16_t node) { for (int i = 0; i < NP; i++) if (pe[i].node == node) return i; return -1; }
static int all_zero(const uint8_t *p, int n) { for (int i = 0; i < n; i++) if (p[i]) return 0; return 1; }
static int holds(const uint8_t *hay, int hn, const uint8_t *needle, int nn)
{
    for (int i = 0; i + 8 <= nn; i++)
        for (int j = 0; j + 8 <= hn; j++)
            if (memcmp(hay + j, needle + i, 8) == 0) return 1;
    return 0;
}
static int popc(unsigned v) { int c = 0; while (v) { c += (int)(v & 1u); v >>= 1; } return c; }

static uint8_t blk[ARKR_N_MAX][ARKD_BLK_LEN];
static arkd_deposit rec;
static uint8_t gblk[ARKR_N_MAX][ARKD_GIVE_LEN];
static uint8_t shares[ARKR_N_MAX][32];            /* what each custodian opened */

/* deposit h over the first n peers; hook: rewrite the AKSS headers before the
 * custodians open them (forge != NULL: heir public), bad >= 0: that custodian's
 * share flipped before it gives. Every custodian gives to hpub, the heir takes
 * into got. Returns n or -1. */
static int run(const uint8_t h[32], int n, uint32_t ep, uint8_t seed,
               const uint8_t *forge, int bad, arkd_got *got)
{
    uint8_t c[ARKD_COEF_MAX];
    for (int i = 0; i < (int)sizeof c; i++) c[i] = (uint8_t)(seed + 1 + i * 11);
    int cl = arkd_coef_len(pe, n);
    if (arkd_make(h, pe, n, ep, c, cl, blk, &rec) != n) return -1;
    for (int i = 0; i < n; i++) {
        if (forge) memcpy(blk[i] + 16, forge, 32);
        int s = sk_of(rec.node[i]), x = 0, k = 0;
        uint8_t hp[32];
        if (s < 0 || arkd_open(blk[i], rec.node[i], sk[s], shares[i], &x, &k, hp) != ARKD_OK) return -1;
        if (i == bad) shares[i][5] ^= 0x40;
        if (arkd_give(shares[i], x, k, ep, hp, hpub, gblk[i]) != ARKD_OK) return -1;
        if (arkd_take(gblk[i], hsk, &got[i]) != ARKD_OK) return -1;
    }
    return n;
}

int main(void)
{
    init();
    uint8_t A[32], B[32], pubA[32], pubB[32], out[32];
    unsigned used;
    key_fill(A, 1); key_fill(B, 2);
    arkc_x25519_base(pubA, A); arkc_x25519_base(pubB, B);

    {   /* [arkc-give] */
        arkd_got g[ARKR_N_MAX];
        memset(g, 0, sizeof g);
        int ok = run(A, 5, 7, 1, NULL, -1, g) == 5;
        for (int i = 0; ok && i < 5; i++) {
            if (g[i].x != i + 1 || g[i].k != 3 || g[i].epoch != 7 || memcmp(g[i].heir_pub, pubA, 32) != 0 ||
                memcmp(g[i].share, shares[i], 32) != 0) ok = 0;
            arkd_got t;
            int s = sk_of(rec.node[i]);
            if (arkd_take(gblk[i], sk[s], &t) != ARKD_E_OPEN || !all_zero((const uint8_t *)&t, (int)sizeof t)) ok = 0;
            uint8_t f[ARKD_GIVE_LEN];
            memcpy(f, gblk[i], sizeof f);
            f[ARKD_GIVE_LEN - 20] ^= 1;
            if (arkd_take(f, hsk, &t) != ARKD_E_OPEN) ok = 0;
            if (holds(gblk[i], ARKD_GIVE_LEN, A, 32)) ok = 0;
            for (int j = 0; j < 5; j++) if (holds(gblk[i], ARKD_GIVE_LEN, shares[j], 32)) ok = 0;
        }
        uint8_t u[ARKD_GIVE_LEN], z[32];
        memset(u, 0xEE, sizeof u); memset(z, 0, 32);
        if (arkd_give(shares[0], 0, 3, 1, pubA, hpub, u) != ARKD_E_ARG ||
            arkd_give(shares[0], 1, 1, 1, pubA, hpub, u) != ARKD_E_ARG ||
            arkd_give(shares[0], 6, 3, 1, pubA, hpub, u) != ARKD_E_ARG ||
            arkd_give(shares[0], 1, 3, 1, pubA, z, u) != ARKD_E_ARG ||
            arkd_give(NULL, 1, 3, 1, pubA, hpub, u) != ARKD_E_ARG) ok = 0;
        for (int i = 0; i < (int)sizeof u; i++) if (u[i] != 0xEE) ok = 0;
        check(ok, "[arkc-give] AKSG opens with the heir's key only, gives x k epoch heir back, no window of a share or the key");
    }
    {   /* [arkc-k] */
        int ok = 1;
        for (int n = 3; n <= 5; n++) {
            arkd_got g[ARKR_N_MAX];
            if (run(A, n, 1, (uint8_t)(20 + n), NULL, -1, g) != n) { ok = 0; continue; }
            int k = rec.k;
            for (unsigned mask = 1; mask < (1u << n); mask++) {
                if (popc(mask) != k) continue;
                arkd_got s[ARKR_N_MAX];
                int m = 0;
                for (int i = 0; i < n; i++) if (mask & (1u << i)) s[m++] = g[i];
                used = 0;
                if (arkd_recover(s, m, out, &used) != ARKD_OK || memcmp(out, A, 32) != 0 ||
                    used != (1u << k) - 1) ok = 0;
            }
            used = 0;
            if (arkd_recover(g, n, out, &used) != ARKD_OK || memcmp(out, A, 32) != 0 || used != (1u << k) - 1) ok = 0;
        }
        check(ok, "[arkc-k] n3..5: every k-subset gives the heir key; all n give it with the first k");
    }
    {   /* [arkc-few] */
        int ok = 1;
        arkd_got g[ARKR_N_MAX];
        if (run(A, 5, 1, 3, NULL, -1, g) != 5) ok = 0;
        memset(out, 0xAA, 32);
        if (arkd_recover(g, 2, out, NULL) != ARKD_E_FEW || !all_zero(out, 32)) ok = 0;
        arkd_got t[3] = { g[0], g[1], g[0] };
        memset(out, 0xAA, 32);
        if (arkd_recover(t, 3, out, NULL) != ARKD_E_FEW || !all_zero(out, 32)) ok = 0;
        check(ok, "[arkc-few] k-1 shares, and k with an x twice, are E_FEW (key zero)");
    }
    {   /* [arkc-forged] */
        int ok = 1;
        arkd_got g[ARKR_N_MAX];
        for (int n = 3; n <= 5; n++) {
            if (run(A, n, 1, (uint8_t)(40 + n), pubB, -1, g) != n) { ok = 0; continue; }
            for (int i = 0; i < n; i++) if (memcmp(g[i].heir_pub, pubB, 32) != 0) ok = 0;
            memset(out, 0xAA, 32);
            if (arkd_recover(g, n, out, NULL) != ARKD_E_MISMATCH || !all_zero(out, 32)) ok = 0;
        }
        check(ok, "[arkc-forged] heir public rewritten in every AKSS header: MISMATCH, never a key");
    }
    {   /* [arkc-bad] */
        int ok = 1;
        arkd_got g[ARKR_N_MAX];
        if (run(A, 5, 1, 5, NULL, 0, g) != 5) ok = 0;
        used = 0;
        if (arkd_recover(g, 5, out, &used) != ARKD_OK || memcmp(out, A, 32) != 0 ||
            (used & 1u) || popc(used) != 3) ok = 0;
        memset(out, 0xAA, 32);
        if (arkd_recover(g, 3, out, NULL) != ARKD_E_MISMATCH || !all_zero(out, 32)) ok = 0;
        check(ok, "[arkc-bad] one wrong share of five: the key from the others; wrong one with two good: MISMATCH");
    }
    {   /* [arkc-mix] */
        int ok = 1;
        arkd_got e1[ARKR_N_MAX], e2[ARKR_N_MAX], m3[3];
        if (run(A, 3, 1, 60, NULL, -1, e1) != 3 || run(A, 3, 2, 61, NULL, -1, e2) != 3) ok = 0;
        m3[0] = e1[0]; m3[1] = e2[1];
        memset(out, 0xAA, 32);
        if (arkd_recover(m3, 2, out, NULL) != ARKD_E_MISMATCH || !all_zero(out, 32)) ok = 0;
        m3[2] = e2[2];
        used = 0;
        if (arkd_recover(m3, 3, out, &used) != ARKD_OK || memcmp(out, A, 32) != 0 || used != 6u) ok = 0;

        arkd_got a[ARKR_N_MAX], b[ARKR_N_MAX], ab[4];
        if (run(A, 3, 1, 62, NULL, -1, a) != 3 || run(B, 3, 1, 63, NULL, -1, b) != 3) ok = 0;
        ab[0] = a[0]; ab[1] = b[1];
        if (arkd_recover(ab, 2, out, NULL) != ARKD_E_FEW) ok = 0;
        ab[0] = a[0]; ab[1] = a[1]; ab[2] = b[0]; ab[3] = b[1];
        used = 0;
        if (arkd_recover(ab, 4, out, &used) != ARKD_OK || memcmp(out, A, 32) != 0 || used != 3u) ok = 0;
        (void)pubB;
        check(ok, "[arkc-mix] epochs: one each MISMATCH, 1+2 the key from the two; A and B: A, A x1 + B x2 E_FEW");
    }
    {   /* [arkc-epoch] ARK-RECOVER-EPOCH: k old shares (A, epoch 1) first, then k new (B, epoch 2) */
        int ok = 1;
        uint8_t C[32], pubC[32];
        key_fill(C, 3); arkc_x25519_base(pubC, C);
        arkd_got o[ARKR_N_MAX], w[ARKR_N_MAX], g4[4];
        if (run(A, 3, 1, 70, NULL, -1, o) != 3 || run(B, 3, 2, 71, NULL, -1, w) != 3) ok = 0;
        g4[0] = o[0]; g4[1] = o[1]; g4[2] = w[0]; g4[3] = w[1];
        used = 0; memset(out, 0xAA, 32);
        if (arkd_recover_for(g4, 4, pubB, out, &used) != ARKD_OK || memcmp(out, B, 32) != 0 || used != 12u) ok = 0;
        used = 0;
        if (arkd_recover_for(g4, 4, pubA, out, &used) != ARKD_OK || memcmp(out, A, 32) != 0 || used != 3u) ok = 0;
        memset(out, 0xAA, 32);
        if (arkd_recover_for(g4, 4, pubC, out, NULL) != ARKD_E_FEW || !all_zero(out, 32)) ok = 0;
        used = 0;
        if (arkd_recover_for(g4, 4, NULL, out, &used) != ARKD_OK || memcmp(out, A, 32) != 0 || used != 3u) ok = 0;
        check(ok, "[arkc-epoch] old A first, new B: want B gives B (used 12), want A gives A, want C E_FEW, NULL A");
    }
    {   /* [arkc-args] */
        int ok = 1;
        arkd_got g[ARKR_N_MAX];
        if (run(A, 3, 1, 9, NULL, -1, g) != 3) ok = 0;
        arkd_got big[ARKD_GOT_MAX + 1];
        memset(big, 0, sizeof big);
        if (arkd_recover(NULL, 2, out, NULL) != ARKD_E_ARG ||
            arkd_recover(g, 2, NULL, NULL) != ARKD_E_ARG ||
            arkd_recover(g, -1, out, NULL) != ARKD_E_ARG ||
            arkd_recover(big, ARKD_GOT_MAX + 1, out, NULL) != ARKD_E_ARG ||
            arkd_recover(g, 0, out, NULL) != ARKD_E_FEW) ok = 0;
        arkd_got t;
        if (arkd_take(NULL, hsk, &t) != ARKD_E_OPEN || arkd_take(gblk[0], NULL, &t) != ARKD_E_OPEN ||
            arkd_take(gblk[0], hsk, NULL) != ARKD_E_OPEN) ok = 0;
        check(ok, "[arkc-args] NULLs and m out of range are E_ARG, m 0 is E_FEW, take refuses NULLs");
    }
    printf("SUMMARY: %d FAIL\n", fails);
    return fails ? 1 : 0;
}
