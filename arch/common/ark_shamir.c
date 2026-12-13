/* ark_shamir.c - see ark_shamir.h (ark-handover.md §1, H1). First slice: the
 * stub that the test reddens before the real parts go in. */
#include "ark_shamir.h"

uint8_t ark_gf256_mul(uint8_t a, uint8_t b)
{
    (void)a; (void)b;
    return 0;
}

int ark_shamir_split(const uint8_t *secret, size_t len, int n, int k,
                     const uint8_t *coef, uint8_t *shares)
{
    (void)secret; (void)len; (void)n; (void)k; (void)coef; (void)shares;
    return ARKS_E_ARG;
}

int ark_shamir_combine(const uint8_t *xs, const uint8_t *const *shares, int m,
                       size_t len, uint8_t *out)
{
    (void)xs; (void)shares; (void)m; (void)len; (void)out;
    return ARKS_E_ARG;
}
