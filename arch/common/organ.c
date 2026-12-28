/*
 *  organ.c — a public model as an organ: its layers shared out between nodes
 *  (30-module/research/organ-petals.md §3; the shell and log lines are what
 *  tests/llm/organ_live.py reads). Hosted only.
 *
 *    organ serve A B        this node runs layers A..B for others (the back)
 *    organ gen N id,id,..   this node is the front: embedding, layers 0..A-1
 *                           and the head; the back layers run on a node that serves
 *    organ stop | organ     stop serving | what this node does
 *
 *  Nothing starts by itself and no weights travel: each node opens the model
 *  file its owner put there (PKERNEL_LLM_GGUF), and the two compare a sum of
 *  the whole file first. One token = one hidden state (d_model floats) each
 *  way, in parts of 256 floats, over UDP: stop and wait, asked again after
 *  ORG_WAIT_MS. The same tree on the same kind of machine gives the same bytes,
 *  so the tokens are those of lm_generate on one node (gate G1).
 *
 *  First cut (G0, G1): when the back that serves is gone the run ends with
 *  "gen fail"; going over to the other back and replaying is the next one.
 */
#include "organ.h"
#include "kernel.h"
#include "pk_node.h"
#include "drpc.h"
#include "netstack.h"
#include "gguf.h"
#include "forward.h"

extern char *getenv(const char *);
extern int sign_entropy(unsigned char *out, int n);

typedef void (*emit_fn)(const char *);

#define ORG_PORT      7391
#define ORG_MAGIC     0x3147524FUL      /* "ORG1": the name and the version */
#define ORG_PART      256               /* floats in a part (1 KB)          */
#define ORG_PARTS_MAX 8
#define ORG_D_MAX     (ORG_PART * ORG_PARTS_MAX)
#define ORG_WAIT_MS   400
#ifndef ORGAN_NC_NO_RESEND
#define ORG_TRIES     25                /* 10 s without an answer           */
#else
#define ORG_TRIES     1                 /* falsifier: a lost part ends the run */
#endif
#define ORG_IDLE_MS   10000             /* a front silent so long is gone   */
#define ORG_BACKS     8

enum { ORG_WHO = 1, ORG_HERE, ORG_HID, ORG_RES };

typedef struct {
    UW magic;
    UB type, part, parts, rsv;
    UW gen;                 /* the front's number for this generation       */
    UW pos;                 /* the token's position                         */
    UW sum;                 /* the model file                               */
    UH a, b;                /* the back's layers                            */
    UH d;                   /* d_model                                      */
    UH node;                /* the sender's PKERNEL_NODE_ID                 */
    UB v[ORG_PART * 4];     /* floats of this part (HID, RES)               */
} __attribute__((packed)) ORG_PKT;
#define ORG_HEAD ((UH)(sizeof(ORG_PKT) - ORG_PART * 4))

/* a hidden state put together from its parts. net_task fills it while !full,
 * the task that waits on `sem` reads it while full and then clears full. */
typedef struct {
    volatile int want;      /* RES only: (ip, gen, pos) is asked for        */
    volatile int full;
    UW  ip, gen, pos;
    UW  have;               /* a bit for each part                          */
    ID  sem;
    float x[ORG_D_MAX];
} ORG_BOX;

typedef struct { UW ip; UH a, b, node; } ORG_BACK;

static gguf_file org_gf;
static lm_model  org_m;
static UW        org_sum;
static int       org_open;              /* the model is loaded              */
static int       org_bound;

static volatile int org_serving;        /* 1 = this node is a back          */
static volatile int org_busy;           /* the back's task is using org_m     */
static int       org_a, org_b;
static ID        org_tid;
static ORG_BOX   org_in;                /* at the back: what came           */
static UW        org_served;

static ORG_BOX   org_back;              /* at the front: the answer         */
static ORG_BACK  org_found[ORG_BACKS];
static volatile int org_nfound, org_looking;

/* ---- the model ------------------------------------------------------- */
static int org_load(emit_fn emit)
{
    if (org_open) return 0;
    const char *path = getenv("PKERNEL_LLM_GGUF");
    if (!path || !path[0]) { emit("[organ] no model: set PKERNEL_LLM_GGUF\r\n"); return -1; }
    if (gguf_open(&org_gf, path) != GGUF_OK) { emit("[organ] the model file does not open\r\n"); return -1; }
    int rc = lm_load(&org_m, &org_gf);
    if (rc == LM_OK && (org_m.d_model > ORG_D_MAX || org_m.n_layer < 2)) { lm_free(&org_m); rc = LM_E_SHAPE; }
    if (rc != LM_OK) {
        emit("[organ] the model does not load: "); emit(lm_strerror(rc)); emit("\r\n");
        gguf_close(&org_gf);
        return -1;
    }
    /* FNV-1a over 8 bytes at a time: finds a different file, not a forged one */
    unsigned long long h = 14695981039346656037ULL;
    const UB *p = (const UB *)org_gf.base;
    for (size_t i = 0; i + 8 <= org_gf.size; i += 8) {
        unsigned long long w = 0;
        for (int k = 0; k < 8; k++) w |= (unsigned long long)p[i + k] << (8 * k);
        h = (h ^ w) * 1099511628211ULL;
    }
    h ^= org_gf.size;
    org_sum = (UW)(h ^ (h >> 32));
    org_open = 1;
    return 0;
}

/* ---- parts ----------------------------------------------------------- */
static int org_parts(void) { return (org_m.d_model + ORG_PART - 1) / ORG_PART; }
static int org_part_n(int part)
{
    int left = org_m.d_model - part * ORG_PART;
    return left < ORG_PART ? left : ORG_PART;
}

static void org_head(ORG_PKT *p, UB type, UW gen, UW pos, UH a, UH b)
{
    p->magic = ORG_MAGIC; p->type = type; p->part = 0; p->parts = 0; p->rsv = 0;
    p->gen = gen; p->pos = pos; p->sum = org_sum; p->a = a; p->b = b;
    p->d = (UH)org_m.d_model; p->node = (UH)(drpc_my_node + 1);
}

static void org_send_x(ORG_PKT *p, UW ip, UB type, UW gen, UW pos, UH a, UH b, const float *x)
{
    org_head(p, type, gen, pos, a, b);
    p->parts = (UB)org_parts();
    for (int k = 0; k < org_parts(); k++) {
        const UB *s = (const UB *)(x + k * ORG_PART);
        int n = org_part_n(k) * 4;
        p->part = (UB)k;
        for (int i = 0; i < n; i++) p->v[i] = s[i];
        udp_send(ip, ORG_PORT, ORG_PORT, (const UB *)p, (UH)(ORG_HEAD + n));
    }
}

/* one part into the box; 1 when it is whole now */
static int org_put(ORG_BOX *bx, UW ip, const ORG_PKT *p)
{
    if (bx->full) return 0;
    if (bx->ip != ip || bx->gen != p->gen || bx->pos != p->pos) {
        bx->ip = ip; bx->gen = p->gen; bx->pos = p->pos; bx->have = 0;
    }
    UB *d = (UB *)(bx->x + p->part * ORG_PART);
    int n = org_part_n(p->part) * 4;
    for (int i = 0; i < n; i++) d[i] = p->v[i];
    bx->have |= 1UL << p->part;
    if (bx->have != (1UL << org_parts()) - 1) return 0;
    bx->full = 1;
    return 1;
}

/* ---- what comes (net_task) ------------------------------------------- */
static void org_rx(UW ip, UH src_port, const UB *data, UH len)
{
    (void)src_port;
    const ORG_PKT *p = (const ORG_PKT *)data;
    if (len < ORG_HEAD || p->magic != ORG_MAGIC || !org_open) return;
#ifdef ORGAN_DROP                   /* test: every ORGAN_DROP-th packet is lost */
    static UW nth;
    if (++nth % ORGAN_DROP == 0) return;
#endif
    if (p->type == ORG_WHO) {
        if (!org_serving) return;
        static ORG_PKT me;                          /* net_task only */
        org_head(&me, ORG_HERE, p->gen, 0, (UH)org_a, (UH)org_b);
        udp_send(ip, ORG_PORT, ORG_PORT, (const UB *)&me, ORG_HEAD);
        return;
    }
    if (p->sum != org_sum || p->d != org_m.d_model) return;     /* another model */
    if (p->type == ORG_HERE) {
        if (!org_looking || p->gen != org_back.gen || p->a < 1 || p->b != org_m.n_layer - 1) return;
        if (p->node < 1 || p->node > DNODE_MAX ||       /* the number indexes the node table */
            (UW)pk_node_ip_like((pk_node_t)(p->node - 1), (unsigned int)net_my_ip) != ip) return;
        for (int i = 0; i < org_nfound; i++) if (org_found[i].ip == ip) return;
        if (org_nfound >= ORG_BACKS) return;
        org_found[org_nfound] = (ORG_BACK){ ip, p->a, p->b, p->node };
        org_nfound++;
        return;
    }
    if (p->parts != org_parts() || p->part >= p->parts || p->pos >= (UW)org_m.max_ctx ||
        len != ORG_HEAD + org_part_n(p->part) * 4) return;
    if (p->type == ORG_HID) {
        if (!org_serving || p->a != org_a || p->b != org_b) return;
        if (org_put(&org_in, ip, p)) tk_sig_sem(org_in.sem, 1);
    } else if (p->type == ORG_RES) {
        if (!org_back.want || org_back.ip != ip || org_back.gen != p->gen || org_back.pos != p->pos) return;
        if (org_put(&org_back, ip, p)) tk_sig_sem(org_back.sem, 1);
    }
}

static int org_bind(emit_fn emit)
{
    if (org_bound) return 0;
    if (net_my_ip == 0 || drpc_my_node >= DNODE_MAX) { emit("[organ] the net is not up\r\n"); return -1; }
    T_CSEM cs = { .exinf = NULL, .sematr = TA_TFIFO, .isemcnt = 0, .maxsem = 1 };
    if (org_in.sem <= 0)   org_in.sem   = tk_cre_sem(&cs);
    if (org_back.sem <= 0) org_back.sem = tk_cre_sem(&cs);
    if (org_in.sem <= 0 || org_back.sem <= 0 || udp_bind(ORG_PORT, org_rx) != 0) {
        emit("[organ] no semaphore or port\r\n");
        return -1;
    }
    org_bound = 1;
    return 0;
}

/* ---- the back -------------------------------------------------------- */
static UW org_now(void)
{
    SYSTIM t;
    tk_get_otm(&t);
    return (UW)t.lo;
}

static void org_task(INT stacd, void *exinf)
{
    static ORG_PKT out;
    static float   x[ORG_D_MAX], last[ORG_D_MAX];
    UW ip = 0, gen = 0, seen = 0;
    int next = 0;                   /* the next position; 0 = no generation */
    (void)stacd; (void)exinf;
    for (;;) {
        if (tk_wai_sem(org_in.sem, 1, TMO_FEVR) != E_OK || !org_in.full) continue;
        UW from = org_in.ip, g = org_in.gen, pos = org_in.pos;
        for (int i = 0; i < org_m.d_model; i++) x[i] = org_in.x[i];
        org_in.have = 0;                            /* one part of a repeat is not the whole */
        org_in.full = 0;
        org_busy = 1;                               /* before the look at org_serving */
        if (!org_serving) { next = 0; org_busy = 0; continue; }
        if (next > 0 && from == ip && g == gen && pos == (UW)(next - 1)) {
            seen = org_now();                       /* our answer was lost  */
            org_send_x(&out, ip, ORG_RES, gen, pos, (UH)org_a, (UH)org_b, last);
            org_busy = 0;
            continue;
        }
        if (pos == 0) {
            /* one front at a time: another one waits until this one is silent */
            if (next > 0 && from != ip && org_now() - seen < ORG_IDLE_MS) { org_busy = 0; continue; }
            ip = from; gen = g; next = 0;
            lm_reset(&org_m);
        } else if (from != ip || g != gen || pos != (UW)next) {
            org_busy = 0;
            continue;
        }
        seen = org_now();
        for (int i = 0; i < org_m.d_model; i++) org_m.x[i] = x[i];
        org_m.pos = next;
        if (lm_layers(&org_m, org_a, org_b) != LM_OK) { next = 0; org_busy = 0; continue; }
        next++;
        org_served++;
        for (int i = 0; i < org_m.d_model; i++) last[i] = org_m.x[i];
        org_send_x(&out, ip, ORG_RES, gen, pos, (UH)org_a, (UH)org_b, last);
        org_busy = 0;
    }
}

/* ---- the front ------------------------------------------------------- */
static void org_num(emit_fn emit, UW v)
{
    char b[12]; int i = 11;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v && i > 0);
    emit(&b[i]);
}

/* ask the nodes this one sees which of them serve; the lowest node id is taken */
static int org_find(UW gen, ORG_BACK *out)
{
    static ORG_PKT who;
    org_nfound = 0;
    org_back.gen = gen;
    org_looking = 1;
    for (int t = 0; t < 10 && org_nfound == 0; t++) {
        org_head(&who, ORG_WHO, gen, 0, 0, 0);
        for (INT n = 0; n < DNODE_MAX; n++)
            if ((pk_node_t)n != drpc_my_node && dnode_state(n) == DNODE_ALIVE)
                udp_send((UW)pk_node_ip_like((pk_node_t)n, (unsigned int)net_my_ip), ORG_PORT, ORG_PORT,
                         (const UB *)&who, ORG_HEAD);
        tk_dly_tsk(300);
    }
    org_looking = 0;
    if (org_nfound == 0) return -1;
    *out = org_found[0];
    for (int i = 1; i < org_nfound; i++) if (org_found[i].node < out->node) *out = org_found[i];
    return 0;
}

/* one token through the front layers, the back and the head -> logits */
static int org_step(const ORG_BACK *bk, UW gen, int token)
{
    static ORG_PKT out;
    static float   x[ORG_D_MAX];
    if (lm_embed(&org_m, token) != LM_OK || lm_layers(&org_m, 0, bk->a - 1) != LM_OK) return -1;
    for (int i = 0; i < org_m.d_model; i++) x[i] = org_m.x[i];
    org_back.want = 0;
    org_back.full = 0;
    org_back.ip = bk->ip; org_back.gen = gen; org_back.pos = (UW)org_m.pos; org_back.have = 0;
    org_back.want = 1;
    for (int t = 0; t < ORG_TRIES && !org_back.full; t++) {
        org_send_x(&out, bk->ip, ORG_HID, gen, (UW)org_m.pos, bk->a, bk->b, x);
        /* a signal left over from an answer that came twice only ends one wait early */
        while (!org_back.full && tk_wai_sem(org_back.sem, 1, ORG_WAIT_MS) == E_OK) ;
        if (!org_back.full && dnode_state(bk->node - 1) == DNODE_DEAD) break;
    }
    org_back.want = 0;
    if (!org_back.full) return -2;
    for (int i = 0; i < org_m.d_model; i++) org_m.x[i] = org_back.x[i];
    if (lm_head(&org_m) != LM_OK) return -1;
    org_m.pos++;
    return 0;
}

static const char *org_int(const char *p, int *v)
{
    long n = 0;
    if (*p < '0' || *p > '9') return NULL;
    while (*p >= '0' && *p <= '9') { n = n * 10 + (*p++ - '0'); if (n > 9999999) return NULL; }
    *v = (int)n;
    return p;
}

static void org_gen(const char *p, emit_fn emit)
{
    static int in[64];
    int n_gen, n_in = 0;
    ORG_BACK bk;
    UW gen;
    p = org_int(p, &n_gen);
    if (p) while (*p == ' ') p++;
    while (p && *p && n_in < 64) {
        p = org_int(p, &in[n_in]);
        if (!p) break;
        n_in++;
        if (*p == ',') p++; else break;
    }
    if (!p || *p || n_in == 0 || n_gen < 1) { emit("[organ] use: organ gen N id,id,..\r\n"); return; }
    if (org_serving) { emit("[organ] this node serves the back layers: `organ stop` first\r\n"); return; }
    if (org_load(emit) != 0 || org_bind(emit) != 0) return;
    while (org_busy) tk_dly_tsk(20);        /* `organ stop` a moment ago: the back's last token */
    if (n_in + n_gen > org_m.max_ctx) { emit("[organ] too long for the model\r\n"); return; }
    /* a number no earlier front used (a back takes the same one for a repeat); it is
     * no secret, so the weak source will do too */
    (void)sign_entropy((unsigned char *)&gen, (int)sizeof gen);
    emit("[organ] gen start\r\n");
    if (org_find(gen, &bk) != 0) { emit("[organ] gen fail no node serves the back layers of this model\r\n"); return; }
    lm_reset(&org_m);
    for (int i = 0; i < n_in + n_gen - 1; i++) {
        int tok = i < n_in ? in[i] : lm_argmax(&org_m);
        int rc = org_step(&bk, gen, tok);
        if (rc != 0) {
            emit(rc == -2 ? "[organ] gen fail the back does not answer\r\n" : "[organ] gen fail the model refused\r\n");
            return;
        }
        if (i >= n_in - 1) {
            emit("[organ] tok "); org_num(emit, (UW)(i - n_in + 1)); emit(" ");
            org_num(emit, (UW)lm_argmax(&org_m)); emit(" via="); org_num(emit, bk.node); emit("\r\n");
        }
    }
    emit("[organ] gen done "); org_num(emit, (UW)n_gen); emit("\r\n");
}

static void org_serve(const char *p, emit_fn emit)
{
    int a, b;
    p = org_int(p, &a);
    if (p) while (*p == ' ') p++;
    if (p) p = org_int(p, &b);
    if (!p || *p) { emit("[organ] use: organ serve A B\r\n"); return; }
    if (org_serving) { emit("[organ] serves already: `organ stop` first\r\n"); return; }
    if (org_load(emit) != 0 || org_bind(emit) != 0) return;
    if (a < 1 || b != org_m.n_layer - 1 || a > b) {
        emit("[organ] the back layers are A..last, A >= 1\r\n");
        return;
    }
    while (org_busy) tk_dly_tsk(20);
    org_a = a; org_b = b;
    if (org_tid <= 0) {
        T_CTSK ct = { .exinf = NULL, .tskatr = TA_HLNG | TA_RNG0, .task = (FP)org_task, .itskpri = 9, .stksz = 262144 };
        org_tid = tk_cre_tsk(&ct);
        if (org_tid <= 0 || tk_sta_tsk(org_tid, 0) != E_OK) { emit("[organ] no task\r\n"); return; }
    }
    org_in.full = 0;
    org_in.have = 0;
    org_serving = 1;
    emit("[organ] serving "); org_num(emit, (UW)a); emit(".."); org_num(emit, (UW)b); emit("\r\n");
}

void organ_cmd(const char *p, emit_fn emit)
{
    if (p[0] == 's' && p[1] == 'e' && p[2] == 'r' && p[3] == 'v' && p[4] == 'e' && p[5] == ' ') { org_serve(p + 6, emit); return; }
    if (p[0] == 'g' && p[1] == 'e' && p[2] == 'n' && p[3] == ' ') { org_gen(p + 4, emit); return; }
    if (p[0] == 's' && p[1] == 't' && p[2] == 'o' && p[3] == 'p' && !p[4]) { org_serving = 0; emit("[organ] not serving\r\n"); return; }
    if (p[0]) { emit("[organ] use: organ | organ serve A B | organ gen N id,id,.. | organ stop\r\n"); return; }
    if (org_serving) { emit("[organ] serves layers "); org_num(emit, (UW)org_a); emit(".."); org_num(emit, (UW)org_b); }
    else             emit("[organ] not serving");
    emit(", tokens served "); org_num(emit, org_served); emit("\r\n");
}
