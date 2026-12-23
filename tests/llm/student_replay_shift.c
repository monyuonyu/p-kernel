/*
 * student_replay_shift.c - [st-replay-shift] (research/b-replay.md §6): is the
 * replay store a forgetting-stop when the lessons change topic, or only "more
 * text"? The first judgement (seeds 431-438) took all 8 lessons from one text
 * and found the win was the amount of text (rp ~ foreign). Here lessons 0..3
 * are 6,144 B slices of text A (the B3 text) and lessons 4..7 slices of text
 * B (C source), so the ring forgets A. The store is the product's st_replay
 * (student.c); nothing in the product changes. Judge: st_replay_shift_check.py.
 *
 *   student_replay_shift <b1_held.txt> <textA> <textB> <seed> [arms]
 *       arms = comma list of ring,rp,foreign (default all three)
 *
 * Arms (S, ST_LR, S_STEPS steps a lesson, the product split 3/4 train, 1/4 held):
 *   ring     the current lesson only (today's product)
 *   rp       when lesson l > 0 arrives, lesson l-1 goes into the store; with
 *            probability RP_F a step trains on st_replay_window instead
 *   foreign  the same adds and draws, but each add is a slice of text B from
 *            its second half (as much text, the same topic as the new lessons,
 *            none of it a past lesson) = the "it is only more text" control
 * Offsets: A lessons in the first half of A, B lessons in the first half of B,
 * foreign slices in the second half of B (no overlap with any lesson).
 * Rulers at the end: oldA = mean held bpb of lessons 0..3, oldB = of 4..6,
 * cur = of lesson 7, gen = b1_held.txt.  -DSTRP_NC_NONE: the store never gives
 * a window (every arm = ring), the negative control.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../../arch/common/llm/student.h"
#include "../../arch/common/llm/held_indep.h"

#define SEQ 32
#define NL 8
#define NA 4            /* lessons 0..NA-1 from text A, the rest from text B */
#define S_STEPS 1536
#define RP_F 0.5f
#define LB 6144
#define LN2 0.69314718055994530942

static st_replay g_r;
static uint8_t held[65536]; static int hn;
static uint8_t *ta, *tb; static long na, nb;
static long oa, ob, of;
static float *lg;
static uint32_t rs;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }

static const uint8_t *win(st_replay *r, int seqlen)
{
#if defined(STRP_NC_NONE)
    (void)r; (void)seqlen; return NULL;
#else
    return st_replay_window(r, seqlen);
#endif
}
static uint8_t *slurp(const char *p, long *n)
{
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc((size_t)*n + 1);
    if (!b || fread(b, 1, (size_t)*n, f) != (size_t)*n) { fclose(f); return NULL; }
    fclose(f); return b;
}
static const uint8_t *lesson(int l)
{
    return l < NA ? ta + oa + (long)l * LB : tb + ob + (long)(l - NA) * LB;
}
static double ev(st_model *m, const uint8_t *p, int nw)
{
    double s = 0; int got = 0;
    for (int w = 0; w < nw; w++) {
        int np = 0; float l = st_eval_loss(m, p + w * SEQ, SEQ, &np);
        if (np) { s += l; got++; }
    }
    return got ? s / got / LN2 : 0;
}
/* which: 0 ring, 1 rp, 2 foreign */
static void arm(uint32_t seed, int which)
{
    st_model m; st_init_tier(&m, seed, ST_TIER_S);
    st_replay_init(&g_r, seed);
    rs = seed * 2654435761u + 1u;
    st_split sp = st_held_split(LB, SEQ);
    long drawn = 0;
    for (int l = 0; l < NL; l++) {
        const uint8_t *cur = lesson(l);
        if (l > 0 && which) {
            const uint8_t *add = which == 2 ? tb + of + (long)(l - 1) * LB : lesson(l - 1);
            st_replay_add(&g_r, add, LB, (uint32_t)l);
        }
        for (long i = 0; i < S_STEPS; i++) {
            const uint8_t *p = cur + (i % sp.trainw) * SEQ;
            if (which && (rnd() % 1000000u) < (uint32_t)(RP_F * 1000000.0f)) {
                const uint8_t *q = win(&g_r, SEQ);
                if (q) { p = q; drawn++; }
            }
            ST_TRAIN_STEP(&m, p, SEQ, lg, ST_LR);
        }
    }
    double a = 0, b = 0;
    for (int l = 0; l < NA; l++) a += ev(&m, lesson(l) + sp.train_end, sp.heldw);
    for (int l = NA; l < NL - 1; l++) b += ev(&m, lesson(l) + sp.train_end, sp.heldw);
    printf("[strs] seed %u arm %s oldA %.4f oldB %.4f cur %.4f gen %.4f drawn %ld oa %ld ob %ld of %ld\n",
           (unsigned)seed, which == 0 ? "ring" : which == 1 ? "rp" : "foreign",
           a / NA, b / (NL - 1 - NA), ev(&m, lesson(NL - 1) + sp.train_end, sp.heldw),
           ev(&m, held, hn / SEQ), drawn, oa, ob, of);
    fflush(stdout);
    st_free(&m);
}
int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: %s <b1_held> <textA> <textB> <seed> [ring,rp,foreign]\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[1], "rb"); if (!f) return 2;
    hn = (int)fread(held, 1, sizeof held, f); fclose(f);
    ta = slurp(argv[2], &na); tb = slurp(argv[3], &nb);
    if (!ta || !tb) return 2;
    uint32_t seed = (uint32_t)strtoul(argv[4], NULL, 10);
    long spanA = (long)NA * LB, spanB = (long)(NL - NA) * LB;
    if (na < 4 * spanA || nb < 2 * spanB + 2 * (long)(NL - 1) * LB) return 2;
    oa = (long)((seed * 7919u) % (uint32_t)(na / 2 / spanA)) * spanA;
    ob = (long)((seed * 104729u) % (uint32_t)(nb / 2 / spanB)) * spanB;
    of = nb / 2 + (long)(seed % 8u) * LB;
    if (of + (long)(NL - 1) * LB > nb) return 2;     /* the foreign slices reach past textB */
    lg = malloc(sizeof(float) * SEQ * ST_VOCAB);
    if (!lg) return 2;
    const char *arms = argc > 5 ? argv[5] : "ring,rp,foreign";
    static const char *nm[3] = { "ring", "rp", "foreign" };
    for (int w = 0; w < 3; w++) {
        const char *s = strstr(arms, nm[w]);
        /* "rp" must not match inside another name; the three names do not overlap */
        if (s) arm(seed, w);
    }
    return 0;
}
