/* ark_life.c - 4c-2 of 30-module/ark-handover.md §8: the owner's signed sign of
 * life to its custodians ("AKSL"). See ark_life.h for the contract. Layout of
 * the body (little endian): "AKSL" | 1 | n heirs | 0 0 | owner | seq | rec
 * version | heir version | W (8) | epoch | 0 0 0 0 | heir public 32 | heirs
 * 4 x 32 (unused ones zero) | the AKSH chain head 32; then the Ed25519
 * signature over the body.
 * Hosted only (no bare-metal Makefile lists the ark_* files): the crown does
 * not move. Falsifiers (run_ark_life.sh nc): -DARKL_NC_NOSIG (the signature not
 * verified), -DARKL_NC_NOSEQ (any note of the owner taken, an old one too),
 * -DARKL_NC_HOLD_ANY (every block held). */
#include <string.h>
#include "ark_life.h"
#include "ed25519.h"

static const uint8_t MAGIC[4] = { 'A', 'K', 'S', 'L' };

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static int zeros(const uint8_t *p, int n) { uint8_t a = 0; for (int i = 0; i < n; i++) a |= p[i]; return a == 0; }

int arkl_body(uint8_t out[ARKL_BODY_LEN], const arkl_note *n)
{
    if (!out || !n) return ARKL_E_ARG;
    if (n->n_heirs < 0 || n->n_heirs > ARKH_HEIRS_MAX || n->wait_s < ARKH_W_MIN) return ARKL_E_FORM;   /* 0: cleared (4c-5) */
    memset(out, 0, ARKL_BODY_LEN);
    memcpy(out, MAGIC, 4);
    out[4] = 1; out[5] = (uint8_t)n->n_heirs;
    put32(out + 8, n->owner); put32(out + 12, n->seq);
    put32(out + 16, n->rec_ver); put32(out + 20, n->heir_ver);
    put32(out + 24, (uint32_t)n->wait_s); put32(out + 28, (uint32_t)(n->wait_s >> 32));
    put32(out + 32, n->epoch);
    memcpy(out + 40, n->heir_pub, 32);
    memcpy(out + 72, n->heirs, (size_t)n->n_heirs * ARKH_KEY_LEN);
    memcpy(out + 72 + ARKH_HEIRS_MAX * ARKH_KEY_LEN, n->head, 32);     /* 4c-3c */
    return ARKL_BODY_LEN;
}

int arkl_make(uint8_t out[ARKL_REC_LEN], const arkl_note *n, const uint8_t ed_sk[64])
{
    if (!out || !n || !ed_sk) return ARKL_E_ARG;
    uint8_t b[ARKL_REC_LEN];
    int r = arkl_body(b, n);
    if (r != ARKL_BODY_LEN) return r;
    if (!ed25519_sign(b + ARKL_BODY_LEN, b, ARKL_BODY_LEN, ed_sk)) return ARKL_E_ARG;
    memcpy(out, b, sizeof b);
    return ARKL_REC_LEN;
}

int arkl_check(const uint8_t rec[ARKL_REC_LEN], uint32_t owner, const uint8_t ed_pub[32], arkl_note *n)
{
    if (n) memset(n, 0, sizeof *n);
    if (!rec || !ed_pub || !n) return ARKL_E_ARG;
    int nh = rec[5];
    uint64_t w = (uint64_t)get32(rec + 24) | ((uint64_t)get32(rec + 28) << 32);
    if (memcmp(rec, MAGIC, 4) != 0 || rec[4] != 1 || nh > ARKH_HEIRS_MAX || w < ARKH_W_MIN ||
        !zeros(rec + 6, 2) || !zeros(rec + 36, 4) ||
        !zeros(rec + 72 + nh * ARKH_KEY_LEN, (ARKH_HEIRS_MAX - nh) * ARKH_KEY_LEN)) return ARKL_E_FORM;
    if (get32(rec + 8) != owner) return ARKL_E_NODE;
#ifndef ARKL_NC_NOSIG
    if (!ed25519_verify(rec + ARKL_BODY_LEN, rec, ARKL_BODY_LEN, ed_pub)) return ARKL_E_SIG;
#endif
    n->owner = owner; n->seq = get32(rec + 12);
    n->rec_ver = get32(rec + 16); n->heir_ver = get32(rec + 20);
    n->wait_s = w; n->epoch = get32(rec + 32);
    memcpy(n->heir_pub, rec + 40, 32);
    n->n_heirs = nh;
    memcpy(n->heirs, rec + 72, (size_t)nh * ARKH_KEY_LEN);
    memcpy(n->head, rec + 72 + ARKH_HEIRS_MAX * ARKH_KEY_LEN, 32);
    return ARKL_OK;
}

void arkl_keep_init(arkl_keep *k, uint32_t owner)
{
    if (!k) return;
    memset(k, 0, sizeof *k);
    arkh_init(&k->h);
    k->owner = owner;
}

int arkl_take(arkl_keep *k, const uint8_t rec[ARKL_REC_LEN], const uint8_t ed_pub[32], uint64_t now)
{
    if (!k || !rec || !ed_pub) return ARKL_E_ARG;
    arkl_note n;
    int r = arkl_check(rec, k->owner, ed_pub, &n);
    if (r != ARKL_OK) return r;
#ifndef ARKL_NC_NOSEQ
    if (n.seq <= k->seq) return ARKL_STALE;
#endif
    /* checked above (n heirs, W): see_heir does not refuse; an older version is OLD */
    if (arkh_see_heir(&k->h, n.heir_ver, (const uint8_t (*)[ARKH_KEY_LEN])n.heirs, n.n_heirs, n.wait_s, now) < 0)
        return ARKL_E_FORM;
    (void)arkh_see_rec(&k->h, n.rec_ver, now);
    k->seq = n.seq;
    k->epoch = n.epoch;
    memcpy(k->heir_pub, n.heir_pub, 32);
    return ARKL_TAKEN;
}

int arkl_holds(const arkl_keep *k, const uint8_t blk[ARKD_BLK_LEN])
{
    if (!k || !blk) return 0;
#ifdef ARKL_NC_HOLD_ANY
    return 1;
#endif
    if (k->seq == 0) return 0;
    if (memcmp(blk, "AKSS", 4) != 0 || blk[4] != 1) return 0;
    return get32(blk + 12) == k->epoch && memcmp(blk + 16, k->heir_pub, 32) == 0;
}

/* K2: see ark_life.h. -DARKL_NC_OLD_HEIRS: the heirs stay; -DARKL_NC_OLD_WAIT: the wait does */
int arkl_follow(arkl_keep *old, const arkl_keep *now)
{
    if (!old || !now) return 0;
#ifndef ARKL_NC_OLD_HEIRS
    memcpy(old->h.heirs, now->h.heirs, sizeof old->h.heirs);
    old->h.n_heirs = now->h.n_heirs;
#endif
#ifndef ARKL_NC_OLD_WAIT
    if (now->h.wait_s > old->h.wait_s) old->h.wait_s = now->h.wait_s;
#endif
    return arkh_alive(&old->h);
}
/* -DARKL_NC_MOVE_NUMS: the old device's numbers stay */
int arkl_alive(arkl_keep *k) { return k ? arkh_alive(&k->h) : 0; }
int arkl_move(arkl_keep *k, uint32_t seq)
{
    if (!k) return 0;
    int n = arkh_alive(&k->h);
#ifndef ARKL_NC_MOVE_NUMS
    k->seq = seq;
    k->h.max_rec = 0;
    k->h.max_heir = 0;
#else
    (void)seq;
#endif
    return n;
}
