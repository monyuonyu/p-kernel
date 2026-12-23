/* tests/host/ark_heir_test.c - H2, H3, H4 of 30-module/ark-handover.md §5 for one
 * custodian (arch/common/ark_heir.c). The clock is the test's (seconds). One line
 * per check id:
 *   [arkh-h2]          an offer is released at W after it arrived, not at W-1
 *                      (default W 180 days, and a self/heir with W 30 days)
 *   [arkh-h3-rec]      a newer self/rec during the wait drops it (also after W)
 *   [arkh-h3-heir]     a newer self/heir that only re-lists the same heirs drops it
 *   [arkh-h3-resend]   during the wait, a resend of the largest known self/rec and
 *                      of an older one, and a resend of the known self/heir, do not
 *                      drop it; a version newer than all, seen BEFORE the offer,
 *                      does not either: released at W
 *   [arkh-h3-reoffer]  a dropped offer is gone: the same heir offering again later
 *                      (the drop polled or not) waits W from the new arrival and is
 *                      released; a resend of the new offer keeps its clock
 *   [arkh-h4-key]      an offer whose key is only in an older self/heir (the offer
 *                      points at that version and carries its list) is refused; a
 *                      key removed in the latest self/heir offering again is refused
 *   [arkh-h4-removed]  an heir removed while its offer waits is not given the share,
 *                      before or after W
 *   [arkh-h4-none]     (4c-5) a self/heir with no heirs: the waiting offer is not
 *                      released, the former heir offering again is refused
 *   [arkh-multi]       two heirs in one self/heir: both offers kept, both released
 *   [arkh-rows]        ten heirs one after another, each offering while it is
 *                      the heir: every one is kept and released, the row of one that is
 *                      no longer an heir is used again
 *   [arkh-args]        W < 30 days refused (nothing changes), too many heirs, NULLs,
 *                      poll for a key without an offer = NONE
 * Falsifiers (run_ark_heir.sh nc), ark-handover.md §5's six builds:
 *   -DARKH_NC_NO_WAIT [arkh-h2]; -DARKH_NC_NO_NEWER [arkh-h3-rec] [arkh-h3-heir]
 *   [arkh-h4-removed]; -DARKH_NC_NO_KEY [arkh-h4-key]; -DARKH_NC_BY_TIME
 *   [arkh-h3-resend]; -DARKH_NC_OFFER_VER [arkh-h4-key]; -DARKH_NC_HEIR_NOT_NEWER
 *   [arkh-h3-heir] [arkh-h4-removed]; NO_WAIT and NO_NEWER also redden
 *   [arkh-h3-reoffer]. Two for the re-offer: -DARKH_NC_REOFFER_LOCK and
 *   -DARKH_NC_RESEND_RESETS [arkh-h3-reoffer]. Output "SUMMARY: <n> FAIL". */
#include <stdio.h>
#include <string.h>
#include "ark_heir.h"

static int fails;
static void check(int ok, const char *what)
{
    printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    fails += !ok;
}

static uint8_t K[4][ARKH_KEY_LEN];      /* heirs A, B, C, D */
#define T0 1000000ull
#define W  ARKH_W_DEFAULT

/* a custodian that knows self/rec v5 and self/heir v3 = {A} (W default) */
static void setup(arkh_custody_t *c)
{
    arkh_init(c);
    arkh_see_rec(c, 5, 10);
    uint8_t h[1][ARKH_KEY_LEN];
    memcpy(h[0], K[0], ARKH_KEY_LEN);
    arkh_see_heir(c, 3, (const uint8_t (*)[ARKH_KEY_LEN])h, 1, W, 20);
}
static int offer_a(arkh_custody_t *c, uint64_t now)
{
    uint8_t h[1][ARKH_KEY_LEN];
    memcpy(h[0], K[0], ARKH_KEY_LEN);
    return arkh_offer(c, K[0], 3, (const uint8_t (*)[ARKH_KEY_LEN])h, 1, now);
}

int main(void)
{
    char line[240];
    for (int i = 0; i < 4; i++) memset(K[i], 0xA0 + i, ARKH_KEY_LEN);
    arkh_custody_t c;

    /* [arkh-h2] */
    {
        setup(&c);
        int k = offer_a(&c, T0);
        int w1 = arkh_poll(&c, K[0], T0 + W - 1);
        int r1 = arkh_poll(&c, K[0], T0 + W);
        /* a self/heir with W = 30 days */
        setup(&c);
        uint8_t h[1][ARKH_KEY_LEN];
        memcpy(h[0], K[0], ARKH_KEY_LEN);
        int s = arkh_see_heir(&c, 4, (const uint8_t (*)[ARKH_KEY_LEN])h, 1, ARKH_W_MIN, 30);
        int k2 = arkh_offer(&c, K[0], 4, (const uint8_t (*)[ARKH_KEY_LEN])h, 1, T0);
        int w2 = arkh_poll(&c, K[0], T0 + ARKH_W_MIN - 1);
        int r2 = arkh_poll(&c, K[0], T0 + ARKH_W_MIN);
        snprintf(line, sizeof line, "[arkh-h2] W 180 d: offer %d, W-1 %d, W %d; W 30 d: see %d, offer %d, W-1 %d, W %d",
                 k, w1, r1, s, k2, w2, r2);
        check(k == ARKH_KEPT && w1 == ARKH_WAIT && r1 == ARKH_RELEASE && s == ARKH_NEWER &&
              k2 == ARKH_KEPT && w2 == ARKH_WAIT && r2 == ARKH_RELEASE, line);
    }

    /* [arkh-h3-rec] */
    {
        setup(&c);
        int k = offer_a(&c, T0);
        int s = arkh_see_rec(&c, 6, T0 + 5);
        int d1 = arkh_poll(&c, K[0], T0 + 10);
        int d2 = arkh_poll(&c, K[0], T0 + W + 10);
        snprintf(line, sizeof line, "[arkh-h3-rec] offer %d, self/rec v6 %d, poll %d, after W %d", k, s, d1, d2);
        check(k == ARKH_KEPT && s == ARKH_NEWER && d1 == ARKH_DROPPED && d2 == ARKH_DROPPED, line);
    }

    /* [arkh-h3-heir] */
    {
        setup(&c);
        int k = offer_a(&c, T0);
        uint8_t h[1][ARKH_KEY_LEN];
        memcpy(h[0], K[0], ARKH_KEY_LEN);
        int s = arkh_see_heir(&c, 4, (const uint8_t (*)[ARKH_KEY_LEN])h, 1, W, T0 + 5);
        int d = arkh_poll(&c, K[0], T0 + W + 10);
        snprintf(line, sizeof line, "[arkh-h3-heir] offer %d, self/heir v4 (same heirs) %d, after W %d", k, s, d);
        check(k == ARKH_KEPT && s == ARKH_NEWER && d == ARKH_DROPPED, line);
    }

    /* [arkh-h3-resend] */
    {
        setup(&c);
        int k = offer_a(&c, T0);
        int s1 = arkh_see_rec(&c, 5, T0 + 5);
        int s2 = arkh_see_rec(&c, 2, T0 + 6);
        uint8_t h[1][ARKH_KEY_LEN];
        memcpy(h[0], K[0], ARKH_KEY_LEN);
        int s3 = arkh_see_heir(&c, 3, (const uint8_t (*)[ARKH_KEY_LEN])h, 1, W, T0 + 7);
        int r = arkh_poll(&c, K[0], T0 + W);
        /* newer than all, but before the offer */
        setup(&c);
        int s4 = arkh_see_rec(&c, 9, T0 - 5);
        int k2 = offer_a(&c, T0);
        int r2 = arkh_poll(&c, K[0], T0 + W);
        snprintf(line, sizeof line, "[arkh-h3-resend] offer %d, resends %d %d %d, W %d; v9 before the offer %d, offer %d, W %d",
                 k, s1, s2, s3, r, s4, k2, r2);
        check(k == ARKH_KEPT && s1 == ARKH_OLD && s2 == ARKH_OLD && s3 == ARKH_OLD && r == ARKH_RELEASE &&
              s4 == ARKH_NEWER && k2 == ARKH_KEPT && r2 == ARKH_RELEASE, line);
    }

    /* [arkh-h3-reoffer] (audit-286): a dropped offer is gone (§2 "捨てる"); the same
     * heir offering again after the owner falls silent is a new offer that waits W
     * from its own arrival. (a) the drop was seen by a poll, (b) nobody polled
     * between the newer version and the new offer, (c) a resend of the new offer
     * keeps the new offer's clock */
    {
        setup(&c);
        int k = offer_a(&c, T0);
        int s = arkh_see_rec(&c, 6, T0 + 5);
        int d = arkh_poll(&c, K[0], T0 + 10);
        int d0 = arkh_poll(&c, K[0], T0 + 400 * ARKH_DAY);   /* before the new offer */
        uint64_t t2 = T0 + 400 * ARKH_DAY;
        int k2 = offer_a(&c, t2);
        int k3 = offer_a(&c, t2 + 100);                       /* (c) resend */
        int w2 = arkh_poll(&c, K[0], t2 + W - 1);
        int r2 = arkh_poll(&c, K[0], t2 + W);
        /* (b) no poll between the newer self/rec and the new offer */
        setup(&c);
        int kb = offer_a(&c, T0);
        int sb = arkh_see_rec(&c, 6, T0 + 5);
        int kb2 = offer_a(&c, t2);
        int wb = arkh_poll(&c, K[0], t2 + W - 1);
        int rb = arkh_poll(&c, K[0], t2 + W);
        snprintf(line, sizeof line, "[arkh-h3-reoffer] (a) offer %d, v6 %d, poll %d %d, again %d, resend %d, W-1 %d, W %d; "
                 "(b) offer %d, v6 %d, again %d, W-1 %d, W %d", k, s, d, d0, k2, k3, w2, r2, kb, sb, kb2, wb, rb);
        check(k == ARKH_KEPT && s == ARKH_NEWER && d == ARKH_DROPPED && d0 == ARKH_DROPPED &&
              k2 == ARKH_KEPT && k3 == ARKH_KEPT && w2 == ARKH_WAIT && r2 == ARKH_RELEASE &&
              kb == ARKH_KEPT && sb == ARKH_NEWER && kb2 == ARKH_KEPT && wb == ARKH_WAIT && rb == ARKH_RELEASE, line);
    }

    /* [arkh-h4-key] */
    {
        setup(&c);                                   /* v3 = {A} */
        uint8_t h2[2][ARKH_KEY_LEN];
        memcpy(h2[0], K[0], ARKH_KEY_LEN); memcpy(h2[1], K[1], ARKH_KEY_LEN);
        uint8_t hb[1][ARKH_KEY_LEN];
        memcpy(hb[0], K[1], ARKH_KEY_LEN);
        /* B claims v2 = {A, B}; the custodian knows only the latest v3 = {A} */
        int o1 = arkh_offer(&c, K[1], 2, (const uint8_t (*)[ARKH_KEY_LEN])h2, 2, T0);
        int p1 = arkh_poll(&c, K[1], T0 + W + 1);
        /* the latest v4 = {B} removes A; A offers again carrying v3's list */
        int s = arkh_see_heir(&c, 4, (const uint8_t (*)[ARKH_KEY_LEN])hb, 1, W, T0 + 2);
        int o2 = offer_a(&c, T0 + 3);
        int p2 = arkh_poll(&c, K[0], T0 + W + 10);
        snprintf(line, sizeof line, "[arkh-h4-key] old-version key: offer %d, poll %d; removed key: see %d, offer %d, poll %d",
                 o1, p1, s, o2, p2);
        check(o1 == ARKH_DROP && p1 == ARKH_NONE && s == ARKH_NEWER && o2 == ARKH_DROP && p2 == ARKH_NONE, line);
    }

    /* [arkh-h4-removed] */
    {
        setup(&c);
        int k = offer_a(&c, T0);
        uint8_t hb[1][ARKH_KEY_LEN];
        memcpy(hb[0], K[1], ARKH_KEY_LEN);
        int s = arkh_see_heir(&c, 4, (const uint8_t (*)[ARKH_KEY_LEN])hb, 1, W, T0 + 5);
        int d1 = arkh_poll(&c, K[0], T0 + 6);
        int d2 = arkh_poll(&c, K[0], T0 + W + 10);
        snprintf(line, sizeof line, "[arkh-h4-removed] offer %d, v4 without A %d, poll %d, after W %d", k, s, d1, d2);
        check(k == ARKH_KEPT && s == ARKH_NEWER && d1 != ARKH_RELEASE && d2 != ARKH_RELEASE &&
              d2 == ARKH_DROPPED, line);
    }

    /* [arkh-h4-none] (4c-5): a self/heir with no heirs (`ark heir clear`) is taken; the
     * waiting offer of A is not released (before or after W) and A offering again is refused */
    {
        setup(&c);
        int k = offer_a(&c, T0);
        uint8_t h0[1][ARKH_KEY_LEN];
        memset(h0, 0, sizeof h0);
        int s = arkh_see_heir(&c, 4, (const uint8_t (*)[ARKH_KEY_LEN])h0, 0, W, T0 + 5);
        int d1 = arkh_poll(&c, K[0], T0 + W + 10);
        int o2 = offer_a(&c, T0 + W + 20);
        int d2 = arkh_poll(&c, K[0], T0 + 3 * W);
        snprintf(line, sizeof line, "[arkh-h4-none] offer %d, v4 with no heirs %d, poll after W %d, offer again %d, poll %d",
                 k, s, d1, o2, d2);
        check(k == ARKH_KEPT && s == ARKH_NEWER && d1 != ARKH_RELEASE && o2 == ARKH_DROP && d2 != ARKH_RELEASE, line);
    }

    /* [arkh-multi] */
    {
        arkh_init(&c);
        uint8_t h2[2][ARKH_KEY_LEN];
        memcpy(h2[0], K[2], ARKH_KEY_LEN); memcpy(h2[1], K[3], ARKH_KEY_LEN);
        int s = arkh_see_heir(&c, 1, (const uint8_t (*)[ARKH_KEY_LEN])h2, 2, W, 5);
        int oc = arkh_offer(&c, K[2], 1, (const uint8_t (*)[ARKH_KEY_LEN])h2, 2, T0);
        int od = arkh_offer(&c, K[3], 1, (const uint8_t (*)[ARKH_KEY_LEN])h2, 2, T0 + 100);
        int rc = arkh_poll(&c, K[2], T0 + W + 100);
        int rd = arkh_poll(&c, K[3], T0 + W + 100);
        snprintf(line, sizeof line, "[arkh-multi] see %d, offers %d %d, released %d %d", s, oc, od, rc, rd);
        check(s == ARKH_NEWER && oc == ARKH_KEPT && od == ARKH_KEPT && rc == ARKH_RELEASE && rd == ARKH_RELEASE, line);
    }

    /* [arkh-rows] */
    {
        setup(&c);
        int kept = 0, rel = 0, two = 0;
        for (int i = 0; i < 10; i++) {
            uint8_t h[2][ARKH_KEY_LEN];
            memset(h[0], 0x10 + i, ARKH_KEY_LEN); memset(h[1], 0x40, ARKH_KEY_LEN);
            uint64_t t = T0 + (uint64_t)i * 2 * W;
            arkh_see_heir(&c, 10 + (uint32_t)i, (const uint8_t (*)[ARKH_KEY_LEN])h, 2, W, t);
            if (i == 0) arkh_offer(&c, h[1], 10, (const uint8_t (*)[ARKH_KEY_LEN])h, 2, t);
            kept += arkh_offer(&c, h[0], 10, (const uint8_t (*)[ARKH_KEY_LEN])h, 2, t) == ARKH_KEPT;
            rel += arkh_poll(&c, h[0], t + W) == ARKH_RELEASE;
            two += arkh_poll(&c, h[1], t + W) != ARKH_NONE;      /* an heir all the time: its row stays */
        }
        snprintf(line, sizeof line, "[arkh-rows] 10 heirs in turn: kept %d, released %d, the row of a lasting heir %d", kept, rel, two);
        check(kept == 10 && two == 10 && rel == 10, line);
    }

    /* [arkh-args] */
    {
        setup(&c);
        arkh_custody_t before = c;
        uint8_t h5[5][ARKH_KEY_LEN];
        memset(h5, 0x11, sizeof h5);
        int ok = 1;
        ok &= arkh_see_heir(&c, 9, (const uint8_t (*)[ARKH_KEY_LEN])h5, 1, ARKH_W_MIN - 1, 50) == ARKH_E_ARG;
        ok &= arkh_see_heir(&c, 9, (const uint8_t (*)[ARKH_KEY_LEN])h5, 5, W, 50) == ARKH_E_ARG;
        ok &= arkh_see_heir(&c, 9, NULL, 0, W, 50) == ARKH_E_ARG;   /* 4c-5: 0 heirs is a clear, NULL is not */
        ok &= arkh_see_heir(&c, 9, NULL, 1, W, 50) == ARKH_E_ARG;
        ok &= arkh_see_heir(NULL, 9, (const uint8_t (*)[ARKH_KEY_LEN])h5, 1, W, 50) == ARKH_E_ARG;
        ok &= arkh_see_rec(NULL, 9, 50) == ARKH_E_ARG;
        ok &= arkh_offer(&c, NULL, 3, NULL, 0, 50) == ARKH_E_ARG;
        ok &= arkh_poll(&c, NULL, 50) == ARKH_E_ARG;
        int same = memcmp(&before, &c, sizeof c) == 0;
        ok &= arkh_poll(&c, K[3], 50) == ARKH_NONE;
        snprintf(line, sizeof line, "[arkh-args] refused %s, refused calls changed nothing %s", ok ? "yes" : "NO", same ? "yes" : "NO");
        check(ok && same, line);
    }

    printf("SUMMARY: %d FAIL\n", fails);
    return fails ? 1 : 0;
}
