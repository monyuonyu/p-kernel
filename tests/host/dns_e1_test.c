/*
 * dns_e1_test.c — DNS-E1 (30-module/dmn-netstall.md §3, §6): the teeth of the
 * breath's detection. student.c is built with the hosted no-switch keys
 * (-DPK_NOSW_HOSTED) and this file stands in for preempt.c: pk_nosw_breathe()
 * is where another task would run, so at a chosen breath it does what that
 * task would do to g_student:
 *
 *   fwd-epoch  at the 1st breath of st_forward, another st_forward on the same
 *              model (cache_get FREES the cache the outer forward holds)
 *   fwd-gen    at the 1st breath of st_forward, a writer (st_breathe_gen++,
 *              what student_consol_abort does)
 *   bwd-epoch  forward clean, then at the 1st breath of st_backward another
 *              st_forward
 *   bwd-gen    the same with a writer
 *   adam-clean the DMN's adam (st_adam_step_breathing) breathes between chunks
 *              and leaves w, mu, vu, adam_t the same bytes as st_adam_step
 *   adam-epoch a reader's st_forward at its 1st breath: adam does not stop
 *              (it does not use the cache), the same bytes as st_adam_step
 *   adam-gen   a writer at its 1st breath: it stops there (the first chunk
 *              stepped, the rest untouched, st_breath_broken)
 *   clean      no intrusion: 5L-1 breaths in forward and in backward (layer
 *              bounds, attention|MoE, every 8 MoE tokens), and logits and grads
 *              are the same bytes as with no owner (no breathing at all)
 *
 * Each case prints "[dns-e1] PASS <case>" when the pass left at once
 * (ST_E_BREATH from forward / st_breath_broken from backward) and, with
 * ASan, without touching the freed cache. Built with -DDNS_NC_NO_DETECT
 * (the breath does not look at the two numbers) the epoch cases must die
 * with heap-use-after-free and the gen cases must print FAIL.
 *
 *   dns_e1_test <case>     exit 0 = PASS
 */
#define _POSIX_C_SOURCE 199309L
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "student.h"

/* ---- the stand-in for preempt.c's no-switch calls ---- */
static int depth;
void pk_nosw_enter(void) { depth++; }
void pk_nosw_leave(void) { depth--; }
int pk_nosw_self(void) { return 7; }

static st_model M;
static int breaths;          /* breaths seen */
static int poke_at;          /* intrude at this breath (1-based), 0 = never */
static int poke_kind;        /* 1 = another forward, 2 = a writer */
static uint8_t other[32];
static float *other_logits;
static double t_last, gap_max;   /* ms between breaths (the longest no-switch stretch) */

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

void pk_nosw_breathe(void)
{
    double t = now_ms();
    if (t - t_last > gap_max) gap_max = t - t_last;
    t_last = t;
    breaths++;
    if (breaths != poke_at) return;
    if (poke_kind == 1) {
        int own = st_breathe_owner;
        st_breathe_owner = 0;            /* the other task does not breathe */
        (void)st_forward(&M, other, 32, other_logits);
        st_breathe_owner = own;
    } else {
        st_breathe_gen++;
    }
}

static uint8_t text[32];
/* breaths in one st_forward (and one st_backward) of 32 bytes: at the layer
 * bounds (L-1) and, since DMN-NETSTALL's second step, between attention and
 * MoE in each layer (L) and every 8 tokens in the MoE loop (3 a layer) */
#define BREATHS(L) (2 * (L) - 1 + 3 * (L))

static int run(const char *cs)
{
    float *lg = (float *)malloc((size_t)32 * ST_VOCAB * sizeof(float));
    float *lg2 = (float *)malloc((size_t)32 * ST_VOCAB * sizeof(float));
    other_logits = (float *)malloc((size_t)32 * ST_VOCAB * sizeof(float));
    if (!lg || !lg2 || !other_logits) return 2;
    for (int i = 0; i < 32; i++) { text[i] = (uint8_t)("the sky is blue and the sea is wide"[i]); other[i] = (uint8_t)('a' + i % 26); }
    if (st_init_tier(&M, 1, ST_TIER_M) != 0) { printf("[dns-e1] FAIL init\n"); return 2; }
    if (M.nlayer < 2) { printf("[dns-e1] FAIL nlayer %d (no breath)\n", M.nlayer); return 2; }
    int ok = 0;
    if (!strcmp(cs, "clean")) {
        /* no owner: no breath */
        st_breathe_owner = 0;
        st_zero_grad(&M);
        if (st_forward(&M, text, 32, lg2) != ST_OK) { printf("[dns-e1] FAIL forward\n"); return 1; }
        (void)st_backward(&M, text, 32);
        float *g0 = (float *)malloc((size_t)M.n_params * sizeof(float));
        if (!g0) return 2;
        memcpy(g0, M.g, (size_t)M.n_params * sizeof(float));
        /* owner: breaths, nobody comes in */
        st_breathe_owner = pk_nosw_self(); st_breath_broken = 0; poke_at = 0; breaths = 0;
        st_zero_grad(&M);
        double t0 = now_ms();
        t_last = t0; gap_max = 0;
        int frc = st_forward(&M, text, 32, lg);
        int bf = breaths;
        (void)st_backward(&M, text, 32);
        double t1 = now_ms();
        if (t1 - t_last > gap_max) gap_max = t1 - t_last;
        int bb = breaths - bf;
        st_breathe_owner = 0;
        int same_l = memcmp(lg, lg2, (size_t)32 * ST_VOCAB * sizeof(float)) == 0;
        int same_g = memcmp(g0, M.g, (size_t)M.n_params * sizeof(float)) == 0;
        printf("[dns-e1] clean: layers %d, breaths forward %d backward %d (want %d each), logits %s, grads %s, broken %d\n",
               M.nlayer, bf, bb, BREATHS(M.nlayer), same_l ? "same" : "DIFFER", same_g ? "same" : "DIFFER", (int)st_breath_broken);
        printf("[dns-e1] clean: pass %.2f ms, the longest stretch between breaths %.2f ms\n", t1 - t0, gap_max);
        ok = frc == ST_OK && bf == BREATHS(M.nlayer) && bb == BREATHS(M.nlayer) && same_l && same_g && !st_breath_broken;
        free(g0);
    } else if (!strcmp(cs, "fwd-epoch") || !strcmp(cs, "fwd-gen")) {
        poke_kind = strstr(cs, "epoch") ? 1 : 2;
        st_breathe_owner = pk_nosw_self(); st_breath_broken = 0; breaths = 0; poke_at = 1;
        unsigned e0 = st_cache_epoch, g0 = st_breathe_gen;
        int frc = st_forward(&M, text, 32, lg);
        st_breathe_owner = 0;
        printf("[dns-e1] %s: forward rc %d, broken %d, breaths %d, epoch +%u, gen +%u\n", cs, frc,
               (int)st_breath_broken, breaths, st_cache_epoch - e0, st_breathe_gen - g0);
        ok = frc == ST_E_BREATH && st_breath_broken && breaths == 1;
    } else if (!strcmp(cs, "bwd-epoch") || !strcmp(cs, "bwd-gen")) {
        poke_kind = strstr(cs, "epoch") ? 1 : 2;
        st_breathe_owner = pk_nosw_self(); st_breath_broken = 0; breaths = 0;
        poke_at = BREATHS(M.nlayer) + 1;   /* after forward's breaths: backward's 1st */
        st_zero_grad(&M);
        int frc = st_forward(&M, text, 32, lg);
        int bf = breaths;
        (void)st_backward(&M, text, 32);
        st_breathe_owner = 0;
        printf("[dns-e1] %s: forward rc %d (breaths %d), backward broken %d, breaths %d\n", cs, frc, bf,
               (int)st_breath_broken, breaths);
        ok = frc == ST_OK && bf == BREATHS(M.nlayer) && st_breath_broken && breaths == BREATHS(M.nlayer) + 1;
    } else if (!strcmp(cs, "adam-clean") || !strcmp(cs, "adam-gen") || !strcmp(cs, "adam-epoch")) {
        /* DNS-ADAM: the DMN's adam breathes between chunks of ST_ADAM_CHUNK
         * parameters and stops at a chunk bound when a writer came in (gen). */
        static st_model A;
        if (st_init_tier(&A, 1, ST_TIER_M) != 0) { printf("[dns-e1] FAIL init A\n"); return 2; }
        st_breathe_owner = 0;
        st_zero_grad(&M); st_zero_grad(&A);
        (void)st_forward(&M, text, 32, lg); (void)st_backward(&M, text, 32);
        (void)st_forward(&A, text, 32, lg); (void)st_backward(&A, text, 32);
        size_t nb = (size_t)M.n_params * sizeof(float);
        float *w0 = (float *)malloc(nb);
        if (!w0) return 2;
        memcpy(w0, M.w, nb);
        st_adam_step(&A, 5e-4f);                      /* the reference: one region */
        poke_kind = !strcmp(cs, "adam-epoch") ? 1 : 2;     /* a reader's forward / a writer */
        poke_at = !strcmp(cs, "adam-clean") ? 0 : 1;
        st_breathe_owner = pk_nosw_self(); st_breath_broken = 0; breaths = 0;
        int all = st_adam_step_breathing(&M, 5e-4f);
        st_breathe_owner = 0;
        int want_b = (M.n_params + ST_ADAM_CHUNK - 1) / ST_ADAM_CHUNK - 1;
        if (poke_at == 0 || poke_kind == 1) {   /* clean, or a reader: every chunk steps */
            int same = !memcmp(M.w, A.w, nb) && !memcmp(M.mu, A.mu, nb) && !memcmp(M.vu, A.vu, nb)
                       && M.adam_t == A.adam_t;
            printf("[dns-e1] %s: params %d, breaths %d (want %d), all %d, w mu vu adam_t %s\n", cs,
                   M.n_params, breaths, want_b, all, same ? "same as st_adam_step" : "DIFFER");
            ok = all == 1 && breaths == want_b && want_b > 0 && same && !st_breath_broken;
        } else {
            /* stopped at the 1st chunk bound: the first chunk stepped, the rest untouched */
            int head = memcmp(M.w, A.w, (size_t)ST_ADAM_CHUNK * sizeof(float)) == 0;
            int tail = memcmp(M.w + ST_ADAM_CHUNK, w0 + ST_ADAM_CHUNK,
                              nb - (size_t)ST_ADAM_CHUNK * sizeof(float)) == 0;
            printf("[dns-e1] %s: all %d, broken %d, breaths %d, first chunk stepped %d, the rest untouched %d\n",
                   cs, all, (int)st_breath_broken, breaths, head, tail);
            ok = all == 0 && st_breath_broken && breaths == 1 && head && tail;
        }
        free(w0);
        st_free(&A);
    } else {
        printf("[dns-e1] FAIL case %s\n", cs);
        return 2;
    }
    printf("[dns-e1] %s %s\n", ok ? "PASS" : "FAIL", cs);
    st_free(&M);
    free(lg); free(lg2); free(other_logits);
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: %s clean|fwd-epoch|fwd-gen|bwd-epoch|bwd-gen|adam-clean|adam-epoch|adam-gen\n", argv[0]); return 2; }
    return run(argv[1]);
}
