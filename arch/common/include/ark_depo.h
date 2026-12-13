/* ark_depo.h - 4b-2 of 30-module/ark-handover.md §8 (first slice: the pure part).
 * The heir key's secret (ark.heir.key, 4b-1) is split with ark_shamir into n
 * shares (n, k from arkr_plan: fewer than 3 peers refused) and share i is
 * wrapped (arkc_box_wrap) to the ark public key of peer i, the peers pinned by
 * `ark peer` (4a). One block per custodian ("AKSS"); the custodian opens only
 * its own; k shares give the heir key back. arkd_stale says when the heir key
 * is no longer the one deposited (it was made again: ark.heir.key is not in
 * the ark.key backup, audit-289) = deposit again (H5).
 * Pure: the coefficient bytes come from the caller (getrandom in the product),
 * (k-1)*32, coefficient j of byte b at coef[(j-1)*32 + b] as in ark_shamir;
 * the ephemeral key of each wrap is fresh (arkc_box_wrap). The wiring (the
 * verb, p-fs, the custodian's discovery) is the next slice. Hosted only.
 * Limits: the header (x, k, node, heir public) is not bound by the wrap's
 * tag (a custodian lied to about x gets a wrong key back, not a key it should
 * not have). */
#ifndef PKERNEL_ARK_DEPO_H
#define PKERNEL_ARK_DEPO_H

#include <stdint.h>
#include "ark_crypto.h"
#include "ark_reshare.h"

#define ARKD_OK      0
#define ARKD_E_ARG   (-1)            /* NULL, bad coef, no heir key */
#define ARKD_E_FEW   ARKR_E_FEW      /* fewer than 3 usable peers */
#define ARKD_E_OPEN  (-4)            /* not ours, wrong key, bad block */

#define ARKD_KEY_LEN 32
#define ARKD_COEF_MAX ((3 - 1) * ARKD_KEY_LEN)   /* k <= 3 for n <= 5 (arkr_plan) */
/* "AKSS" 4, version 1, n 1, k 1, x 1, custodian node 2, 0 2, epoch 4,
 * heir public 32, the wrapped share ARKC_WRAP_LEN */
#define ARKD_BLK_LEN (16 + ARKD_KEY_LEN + ARKC_WRAP_LEN)

typedef struct { uint16_t node; uint8_t pub[32]; } arkd_peer;

/* what was deposited (kept by the owner's node; n 0 = nothing yet) */
typedef struct {
    uint8_t  heir_pub[32];
    uint32_t epoch;
    int      n, k;
    uint16_t node[ARKR_N_MAX];       /* custodian of share x = i+1 */
} arkd_deposit;

/* The coefficient bytes arkd_make will read for npeers usable peers (0 if
 * refused): the caller fills that many from getrandom. */
int arkd_coef_len(const arkd_peer *peers, int npeers);

/* Split heir_sk and wrap share i to the i-th usable peer: the peers by node id
 * ascending, one per node, an all-zero public key skipped; the first n. The
 * blocks and rec are written only on success (n returned); E_FEW / E_ARG leave
 * them untouched. epoch is the caller's count (rec->epoch). */
int arkd_make(const uint8_t heir_sk[ARKD_KEY_LEN], const arkd_peer *peers, int npeers,
              uint32_t epoch, const uint8_t *coef, int coef_len,
              uint8_t blocks[ARKR_N_MAX][ARKD_BLK_LEN], arkd_deposit *rec);

/* The custodian my_node opens its block with its ark secret key: ARKD_OK and
 * share, x, k, heir_pub; or ARKD_E_OPEN with share zero. */
int arkd_open(const uint8_t blk[ARKD_BLK_LEN], uint16_t my_node, const uint8_t my_sk[32],
              uint8_t share[ARKD_KEY_LEN], int *x, int *k, uint8_t heir_pub[32]);

/* 1 = deposit (again): nothing deposited, or the heir key now is not the one
 * deposited; 0 = the deposit stands. */
int arkd_stale(const arkd_deposit *rec, const uint8_t heir_pub_now[32]);

#endif /* PKERNEL_ARK_DEPO_H */
