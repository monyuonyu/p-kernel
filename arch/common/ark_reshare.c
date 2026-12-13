/* ark_reshare.c - the owner's side of 30-module/ark-handover.md §1 and §3, see
 * ark_reshare.h. Falsifiers (tests only): ARKR_NC_REUSE_KEY keeps K on a split
 * again, ARKR_NC_NEED_AT_K waits until alive < k, ARKR_NC_K_HALF takes k = n/2. */
#include <string.h>
#include "ark_reshare.h"
#include "ark_shamir.h"

int arkr_plan(int peers, int *n, int *k)
{
    if (!n || !k) return ARKR_E_ARG;
    if (peers < 3) return ARKR_E_FEW;          /* §1: 2 custodians either seal at one loss or open with one */
    int nn = peers < ARKR_N_MAX ? peers : ARKR_N_MAX;
#ifdef ARKR_NC_K_HALF
    *k = nn / 2;
#else
    *k = nn / 2 + 1;                           /* majority */
#endif
    *n = nn;
    return ARKR_OK;
}

int arkr_need(int alive, int k)
{
    if (alive < 0 || k < 2 || k > ARKR_N_MAX) return ARKR_E_ARG;
#ifdef ARKR_NC_NEED_AT_K
    return alive < k;
#else
    return alive < k + 1;                      /* §3: one more loss would still leave k */
#endif
}

static int all_zero(const uint8_t *p, int len)
{
    uint8_t acc = 0;
    for (int i = 0; i < len; i++) acc |= p[i];
    return acc == 0;
}

int arkr_reshare(arkr_set *s, int peers, const uint8_t fresh[ARKR_KEY_LEN],
                 const uint8_t *coef)
{
    if (!s || !fresh || !coef) return ARKR_E_ARG;
    int n, k, r = arkr_plan(peers, &n, &k);
    if (r != ARKR_OK) return r;
    const uint8_t *key = fresh;
#ifdef ARKR_NC_REUSE_KEY
    if (s->epoch > 0) key = s->key;            /* the falsifier: the old K again */
    else
#endif
    if (all_zero(fresh, ARKR_KEY_LEN) ||
        (s->epoch > 0 && memcmp(fresh, s->key, ARKR_KEY_LEN) == 0))
        return ARKR_E_KEY;                     /* H5 rests on K' != K */
    uint8_t sh[ARKR_N_MAX * ARKR_KEY_LEN];
    if (ark_shamir_split(key, ARKR_KEY_LEN, n, k, coef, sh) != ARKS_OK) return ARKR_E_ARG;
    memmove(s->key, key, ARKR_KEY_LEN);
    memset(s->share, 0, sizeof s->share);
    memcpy(s->share, sh, (size_t)n * ARKR_KEY_LEN);
    memset(sh, 0, sizeof sh);
    s->n = n;
    s->k = k;
    s->epoch++;
    return ARKR_OK;
}
