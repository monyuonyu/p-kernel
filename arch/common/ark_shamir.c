/* ark_shamir.c - see ark_shamir.h (ark-handover.md §1, H1).
 *
 * Split: for each byte b, the polynomial f(x) = s_b + c_1 x + ... + c_{k-1} x^{k-1}
 * over GF(2^8); share i is f(i+1) (Horner). Combine: Lagrange at x = 0,
 * s = sum_i y_i * prod_{j != i} x_j / (x_j - x_i), and in GF(2^8) minus is xor.
 * Falsifiers (tests/host/run_ark_shamir.sh nc): -DARKS_NC_LOW_DEGREE (the top
 * coefficient is 0: k-1 shares are enough), -DARKS_NC_X_BY_INDEX (combine
 * ignores xs and takes position+1), -DARKS_NC_GF_NO_REDUCE (no reduction). */
#include "ark_shamir.h"

/* a*b mod x^8+x^4+x^3+x+1, eight rounds with masks (no branch, no table) */
uint8_t ark_gf256_mul(uint8_t a, uint8_t b)
{
    unsigned p = 0, aa = a, bb = b;
    for (int i = 0; i < 8; i++) {
        p ^= aa & (0u - (bb & 1u));
        unsigned hi = (aa >> 7) & 1u;
        aa = (aa << 1) & 0xFFu;
#ifndef ARKS_NC_GF_NO_REDUCE
        aa ^= 0x1Bu & (0u - hi);
#else
        (void)hi;
#endif
        bb >>= 1;
    }
    return (uint8_t)p;
}

/* a^254 = a^-1 for a != 0 (0 -> 0); square-and-multiply over the fixed exponent */
static uint8_t gf_inv(uint8_t a)
{
    uint8_t r = 1, x = a;
    unsigned e = 254;
    for (int i = 0; i < 8; i++) {
        uint8_t m = ark_gf256_mul(r, x);
        uint8_t take = (uint8_t)(0u - (e & 1u));
        r = (uint8_t)((m & take) | (r & (uint8_t)~take));
        x = ark_gf256_mul(x, x);
        e >>= 1;
    }
    return r;
}

int ark_shamir_split(const uint8_t *secret, size_t len, int n, int k,
                     const uint8_t *coef, uint8_t *shares)
{
    if (!secret || !coef || !shares || len == 0 || k < 2 || k > n || n > ARKS_N_MAX)
        return ARKS_E_ARG;
    for (int i = 0; i < n; i++) {
        uint8_t x = (uint8_t)(i + 1);
        for (size_t b = 0; b < len; b++) {
            uint8_t y = 0;
            for (int j = k - 1; j >= 1; j--) {           /* Horner, top first */
                uint8_t c = coef[(size_t)(j - 1) * len + b];
#ifdef ARKS_NC_LOW_DEGREE
                if (j == k - 1) c = 0;
#endif
                y = (uint8_t)(ark_gf256_mul(y, x) ^ c);
            }
            y = (uint8_t)(ark_gf256_mul(y, x) ^ secret[b]);
            shares[(size_t)i * len + b] = y;
        }
    }
    return ARKS_OK;
}

int ark_shamir_combine(const uint8_t *xs, const uint8_t *const *shares, int m,
                       size_t len, uint8_t *out)
{
    if (!xs || !shares || !out || m < 1 || m > ARKS_N_MAX || len == 0) return ARKS_E_ARG;
    for (int i = 0; i < m; i++) {
        if (xs[i] == 0 || !shares[i]) return ARKS_E_ARG;
        for (int j = 0; j < i; j++)
            if (xs[j] == xs[i]) return ARKS_E_ARG;
    }
    for (size_t b = 0; b < len; b++) out[b] = 0;
    for (int i = 0; i < m; i++) {
#ifndef ARKS_NC_X_BY_INDEX
        uint8_t xi = xs[i];
#else
        uint8_t xi = (uint8_t)(i + 1);
#endif
        uint8_t num = 1, den = 1;                         /* basis l_i(0) = num/den */
        for (int j = 0; j < m; j++) {
            if (j == i) continue;
#ifndef ARKS_NC_X_BY_INDEX
            uint8_t xj = xs[j];
#else
            uint8_t xj = (uint8_t)(j + 1);
#endif
            num = ark_gf256_mul(num, xj);
            den = ark_gf256_mul(den, (uint8_t)(xj ^ xi));
        }
        uint8_t li = ark_gf256_mul(num, gf_inv(den));
        for (size_t b = 0; b < len; b++)
            out[b] ^= ark_gf256_mul(shares[i][b], li);
    }
    return ARKS_OK;
}
