/* ark_reshare.h - the owner's side of 30-module/ark-handover.md §1 and §3: how
 * many custodians (n = min(5, peers), k = majority, fewer than 3 peers = the
 * "to my heir" record cannot be written), when to split again (fewer than k+1
 * custodians alive), and the split again itself, which always takes a NEW key
 * K' (H5: the versions written after it cannot be read with the old shares;
 * the old versions stay readable with them, §4).
 *
 * Pure: the fresh key and the (k-1)*32 coefficient bytes come from the caller
 * (getrandom in the product), so the tests are deterministic. The record
 * itself is sealed by the caller with arkc_aead_seal(set.key, ...). Not yet
 * called by the product (third slice). */
#ifndef PKERNEL_ARK_RESHARE_H
#define PKERNEL_ARK_RESHARE_H

#include <stdint.h>

#define ARKR_OK      0
#define ARKR_E_ARG   (-1)   /* NULL, alive/peers < 0, k out of range */
#define ARKR_E_FEW   (-2)   /* fewer than 3 peers: "to my heir" cannot be written */
#define ARKR_E_KEY   (-3)   /* the fresh key is all zero or the same as the current one */

#define ARKR_N_MAX   5
#define ARKR_KEY_LEN 32

typedef struct {
    uint8_t  key[ARKR_KEY_LEN];               /* K of the versions written from now on */
    uint8_t  share[ARKR_N_MAX][ARKR_KEY_LEN]; /* share i at x = i+1 (ark_shamir) */
    int      n, k;                            /* 0, 0 before the first split */
    uint32_t epoch;                           /* splits so far */
} arkr_set;

/* n = min(5, peers), k = n/2 + 1. ARKR_E_FEW when peers < 3 (n, k untouched). */
int arkr_plan(int peers, int *n, int *k);

/* 1 when the owner must split again (alive < k+1), 0 when not, ARKR_E_ARG. */
int arkr_need(int alive, int k);

/* Split again over `peers` custodians with the fresh key: plan, refuse a fresh
 * key that is all zero or equal to the current one, split it, epoch+1. coef
 * holds (k-1)*32 bytes. On any error the set is left as it was. */
int arkr_reshare(arkr_set *s, int peers, const uint8_t fresh[ARKR_KEY_LEN],
                 const uint8_t *coef);

#endif /* PKERNEL_ARK_RESHARE_H */
