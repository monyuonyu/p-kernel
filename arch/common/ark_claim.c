/* ark_claim.c - 4c first slice of 30-module/ark-handover.md §8 (test-first stub:
 * nothing inside yet). See ark_claim.h. */
#include <string.h>
#include "ark_claim.h"

int arkd_give(const uint8_t share[ARKD_KEY_LEN], int x, int k, uint32_t epoch,
              const uint8_t heir_pub[32], const uint8_t to_pub[32], uint8_t blk[ARKD_GIVE_LEN])
{
    (void)share; (void)x; (void)k; (void)epoch; (void)heir_pub; (void)to_pub; (void)blk;
    return ARKD_E_ARG;
}

int arkd_take(const uint8_t blk[ARKD_GIVE_LEN], const uint8_t my_sk[32], arkd_got *g)
{
    (void)blk; (void)my_sk;
    if (g) memset(g, 0, sizeof *g);
    return ARKD_E_OPEN;
}

int arkd_recover(const arkd_got *g, int m, uint8_t heir_sk[ARKD_KEY_LEN], unsigned *used)
{
    (void)g; (void)m; (void)used;
    if (heir_sk) memset(heir_sk, 0, ARKD_KEY_LEN);
    return ARKD_E_ARG;
}
