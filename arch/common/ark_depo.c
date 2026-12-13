/* ark_depo.c - see ark_depo.h. The test's target before the code: every part
 * refuses (run_ark_depo.sh must be red on every check). */
#include <string.h>
#include "ark_depo.h"

int arkd_coef_len(const arkd_peer *peers, int npeers) { (void)peers; (void)npeers; return -1; }

int arkd_make(const uint8_t heir_sk[ARKD_KEY_LEN], const arkd_peer *peers, int npeers,
              uint32_t epoch, const uint8_t *coef, int coef_len,
              uint8_t blocks[ARKR_N_MAX][ARKD_BLK_LEN], arkd_deposit *rec)
{
    (void)heir_sk; (void)peers; (void)npeers; (void)epoch; (void)coef; (void)coef_len;
    (void)blocks; (void)rec;
    return ARKD_E_ARG;
}

int arkd_open(const uint8_t blk[ARKD_BLK_LEN], uint16_t my_node, const uint8_t my_sk[32],
              uint8_t share[ARKD_KEY_LEN], int *x, int *k, uint8_t heir_pub[32])
{
    (void)blk; (void)my_node; (void)my_sk; (void)x; (void)k; (void)heir_pub;
    if (share) memset(share, 0, ARKD_KEY_LEN);
    return ARKD_E_OPEN;
}

int arkd_stale(const arkd_deposit *rec, const uint8_t heir_pub_now[32])
{
    (void)rec; (void)heir_pub_now;
    return 0;
}
