/* ark_heir.c - see ark_heir.h. Stub first: the test reddens it. */
#include "ark_heir.h"
#include <string.h>

void arkh_init(arkh_custody_t *c) { if (c) memset(c, 0, sizeof *c); }
int arkh_see_heir(arkh_custody_t *c, uint32_t ver, const uint8_t (*heirs)[ARKH_KEY_LEN],
                  int n, uint64_t wait_s, uint64_t now)
{ (void)c; (void)ver; (void)heirs; (void)n; (void)wait_s; (void)now; return ARKH_E_ARG; }
int arkh_see_rec(arkh_custody_t *c, uint32_t ver, uint64_t now)
{ (void)c; (void)ver; (void)now; return ARKH_E_ARG; }
int arkh_offer(arkh_custody_t *c, const uint8_t key[ARKH_KEY_LEN], uint32_t points_ver,
               const uint8_t (*claimed)[ARKH_KEY_LEN], int n_claimed, uint64_t now)
{ (void)c; (void)key; (void)points_ver; (void)claimed; (void)n_claimed; (void)now; return ARKH_E_ARG; }
int arkh_poll(arkh_custody_t *c, const uint8_t key[ARKH_KEY_LEN], uint64_t now)
{ (void)c; (void)key; (void)now; return ARKH_E_ARG; }
