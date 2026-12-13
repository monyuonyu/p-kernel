/* ark_reshare.c - see ark_reshare.h (stub: the test comes first) */
#include "ark_reshare.h"

int arkr_plan(int peers, int *n, int *k) { (void)peers; (void)n; (void)k; return ARKR_E_ARG; }
int arkr_need(int alive, int k) { (void)alive; (void)k; return ARKR_E_ARG; }
int arkr_reshare(arkr_set *s, int peers, const uint8_t fresh[ARKR_KEY_LEN],
                 const uint8_t *coef) { (void)s; (void)peers; (void)fresh; (void)coef; return ARKR_E_ARG; }
