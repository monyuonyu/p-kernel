/* ark_life.c - 4c-2 of 30-module/ark-handover.md §8 (test-first stub: nothing
 * inside yet). See ark_life.h. */
#include <string.h>
#include "ark_life.h"

int arkl_body(uint8_t out[ARKL_BODY_LEN], const arkl_note *n) { (void)out; (void)n; return ARKL_E_ARG; }
int arkl_make(uint8_t out[ARKL_REC_LEN], const arkl_note *n, const uint8_t ed_sk[64]) { (void)out; (void)n; (void)ed_sk; return ARKL_E_ARG; }
int arkl_check(const uint8_t rec[ARKL_REC_LEN], uint32_t owner, const uint8_t ed_pub[32], arkl_note *n)
{
    (void)rec; (void)owner; (void)ed_pub;
    if (n) memset(n, 0, sizeof *n);
    return ARKL_E_ARG;
}
void arkl_keep_init(arkl_keep *k, uint32_t owner) { if (k) { memset(k, 0, sizeof *k); k->owner = owner; } }
int arkl_take(arkl_keep *k, const uint8_t rec[ARKL_REC_LEN], const uint8_t ed_pub[32], uint64_t now)
{
    (void)k; (void)rec; (void)ed_pub; (void)now; return ARKL_E_ARG;
}
int arkl_holds(const arkl_keep *k, const uint8_t blk[ARKD_BLK_LEN]) { (void)k; (void)blk; return 0; }
