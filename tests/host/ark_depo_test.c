/* tests/host/ark_depo_test.c - 4b-2 first slice of 30-module/ark-handover.md §8
 * (arch/common/ark_depo.c on ark_shamir.c, ark_reshare.c's arkr_plan and the
 * key box of ark_crypto.c). Written before the code. One line per check id:
 *   [arkd-few]   0, 1, 2 usable peers (and 3 with one twice, 3 with one all-zero
 *                key) are refused E_FEW, the blocks and the record untouched
 *   [arkd-plan]  3 -> n3 k2, 4 -> n4 k3, 5 -> n5 k3, 7 -> n5 k3 over the five
 *                smallest node ids (given out of order); the record names them
 *   [arkd-own]   every block opens with its custodian's key and node only: not
 *                with another peer's key, not under another node id, not after a
 *                byte of the wrap is flipped
 *   [arkd-k]     n 3..5: every k-subset of the opened shares gives heir_sk back,
 *                no (k-1)-subset does
 *   [arkd-coef]  an heir key of 32 equal bytes with distinct coefficient bytes:
 *                no share has 32 equal bytes (a coefficient shared by every byte
 *                would leak the byte differences from one share, audit-286 b2)
 *   [arkd-plain] no block holds any 8-byte window of heir_sk or of a share
 *   [arkd-stale] nothing deposited -> stale; deposited with key A: A not stale,
 *                B stale; deposit again with B (epoch 2): the k old shares give
 *                A back, not B, and the new ones give B
 *   [arkd-args]  NULLs, a short coef, arkd_coef_len agrees with arkd_make
 * Falsifiers (run_ark_depo.sh nc):
 *   -DARKD_NC_TWO         (2 peers allowed, n2 k2)  [arkd-few] [arkd-args]
 *                         (args: arkd_coef_len is 0 for two peers; first written
 *                         as few alone, the run said both)
 *   -DARKD_NC_CLEAR       (the share in clear)      [arkd-own] [arkd-plain]
 *   -DARKD_NC_ONECOEF     (one coefficient for all bytes) [arkd-coef]
 *   -DARKD_NC_STALE_NEVER (a deposit never goes stale)    [arkd-stale]
 * Output "SUMMARY: <n> FAIL". */
#include <stdio.h>
#include <string.h>
#include "ark_depo.h"
#include "ark_shamir.h"
#include "ark_crypto.h"

static int fails;
static void check(int ok, const char *what)
{
    printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    fails += !ok;
}

#define NP 7
static uint8_t sk[NP][32];
static arkd_peer pe[NP];
static const uint16_t IDS[NP] = { 9, 2, 14, 5, 30, 1, 7 };   /* out of order */

static void peers_init(void)
{
    for (int i = 0; i < NP; i++) {
        for (int b = 0; b < 32; b++) sk[i][b] = (uint8_t)(0x40 + 7 * i + 3 * b);
        sk[i][0] &= 248; sk[i][31] = (uint8_t)((sk[i][31] & 127) | 64);
        pe[i].node = IDS[i];
        arkc_x25519_base(pe[i].pub, sk[i]);
    }
}
static int sk_of(uint16_t node)
{
    for (int i = 0; i < NP; i++) if (pe[i].node == node) return i;
    return -1;
}
static void heir_fill(uint8_t h[32], uint8_t seed)
{
    for (int b = 0; b < 32; b++) h[b] = (uint8_t)(seed * 31 + b * 17 + 1);
}
static void coef_fill(uint8_t *c, int len, uint8_t seed)
{
    for (int i = 0; i < len; i++) c[i] = (uint8_t)(seed + 1 + i * 7);   /* distinct per byte */
}
static int all_zero(const uint8_t *p, int n) { for (int i = 0; i < n; i++) if (p[i]) return 0; return 1; }
static int holds(const uint8_t *hay, int hn, const uint8_t *needle, int nn)
{
    for (int i = 0; i + 8 <= nn; i++)
        for (int j = 0; j + 8 <= hn; j++)
            if (memcmp(hay + j, needle + i, 8) == 0) return 1;
    return 0;
}

static uint8_t blk[ARKR_N_MAX][ARKD_BLK_LEN];
static arkd_deposit rec;

/* make over the first m peers of pe (in pe's order) */
static int make_m(const uint8_t h[32], const arkd_peer *p, int m, uint32_t ep, uint8_t seed)
{
    uint8_t c[ARKD_COEF_MAX];
    int cl = arkd_coef_len(p, m);
    if (cl < 0 || cl > (int)sizeof c) cl = (int)sizeof c;
    coef_fill(c, cl, seed);
    memset(blk, 0, sizeof blk);
    memset(&rec, 0, sizeof rec);
    return arkd_make(h, p, m, ep, c, cl, blk, &rec);
}
/* open every block of the last make with the named custodian: shares[x-1] */
static int open_all(int n, uint8_t sh[ARKR_N_MAX][32], int *kk)
{
    for (int i = 0; i < n; i++) {
        int s = sk_of(rec.node[i]), x = 0, k = 0;
        uint8_t hp[32];
        if (s < 0) return 0;
        if (arkd_open(blk[i], rec.node[i], sk[s], sh[i], &x, &k, hp) != ARKD_OK) return 0;
        if (x != i + 1 || memcmp(hp, rec.heir_pub, 32) != 0) return 0;
        *kk = k;
    }
    return 1;
}
static int gives(uint8_t sh[ARKR_N_MAX][32], unsigned mask, int n, const uint8_t want[32])
{
    uint8_t xs[ARKR_N_MAX], out[32];
    const uint8_t *ps[ARKR_N_MAX];
    int m = 0;
    for (int i = 0; i < n; i++) if (mask & (1u << i)) { xs[m] = (uint8_t)(i + 1); ps[m] = sh[i]; m++; }
    if (ark_shamir_combine(xs, ps, m, 32, out) != ARKS_OK) return 0;
    return memcmp(out, want, 32) == 0;
}
static int popc(unsigned v) { int c = 0; while (v) { c += (int)(v & 1u); v >>= 1; } return c; }

int main(void)
{
    peers_init();
    uint8_t A[32], B[32], pubA[32];
    heir_fill(A, 1); heir_fill(B, 2);
    arkc_x25519_base(pubA, A);

    {   /* [arkd-few] */
        int ok = 1;
        for (int m = 0; m <= 2; m++) {
            int r = make_m(A, pe, m, 1, 0);
            if (r != ARKD_E_FEW || !all_zero(&blk[0][0], (int)sizeof blk) || rec.n != 0) ok = 0;
        }
        arkd_peer twice[3] = { pe[0], pe[1], pe[0] };
        if (make_m(A, twice, 3, 1, 0) != ARKD_E_FEW || !all_zero(&blk[0][0], (int)sizeof blk)) ok = 0;
        arkd_peer zero[3] = { pe[0], pe[1], pe[2] };
        memset(zero[2].pub, 0, 32);
        if (make_m(A, zero, 3, 1, 0) != ARKD_E_FEW || !all_zero(&blk[0][0], (int)sizeof blk)) ok = 0;
        check(ok, "[arkd-few] 0-2 usable peers (and a twice-named or zero-key third) refused, nothing written");
    }
    {   /* [arkd-plan] */
        static const int M[4] = { 3, 4, 5, 7 }, WN[4] = { 3, 4, 5, 5 }, WK[4] = { 2, 3, 3, 3 };
        int ok = 1;
        for (int t = 0; t < 4; t++) {
            int r = make_m(A, pe, M[t], 1, 0);
            if (r != WN[t] || rec.n != WN[t] || rec.k != WK[t] || rec.epoch != 1 ||
                memcmp(rec.heir_pub, pubA, 32) != 0) ok = 0;
            /* the WN[t] smallest of the first M[t] ids, ascending */
            uint16_t ids[NP]; int c = 0;
            for (int i = 0; i < M[t]; i++) ids[c++] = IDS[i];
            for (int i = 0; i < c; i++) for (int j = i + 1; j < c; j++)
                if (ids[j] < ids[i]) { uint16_t z = ids[i]; ids[i] = ids[j]; ids[j] = z; }
            for (int i = 0; i < WN[t] && ok; i++) if (rec.node[i] != ids[i]) ok = 0;
        }
        check(ok, "[arkd-plan] 3->n3k2 4->n4k3 5->n5k3 7->n5k3 over the smallest node ids, ascending");
    }
    {   /* [arkd-own] */
        int ok = make_m(A, pe, 5, 1, 0) == 5;
        for (int i = 0; ok && i < 5; i++) {
            int s = sk_of(rec.node[i]), x, k;
            uint8_t sh[32], hp[32];
            if (arkd_open(blk[i], rec.node[i], sk[s], sh, &x, &k, hp) != ARKD_OK) ok = 0;
            int o = sk_of(rec.node[(i + 1) % 5]);
            if (arkd_open(blk[i], rec.node[i], sk[o], sh, &x, &k, hp) != ARKD_E_OPEN || !all_zero(sh, 32)) ok = 0;
            if (arkd_open(blk[i], rec.node[(i + 1) % 5], sk[s], sh, &x, &k, hp) != ARKD_E_OPEN) ok = 0;
            uint8_t t[ARKD_BLK_LEN];
            memcpy(t, blk[i], sizeof t);
            t[ARKD_BLK_LEN - 20] ^= 1;
            if (arkd_open(t, rec.node[i], sk[s], sh, &x, &k, hp) != ARKD_E_OPEN) ok = 0;
        }
        check(ok, "[arkd-own] each block opens with its custodian's key and node only (not another's key or node, not tampered)");
    }
    {   /* [arkd-k] */
        int ok = 1;
        for (int n = 3; n <= 5; n++) {
            uint8_t sh[ARKR_N_MAX][32];
            int k = 0;
            if (make_m(A, pe, n, 1, (uint8_t)n) != n || !open_all(n, sh, &k) || k != rec.k) { ok = 0; continue; }
            for (unsigned mask = 1; mask < (1u << n); mask++) {
                int c = popc(mask);
                if (c == k && !gives(sh, mask, n, A)) ok = 0;
                if (c == k - 1 && gives(sh, mask, n, A)) ok = 0;
            }
        }
        check(ok, "[arkd-k] n3..5: every k-subset of opened shares gives the heir key, no (k-1)-subset does");
    }
    {   /* [arkd-coef] */
        uint8_t E[32];
        memset(E, 0x5A, 32);
        uint8_t sh[ARKR_N_MAX][32];
        int k = 0, ok = make_m(E, pe, 5, 1, 9) == 5 && open_all(5, sh, &k);
        for (int i = 0; ok && i < 5; i++) {
            int same = 1;
            for (int b = 1; b < 32; b++) if (sh[i][b] != sh[i][0]) same = 0;
            if (same) ok = 0;
        }
        check(ok, "[arkd-coef] heir key of equal bytes: no share has equal bytes (coefficients per byte)");
    }
    {   /* [arkd-plain] */
        uint8_t sh[ARKR_N_MAX][32];
        int k = 0, ok = make_m(A, pe, 5, 1, 3) == 5 && open_all(5, sh, &k);
        for (int i = 0; ok && i < 5; i++) {
            if (holds(blk[i], ARKD_BLK_LEN, A, 32)) ok = 0;
            for (int j = 0; j < 5; j++) if (holds(blk[i], ARKD_BLK_LEN, sh[j], 32)) ok = 0;
        }
        check(ok, "[arkd-plain] no block holds an 8-byte window of the heir key or of a share");
    }
    {   /* [arkd-stale] */
        uint8_t pubB[32];
        arkc_x25519_base(pubB, B);
        arkd_deposit none;
        memset(&none, 0, sizeof none);
        int ok = arkd_stale(&none, pubA) == 1;
        uint8_t sa[ARKR_N_MAX][32], sb[ARKR_N_MAX][32];
        int k = 0;
        ok = ok && make_m(A, pe, 4, 1, 4) == 4 && open_all(4, sa, &k);
        arkd_deposit ra = rec;
        ok = ok && arkd_stale(&ra, pubA) == 0 && arkd_stale(&ra, pubB) == 1;
        ok = ok && make_m(B, pe, 4, ra.epoch + 1, 5) == 4 && open_all(4, sb, &k) && rec.epoch == 2;
        ok = ok && arkd_stale(&rec, pubB) == 0;
        ok = ok && gives(sa, 0x7u, 4, A) && !gives(sa, 0x7u, 4, B) && gives(sb, 0x7u, 4, B) && !gives(sb, 0x7u, 4, A);
        check(ok, "[arkd-stale] none stale; A stands, B stale; again with B: old shares give A not B, new give B");
    }
    {   /* [arkd-args] */
        uint8_t c[ARKD_COEF_MAX], sh[32], hp[32];
        int x, k, ok = 1;
        coef_fill(c, (int)sizeof c, 0);
        ok = ok && arkd_coef_len(pe, 3) == 32 && arkd_coef_len(pe, 5) == 64 && arkd_coef_len(pe, 2) == 0;
        ok = ok && arkd_make(NULL, pe, 5, 1, c, 64, blk, &rec) == ARKD_E_ARG;
        ok = ok && arkd_make(A, NULL, 5, 1, c, 64, blk, &rec) == ARKD_E_ARG;
        ok = ok && arkd_make(A, pe, 5, 1, NULL, 64, blk, &rec) == ARKD_E_ARG;
        ok = ok && arkd_make(A, pe, 5, 1, c, 63, blk, &rec) == ARKD_E_ARG;   /* short coef */
        ok = ok && arkd_make(A, pe, 5, 1, c, 64, NULL, &rec) == ARKD_E_ARG;
        ok = ok && arkd_open(NULL, 1, sk[0], sh, &x, &k, hp) == ARKD_E_OPEN;
        ok = ok && arkd_stale(NULL, pubA) == 1;
        check(ok, "[arkd-args] NULLs and a short coef refused; arkd_coef_len agrees");
    }
    printf("SUMMARY: %d FAIL\n", fails);
    return fails != 0;
}
