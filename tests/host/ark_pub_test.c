/* tests/host/ark_pub_test.c - 4a of 30-module/ark-handover.md §8
 * (arch/common/ark_pub.c on ed25519.c). One line per check id:
 *   [arkp-make]   node 7's record (seq 1) is ARKP_REC_LEN bytes; read as
 *                 node 7's into an empty table: NEW, its ark key is believed
 *   [arkp-sig]    one bit flipped in each of the ark key, the seq, the Ed25519
 *                 key's byte and the signature: refused (E_SIG or, for the
 *                 Ed25519 key, E_SIG), the table unchanged; the node field
 *                 changed to 9 and given as node 9's: E_SIG (the node is signed)
 *   [arkp-node]   node 7's genuine record given as node 9's: E_NODE, no pin for 9
 *   [arkp-tofu]   a forger's validly self-signed record for node 7 (its own key,
 *                 seq 50, another ark key): E_OTHER, node 7's ark key unchanged
 *   [arkp-newer]  node 7 at seq 2 with a new ark key: NEWER, believed; seq 2
 *                 again with a third ark key and seq 1: STALE, unchanged
 *   [arkp-forget] forget 7 -> 1 (and again -> 0); the forger's record now NEW
 *   [arkp-full]   ARKP_PIN_MAX nodes pinned, one more E_FULL; a pinned one
 *                 still takes a newer seq
 *   [arkp-args]   NULLs, a bad magic (E_FORM, signed so only the form is wrong)
 *   [arkp-name]   the person's name for a device, by its Ed25519 key: taken (48
 *                 bytes, a joined emoji), replaced, taken away by an empty one;
 *                 refused and the old one kept: 49 bytes, blanks only, control
 *                 bytes, C1, U+2028, direction marks, U+200B, broken UTF-8 (a cut
 *                 end, an overlong form, a surrogate, above U+10FFFF)
 * Falsifiers (run_ark_pub.sh nc):
 *   -DARKP_NC_NOSIG  (the signature is not checked)      [arkp-sig]
 *   -DARKP_NC_NOPIN  (another key replaces the pin)      [arkp-tofu]
 *   -DARKP_NC_NONODE (the name is not compared)          [arkp-node]
 *   -DARKP_NC_NAME_RAW (any bytes are a name)          [arkp-name]
 * Output "SUMMARY: <n> FAIL". */
#include <stdio.h>
#include <string.h>
#include "ark_pub.h"
#include "ed25519.h"

static int fails;
static void check(int ok, const char *what)
{
    printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    fails += !ok;
}

static uint8_t PK7[32], SK7[64], PKF[32], SKF[64];
static uint8_t ARK1[32], ARK2[32], ARK3[32], ARKF[32];

static void keys(void)
{
    uint8_t s[32];
    memset(s, 7, 32);   ed25519_keypair_from_seed(s, PK7, SK7);
    memset(s, 0xF0, 32); ed25519_keypair_from_seed(s, PKF, SKF);
    memset(ARK1, 0x11, 32); memset(ARK2, 0x22, 32); memset(ARK3, 0x33, 32); memset(ARKF, 0xFF, 32);
}

static int same_ark(const arkp_pins *t, uint32_t node, const uint8_t *want)
{
    const uint8_t *a = arkp_ark_pub(t, node);
    if (!want) return a == NULL;
    return a && memcmp(a, want, 32) == 0;
}

static arkp_pins T;

int main(void)
{
    keys();
    uint8_t r[ARKP_REC_LEN], x[ARKP_REC_LEN];
    char what[160];

    /* make */
    memset(&T, 0, sizeof T);
    int m = arkp_make(r, 7, 1, ARK1, SK7);
    int a = arkp_accept(&T, 7, r);
    snprintf(what, sizeof what, "[arkp-make] make %d (want %d), accept %d (want NEW), believed", m, ARKP_REC_LEN, a);
    check(m == ARKP_REC_LEN && a == ARKP_NEW && same_ark(&T, 7, ARK1) && T.n == 1, what);

    /* sig: one bit in each field after the node */
    {
        static const struct { int off; const char *name; } F[] = {
            { 12, "seq" }, { 16, "ark key" }, { 16 + 32, "Ed25519 key" }, { ARKP_BODY_LEN, "signature" },
            { ARKP_BODY_LEN + 63, "signature end" },
        };
        int ok = 1;
        for (unsigned i = 0; i < sizeof F / sizeof F[0]; i++) {
            arkp_pins before = T;
            memcpy(x, r, sizeof r);
            x[F[i].off] ^= 0x01;
            if (F[i].off == 12) x[F[i].off] ^= 0x03;   /* seq 1 -> 3: newer, would be taken */
            int rc = arkp_accept(&T, 7, x);
            if (rc != ARKP_E_SIG || memcmp(&before, &T, sizeof T)) {
                ok = 0; printf("    %s: %d\n", F[i].name, rc);
            }
        }
        /* the node field: 7 -> 9 given as node 9's */
        memcpy(x, r, sizeof r);
        x[8] = 9;
        int rc = arkp_accept(&T, 9, x);
        if (rc != ARKP_E_SIG || arkp_ark_pub(&T, 9)) { ok = 0; printf("    node field: %d\n", rc); }
        check(ok, "[arkp-sig] a flipped bit in seq, ark key, Ed25519 key, signature, or the node -> E_SIG, table unchanged");
    }

    /* node (a fresh table: under NOSIG the sig check's forged node 9 got in) */
    memset(&T, 0, sizeof T);
    (void)arkp_accept(&T, 7, r);
    a = arkp_accept(&T, 9, r);
    snprintf(what, sizeof what, "[arkp-node] node 7's record as node 9's: %d (want E_NODE), no pin for 9", a);
    check(a == ARKP_E_NODE && arkp_ark_pub(&T, 9) == NULL && T.n == 1, what);

    /* tofu */
    {
        uint8_t f[ARKP_REC_LEN];
        arkp_make(f, 7, 50, ARKF, SKF);
        a = arkp_accept(&T, 7, f);
        snprintf(what, sizeof what, "[arkp-tofu] a forger's own-key record for node 7 (seq 50): %d (want E_OTHER), ark key unchanged", a);
        check(a == ARKP_E_OTHER && same_ark(&T, 7, ARK1), what);
    }

    /* newer, stale */
    {
        uint8_t r2[ARKP_REC_LEN], r2b[ARKP_REC_LEN], r1b[ARKP_REC_LEN];
        memset(&T, 0, sizeof T);                 /* a fresh table: the checks stay apart */
        (void)arkp_accept(&T, 7, r);
        arkp_make(r2, 7, 2, ARK2, SK7);
        int n2 = arkp_accept(&T, 7, r2);
        int ok2 = same_ark(&T, 7, ARK2);
        arkp_make(r2b, 7, 2, ARK3, SK7);
        int s2 = arkp_accept(&T, 7, r2b);
        arkp_make(r1b, 7, 1, ARK3, SK7);
        int s1 = arkp_accept(&T, 7, r1b);
        snprintf(what, sizeof what, "[arkp-newer] seq 2 %d (want NEWER), seq 2 again %d, seq 1 %d (want STALE), ark key 2", n2, s2, s1);
        check(n2 == ARKP_NEWER && ok2 && s2 == ARKP_STALE && s1 == ARKP_STALE && same_ark(&T, 7, ARK2), what);
    }

    /* forget */
    {
        uint8_t f[ARKP_REC_LEN];
        int g1 = arkp_forget(&T, 7), g2 = arkp_forget(&T, 7);
        int none = arkp_ark_pub(&T, 7) == NULL;
        arkp_make(f, 7, 50, ARKF, SKF);
        a = arkp_accept(&T, 7, f);
        snprintf(what, sizeof what, "[arkp-forget] forget %d then %d, the forger's record now %d (want NEW)", g1, g2, a);
        check(g1 == 1 && g2 == 0 && none && a == ARKP_NEW && same_ark(&T, 7, ARKF), what);
    }

    /* full */
    {
        memset(&T, 0, sizeof T);
        int ok = 1;
        for (uint32_t nd = 100; nd < 100 + ARKP_PIN_MAX; nd++) {
            arkp_make(x, nd, 1, ARK1, SK7);
            if (arkp_accept(&T, nd, x) != ARKP_NEW) ok = 0;
        }
        arkp_make(x, 999, 1, ARK1, SK7);
        int over = arkp_accept(&T, 999, x);
        arkp_make(x, 100, 2, ARK2, SK7);
        int upd = arkp_accept(&T, 100, x);
        snprintf(what, sizeof what, "[arkp-full] %d pinned, one more %d (want E_FULL), a pinned node's seq 2 %d (want NEWER)",
                 T.n, over, upd);
        check(ok && T.n == ARKP_PIN_MAX && over == ARKP_E_FULL && upd == ARKP_NEWER && same_ark(&T, 100, ARK2), what);
    }

    /* args, form */
    {
        memset(&T, 0, sizeof T);
        int ok = arkp_make(NULL, 1, 1, ARK1, SK7) == ARKP_E_ARG && arkp_make(r, 1, 1, NULL, SK7) == ARKP_E_ARG &&
                 arkp_make(r, 1, 1, ARK1, NULL) == ARKP_E_ARG && arkp_accept(NULL, 1, r) == ARKP_E_ARG &&
                 arkp_accept(&T, 1, NULL) == ARKP_E_ARG && arkp_ark_pub(NULL, 1) == NULL && arkp_forget(NULL, 1) == 0;
        /* a bad magic, signed correctly over the bad body */
        arkp_make(r, 5, 1, ARK1, SK7);
        r[0] ^= 0x40;
        ed25519_sign(r + ARKP_BODY_LEN, r, ARKP_BODY_LEN, SK7);
        int fm = arkp_accept(&T, 5, r);
        snprintf(what, sizeof what, "[arkp-args] NULLs refused, a signed record with a bad magic %d (want E_FORM)", fm);
        check(ok && fm == ARKP_E_FORM && T.n == 0, what);
    }

    /* the person's names */
    {
        static arkp_names N;
        static const char *const BAD[] = {
            "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx", "   ", "a\nb", "a\tb", "a\x7f", "a\xC2\x85",
            "a\xE2\x80\xA8", "a\xE2\x80\xAE" "b", "a\xE2\x81\xA6", "a\xE2\x80\x8B", "a\xEF\xBB\xBF",
            "a\xE3\x81", "\x81", "a\xC0\xAF", "a\xED\xA0\x80", "a\xF4\x90\x80\x80", "a\xFF",
        };
        static const char *const GOOD[] = {
            "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx", "\xE6\xAF\x8D", "a \"b\" \\ c",
            "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7",
        };
        int bad = 0, good = 0;
        memset(&N, 0, sizeof N);
        int s0 = arkp_name_set(&N, PK7, "old", 3);
        for (unsigned i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
            int e = arkp_name_set(&N, PK7, BAD[i], (int)strlen(BAD[i]));
            const arkp_name *g = arkp_name_get(&N, PK7);
            if (e == ARKP_E_ARG && g && g->len == 3 && memcmp(g->s, "old", 3) == 0) bad++;
        }
        for (unsigned i = 0; i < sizeof GOOD / sizeof GOOD[0]; i++) {
            int l = (int)strlen(GOOD[i]), e = arkp_name_set(&N, PK7, GOOD[i], l);
            const arkp_name *g = arkp_name_get(&N, PK7);
            if (e == 0 && g && g->len == l && memcmp(g->s, GOOD[i], (size_t)l) == 0) good++;
        }
        int other = arkp_name_get(&N, PKF) == NULL, one = N.n == 1;
        int gone = arkp_name_set(&N, PK7, "", 0) == 0 && arkp_name_get(&N, PK7) == NULL && N.n == 0;
        int full = 0;
        uint8_t k[32];
        for (int i = 0; i < ARKP_PIN_MAX; i++) { memset(k, i + 1, 32); full += arkp_name_set(&N, k, "n", 1) == 0; }
        memset(k, 0xEE, 32);
        int over = arkp_name_set(&N, k, "n", 1);
        snprintf(what, sizeof what, "[arkp-name] refused %d of %d, taken %d of %d, one more than %d: %d (want E_FULL)",
                 bad, (int)(sizeof BAD / sizeof BAD[0]), good, (int)(sizeof GOOD / sizeof GOOD[0]), full, over);
        check(s0 == 0 && bad == (int)(sizeof BAD / sizeof BAD[0]) && good == (int)(sizeof GOOD / sizeof GOOD[0]) &&
              other && one && gone && full == ARKP_PIN_MAX && over == ARKP_E_FULL, what);
    }

    printf("SUMMARY: %d FAIL\n", fails);
    return fails ? 1 : 0;
}
