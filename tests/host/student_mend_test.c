/*
 * student_mend_test.c - the resident baby is not lost and not mixed (built by
 * run_llm_unit.sh; #includes the real student_shell.c and dlb.c, the hosted
 * no-switch keys on, a small in-memory durable store). One case per run:
 *   corpus   [mend-corpus]  a harder lesson after an easy one is saved
 *   tier     [mend-tier]    a baby saved in another tier than the device now
 *                           measures is loaded; one that does not load is kept
 *   writer   [mend-writer]  weights a writer puts in during the DMN's read-back
 *                           stay
 *   region   [mend-region]  a batch / EMA copy started during a region round's
 *                           fetches does not outlive the adopted weights
 *   forward  [mend-forward] another model's forward during a remote expert call
 *                           does not change this one; KV path == st_forward
 *                           after a growth
 *   dlb      [mend-dlb]     a winner enqueued into a full ring at the end of a
 *                           distill step does not move the pass to another trace
 */
#define _POSIX_C_SOURCE 200809L
#include "../../arch/common/llm/student_shell.c"
#include "../../arch/common/llm/dlb.c"

static int g_fail;
#define CHECK(c, m) do { printf("  %s  %s\n", (c) ? "PASS" : "FAIL", m); if (!(c)) g_fail++; } while (0)

/* pk_nosw.h: one task; `on_leave` stands for the tick a leave makes good */
static int depth; static void (*on_leave)(void);
void pk_nosw_enter(void) { depth++; }
void pk_nosw_leave(void) { if (--depth == 0 && on_leave) on_leave(); }
int  pk_nosw_self(void) { return 1; }
void pk_nosw_breathe(void) { }

typedef struct { char n[32]; unsigned char *b; unsigned len, w; } memfile;
static memfile fs[8]; static void (*on_read)(void);
static memfile *ff(const char *n, int mk)
{
    for (int i = 0; i < 8; i++) {
        if (fs[i].n[0] && !strcmp(fs[i].n, n)) return &fs[i];
        if (!fs[i].n[0]) { if (!mk) return NULL; snprintf(fs[i].n, sizeof fs[i].n, "%s", n); return &fs[i]; }
    }
    return NULL;
}
int pfs_dur_active(void) { return 1; }
int pfs_dur_write(const char *f, const void *d, unsigned n)
{
    memfile *x = ff(f, 1);
    x->b = realloc(x->b, n); memcpy(x->b, d, n); x->len = n; x->w++;
    return 0;
}
int pfs_dur_read(const char *f, void *b, unsigned m)
{
    memfile *x = ff(f, 0);
    if (!x || !x->b) return -1;
    unsigned n = x->len < m ? x->len : m;
    memcpy(b, x->b, n);
    if (on_read && m > 100000) { void (*g)(void) = on_read; on_read = 0; g(); }
    return (int)n;
}
int pfs_dur_rename(const char *a, const char *b)
{
    memfile *x = ff(a, 0);
    if (!x || !x->b) return -1;
    memfile *y = ff(b, 1);
    free(y->b); y->b = x->b; y->len = x->len; x->b = NULL; x->len = 0;
    return 0;
}
int  gguf_open(gguf_file *g, const char *p) { (void)g; (void)p; return -1; }
void gguf_close(gguf_file *g) { (void)g; }
int  lm_load(lm_model *m, const gguf_file *g) { (void)m; (void)g; return -1; }
void lm_free(lm_model *m) { (void)m; }
void ss6_live_install(void *m) { (void)m; }
void ss6_live_uninstall(void) { }
void ss6_live_set_enabled(int o) { (void)o; }
unsigned ss6_live_req_sent(void) { return 0; }
unsigned ss6_live_req_served(void) { return 0; }
int  ss6_live_enabled(void) { return 0; }
void ss6_live_lazy_wait(void) { }
void ss6_live_lazy_built(void) { }
void ss6_live_arm(int o) { (void)o; }

static void tick(void) { int c = 0; while (!student_dmn_consolidate() && c++ < 100000) { } }
static void say(const char *s) { fputs(s, stdout); }
static float hl(st_model *m)
{
    st_split s = st_held_split(cradle_corpus_len(), 32);
    return heldout_loss(m, 32, s.train_end, s.heldw);
}
static float diskl(void)
{
    st_model c; memfile *x = ff(STUDENT_DUR_FILE, 0); float r = 99.0f;
    if (st_init_tier(&c, 1, g_student.tier) != ST_OK) return r;
    if (x && x->b && st_load(&c, x->b, x->len) == ST_OK) r = hl(&c);
    st_free(&c);
    return r;
}
static void spoil(st_model *m, float amp)
{
    uint32_t q = 7;
    for (int i = 0; i < m->n_params; i++) {
        q = q * 1664525u + 1013904223u;
        m->w[i] += amp * ((float)(q >> 8) / 16777216.0f - 0.5f);
    }
}
static void copy_w(st_model *d, const st_model *s) { memcpy(d->w, s->w, (size_t)s->n_params * sizeof(float)); }

static void t_corpus(void)
{
    static uint8_t a[6000], b[3200];
    for (int i = 0; i < (int)sizeof a; i++) a[i] = (uint8_t)("the cat sat on the mat. "[i % 24]);
    memcpy(b, TEACHER_FIXTURE, sizeof b);
    student_boot_restore(say);
    cradle_lesson_ingest(a, (int)sizeof a);
    for (int i = 0; i < 2; i++) tick();
    float la = g_dmn_saved_loss;
    student_consol_abort();
    cradle_lesson_ingest(b, (int)sizeof b);
    unsigned w0 = ff(STUDENT_DUR_FILE, 0)->w;
    float d0 = diskl();
    for (int i = 0; i < 3; i++) tick();
    unsigned w1 = ff(STUDENT_DUR_FILE, 0)->w;
    printf("[mend] easy lesson saved at %.3f; harder one: live %.3f, disk %.3f -> %.3f, saves +%u\n",
           (double)la, (double)hl(&g_student), (double)d0, (double)diskl(), w1 - w0);
    CHECK(w1 > w0 && diskl() < d0 - 0.5f, "[mend-corpus] what a harder lesson taught is on disk");
}

static void reboot(const char *cores)
{
    st_free(&g_student); g_have_student = 0; g_dmn_saved = 0;
    setenv("PKERNEL_DEVICE_CORES", cores, 1);
    student_boot_restore(say);
}
static void t_tier(void)
{
    setenv("PKERNEL_DEVICE_CORES", "1", 1);
    student_boot_restore(say);
    spoil(&g_student, 0.1f);                   /* what it learned */
    student_persist(say);
    int t0 = g_student.tier; float h0 = hl(&g_student);
    reboot("4");
    printf("[mend] saved in tier %d held %.3f; now tier %d held %.3f, loaded %d\n", t0, (double)h0,
           g_student.tier, (double)hl(&g_student), g_loaded_from_disk);
    CHECK(g_loaded_from_disk && g_student.tier == t0 && hl(&g_student) == h0,
          "[mend-tier] another number of cores: the saved baby is loaded");
    memfile *x = ff(STUDENT_DUR_FILE, 0);
    unsigned len = x->len;
    unsigned char *was = malloc(len); memcpy(was, x->b, len);
    x->b[4] ^= 0x55; was[4] ^= 0x55;           /* another blob version */
    reboot("1");
    memfile *o = ff("ns1_student.bin.old", 0);
    CHECK(!g_loaded_from_disk && o && o->b && o->len == len && !memcmp(o->b, was, len),
          "[mend-tier] a baby that does not load is set aside, not overwritten");
    free(was);
}

static st_model better;
static void writer(void) { student_consol_abort(); copy_w(&g_student, &better); }
static void t_writer(void)
{
    student_boot_restore(say);
    tick(); tick();
    st_init_tier(&better, 1, g_student.tier); copy_w(&better, &g_student);
    st_split s = st_held_split(cradle_corpus_len(), 32);
    sleep_rounds(&better, 32, s.trainw, 3, 3e-4f);
    spoil(&g_student, 2.0f);
    student_consol_abort();
    on_read = writer;
    tick();
    printf("[mend] writer's %.3f, live after the tick %.3f, disk %.3f\n", (double)hl(&better), (double)hl(&g_student),
           (double)diskl());
    CHECK(!on_read, "[mend-writer] setup: the tick read the saved file");
    CHECK(!memcmp(g_student.w, better.w, (size_t)better.n_params * sizeof(float)),
          "[mend-writer] the writer's weights are still live");
}

static int fetched;
int my_fetch(unsigned short n, void *o, unsigned cap)      /* student_mend's gl_student_fetch (the script's stub) */
{
    (void)n;
    if (!fetched++) for (int i = 0; i < 3; i++) (void)student_dmn_consolidate();   /* the DMN meanwhile */
    return (int)st_rg_wrap_q8(&better, 5, o, cap);
}
static void t_region(void)
{
    setenv("PKERNEL_STUDENT_EMA", "1", 1);
    student_boot_restore(say);
    tick(); tick();
    st_init_tier(&better, 1, g_student.tier); copy_w(&better, &g_student);
    st_split s = st_held_split(cradle_corpus_len(), 32);
    sleep_rounds(&better, 32, s.trainw, 3, 3e-4f);
    float h0 = hl(&g_student);
    unsigned g0 = st_breathe_gen;
    student_region_merge(5, say, "region");
    printf("[mend] held %.3f -> %.3f, batch active %d, EMA copy %d\n", (double)h0, (double)hl(&g_student),
           g_consol_active, g_ema_have);
    CHECK(fetched && hl(&g_student) < h0, "[mend-region] setup: the round adopted the merge");
    CHECK(!g_consol_active && !g_ema_have && st_breathe_gen > g0 + 1,
          "[mend-region] no batch and no EMA copy from before the adoption goes on");
}

static st_model A, O; static int cut_in;
static float *olog;
static int fgate(int l, int j, int k, int e, void *c) { (void)l; (void)e; (void)c; return j >= k; }
static int frem(int l, int e, const float *fin, int d, int dff, float *out, void *c)
{
    (void)d; (void)dff; (void)c;
    int rc = st_expert_forward_ref(&A, l, e, fin, out);
    if (cut_in == 1) {
        cut_in = 2;
        st_forward(&O, (const uint8_t *)"another task, other bytes here..", 32, olog);
        cut_in = 1;
    }
    return rc;
}
static uint64_t gen_hash(int kv, uint8_t *out)
{
    st_kv_set_enabled(kv); st_gen_logit_hash_reset();
    st_generate(&A, (const uint8_t *)"the cat sat on the mat.", 23, out, 24, 0.8f, 40, 5);
    return st_gen_logit_hash();
}
static void t_forward(void)
{
    const uint8_t *p = (const uint8_t *)"the cat sat on the mat. the dog "; const int n = 32;
    size_t lb = (size_t)n * ST_VOCAB * sizeof(float);
    float *l1 = malloc(lb), *l2 = malloc(lb); olog = malloc(lb);
    st_init_tier(&A, 0x5A5A0001u, ST_TIER_M); st_init_tier(&O, 9, ST_TIER_M);
    for (int i = 0; i < 3; i++) ST_TRAIN_STEP(&A, p, n, l1, 1e-3f);
    st_forward(&A, p, n, l1);
    st_set_remote_expert(frem, fgate, NULL);
    st_forward(&A, p, n, l2);
    int f0 = st_last_remote_fired();
    CHECK(f0 > 0 && !memcmp(l1, l2, lb), "[mend-forward] setup: remote experts, the same logits");
    cut_in = 1;
    st_forward(&A, p, n, l2);
    printf("[mend] remote experts %d alone, %d with another forward in each wait\n", f0, st_last_remote_fired());
    CHECK(st_last_remote_fired() == f0 && !memcmp(l1, l2, lb),
          "[mend-forward] another model's forward during a remote call: the same logits");
    cut_in = 0;
    st_set_remote_expert(NULL, NULL, NULL);
    uint8_t o1[64], o2[64];
    uint64_t was = gen_hash(0, o1);
    CHECK(st_grow_experts(&A, 8) == ST_OK && gen_hash(0, o1) == was, "[mend-forward] setup: a growth keeps the function");
    CHECK(gen_hash(1, o2) == was && !memcmp(o1, o2, 24), "[mend-forward] the KV path keeps it too");
    st_kv_set_enabled(1);
}

static st_model T; static int enq;
static void late_winner(void)
{
    if (enq || T.adam_t == 0) return;
    enq = 1;
    (void)dlb_compound_enqueue((const uint8_t *)"9+9=", 4, (const uint8_t *)"18", 2, 1);
}
static void t_dlb(void)
{
    st_init_tier(&T, 1, ST_TIER_S);
    for (int i = 0; i < DLB_RING_MAX; i++) {
        uint8_t q[4] = { (uint8_t)('A' + i % 26), (uint8_t)('a' + i / 26), '+', '=' };
        (void)dlb_compound_enqueue(q, 4, (const uint8_t *)"7", 1, 1);
    }
    g_ring[0].rounds_done = DLB_TRACE_ROUNDS_MAX;          /* spent, kept for a refund */
    on_leave = late_winner;
    dlb_compound_distill(&T, 1, 1e-3f, 1);
    on_leave = 0;
    int first = -1;
    for (int i = 0; i < g_ring_n; i++) if (g_ring[i].bytes[0] == 'B' && g_ring[i].bytes[1] == 'a') first = g_ring[i].rounds_done;
    CHECK(enq && g_ring_n == DLB_RING_MAX, "[mend-dlb] setup: a winner came in at the end of the first step");
    CHECK(first == 1, "[mend-dlb] the trace that trained is the one charged");
}

int main(int argc, char **argv)
{
    static const struct { const char *n; void (*f)(void); } T_[] = {
        { "corpus", t_corpus }, { "tier", t_tier }, { "writer", t_writer },
        { "region", t_region }, { "forward", t_forward }, { "dlb", t_dlb } };
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) return 2;
    setenv("PKERNEL_DEVICE_TIER", "S", 1);
    if (!strcmp(argv[1], "tier")) { unsetenv("PKERNEL_DEVICE_TIER"); setenv("PKERNEL_DEVICE_RAM_BYTES", "8000000000", 1); }
    for (int i = 0; i < 6; i++) if (!strcmp(argv[1], T_[i].n)) { T_[i].f(); return g_fail != 0; }
    return 2;
}
