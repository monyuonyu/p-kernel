/*
 * student_replay_test.c - [st-replay] (research/b-replay.md): the lesson ring
 * holds ONE lesson (CRADLE_RING_BYTES) and a new lesson replaces it, so a
 * small brain only ever learns its latest 6 KB and forgets the rest. A replay
 * store keeps past lessons (reservoir sampling = a uniform sample of the whole
 * life, CLEAR arXiv:1811.11682) and the trainer draws a fraction of its
 * windows from it. Written before the store: on a tree without it the build
 * stops at the #error below, which run_st_replay.sh reports as RED. Lines
 * fixed in the design before the judgement seeds; the judge is
 * tests/llm/st_replay_check.py.
 *
 *   student_replay_test unit                                  Z1-Z9
 *   student_replay_test <b1_held.txt> <train.txt> <seed>      one seed's arms
 *
 * Arms (S, ST_LR, NL lessons = consecutive 6,144 B slices of the B3 text from
 * an offset the seed picks, S_STEPS steps a lesson in every arm, the product
 * split: the first 3/4 windows of a lesson are trained, the last 1/4 held):
 *   ring     the current lesson only (today)
 *   rp       with probability RP_F a window from st_replay_window (the past
 *            lessons, each added when the next one arrives)
 *   foreign  the same, but the store holds NL slices of the same text from
 *            far away (as much text, none of it the past lessons; a reading:
 *            on the seen seeds rp - foreign was only -0.024 -0.011 on old)
 * Rulers at the end only: old = mean held bpb over lessons 0..NL-2, cur =
 * held bpb of the last lesson, gen = b1_held.txt bpb. -DSTRP_NC_NONE is the
 * negative control (the store never gives a window = ring).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../../arch/common/llm/student.h"
#include "../../arch/common/llm/held_indep.h"

#ifndef ST_REPLAY_MAX
#error "the replay store (st_replay_*) is not in student.h yet (research/b-replay.md)"
#endif

#define SEQ 32
#define NL 8
#define S_STEPS 1536
#define RP_F 0.5f
#define LB 6144
#define LN2 0.69314718055994530942

static int fails;
static void check(int ok, const char *id, const char *what)
{
    printf("  %s  [%s] %s\n", ok ? "PASS" : "FAIL", id, what);
    if (!ok) fails++;
}
static const uint8_t *win(st_replay *r, int seqlen)
{
#if defined(STRP_NC_NONE)
    (void)r; (void)seqlen; return NULL;
#else
    return st_replay_window(r, seqlen);
#endif
}
static st_replay g_r, g_r2;
static uint8_t L[64][LB];

/* which kept lesson does p point into, and is it a train window? -1 = none */
static int where(st_replay *r, const uint8_t *p, int seqlen, int *train_ok)
{
    for (int i = 0; i < r->n; i++) {
        const uint8_t *b = r->buf[i];
        if (p >= b && p < b + r->len[i]) {
            long off = p - b;
            st_split sp = st_held_split(r->len[i], seqlen);
            *train_ok = (off % seqlen == 0) && off + seqlen <= sp.train_end;
            return (int)r->tag[i];
        }
    }
    *train_ok = 0; return -1;
}
static int unit(void)
{
    for (int l = 0; l < 64; l++) for (int i = 0; i < LB; i++) L[l][i] = (uint8_t)(l * 31 + i * 7);
    st_replay_init(&g_r, 7);
    check(win(&g_r, SEQ) == NULL && g_r.n == 0, "Z1", "an empty store gives no window");
    int e1 = st_replay_add(&g_r, L[0], 0, 1), e2 = st_replay_add(&g_r, L[0], LB + 1, 1),
        e3 = st_replay_add(&g_r, NULL, LB, 1), e4 = st_replay_add(NULL, L[0], LB, 1);
    check(e1 == ST_E_ARG && e2 == ST_E_ARG && e3 == ST_E_ARG && e4 == ST_E_ARG && g_r.n == 0,
          "Z2", "len 0, len > ST_REPLAY_BYTES, NULL bytes, NULL store are ST_E_ARG and keep nothing");
    st_replay_add(&g_r, L[1], LB, 11); st_replay_add(&g_r, L[2], 4096, 12);
    st_replay_add(&g_r, L[3], 2000, 13); st_replay_add(&g_r, L[4], LB, 14);
    int bad = 0, cnt[4] = { 0 };
    for (int d = 0; d < 4000; d++) {
        const uint8_t *p = win(&g_r, SEQ); int ok = 0;
        int t = p ? where(&g_r, p, SEQ, &ok) : -1;
        if (t < 11 || t > 14 || !ok) bad++; else cnt[t - 11]++;
    }
    check(g_r.n == 4 && bad == 0, "Z3", "every window is inside a kept lesson, on a window boundary, in its train part (never the held 1/4)");
    check(cnt[0] > 600 && cnt[1] > 600 && cnt[2] > 600 && cnt[3] > 600, "Z4", "every kept lesson is drawn (each > 15% of 4000)");
    int nd = st_replay_drop(&g_r, 12), nu = st_replay_drop(&g_r, 99);
    int seen12 = 0;
    for (int d = 0; d < 2000; d++) {
        const uint8_t *p = win(&g_r, SEQ); int ok = 0;
        if (!p || where(&g_r, p, SEQ, &ok) == 12) seen12++;
        if (p && p >= L[2] && p < L[2] + LB) seen12++;
    }
    check(nd == 1 && nu == 0 && g_r.n == 3 && seen12 == 0, "Z5", "drop(tag) removes that lesson (consent withdrawn): never drawn again; an unknown tag drops 0");
    L[1][0] ^= 0xFF;
    int copied = 0;
    for (int i = 0; i < g_r.n; i++) if (g_r.tag[i] == 11) copied = g_r.buf[i][0] != L[1][0];
    L[1][0] ^= 0xFF;
    check(copied, "Z6", "add copies the bytes (the caller's ring is overwritten by the next lesson)");
    st_replay_init(&g_r, 7);
    for (int l = 0; l < 64; l++) st_replay_add(&g_r, L[l], LB, (uint32_t)l);
    int early = 0;
    for (int i = 0; i < g_r.n; i++) if (g_r.tag[i] < 48) early++;
    check(g_r.n == ST_REPLAY_MAX && g_r.seen == 64 && early >= 4, "Z7", "full store: reservoir keeps ST_REPLAY_MAX lessons sampled over the whole life (>= 4 of the first 48, not just the newest)");
    st_replay_init(&g_r, 7); st_replay_init(&g_r2, 7);
    for (int l = 0; l < 40; l++) { st_replay_add(&g_r, L[l], LB, (uint32_t)l); st_replay_add(&g_r2, L[l], LB, (uint32_t)l); }
    int same = 1;
    for (int d = 0; d < 500; d++) {
        const uint8_t *p = win(&g_r, SEQ), *q = win(&g_r2, SEQ);
        int a = 0, b = 0;
        if (!p || !q || where(&g_r, p, SEQ, &a) != where(&g_r2, q, SEQ, &b) || (p - g_r.buf[0]) != (q - g_r2.buf[0])) same = 0;
    }
    check(same, "Z8", "the same seed and the same adds give the same windows (deterministic)");
    st_replay_init(&g_r, 9);
    int r = st_replay_add(&g_r, L[5], 20, 5);
    check(r == ST_OK && win(&g_r, SEQ) == NULL, "Z9", "a lesson shorter than two windows is kept but gives no window (no train part)");
    /* Z10 (audit-251): Z7 only asks for >= 4 early lessons, which a store that
     * always replaces a random slot (recency, not a reservoir) or one that
     * keeps every offer in slot 0 also passes on seed 7. Over 400 seeds each
     * of 64 lessons must be kept about ST_REPLAY_MAX/64 = 1/4 of the time,
     * and the first 16 as often as the last 16 (the whole life, not the end). */
    static int kept[64];
    memset(kept, 0, sizeof kept);
    for (uint32_t s = 1; s <= 400; s++) {
        st_replay_init(&g_r, s);
        for (int l = 0; l < 64; l++) st_replay_add(&g_r, L[l], 64, (uint32_t)l);
        for (int i = 0; i < g_r.n; i++) if (g_r.tag[i] < 64) kept[g_r.tag[i]]++;
    }
    int klo = 1 << 30, khi = 0, kfirst = 0, klast = 0;
    for (int l = 0; l < 64; l++) {
        if (kept[l] < klo) klo = kept[l];
        if (kept[l] > khi) khi = kept[l];
        if (l < 16) kfirst += kept[l];
        if (l >= 48) klast += kept[l];
    }
    printf("  (Z10 reading: each lesson kept %d..%d of 400 seeds, expect 100; first 16 %d, last 16 %d, expect 1600)\n",
           klo, khi, kfirst, klast);
    check(klo >= 60 && khi <= 140 && abs(kfirst - klast) <= 160, "Z10",
          "reservoir: over 400 seeds every one of 64 lessons is kept about 1/4 of the time (60..140) and the first 16 as often as the last 16 (within 10%)");
    printf("[st-replay] unit %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}

static uint8_t held[65536]; static int hn;
static uint8_t *tr; static long trn;
static float *lg;
static uint32_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static double ev(st_model *m, const uint8_t *p, int nw)
{
    double s = 0; int got = 0;
    for (int w = 0; w < nw; w++) {
        int np = 0; float l = st_eval_loss(m, p + w * SEQ, SEQ, &np);
        if (np) { s += l; got++; }
    }
    return got ? s / got / LN2 : 0;
}
/* arm 0 ring, 1 rp, 2 foreign; out[0..2] = old cur gen */
static void arm(uint32_t seed, long o0, long ofar, int which, double out[3])
{
    st_model m; st_init_tier(&m, seed, ST_TIER_S);
    st_replay_init(&g_r, seed);
    rs = seed * 2654435761u + 1u;
    st_split sp = st_held_split(LB, SEQ);
    for (int l = 0; l < NL; l++) {
        const uint8_t *cur = tr + o0 + (long)l * LB;
        if (l > 0) {
            const uint8_t *prev = which == 2 ? tr + ofar + (long)(l - 1) * LB : cur - LB;
            if (which) st_replay_add(&g_r, prev, LB, (uint32_t)l);
        }
        for (long i = 0; i < S_STEPS; i++) {
            const uint8_t *p = cur + (i % sp.trainw) * SEQ;
            if (which && (rnd() % 1000000u) < (uint32_t)(RP_F * 1000000.0f)) {
                const uint8_t *q = win(&g_r, SEQ);
                if (q) p = q;
            }
            ST_TRAIN_STEP(&m, p, SEQ, lg, ST_LR);
        }
    }
    double old = 0;
    for (int l = 0; l < NL - 1; l++) old += ev(&m, tr + o0 + (long)l * LB + sp.train_end, sp.heldw);
    out[0] = old / (NL - 1);
    out[1] = ev(&m, tr + o0 + (long)(NL - 1) * LB + sp.train_end, sp.heldw);
    out[2] = ev(&m, held, hn / SEQ);
    st_free(&m);
}
int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "unit")) return unit();
    if (argc < 4) { fprintf(stderr, "usage: %s unit | <b1_held> <train> <seed>\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb"); if (!f) return 2; hn = (int)fread(held, 1, sizeof held, f); fclose(f);
    f = fopen(argv[2], "rb"); if (!f) return 2;
    fseek(f, 0, SEEK_END); trn = ftell(f); fseek(f, 0, SEEK_SET);
    tr = malloc((size_t)trn); if (!tr || fread(tr, 1, (size_t)trn, f) != (size_t)trn) return 2; fclose(f);
    uint32_t seed = (uint32_t)strtoul(argv[3], NULL, 10);
    long span = (long)NL * LB;
    if (trn < 4 * span) return 2;
    long o0 = (long)((seed * 7919u) % (uint32_t)(trn / span / 2)) * span;   /* first half of the text */
    long ofar = trn / 2 + (long)((seed * 104729u) % (uint32_t)(trn / span / 2 - 1)) * span;
    lg = malloc(sizeof(float) * SEQ * ST_VOCAB);
    double r[3], p[3], x[3];
    arm(seed, o0, ofar, 0, r); arm(seed, o0, ofar, 1, p); arm(seed, o0, ofar, 2, x);
    printf("[strp] seed %u o0 %ld ring %.4f %.4f %.4f rp %.4f %.4f %.4f foreign %.4f %.4f %.4f\n",
           (unsigned)seed, o0, r[0], r[1], r[2], p[0], p[1], p[2], x[0], x[1], x[2]);
    return 0;
}
