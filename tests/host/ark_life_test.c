/* tests/host/ark_life_test.c - 4c-2 of 30-module/ark-handover.md §8
 * (arch/common/ark_life.c on ark_heir.c, ark_depo.c and ed25519.c). Written
 * before the code. One line per check id:
 *   [arkl-sig]    a note made and checked under the owner's key gives every field
 *                 back; a flipped body byte or signature byte, another pinned key
 *                 are E_SIG; another owner E_NODE; a bad magic E_FORM; the note
 *                 out is zero on every error
 *   [arkl-form]   make refuses n heirs 5 and W below 30 days (E_FORM)
 *   [arkl-revoke] (4c-5) a note with no heirs (`ark heir clear`) is made, checked
 *                 and taken; H1 offer waiting is not released, H1 again is DROP
 *   [arkl-feed]   H3 on signed numbers: note 1 (rec 3, heir 1, heirs {H1}, W 30 d)
 *                 taken; H1 offers at t0 (KEPT); W-1 later WAIT; note 2 (rec 4)
 *                 at t0+10 taken; the offer is DROPPED and stays so after W; an
 *                 offer from H2 (not in the heirs) is DROP
 *   [arkl-replay] after note 2, note 1 again and note 2 again are STALE: epoch,
 *                 heir public and the versions of k unchanged
 *   [arkl-hold]   an AKSS block of heir key A epoch 1: held after a note of A
 *                 epoch 1; not before any note; not after a note of B; not for a
 *                 block of epoch 2; not for a block whose header names B
 *   [arkl-forger] a note signed by another key (the same owner number, rec 9,
 *                 heir B): E_SIG, k unchanged, H1's offer still waits and is
 *                 released at W
 *   [arkl-args]   NULLs refused (E_ARG), arkl_holds of NULL is 0
 * Falsifiers (run_ark_life.sh nc):
 *   -DARKL_NC_NOSIG    (the signature not verified)    [arkl-forger] [arkl-sig]
 *   -DARKL_NC_NOSEQ    (any owner note taken, old too) [arkl-replay]
 *   -DARKL_NC_HOLD_ANY (holds every block)             [arkl-hold]
 * Output "SUMMARY: <n> FAIL". */
#include <stdio.h>
#include <string.h>
#include "ark_life.h"
#include "ark_depo.h"
#include "ark_heir.h"
#include "ark_crypto.h"
#include "ed25519.h"

static int fails;
static void check(int ok, const char *what)
{
    printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    fails += !ok;
}
static int all_zero(const void *p, int n) { const uint8_t *q = p; for (int i = 0; i < n; i++) if (q[i]) return 0; return 1; }

#define OWNER 12u
#define DAY   86400ull
static uint8_t own_pk[32], own_sk[64], bad_pk[32], bad_sk[64];
static uint8_t H1[32], H2[32], A[32], B[32], pubA[32], pubB[32];

static void fill(uint8_t *p, uint8_t s) { for (int i = 0; i < 32; i++) p[i] = (uint8_t)(s * 37 + i * 3 + 1); }
static void xkey(uint8_t k[32], uint8_t s) { fill(k, s); k[0] &= 248; k[31] = (uint8_t)((k[31] & 127) | 64); }

static arkl_note note(uint32_t seq, uint32_t rv, uint32_t hv, const uint8_t *hp, uint32_t ep)
{
    arkl_note n;
    memset(&n, 0, sizeof n);
    n.owner = OWNER; n.seq = seq; n.rec_ver = rv; n.heir_ver = hv;
    n.wait_s = 30 * DAY; n.epoch = ep;
    memcpy(n.heir_pub, hp, 32);
    n.n_heirs = 1; memcpy(n.heirs[0], H1, 32);
    for (int i = 0; i < 32; i++) n.head[i] = (uint8_t)(seq * 7 + i + 1);   /* 4c-3c */
    return n;
}
static int mk(uint8_t out[ARKL_REC_LEN], const arkl_note *n, const uint8_t *sk)
{
    return arkl_make(out, n, sk) == ARKL_REC_LEN;
}

/* an AKSS block of heir key h at epoch ep, for custodian node 5 */
static void akss(uint8_t blk[ARKD_BLK_LEN], const uint8_t h[32], uint32_t ep)
{
    static uint8_t psk[3][32], b[ARKR_N_MAX][ARKD_BLK_LEN];
    arkd_peer pe[3];
    for (int i = 0; i < 3; i++) { xkey(psk[i], (uint8_t)(90 + i)); pe[i].node = (uint16_t)(5 + i); arkc_x25519_base(pe[i].pub, psk[i]); }
    uint8_t c[ARKD_COEF_MAX];
    for (int i = 0; i < (int)sizeof c; i++) c[i] = (uint8_t)(i * 13 + 7);
    arkd_deposit r;
    memset(blk, 0, ARKD_BLK_LEN);
    if (arkd_make(h, pe, 3, ep, c, arkd_coef_len(pe, 3), b, &r) == 3) memcpy(blk, b[0], ARKD_BLK_LEN);
}

int main(void)
{
    uint8_t seed[32];
    fill(seed, 1); ed25519_keypair_from_seed(seed, own_pk, own_sk);
    fill(seed, 2); ed25519_keypair_from_seed(seed, bad_pk, bad_sk);
    fill(H1, 3); fill(H2, 4);
    xkey(A, 5); xkey(B, 6);
    arkc_x25519_base(pubA, A); arkc_x25519_base(pubB, B);
    uint8_t r1[ARKL_REC_LEN], r2[ARKL_REC_LEN], t[ARKL_REC_LEN];
    arkl_note n1 = note(1, 3, 1, pubA, 1), n2 = note(2, 4, 1, pubA, 1), got;

    {   /* [arkl-sig] */
        int ok = mk(r1, &n1, own_sk);
        memset(&got, 0xAA, sizeof got);
        if (arkl_check(r1, OWNER, own_pk, &got) != ARKL_OK || got.owner != OWNER || got.seq != 1 ||
            got.rec_ver != 3 || got.heir_ver != 1 || got.wait_s != 30 * DAY || got.epoch != 1 ||
            memcmp(got.heir_pub, pubA, 32) != 0 || got.n_heirs != 1 || memcmp(got.heirs[0], H1, 32) != 0 ||
            memcmp(got.head, n1.head, 32) != 0) ok = 0;            /* 4c-3c: the chain head too */
        memcpy(t, r1, sizeof t); t[20] ^= 1;
        if (arkl_check(t, OWNER, own_pk, &got) != ARKL_E_SIG || !all_zero(&got, sizeof got)) ok = 0;
        memcpy(t, r1, sizeof t); t[ARKL_REC_LEN - 3] ^= 1;
        if (arkl_check(t, OWNER, own_pk, &got) != ARKL_E_SIG) ok = 0;
        if (arkl_check(r1, OWNER, bad_pk, &got) != ARKL_E_SIG || !all_zero(&got, sizeof got)) ok = 0;
        if (arkl_check(r1, OWNER + 1, own_pk, &got) != ARKL_E_NODE || !all_zero(&got, sizeof got)) ok = 0;
        memcpy(t, r1, sizeof t); t[0] = 'X';
        if (arkl_check(t, OWNER, own_pk, &got) != ARKL_E_FORM) ok = 0;
        check(ok, "[arkl-sig] made and checked under the owner's key; flipped, other key, other owner, bad magic refused");
    }
    {   /* [arkl-form] */
        int ok = 1;
        arkl_note b = n1; b.n_heirs = ARKH_HEIRS_MAX + 1;
        if (arkl_make(t, &b, own_sk) != ARKL_E_FORM) ok = 0;
        b = n1; b.wait_s = 30 * DAY - 1;
        if (arkl_make(t, &b, own_sk) != ARKL_E_FORM) ok = 0;
        check(ok, "[arkl-form] n heirs 5, W below 30 days refused");
    }
    {   /* [arkl-revoke] (4c-5): `ark heir clear` = a note with no heirs. It is made and
         * checked (n heirs 0 back), taken; it drops H1's waiting offer and H1 offering
         * again is refused (DROP), before and after W */
        int ok = 1;
        arkl_note a = n1, z = n1;
        z.seq = n1.seq + 1; z.heir_ver = n1.heir_ver + 1; z.n_heirs = 0;
        memset(z.heirs, 0, sizeof z.heirs);
        uint8_t ra[ARKL_REC_LEN], rz[ARKL_REC_LEN];
        arkl_note gz;
        if (arkl_make(ra, &a, own_sk) != ARKL_OK || arkl_make(rz, &z, own_sk) != ARKL_OK) ok = 0;
        if (arkl_check(rz, OWNER, own_pk, &gz) != ARKL_OK || gz.n_heirs != 0) ok = 0;
        arkl_keep kr;
        arkl_keep_init(&kr, OWNER);
        const uint64_t T = 5000000, WW = 30 * DAY;
        const uint8_t (*cl)[ARKH_KEY_LEN] = (const uint8_t (*)[ARKH_KEY_LEN])H1;
        if (arkl_take(&kr, ra, own_pk, T) != ARKL_TAKEN) ok = 0;
        if (arkh_offer(&kr.h, H1, 1, cl, 1, T + 1) != ARKH_KEPT) ok = 0;
        if (arkl_take(&kr, rz, own_pk, T + 2) != ARKL_TAKEN) ok = 0;
        if (arkh_poll(&kr.h, H1, T + WW + 5) == ARKH_RELEASE) ok = 0;
        if (arkh_offer(&kr.h, H1, 1, cl, 1, T + WW + 6) != ARKH_DROP) ok = 0;
        if (arkh_poll(&kr.h, H1, T + 3 * WW) == ARKH_RELEASE) ok = 0;
        check(ok, "[arkl-revoke] a note with no heirs is made, checked and taken; H1's offer is not released, H1 again is refused");
    }
    arkl_keep k;
    const uint64_t t0 = 1000000, W = 30 * DAY;
    {   /* [arkl-feed] */
        int ok = mk(r1, &n1, own_sk) && mk(r2, &n2, own_sk);
        arkl_keep_init(&k, OWNER);
        if (arkl_take(&k, r1, own_pk, t0 - 5) != ARKL_TAKEN) ok = 0;
        const uint8_t (*cl)[ARKH_KEY_LEN] = (const uint8_t (*)[ARKH_KEY_LEN])H1;
        if (arkh_offer(&k.h, H1, 1, cl, 1, t0) != ARKH_KEPT) ok = 0;
        if (arkh_poll(&k.h, H1, t0 + W - 1) != ARKH_WAIT) ok = 0;
        if (arkl_take(&k, r2, own_pk, t0 + 10) != ARKL_TAKEN) ok = 0;
        if (arkh_poll(&k.h, H1, t0 + 20) != ARKH_DROPPED) ok = 0;
        if (arkh_poll(&k.h, H1, t0 + W + 1) != ARKH_DROPPED) ok = 0;
        if (arkh_offer(&k.h, H2, 1, (const uint8_t (*)[ARKH_KEY_LEN])H2, 1, t0 + 30) != ARKH_DROP) ok = 0;
        check(ok, "[arkl-feed] signed note 2 (newer rec) drops H1's waiting offer; H2 not in the heirs is refused");
    }
    {   /* [arkl-replay] */
        int ok = 1;
        arkl_note n3 = note(3, 4, 1, pubB, 2);              /* heir key B deposited at epoch 2 */
        uint8_t r3[ARKL_REC_LEN];
        if (!mk(r3, &n3, own_sk) || arkl_take(&k, r3, own_pk, t0 + 40) != ARKL_TAKEN) ok = 0;
        arkl_keep before = k;
        if (arkl_take(&k, r1, own_pk, t0 + 50) != ARKL_STALE) ok = 0;
        if (arkl_take(&k, r2, own_pk, t0 + 50) != ARKL_STALE) ok = 0;
        if (arkl_take(&k, r3, own_pk, t0 + 50) != ARKL_STALE) ok = 0;
        if (k.seq != 3 || k.epoch != 2 || memcmp(k.heir_pub, pubB, 32) != 0 ||
            k.h.max_rec != before.h.max_rec || k.h.max_heir != before.h.max_heir) ok = 0;
        check(ok, "[arkl-replay] older and equal notes are STALE: the heir key B and epoch 2 stay");
    }
    {   /* [arkl-hold] */
        int ok = 1;
        uint8_t bA1[ARKD_BLK_LEN], bA2[ARKD_BLK_LEN], bF[ARKD_BLK_LEN];
        akss(bA1, A, 1); akss(bA2, A, 2);
        memcpy(bF, bA1, sizeof bF); memcpy(bF + 16, pubB, 32);
        arkl_keep h;
        arkl_keep_init(&h, OWNER);
        if (arkl_holds(&h, bA1) != 0) ok = 0;                 /* no note yet */
        if (arkl_take(&h, r1, own_pk, t0) != ARKL_TAKEN) ok = 0;   /* A, epoch 1 */
        if (arkl_holds(&h, bA1) != 1 || arkl_holds(&h, bA2) != 0 || arkl_holds(&h, bF) != 0) ok = 0;
        arkl_note nb = note(2, 3, 1, pubB, 1);
        uint8_t rb[ARKL_REC_LEN];
        if (!mk(rb, &nb, own_sk) || arkl_take(&h, rb, own_pk, t0 + 1) != ARKL_TAKEN) ok = 0;
        if (arkl_holds(&h, bA1) != 0) ok = 0;
        check(ok, "[arkl-hold] AKSS held only when its heir key and epoch are the signed ones");
    }
    {   /* [arkl-forger] */
        int ok = 1;
        arkl_keep f;
        arkl_keep_init(&f, OWNER);
        if (arkl_take(&f, r1, own_pk, t0 - 5) != ARKL_TAKEN) ok = 0;
        if (arkh_offer(&f.h, H1, 1, (const uint8_t (*)[ARKH_KEY_LEN])H1, 1, t0) != ARKH_KEPT) ok = 0;
        arkl_note nf = note(9, 9, 9, pubB, 7);
        uint8_t rf[ARKL_REC_LEN];
        if (!mk(rf, &nf, bad_sk)) ok = 0;
        arkl_keep before = f;
        if (arkl_take(&f, rf, own_pk, t0 + 10) != ARKL_E_SIG) ok = 0;
        if (memcmp(&before, &f, sizeof f) != 0) ok = 0;
        if (arkh_poll(&f.h, H1, t0 + W) != ARKH_RELEASE) ok = 0;
        check(ok, "[arkl-forger] a note under another key: E_SIG, nothing changes, the offer is released at W");
    }
    {   /* [arkl-args] */
        int ok = 1;
        arkl_keep a;
        arkl_keep_init(&a, OWNER);
        if (arkl_body(NULL, &n1) != ARKL_E_ARG || arkl_body(t, NULL) != ARKL_E_ARG ||
            arkl_make(t, &n1, NULL) != ARKL_E_ARG || arkl_check(NULL, OWNER, own_pk, &got) != ARKL_E_ARG ||
            arkl_check(r1, OWNER, NULL, &got) != ARKL_E_ARG || arkl_check(r1, OWNER, own_pk, NULL) != ARKL_E_ARG ||
            arkl_take(NULL, r1, own_pk, 0) != ARKL_E_ARG || arkl_take(&a, NULL, own_pk, 0) != ARKL_E_ARG ||
            arkl_take(&a, r1, NULL, 0) != ARKL_E_ARG) ok = 0;
        if (arkl_holds(NULL, r1) != 0 || arkl_holds(&a, NULL) != 0) ok = 0;
        check(ok, "[arkl-args] NULLs refused, holds of NULL is 0");
    }
    printf("SUMMARY: %d FAIL\n", fails);
    return fails ? 1 : 0;
}
