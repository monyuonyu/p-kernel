/* tests/host/ark_move_test.c - K2 of 30-module/research/ark-keys-recovery.md
 * (arch/common/ark_move.c, and arkl_alive / arkl_move of ark_life.c). Written
 * before the code. One line per check id:
 *   [arkm-ok]      the holder of ark.key proves it; the peer reads its note counter
 *   [arkm-other]   someone with another ark key cannot open the challenge; a proof
 *                  with a guessed MAC, signed well, is refused
 *   [arkm-replay]  the same proof twice: the second is refused; an old proof on a
 *                  new challenge is refused; a wrong answer uses the challenge up
 *   [arkm-bind]    a good proof with another device key (signed by it), another note
 *                  counter, or sent to another peer or from another node is refused
 *   [arkm-old]     a challenge older than ARKM_LIFE_S is refused
 *   [arkm-ver]     another version or scheme is refused
 *   [arkm-back]    the whole K2 scene on the custody record: the old device got to
 *                  seq 40, record version 25, heir version 2; H1's offer waits; the
 *                  owner is back with a new device key and counters at 1. Moving
 *                  drops the offer (not released at W), a new offer waits W from its
 *                  own arrival, the new device's first note is taken and drops that
 *   [arkm-late]    back and then gone again without a new note: H1 offers again and
 *                  is released after W (the handover is not lost)
 *   [arkm-oldnote] after the move a note of the old device key is refused, and a
 *                  note of the new key at or below the counter it declared is STALE
 *   [arkm-args]    NULLs refused
 * Falsifiers (run_ark_move.sh nc):
 *   -DARKM_NC_NOMAC        (the MAC not looked at)            [arkm-bind] [arkm-other]
 *   -DARKM_NC_REUSE        (a challenge stays open)           [arkm-replay]
 *   -DARKM_NC_NOCTX        (the MAC covers the challenge only) [arkm-bind]
 *   -DARKL_NC_MOVE_NUMS    (the old counters stay)            [arkm-back] [arkm-oldnote]
 *   -DARKH_NC_ALIVE_KEEPS  (the offers stay)                  [arkm-back] [arkm-late]
 * Output "SUMMARY: <n> FAIL". */
#include <stdio.h>
#include <string.h>
#include "ark_move.h"
#include "ark_life.h"
#include "ark_heir.h"
#include "ark_crypto.h"
#include "ed25519.h"

static int fails;
static void check(int ok, const char *what)
{
    printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    fails += !ok;
}
#define OWNER 12u
#define PEER  5u
#define DAY   86400ull
static const uint64_t T = 1000000, W = 30 * DAY;
static uint8_t old_pk[32], old_sk[64], new_pk[32], new_sk[64], bad_pk[32], bad_sk[64];
static uint8_t A[32], pubA[32], X[32], H1[32], HP[32];

static void fill(uint8_t *p, uint8_t s) { for (int i = 0; i < 32; i++) p[i] = (uint8_t)(s * 37 + i * 3 + 1); }

/* the owner's whole answer to o, for peer number `peer` */
static int answer(uint8_t pr[ARKM_PROOF_LEN], const arkm_open *o, const uint8_t ark_sk[32], uint32_t owner,
                  uint32_t peer, uint32_t seq, const uint8_t ed_pub[32], const uint8_t ed_sk[64])
{
    uint8_t msg[ARKM_MSG_LEN];
    int r = arkm_prove(pr, msg, o->wrap, ark_sk, owner, peer, seq, ed_pub);
    if (r != ARKM_OK) return r;
    return ed25519_sign(pr + ARKM_PROOF_LEN - 64, msg, sizeof msg, ed_sk) ? ARKM_OK : ARKM_E_SIG;
}
/* the body changed after the fact and signed again by the key it names */
static void resign(uint8_t pr[ARKM_PROOF_LEN], const arkm_open *o, const uint8_t ed_sk[64])
{
    uint8_t msg[ARKM_MSG_LEN], tmp[ARKM_PROOF_LEN];
    /* the label comes from a message arkm_prove makes; the body and challenge are ours */
    if (arkm_prove(tmp, msg, o->wrap, A, OWNER, PEER, 0, new_pk) != ARKM_OK) memset(msg, 0, sizeof msg);
    memcpy(msg + 16, pr, ARKM_BODY_LEN);
    ed25519_sign(pr + ARKM_PROOF_LEN - 64, msg, sizeof msg, ed_sk);
}

static arkl_note note(uint32_t seq, uint32_t rv, uint32_t hv)
{
    arkl_note n;
    memset(&n, 0, sizeof n);
    n.owner = OWNER; n.seq = seq; n.rec_ver = rv; n.heir_ver = hv;
    n.wait_s = W; n.epoch = 1; memcpy(n.heir_pub, HP, 32);
    n.n_heirs = 1; memcpy(n.heirs[0], H1, 32);
    return n;
}
static int take(arkl_keep *k, uint32_t seq, uint32_t rv, uint32_t hv, const uint8_t sk[64], const uint8_t pk[32], uint64_t now)
{
    uint8_t r[ARKL_REC_LEN];
    arkl_note n = note(seq, rv, hv);
    if (arkl_make(r, &n, sk) != ARKL_REC_LEN) return -99;
    return arkl_take(k, r, pk, now);
}
static int offer(arkl_keep *k, uint64_t now) { return arkh_offer(&k->h, H1, 1, (const uint8_t (*)[ARKH_KEY_LEN])H1, 1, now); }

int main(void)
{
    uint8_t seed[32], pr[ARKM_PROOF_LEN], p2[ARKM_PROOF_LEN];
    fill(seed, 1); ed25519_keypair_from_seed(seed, old_pk, old_sk);
    fill(seed, 2); ed25519_keypair_from_seed(seed, new_pk, new_sk);
    fill(seed, 3); ed25519_keypair_from_seed(seed, bad_pk, bad_sk);
    fill(A, 4); fill(X, 5); fill(H1, 6); fill(HP, 7);
    arkc_x25519_base(pubA, A);
    arkm_open o, o2;
    uint32_t s;

    {   /* [arkm-ok] */
        int ok = 1; s = 0;
        memset(&o, 0, sizeof o); memset(pr, 0, sizeof pr);
        if (arkm_challenge(&o, OWNER, pubA, new_pk, T) != ARKM_OK) ok = 0;
        if (answer(pr, &o, A, OWNER, PEER, 7, new_pk, new_sk) != ARKM_OK) ok = 0;
        if (arkm_verify(&o, OWNER, PEER, pr, T + 1, &s) != ARKM_OK || s != 7) ok = 0;
        check(ok, "[arkm-ok] the holder of ark.key proves it, the note counter is read");
    }
    {   /* [arkm-other] */
        int ok = 1; s = 99;
        memset(&o, 0, sizeof o); memset(pr, 0, sizeof pr);
        if (arkm_challenge(&o, OWNER, pubA, bad_pk, T) != ARKM_OK) ok = 0;
        if (answer(pr, &o, X, OWNER, PEER, 7, bad_pk, bad_sk) != ARKM_E_PROOF) ok = 0;
        /* the body right, the MAC a guess, the signature good */
        if (answer(pr, &o, A, OWNER, PEER, 7, bad_pk, bad_sk) != ARKM_OK) ok = 0;
        memset(pr + ARKM_BODY_LEN, 0x5A, 64);
        if (arkm_verify(&o, OWNER, PEER, pr, T + 1, &s) != ARKM_E_PROOF || s != 0) ok = 0;
        check(ok, "[arkm-other] without ark.key: the challenge does not open, a guessed MAC is refused");
    }
    {   /* [arkm-replay] */
        int ok = 1;
        memset(&o, 0, sizeof o); memset(pr, 0, sizeof pr);
        if (arkm_challenge(&o, OWNER, pubA, new_pk, T) != ARKM_OK || answer(pr, &o, A, OWNER, PEER, 7, new_pk, new_sk) != ARKM_OK) ok = 0;
        if (arkm_verify(&o, OWNER, PEER, pr, T + 1, &s) != ARKM_OK) ok = 0;
        if (arkm_verify(&o, OWNER, PEER, pr, T + 2, &s) != ARKM_E_FORM) ok = 0;
        memset(&o2, 0, sizeof o2);
        if (arkm_challenge(&o2, OWNER, pubA, new_pk, T + 3) != ARKM_OK) ok = 0;
        if (arkm_verify(&o2, OWNER, PEER, pr, T + 4, &s) == ARKM_OK) ok = 0;
        /* that wrong answer used o2 up: the right one comes too late */
        if (answer(p2, &o2, A, OWNER, PEER, 7, new_pk, new_sk) == ARKM_OK && arkm_verify(&o2, OWNER, PEER, p2, T + 5, &s) == ARKM_OK) ok = 0;
        check(ok, "[arkm-replay] a proof works once, not on a new challenge; a wrong answer uses the challenge up");
    }
    {   /* [arkm-bind]: each on a fresh challenge */
        int ok = 1;
        for (int c = 0; c < 5; c++) {
            memset(&o, 0, sizeof o); memset(pr, 0, sizeof pr);
            /* c 0: the thief asked in its own name for its own device key and got the owner to answer
             * with the owner's; it puts its own key in the body and signs */
            if (arkm_challenge(&o, OWNER, pubA, c == 0 ? bad_pk : new_pk, T) != ARKM_OK) ok = 0;
            if (answer(pr, &o, A, OWNER, c == 2 ? PEER + 1 : PEER, 7, new_pk, new_sk) != ARKM_OK) ok = 0;
            if (c == 0) { memcpy(pr + 56, bad_pk, 32); resign(pr, &o, bad_sk); }
            if (c == 1) { pr[16] ^= 1; resign(pr, &o, new_sk); }                       /* the counter */
            if (c == 4) pr[ARKM_PROOF_LEN - 1] ^= 1;                                    /* the signature */
            int r = arkm_verify(&o, c == 3 ? OWNER + 1 : OWNER, PEER, pr, T + 1, &s);
            int want = c == 0 || c == 1 ? ARKM_E_PROOF : c == 2 ? ARKM_E_CTX : c == 3 ? ARKM_E_FORM : ARKM_E_SIG;
            if (r != want) { ok = 0; printf("        bind case %d: %d, want %d\n", c, r, want); }
        }
        check(ok, "[arkm-bind] another device key, counter, peer, sender or signature: refused");
    }
    {   /* [arkm-old] */
        int ok = 1;
        memset(&o, 0, sizeof o); memset(pr, 0, sizeof pr);
        if (arkm_challenge(&o, OWNER, pubA, new_pk, T) != ARKM_OK || answer(pr, &o, A, OWNER, PEER, 7, new_pk, new_sk) != ARKM_OK) ok = 0;
        if (arkm_verify(&o, OWNER, PEER, pr, T + ARKM_LIFE_S + 1, &s) != ARKM_E_OLD) ok = 0;
        check(ok, "[arkm-old] a challenge older than its life is refused");
    }
    {   /* [arkm-ver] */
        int ok = 1;
        for (int c = 0; c < 2; c++) {
            memset(&o, 0, sizeof o); memset(pr, 0, sizeof pr);
            if (arkm_challenge(&o, OWNER, pubA, new_pk, T) != ARKM_OK || answer(pr, &o, A, OWNER, PEER, 7, new_pk, new_sk) != ARKM_OK) ok = 0;
            pr[c * 4]++;
            resign(pr, &o, new_sk);
            if (arkm_verify(&o, OWNER, PEER, pr, T + 1, &s) != ARKM_E_FORM) ok = 0;
        }
        check(ok, "[arkm-ver] another version or scheme is refused");
    }
    {   /* [arkm-back] */
        int ok = 1;
        arkl_keep k;
        arkl_keep_init(&k, OWNER);
        if (take(&k, 40, 25, 2, old_sk, old_pk, T) != ARKL_TAKEN || offer(&k, T + 10) != ARKH_KEPT) ok = 0;
        if (arkl_move(&k, 0) != 1) ok = 0;                                   /* one waiting offer dropped */
        if (arkh_poll(&k.h, H1, T + 10 + W) != ARKH_DROPPED) ok = 0;
        uint64_t t2 = T + 20 + W;
        if (offer(&k, t2) != ARKH_KEPT || arkh_poll(&k.h, H1, t2 + W - 1) != ARKH_WAIT) ok = 0;
        if (take(&k, 1, 1, 1, new_sk, new_pk, t2 + 5) != ARKL_TAKEN || k.seq != 1) ok = 0;
        if (arkh_poll(&k.h, H1, t2 + W) != ARKH_DROPPED) ok = 0;
        check(ok, "[arkm-back] the owner back with counters at 1: the offer is dropped, its first note is taken");
    }
    {   /* [arkm-late] */
        int ok = 1;
        arkl_keep k;
        arkl_keep_init(&k, OWNER);
        if (take(&k, 40, 25, 2, old_sk, old_pk, T) != ARKL_TAKEN || offer(&k, T + 10) != ARKH_KEPT) ok = 0;
        (void)arkl_move(&k, 0);
        uint64_t t2 = T + 20 + W;
        (void)offer(&k, t2);
        if (arkh_poll(&k.h, H1, t2 + W) != ARKH_RELEASE) ok = 0;
        if (arkl_alive(&k) != 1 || arkh_poll(&k.h, H1, t2 + W + 1) != ARKH_DROPPED || arkl_alive(&k) != 0) ok = 0;
        check(ok, "[arkm-late] back and gone again: a new offer is released after W; alive drops it, once");
    }
    {   /* [arkm-oldnote] */
        int ok = 1;
        arkl_keep k;
        arkl_keep_init(&k, OWNER);
        if (take(&k, 40, 25, 2, old_sk, old_pk, T) != ARKL_TAKEN) ok = 0;
        (void)arkl_move(&k, 6);
        if (take(&k, 41, 26, 3, old_sk, new_pk, T + 1) != ARKL_E_SIG) ok = 0;
        if (take(&k, 6, 30, 5, new_sk, new_pk, T + 2) != ARKL_STALE) ok = 0;
        if (take(&k, 7, 1, 1, new_sk, new_pk, T + 3) != ARKL_TAKEN || k.h.max_heir != 1) ok = 0;
        check(ok, "[arkm-oldnote] the old device's note is refused, the new one's old notes are STALE");
    }
    {   /* [arkm-args] */
        int ok = 1;
        uint8_t msg[ARKM_MSG_LEN];
        if (arkm_challenge(NULL, 1, pubA, new_pk, T) != ARKM_E_ARG || arkm_challenge(&o, 1, NULL, new_pk, T) != ARKM_E_ARG ||
            arkm_prove(NULL, msg, o.wrap, A, 1, 2, 3, new_pk) != ARKM_E_ARG || arkm_prove(pr, msg, NULL, A, 1, 2, 3, new_pk) != ARKM_E_ARG ||
            arkm_verify(NULL, 1, 2, pr, T, &s) != ARKM_E_ARG || arkm_verify(&o, 1, 2, NULL, T, &s) != ARKM_E_ARG ||
            arkm_verify(&o, 1, 2, pr, T, NULL) != ARKM_E_ARG || arkl_move(NULL, 0) != 0 || arkl_alive(NULL) != 0) ok = 0;
        check(ok, "[arkm-args] NULLs refused");
    }
    printf("SUMMARY: %d FAIL\n", fails);
    return fails ? 1 : 0;
}
