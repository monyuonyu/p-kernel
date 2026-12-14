/* ark_depo.c - 4b-2 first slice of 30-module/ark-handover.md §8: the heir key's
 * secret split with ark_shamir and share i wrapped (arkc_box_wrap) to the ark
 * public key of custodian i, one "AKSS" block each; the custodian's open; and
 * when the deposit no longer matches the heir key (deposit again, H5). See
 * ark_depo.h for the contract and the limits. Hosted only (no bare-metal
 * Makefile lists the ark_* files): the crown does not move.
 * Falsifiers (run_ark_depo.sh nc): -DARKD_NC_TWO (two peers allowed, n2 k2),
 * -DARKD_NC_CLEAR (the share in clear where the wrap goes), -DARKD_NC_ONECOEF
 * (coefficient j of byte 0 for every byte), -DARKD_NC_STALE_NEVER. */
#include <string.h>
#include "ark_depo.h"
#include "ark_shamir.h"

static const uint8_t MAGIC[4] = { 'A', 'K', 'S', 'S' };

static int zero32(const uint8_t *p) { uint8_t a = 0; for (int i = 0; i < 32; i++) a |= p[i]; return a == 0; }
static void wipe(void *p, size_t n) { volatile uint8_t *v = (volatile uint8_t *)p; while (n--) *v++ = 0; }

/* the usable peers by node id ascending (one per node: the first named wins; no
 * all-zero key) into out (indices into peers), the cap smallest; returns how many */
static int usable(const arkd_peer *peers, int npeers, int *out, int cap)
{
    int m = 0;
    for (int i = 0; i < npeers; i++) {
        if (zero32(peers[i].pub)) continue;
        int dup = 0;
        for (int j = 0; j < m; j++) if (peers[out[j]].node == peers[i].node) dup = 1;
        if (dup) continue;
        /* insert by node id; past cap the largest falls off */
        int at = m;
        while (at > 0 && peers[out[at - 1]].node > peers[i].node) at--;
        if (at >= cap) continue;
        int last = m < cap ? m : cap - 1;
        for (int j = last; j > at; j--) out[j] = out[j - 1];
        out[at] = i;
        if (m < cap) m++;
    }
    return m;
}

/* n, k for u usable peers (arkr_plan), ARKD_E_FEW below three */
static int plan(int u, int *n, int *k)
{
#ifdef ARKD_NC_TWO
    if (u == 2) { *n = 2; *k = 2; return ARKD_OK; }
#endif
    return arkr_plan(u, n, k) == ARKR_OK ? ARKD_OK : ARKD_E_FEW;
}

/* the number of usable peers counts up to the most a deposit could use: a
 * peer list longer than that only changes which are the smallest ids */
#define ARKD_SCAN_MAX 64

int arkd_coef_len(const arkd_peer *peers, int npeers)
{
    int idx[ARKD_SCAN_MAX], n, k;
    if (!peers || npeers < 0) return 0;
    int u = usable(peers, npeers, idx, ARKD_SCAN_MAX);
    if (plan(u, &n, &k) != ARKD_OK) return 0;
    return (k - 1) * ARKD_KEY_LEN;
}

int arkd_make(const uint8_t heir_sk[ARKD_KEY_LEN], const arkd_peer *peers, int npeers,
              uint32_t epoch, const uint8_t *coef, int coef_len,
              uint8_t blocks[ARKR_N_MAX][ARKD_BLK_LEN], arkd_deposit *rec)
{
    if (!heir_sk || !peers || npeers < 0 || !coef || !blocks || !rec) return ARKD_E_ARG;
    if (zero32(heir_sk)) return ARKD_E_ARG;
    int idx[ARKD_SCAN_MAX], n, k;
    int u = usable(peers, npeers, idx, ARKD_SCAN_MAX);
    if (plan(u, &n, &k) != ARKD_OK) return ARKD_E_FEW;
    if (n > ARKR_N_MAX) n = ARKR_N_MAX;
    int need = (k - 1) * ARKD_KEY_LEN;
    if (coef_len < need || need > ARKD_COEF_MAX) return ARKD_E_ARG;

    const uint8_t *cf = coef;
#ifdef ARKD_NC_ONECOEF
    uint8_t one[ARKD_COEF_MAX];
    for (int j = 0; j < k - 1; j++)
        for (int b = 0; b < ARKD_KEY_LEN; b++) one[j * ARKD_KEY_LEN + b] = coef[j * ARKD_KEY_LEN];
    cf = one;
#endif
    uint8_t sh[ARKR_N_MAX * ARKD_KEY_LEN];
    if (ark_shamir_split(heir_sk, ARKD_KEY_LEN, n, k, cf, sh) != ARKS_OK) return ARKD_E_ARG;

    uint8_t hp[32];
    arkc_x25519_base(hp, heir_sk);
    uint8_t tmp[ARKR_N_MAX][ARKD_BLK_LEN];
    memset(tmp, 0, sizeof tmp);
    int ok = 1;
    for (int i = 0; i < n && ok; i++) {
        const arkd_peer *p = &peers[idx[i]];
        uint8_t *b = tmp[i];
        memcpy(b, MAGIC, 4);
        b[4] = 1; b[5] = (uint8_t)n; b[6] = (uint8_t)k; b[7] = (uint8_t)(i + 1);
        b[8] = (uint8_t)(p->node & 0xFF); b[9] = (uint8_t)(p->node >> 8);
        b[12] = (uint8_t)epoch; b[13] = (uint8_t)(epoch >> 8);
        b[14] = (uint8_t)(epoch >> 16); b[15] = (uint8_t)(epoch >> 24);
        memcpy(b + 16, hp, 32);
#ifdef ARKD_NC_CLEAR
        memcpy(b + 16 + 32 + 32, sh + i * ARKD_KEY_LEN, ARKD_KEY_LEN);   /* the share in clear */
#else
        arkc_box box;
        memcpy(box.k, sh + i * ARKD_KEY_LEN, ARKD_KEY_LEN);
        box.live = 1; box.sealed = 1;
        if (arkc_box_wrap(&box, p->pub, b + 16 + 32) != 0) ok = 0;
        arkc_box_wipe(&box);
#endif
    }
    wipe(sh, sizeof sh);
    if (!ok) { wipe(tmp, sizeof tmp); return ARKD_E_ARG; }
    memcpy(blocks, tmp, (size_t)n * ARKD_BLK_LEN);
    wipe(tmp, sizeof tmp);
    memset(rec, 0, sizeof *rec);
    memcpy(rec->heir_pub, hp, 32);
    rec->epoch = epoch;
    rec->n = n; rec->k = k;
    for (int i = 0; i < n; i++) rec->node[i] = peers[idx[i]].node;
    return n;
}

int arkd_open(const uint8_t blk[ARKD_BLK_LEN], uint16_t my_node, const uint8_t my_sk[32],
              uint8_t share[ARKD_KEY_LEN], int *x, int *k, uint8_t heir_pub[32])
{
    if (share) memset(share, 0, ARKD_KEY_LEN);
    if (!blk || !my_sk || !share || !x || !k || !heir_pub) return ARKD_E_OPEN;
    if (memcmp(blk, MAGIC, 4) != 0 || blk[4] != 1) return ARKD_E_OPEN;
    int n = blk[5], kk = blk[6], xx = blk[7];
    if (n < 2 || n > ARKR_N_MAX || kk < 2 || kk > n || xx < 1 || xx > n) return ARKD_E_OPEN;
    if ((uint16_t)(blk[8] | (blk[9] << 8)) != my_node) return ARKD_E_OPEN;
#ifdef ARKD_NC_CLEAR
    memcpy(share, blk + 16 + 32 + 32, ARKD_KEY_LEN);
#else
    arkc_box box;
    if (arkc_box_unwrap(&box, my_sk, blk + 16 + 32) != 0) { arkc_box_wipe(&box); return ARKD_E_OPEN; }
    memcpy(share, box.k, ARKD_KEY_LEN);
    arkc_box_wipe(&box);
#endif
    *x = xx; *k = kk;
    memcpy(heir_pub, blk + 16, 32);
    return ARKD_OK;
}

int arkd_stale(const arkd_deposit *rec, const uint8_t heir_pub_now[32])
{
    if (!rec || !heir_pub_now || rec->n == 0) return 1;
#ifdef ARKD_NC_STALE_NEVER
    return 0;
#else
    return memcmp(rec->heir_pub, heir_pub_now, 32) != 0;
#endif
}
