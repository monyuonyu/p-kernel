/* ark_claim.c - 4c first slice of 30-module/ark-handover.md §8: the custodian's
 * share given to the heir ("AKSG", the share wrapped to the heir's X25519 key)
 * and the heir's recover, which hands a key back only if its public key is the
 * heir public key every share of the subset claims (the AKSS / AKSG header is
 * not bound by the wrap's tag, audit-290). See ark_claim.h for the contract.
 * Hosted only (no bare-metal Makefile lists the ark_* files): the crown does
 * not move. Falsifiers (run_ark_claim.sh nc): -DARKC_NC_NOCHECK (the first
 * subset combined and handed back, the public key not compared),
 * -DARKC_NC_FIRSTK (compared, but only the first subset tried). */
#include <string.h>
#include "ark_claim.h"
#include "ark_shamir.h"

static const uint8_t MAGIC[4] = { 'A', 'K', 'S', 'G' };

static int zero32(const uint8_t *p) { uint8_t a = 0; for (int i = 0; i < 32; i++) a |= p[i]; return a == 0; }
static void wipe(void *p, size_t n) { volatile uint8_t *v = (volatile uint8_t *)p; while (n--) *v++ = 0; }
static int eq32(const uint8_t *a, const uint8_t *b) { uint8_t d = 0; for (int i = 0; i < 32; i++) d |= (uint8_t)(a[i] ^ b[i]); return d == 0; }

int arkd_give(const uint8_t share[ARKD_KEY_LEN], int x, int k, uint32_t epoch,
              const uint8_t heir_pub[32], const uint8_t to_pub[32], uint8_t blk[ARKD_GIVE_LEN])
{
    if (!share || !heir_pub || !to_pub || !blk) return ARKD_E_ARG;
    if (x < 1 || x > ARKR_N_MAX || k < 2 || k > ARKR_N_MAX || zero32(to_pub)) return ARKD_E_ARG;
    uint8_t b[ARKD_GIVE_LEN];
    memset(b, 0, sizeof b);
    memcpy(b, MAGIC, 4);
    b[4] = 1; b[5] = (uint8_t)k; b[6] = (uint8_t)x;
    b[8] = (uint8_t)epoch; b[9] = (uint8_t)(epoch >> 8);
    b[10] = (uint8_t)(epoch >> 16); b[11] = (uint8_t)(epoch >> 24);
    memcpy(b + 16, heir_pub, 32);
    arkc_box box;
    memcpy(box.k, share, ARKD_KEY_LEN);
    box.live = 1; box.sealed = 1;
    int r = arkc_box_wrap(&box, to_pub, b + 16 + 32);
    arkc_box_wipe(&box);
    if (r != 0) { wipe(b, sizeof b); return ARKD_E_ARG; }
    memcpy(blk, b, sizeof b);
    return ARKD_OK;
}

int arkd_take(const uint8_t blk[ARKD_GIVE_LEN], const uint8_t my_sk[32], arkd_got *g)
{
    if (g) memset(g, 0, sizeof *g);
    if (!blk || !my_sk || !g) return ARKD_E_OPEN;
    if (memcmp(blk, MAGIC, 4) != 0 || blk[4] != 1) return ARKD_E_OPEN;
    int k = blk[5], x = blk[6];
    if (x < 1 || x > ARKR_N_MAX || k < 2 || k > ARKR_N_MAX) return ARKD_E_OPEN;
    arkc_box box;
    if (arkc_box_unwrap(&box, my_sk, blk + 16 + 32) != 0) { arkc_box_wipe(&box); return ARKD_E_OPEN; }
    memcpy(g->share, box.k, ARKD_KEY_LEN);
    arkc_box_wipe(&box);
    g->x = x; g->k = k;
    g->epoch = (uint32_t)blk[8] | ((uint32_t)blk[9] << 8) | ((uint32_t)blk[10] << 16) | ((uint32_t)blk[11] << 24);
    memcpy(g->heir_pub, blk + 16, 32);
    return ARKD_OK;
}

/* the subset mask of g is a candidate: k members (k of its lowest member, in
 * 2..ARKR_N_MAX), all claiming that k and the same heir public, x distinct and
 * in 1..ARKR_N_MAX */
static int candidate(const arkd_got *g, int m, unsigned mask, const uint8_t *want)
{
    int f = -1, c = 0;
    for (int i = 0; i < m; i++) if (mask & (1u << i)) { if (f < 0) f = i; c++; }
    if (f < 0) return 0;
    if (want && !eq32(g[f].heir_pub, want)) return 0;    /* ARK-RECOVER-EPOCH */
    int k = g[f].k;
    if (k < 2 || k > ARKR_N_MAX || c != k) return 0;
    unsigned seen = 0;
    for (int i = 0; i < m; i++) {
        if (!(mask & (1u << i))) continue;
        if (g[i].k != k || !eq32(g[i].heir_pub, g[f].heir_pub)) return 0;
        if (g[i].x < 1 || g[i].x > ARKR_N_MAX || (seen & (1u << g[i].x))) return 0;
        seen |= 1u << g[i].x;
    }
    return 1;
}

static int recover(const arkd_got *g, int m, const uint8_t *want, uint8_t heir_sk[ARKD_KEY_LEN], unsigned *used)
{
    if (heir_sk) memset(heir_sk, 0, ARKD_KEY_LEN);
    if (used) *used = 0;
    if (!g || !heir_sk || m < 0 || m > ARKD_GOT_MAX) return ARKD_E_ARG;
    int cands = 0;
    for (unsigned mask = 1; mask < (1u << m); mask++) {
        if (!candidate(g, m, mask, want)) continue;
        cands++;
        uint8_t xs[ARKR_N_MAX], sk[ARKD_KEY_LEN], pub[32];
        const uint8_t *ps[ARKR_N_MAX];
        int c = 0, f = -1;
        for (int i = 0; i < m; i++)
            if (mask & (1u << i)) { if (f < 0) f = i; xs[c] = (uint8_t)g[i].x; ps[c] = g[i].share; c++; }
        if (ark_shamir_combine(xs, ps, c, ARKD_KEY_LEN, sk) != ARKS_OK) { wipe(sk, sizeof sk); continue; }
        arkc_x25519_base(pub, sk);
#ifdef ARKC_NC_NOCHECK
        memcpy(pub, g[f].heir_pub, 32);
#endif
        if (eq32(pub, g[f].heir_pub)) {
            memcpy(heir_sk, sk, ARKD_KEY_LEN);
            wipe(sk, sizeof sk);
            if (used) *used = mask;
            return ARKD_OK;
        }
        wipe(sk, sizeof sk);
#ifdef ARKC_NC_FIRSTK
        break;
#endif
    }
    return cands ? ARKD_E_MISMATCH : ARKD_E_FEW;
}

int arkd_recover(const arkd_got *g, int m, uint8_t heir_sk[ARKD_KEY_LEN], unsigned *used)
{
    return recover(g, m, NULL, heir_sk, used);
}

/* ARK-RECOVER-EPOCH: only the subsets claiming want_pub (ark_claim.h) */
int arkd_recover_for(const arkd_got *g, int m, const uint8_t want_pub[32],
                     uint8_t heir_sk[ARKD_KEY_LEN], unsigned *used)
{
#ifdef ARKC_NC_ANY_PUB
    want_pub = NULL;
#endif
    return recover(g, m, want_pub, heir_sk, used);
}
