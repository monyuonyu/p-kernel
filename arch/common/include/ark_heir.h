/* ark_heir.h - one custodian's side of the handover (30-module/ark-handover.md
 * §2, H2-H4): what a node that holds a share of someone's record key does
 * with an heir's offer. Pure logic, no clock and no crypto inside: the caller
 * hands in its own clock (seconds, monotonic) and only versions whose owner
 * signature (self/heir, self/rec) or heir signature (the offer) it has
 * already checked. Second slice: not yet called by the product.
 *
 * The rules (§2): an offer is kept only if its key is in the LATEST self/heir
 * this custodian knows (not the version the offer points at); it is released
 * W seconds after it arrived, by this custodian's clock, unless before that
 * the custodian saw a self/rec or self/heir version NEWER than the largest it
 * knew when the offer arrived (newer = a larger version number, never a time;
 * fixing the heirs is a sign of life too, so it drops every waiting offer).
 * A dropped offer is gone: the same key offering again later is a new offer
 * that waits W from its own arrival (a resend of a waiting one keeps its clock). */
#ifndef PKERNEL_ARK_HEIR_H
#define PKERNEL_ARK_HEIR_H

#include <stdint.h>

#define ARKH_KEY_LEN     32
#define ARKH_HEIRS_MAX   4
#define ARKH_OFFERS_MAX  8
#define ARKH_DAY         86400ull
#define ARKH_W_MIN       (30ull * ARKH_DAY)
#define ARKH_W_DEFAULT   (180ull * ARKH_DAY)

/* return codes */
#define ARKH_E_ARG     (-1)
#define ARKH_OLD        0   /* see_*: not newer than what is known, nothing changed */
#define ARKH_NEWER      1   /* see_*: newer, taken */
#define ARKH_KEPT       2   /* offer: waiting */
#define ARKH_DROP       3   /* offer: refused (key not in the latest self/heir, or full) */
#define ARKH_WAIT       4   /* poll: still waiting */
#define ARKH_RELEASE    5   /* poll: W passed, give the share (re-wrapped) to this key */
#define ARKH_DROPPED    6   /* poll: dropped by a newer version during the wait */
#define ARKH_NONE       7   /* poll: no offer from this key */

typedef struct {
    uint8_t  key[ARKH_KEY_LEN];
    uint64_t t_recv;             /* the custodian's clock when it arrived */
    uint32_t rec_at, heir_at;    /* the largest versions known then */
    uint8_t  used;
} arkh_offer_t;

typedef struct {
    uint32_t     max_rec, max_heir;          /* largest versions seen */
    uint8_t      heirs[ARKH_HEIRS_MAX][ARKH_KEY_LEN];   /* from the latest self/heir */
    int          n_heirs;
    uint64_t     wait_s;                     /* W of the latest self/heir */
    arkh_offer_t offers[ARKH_OFFERS_MAX];
} arkh_custody_t;

void arkh_init(arkh_custody_t *c);
/* the owner's self/heir version ver: heirs[n][32], W in seconds (>= ARKH_W_MIN,
 * else ARKH_E_ARG). Newer than any seen -> taken (ARKH_NEWER), else ARKH_OLD. */
int  arkh_see_heir(arkh_custody_t *c, uint32_t ver, const uint8_t (*heirs)[ARKH_KEY_LEN],
                   int n, uint64_t wait_s, uint64_t now);
/* the owner's self/rec version ver (any record) */
int  arkh_see_rec(arkh_custody_t *c, uint32_t ver, uint64_t now);
/* an heir's offer signed with key, pointing at self/heir version points_ver
 * whose heirs were claimed[n_claimed] (the offer's own copy; not trusted) */
int  arkh_offer(arkh_custody_t *c, const uint8_t key[ARKH_KEY_LEN], uint32_t points_ver,
                const uint8_t (*claimed)[ARKH_KEY_LEN], int n_claimed, uint64_t now);
/* K2 (ark-keys-recovery.md): the owner showed up in another way than by a newer
 * version (it proved it holds ark.key): every waiting offer is dropped. How many */
int  arkh_alive(arkh_custody_t *c);
/* what to do with key's offer now */
int  arkh_poll(arkh_custody_t *c, const uint8_t key[ARKH_KEY_LEN], uint64_t now);

#endif /* PKERNEL_ARK_HEIR_H */
