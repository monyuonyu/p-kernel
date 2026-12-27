/* ark_move.c - K2 of 30-module/research/ark-keys-recovery.md: the owner back on
 * another device proves it holds ark.key. See ark_move.h for the contract.
 * Hosted only (no bare-metal Makefile lists the ark_* files): the crown does not
 * move. Falsifiers (run_ark_move.sh nc): -DARKM_NC_NOMAC (the MAC not looked at),
 * -DARKM_NC_REUSE (a challenge stays open after an answer), -DARKM_NC_NOCTX (the
 * MAC covers the challenge only, not who, to whom and which device key). */
#include <string.h>
#include "ark_move.h"
#include "ed25519.h"

static const uint8_t LABEL[16] = { 'p', '-', 'k', ' ', 'a', 'r', 'k', ' ', 'm', 'o', 'v', 'e', ' ', 'v', '1', 0 };

static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static void wipe(void *p, size_t n) { volatile uint8_t *v = (volatile uint8_t *)p; while (n--) *v++ = 0; }
static int same(const uint8_t *a, const uint8_t *b, int n) { uint8_t d = 0; for (int i = 0; i < n; i++) d |= (uint8_t)(a[i] ^ b[i]); return d == 0; }

static void message(uint8_t msg[ARKM_MSG_LEN], const uint8_t *body, const uint8_t *wrap)
{
    memcpy(msg, LABEL, 16);
    memcpy(msg + 16, body, ARKM_BODY_LEN);
    memcpy(msg + 16 + ARKM_BODY_LEN, wrap, ARKC_WRAP_LEN);
}
static int mac(uint8_t out[64], const uint8_t k[32], const uint8_t msg[ARKM_MSG_LEN])
{
#ifdef ARKM_NC_NOCTX
    return arkc_hmac_sha512(k, 32, msg + 16 + ARKM_BODY_LEN, ARKC_WRAP_LEN, out);
#else
    return arkc_hmac_sha512(k, 32, msg, ARKM_MSG_LEN, out);
#endif
}

int arkm_challenge(arkm_open *o, uint32_t src, const uint8_t ark_pub[32],
                   const uint8_t ed_pub[32], uint64_t now)
{
    if (!o || !ark_pub || !ed_pub) return ARKM_E_ARG;
    wipe(o, sizeof *o);
    arkc_box b;
    int r = arkc_box_new(&b);
    if (r == 0) r = arkc_box_wrap(&b, ark_pub, o->wrap);
    if (r != 0) { arkc_box_wipe(&b); wipe(o, sizeof *o); return ARKM_E_ARG; }
    memcpy(o->k, b.k, 32);
    arkc_box_wipe(&b);
    memcpy(o->ark_pub, ark_pub, 32);
    memcpy(o->ed_pub, ed_pub, 32);
    o->src = src; o->t = now; o->used = 1;
    return ARKM_OK;
}

int arkm_prove(uint8_t out[ARKM_PROOF_LEN], uint8_t msg[ARKM_MSG_LEN],
               const uint8_t wrap[ARKC_WRAP_LEN], const uint8_t ark_sk[32],
               uint32_t owner, uint32_t peer, uint32_t seq, const uint8_t ed_pub[32])
{
    if (!out || !msg || !wrap || !ark_sk || !ed_pub) return ARKM_E_ARG;
    memset(out, 0, ARKM_PROOF_LEN);
    arkc_box b;
    if (arkc_box_unwrap(&b, ark_sk, wrap) != 0) { arkc_box_wipe(&b); return ARKM_E_PROOF; }
    put32(out, ARKM_VERSION); put32(out + 4, ARKM_X25519);
    put32(out + 8, owner); put32(out + 12, peer); put32(out + 16, seq);
    arkc_x25519_base(out + 24, ark_sk);
    memcpy(out + 56, ed_pub, 32);
    message(msg, out, wrap);
    int r = mac(out + ARKM_BODY_LEN, b.k, msg);
    arkc_box_wipe(&b);
    if (r != 0) { memset(out, 0, ARKM_PROOF_LEN); return ARKM_E_ARG; }
    return ARKM_OK;
}

static int verify(const arkm_open *o, uint32_t me, const uint8_t *proof, uint64_t now, uint32_t *seq)
{
    if (get32(proof) != ARKM_VERSION || get32(proof + 4) != ARKM_X25519 || get32(proof + 20) != 0) return ARKM_E_FORM;
    if (now < o->t || now - o->t > ARKM_LIFE_S) return ARKM_E_OLD;
    if (get32(proof + 8) != o->src || get32(proof + 12) != me ||
        !same(proof + 24, o->ark_pub, 32) || !same(proof + 56, o->ed_pub, 32)) return ARKM_E_CTX;
    uint8_t msg[ARKM_MSG_LEN], m[64];
    message(msg, proof, o->wrap);
    int r = mac(m, o->k, msg);
    int good = r == 0 && same(m, proof + ARKM_BODY_LEN, 64);
    wipe(m, sizeof m);
#ifdef ARKM_NC_NOMAC
    good = 1;
#endif
    if (!good) return ARKM_E_PROOF;
    if (!ed25519_verify(proof + ARKM_PROOF_LEN - 64, msg, sizeof msg, o->ed_pub)) return ARKM_E_SIG;
    *seq = get32(proof + 16);
    return ARKM_OK;
}

int arkm_verify(arkm_open *o, uint32_t src, uint32_t me,
                const uint8_t proof[ARKM_PROOF_LEN], uint64_t now, uint32_t *seq)
{
    if (!o || !proof || !seq) return ARKM_E_ARG;
    *seq = 0;
    if (!o->used || o->src != src) return ARKM_E_FORM;
    int r = verify(o, me, proof, now, seq);
#ifndef ARKM_NC_REUSE
    wipe(o, sizeof *o);
#endif
    return r;
}
