/*
 * [organ-unit] arch/common/organ.c: what the network may do to a node that
 * serves (the back) or generates (the front). The model is a stub (each back
 * layer adds 1 to every value), the wire is this file. Built with ASan by
 * run_organ_unit.sh, which also breaks organ.c and wants the item red.
 */
#ifndef ORGAN_C
#define ORGAN_C "../../arch/common/organ.c"
#endif
#include ORGAN_C
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

pk_node_t drpc_my_node = 0;
UW net_my_ip = 0x0100010AUL;                        /* 10.1.0.1 */
DNODE_TABLE_DEFINE

/* ---- stubs ---- */
static ORG_PKT sent[64];
static UW      sent_ip[64];
static int     nsent, sig, layers_run;
INT udp_send(UW ip, UH s, UH d, const UB *b, UH n)
{
    (void)s; (void)d;
    if (nsent < 64) { memset(&sent[nsent], 0, sizeof sent[0]); memcpy(&sent[nsent], b, n); sent_ip[nsent++] = ip; }
    return 0;
}
INT udp_bind(UH p, udp_recv_fn f) { (void)p; (void)f; return 0; }
ID  tk_cre_sem(CONST T_CSEM *c) { (void)c; static ID n = 1; return n++; }
ER  tk_sig_sem(ID i, INT c) { (void)i; (void)c; sig++; return E_OK; }
ID  tk_cre_tsk(CONST T_CTSK *c) { (void)c; return 5; }
ER  tk_sta_tsk(ID i, INT s) { (void)i; (void)s; return E_OK; }
ER  tk_dly_tsk(RELTIM t) { (void)t; return E_OK; }
static UW clock_ms;
ER  tk_get_otm(SYSTIM *t) { t->hi = 0; t->lo = clock_ms; return E_OK; }
int sign_entropy(unsigned char *o, int n) { memset(o, 7, (size_t)n); return 1; }
int  gguf_open(gguf_file *g, const char *p) { (void)g; (void)p; return -1; }
void gguf_close(gguf_file *g) { (void)g; }
int  lm_load(lm_model *m, const gguf_file *g) { (void)m; (void)g; return -1; }
void lm_free(lm_model *m) { (void)m; }
void lm_reset(lm_model *m) { m->pos = 0; }
const char *lm_strerror(int e) { (void)e; return ""; }
int  lm_embed(lm_model *m, int t) { (void)m; (void)t; return 0; }
int  lm_head(lm_model *m) { (void)m; return 0; }
int  lm_argmax(const lm_model *m) { (void)m; return 0; }
int  lm_layers(lm_model *m, int a, int b)
{
    layers_run++;
    for (int i = 0; i < m->d_model; i++) m->x[i] += (float)(b - a + 1);
    return 0;
}
/* the back's task waits here: each wait hands it the next packet run, and the
 * script ends by leaving the task with longjmp */
#include <setjmp.h>
static jmp_buf out_of_task;
static void (*script[16])(void);
static int nscript, at;
ER tk_wai_sem(ID i, INT c, TMO t)
{
    (void)i; (void)c; (void)t;
    if (at >= nscript) longjmp(out_of_task, 1);
    script[at++]();
    return E_OK;
}

static int fails;
static void check(const char *what, int ok)
{
    printf("[organ-unit] %s %s\n", ok ? "PASS" : "FAIL", what);
    fails += !ok;
}

#define D 576
static float x_of(int i, UW pos) { return (float)i * 0.25f + (float)pos * 1000.0f; }
static ORG_PKT mk(UB type, UW gen, UW pos, int part)
{
    ORG_PKT p;
    org_head(&p, type, gen, pos, 15, 29);
    p.part = (UB)part;
    p.parts = 3;
    p.node = 2;
    for (int i = 0; i < ORG_PART; i++) {
        float f = part * ORG_PART + i < D ? x_of(part * ORG_PART + i, pos) : 0.0f;
        memcpy(p.v + 4 * i, &f, 4);
    }
    return p;
}
static UH ln(int part) { return (UH)(ORG_HEAD + (part == 2 ? 64 : 256) * 4); }
static void rx(UW ip, const ORG_PKT *p, UH len)
{
    UB *b = malloc(len ? len : 1);                  /* exactly len bytes: ASan sees a read past them */
    memcpy(b, p, len);
    org_rx(ip, ORG_PORT, b, len);
    free(b);
}
static void whole(UW ip, UB type, UW gen, UW pos)
{
    for (int k = 0; k < 3; k++) { ORG_PKT p = mk(type, gen, pos, k); rx(ip, &p, ln(k)); }
}

#define IP2 0x0200010AUL
#define IP3 0x0300010AUL
static void a0(void) { whole(IP2, ORG_HID, 77, 0); }
static void part(void) { ORG_PKT p = mk(ORG_HID, 77, 0, 1); rx(IP2, &p, ln(1)); }
static void a1(void) { whole(IP2, ORG_HID, 77, 1); }
static void a3(void) { whole(IP2, ORG_HID, 77, 3); }
static void o1(void) { whole(IP2, ORG_HID, 78, 1); }
static void b0(void) { whole(IP3, ORG_HID, 99, 0); }
static void late(void) { clock_ms += ORG_IDLE_MS + 1; whole(IP3, ORG_HID, 99, 0); }
static void off(void) { org_serving = 0; org_in.full = 1; }
static void run(int n, void (*s[])(void))
{
    nsent = 0; layers_run = 0; at = 0; nscript = n; clock_ms = 1000;
    org_in.full = 0; org_in.have = 0; org_serving = 1;
    memcpy(script, s, (size_t)n * sizeof s[0]);
    if (!setjmp(out_of_task)) org_task(0, NULL);
}
static int answer_is(int first, UW pos)             /* 3 parts of x + 15 */
{
    for (int i = 0; i < D; i++) {
        float f;
        memcpy(&f, sent[first + i / ORG_PART].v + 4 * (i % ORG_PART), 4);
        if (f != x_of(i, pos) + 15.0f) return 0;
    }
    return sent[first].type == ORG_RES && sent[first].pos == pos && sent[first + 2].part == 2;
}

int main(void)
{
    static float mx[D];
    org_m.d_model = D; org_m.n_layer = 30; org_m.max_ctx = 100; org_m.x = mx;
    org_sum = 0x1234; org_open = 1; org_a = 15; org_b = 29;
    ORG_PKT p;

    /* ---- the back's door ---- */
    org_serving = 1;
    int bad = 0;
#define NOT(what) do { bad += org_in.have != 0 || org_in.full; if (org_in.have || org_in.full) printf("  took: %s\n", what); org_in.have = 0; org_in.full = 0; } while (0)
    p = mk(ORG_HID, 1, 0, 0); rx(IP2, &p, 3); rx(IP2, &p, ORG_HEAD - 1); NOT("a cut head");
    rx(IP2, &p, ORG_HEAD); rx(IP2, &p, ORG_HEAD + 1020); NOT("a short part");
    p = mk(ORG_HID, 1, 0, 2); rx(IP2, &p, ln(0)); NOT("a long last part");
    p = mk(ORG_HID, 1, 0, 0); p.part = 3; rx(IP2, &p, ln(0)); p.part = 255; rx(IP2, &p, ln(0)); NOT("a part past the end");
    /* 512 floats are two whole parts: a third one, empty, has the length it should */
    org_m.d_model = 512; p = mk(ORG_HID, 1, 0, 0); p.parts = 2; p.part = 2; rx(IP2, &p, ORG_HEAD); NOT("an empty part past the end"); org_m.d_model = D;
    p = mk(ORG_HID, 1, 0, 0); p.parts = 1; rx(IP2, &p, ln(0)); NOT("another number of parts");
    p = mk(ORG_HID, 1, 100, 0); rx(IP2, &p, ln(0)); p.pos = 0xFFFFFFFFUL; rx(IP2, &p, ln(0)); NOT("a position past the context");
    p = mk(ORG_HID, 1, 0, 0); p.sum ^= 1; rx(IP2, &p, ln(0)); NOT("another model file");
    p = mk(ORG_HID, 1, 0, 0); p.d = 512; rx(IP2, &p, ln(0)); NOT("another width");
    p = mk(ORG_HID, 1, 0, 0); p.a = 10; rx(IP2, &p, ln(0)); NOT("other layers");
    p = mk(ORG_HID, 1, 0, 0); p.magic ^= 0x01000000UL; rx(IP2, &p, ln(0)); NOT("another version");
    org_serving = 0; p = mk(ORG_HID, 1, 0, 0); rx(IP2, &p, ln(0)); NOT("a node that does not serve");
    check("the back takes no part that does not fit", bad == 0);
    nsent = 0; p = mk(ORG_WHO, 5, 0, 0); rx(IP2, &p, ORG_HEAD);
    check("who serves? a node that does not serve is silent", nsent == 0);
    org_serving = 1; rx(IP2, &p, ORG_HEAD);
    check("who serves? one answer, no longer than the question", nsent == 1 && sent[0].type == ORG_HERE && sent[0].gen == 5 && sent_ip[0] == IP2);

    sig = 0;
    p = mk(ORG_HID, 9, 4, 2); rx(IP2, &p, ln(2)); rx(IP2, &p, ln(2));
    p = mk(ORG_HID, 9, 4, 0); rx(IP2, &p, ln(0));
    int early = sig;
    p = mk(ORG_HID, 9, 4, 1); rx(IP2, &p, ln(1));
    int same = 1;
    for (int i = 0; i < D; i++) same &= org_in.x[i] == x_of(i, 4);
    check("parts in any order and twice: whole once, the right values", early == 0 && sig == 1 && org_in.full && same);
    p = mk(ORG_HID, 9, 5, 0); rx(IP2, &p, ln(0));
    check("nothing is written over a state not read yet", org_in.pos == 4 && org_in.x[0] == x_of(0, 4));

    /* ---- the back's task ---- */
    run(2, (void (*[])(void)){ a0, a1 });
    check("two tokens in order: two answers, 15 layers each", nsent == 6 && layers_run == 2 && answer_is(0, 0) && answer_is(3, 1) && org_m.pos == 1);
    run(3, (void (*[])(void)){ a0, a1, a1 });
    check("the last token again: the same answer, computed once", nsent == 9 && layers_run == 2 && answer_is(6, 1));
    run(2, (void (*[])(void)){ a0, part });
    check("one part of a repeat: no answer yet", nsent == 3 && !org_in.full);
    run(3, (void (*[])(void)){ a0, a3, o1 });
    check("a gap or another generation's token: no answer", nsent == 3 && layers_run == 1);
    run(3, (void (*[])(void)){ a0, b0, a1 });
    check("a second front waits while the first one talks", nsent == 6 && layers_run == 2 && answer_is(3, 1) && sent_ip[5] == IP2);
    run(2, (void (*[])(void)){ a0, late });
    check("a front silent for 10 s gives way", nsent == 6 && sent_ip[3] == IP3 && answer_is(3, 0));
    run(1, (void (*[])(void)){ off });
    check("after `organ stop` nothing is computed, the model is free", layers_run == 0 && nsent == 0 && !org_busy);

    /* ---- the front's door ---- */
    org_serving = 0; org_back.gen = 50; org_nfound = 0; org_looking = 1;
    p = mk(ORG_HERE, 50, 0, 0);
    p.node = 0; rx(IP2, &p, ORG_HEAD); p.node = 0xFFFF; rx(IP2, &p, ORG_HEAD); p.node = 3; rx(IP2, &p, ORG_HEAD);
    check("a node number that is not the sender's is refused", org_nfound == 0);
    p.node = 2; p.gen = 51; rx(IP2, &p, ORG_HEAD); p.gen = 50; p.b = 28; rx(IP2, &p, ORG_HEAD); p.b = 29; p.a = 0; rx(IP2, &p, ORG_HEAD);
    p.a = 15; p.sum ^= 1; rx(IP2, &p, ORG_HEAD); p.sum ^= 1;
    check("an old answer, layers that do not reach the end, another model: refused", org_nfound == 0);
    rx(IP2, &p, ORG_HEAD); rx(IP2, &p, ORG_HEAD);
    check("a back is counted once", org_nfound == 1 && org_found[0].node == 2 && org_found[0].a == 15);
    for (int n = 3; n < 30; n++) { p.node = (UH)n; rx(((UW)n << 24) | 0x00010AUL, &p, ORG_HEAD); }
    check("more backs than the table: the first 8", org_nfound == ORG_BACKS);
    org_looking = 0;
    org_back.want = 0; org_back.full = 0; org_back.have = 0; org_back.ip = IP2; org_back.gen = 50; org_back.pos = 7;
    whole(IP2, ORG_RES, 50, 7);
    int quiet = !org_back.full && !org_back.have;
    org_back.want = 1;
    whole(IP3, ORG_RES, 50, 7); whole(IP2, ORG_RES, 49, 7); whole(IP2, ORG_RES, 50, 6);
    check("an answer nobody asked for, from another node, or for another token: refused", quiet && !org_back.full && !org_back.have);
    whole(IP2, ORG_RES, 50, 7);
    check("the answer asked for is taken", org_back.full && org_back.x[575] == x_of(575, 7));

    int v = -1;
    check("numbers: digits only, no overflow", org_int("12,", &v) && v == 12 && !org_int("x", &v) && !org_int("-1", &v) && !org_int("99999999999999999999", &v));
    printf("[organ-unit] %s\n", fails ? "RED" : "ALL PASS");
    return fails != 0;
}
