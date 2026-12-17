/* ark_claim.h - 4c first slice of 30-module/ark-handover.md §8 (the pure part):
 * the custodian's share given to the heir, and the heir's side that puts the
 * shares back together.
 *
 * arkd_give: after W (ark_heir's ARKH_RELEASE) the custodian wraps the share
 * it opened from its AKSS block (arkd_open) to the heir's X25519 public key,
 * one "AKSG" block. arkd_take: the heir opens a block with its secret key.
 *
 * arkd_recover: the shares the heir collected give the heir key (ark.heir.key)
 * back only if the public key of what was combined is the heir public key that
 * every share of the subset claims. The header of an AKSS / AKSG block (x, k,
 * heir public) is not bound by the wrap's tag (audit-290): a rewritten heir
 * public key, a wrong share, a share of another deposit (epoch) mixed in all
 * end as "no subset matches", never as a wrong key handed back. The subsets of
 * k shares (distinct x, the same claimed k and heir public) are tried in
 * increasing bitmask order of their indices in g; the first that matches wins
 * (one bad custodian among more than k does not block the heir). At most
 * 2^ARKD_GOT_MAX subsets, each one combine and one X25519 base multiplication.
 *
 * What this does NOT check: that the heir public key is the owner's (a forger
 * who could hand out k consistent shares of a key of its own would pass; the
 * owner's signed word on the heir key is the next slice). Pure, hosted only. */
#ifndef PKERNEL_ARK_CLAIM_H
#define PKERNEL_ARK_CLAIM_H

#include <stdint.h>
#include "ark_depo.h"

#define ARKD_E_MISMATCH (-5)          /* recover: k shares or more, no subset matches */
#define ARKD_GOT_MAX    10            /* shares recover looks at (two deposits of five) */

/* "AKSG" 4, version 1, k 1, x 1, 0 1, epoch 4, 0 4, heir public 32, the wrapped share */
#define ARKD_GIVE_LEN (16 + ARKD_KEY_LEN + ARKC_WRAP_LEN)

typedef struct {
    int      x, k;
    uint32_t epoch;
    uint8_t  heir_pub[32];            /* claimed by the block: not trusted */
    uint8_t  share[ARKD_KEY_LEN];
} arkd_got;

/* ARKD_OK and blk; ARKD_E_ARG (NULL, x or k out of 1..ARKR_N_MAX / 2..ARKR_N_MAX,
 * an all-zero to_pub) with blk untouched. */
int arkd_give(const uint8_t share[ARKD_KEY_LEN], int x, int k, uint32_t epoch,
              const uint8_t heir_pub[32], const uint8_t to_pub[32], uint8_t blk[ARKD_GIVE_LEN]);

/* ARKD_OK and g; ARKD_E_OPEN (not this key, a bad block) with g zero. */
int arkd_take(const uint8_t blk[ARKD_GIVE_LEN], const uint8_t my_sk[32], arkd_got *g);

/* ARKD_OK: heir_sk and, if used is not NULL, the bitmask of the indices of g
 * combined. ARKD_E_FEW: no claimed (heir public, k) has k distinct x.
 * ARKD_E_MISMATCH: some do, none matches. ARKD_E_ARG: NULL, m < 0 or > ARKD_GOT_MAX.
 * heir_sk is zero on every error. */
int arkd_recover(const arkd_got *g, int m, uint8_t heir_sk[ARKD_KEY_LEN], unsigned *used);

/* ARK-RECOVER-EPOCH (audit-291): the same, but only the subsets whose shares all
 * claim want_pub are tried (the heir public key in the owner's newest signed note),
 * so k old shares of an earlier deposit sitting first in g do not stop the heir.
 * want_pub NULL: arkd_recover. No subset claims want_pub with k shares: ARKD_E_FEW.
 * -DARKC_NC_ANY_PUB: want_pub ignored ([arkc-epoch] red). */
int arkd_recover_for(const arkd_got *g, int m, const uint8_t want_pub[32],
                     uint8_t heir_sk[ARKD_KEY_LEN], unsigned *used);

#endif /* PKERNEL_ARK_CLAIM_H */
