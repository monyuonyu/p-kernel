/* ark_pub.c - see ark_pub.h (stub: the test is written first) */
#include <string.h>
#include "ark_pub.h"

int arkp_make(uint8_t out[ARKP_REC_LEN], uint32_t node, uint32_t seq,
              const uint8_t ark_pub[32], const uint8_t ed_sk[64])
{
    (void)out; (void)node; (void)seq; (void)ark_pub; (void)ed_sk;
    return ARKP_E_ARG;
}
int arkp_accept(arkp_pins *t, uint32_t name_node, const uint8_t rec[ARKP_REC_LEN])
{
    (void)t; (void)name_node; (void)rec;
    return ARKP_E_ARG;
}
const uint8_t *arkp_ark_pub(const arkp_pins *t, uint32_t node)
{
    (void)t; (void)node;
    return NULL;
}
int arkp_forget(arkp_pins *t, uint32_t node)
{
    (void)t; (void)node;
    return 0;
}
