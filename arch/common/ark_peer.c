/* ark_peer.c - the carrier of ark_pub.c's record (see ark_peer.h).
 *
 * Wire (pmesh, ARKPEER_PORT, little endian):
 *   ask    magic APQ1 u32 | version u32                         (8 B)
 *   answer magic APR1 u32 | the record ARKP_REC_LEN             (148 B)
 * The answer is built once (ark key from ark_rec.c, which never replaces an
 * ark.key; signed with the node key by sign.h, whose secret is not handed out)
 * and kept; its seq is 1 (the ark key of a node key never changes: a new ark
 * key comes only with a reinstalled node = a new node key = forget).
 *
 * The asker takes an answer only from the node it asked, while the ask is open
 * (an unsolicited answer is counted and dropped), checks it with arkp_accept
 * under the pmesh source as the name, and the shell side saves the pins to
 * ark.pins (no file I/O on the net task).
 * Falsifiers: ark_pub.c's -DARKP_NC_* (run_ark_peer.sh uses -DARKP_NC_NOPIN). */
#include "ark_peer.h"
#include "ark_pub.h"
#include "pmesh.h"
#include "drpc.h"
#include "sign.h"
#include "ark_cust.h"

extern int pfs_dur_write(const char *fname, const void *data, unsigned len);
extern int pfs_dur_read(const char *fname, void *buf, unsigned maxlen);
extern INT ark_rec_pub_try(U1 out[32]);
IMPORT void sio_send_frame(const UB *buf, INT size);

#define PINS_FILE  "ark.pins"
#define PINS_MAGIC 0x31504B41u            /* "AKP1" */
#define NAMES_FILE  "ark.names"
#define NAMES_MAGIC 0x314E4B41u           /* "AKN1" */
#define NO_ASK     0xFFFFFFFFu

static arkp_pins pins;
static arkp_names names;                  /* under the same lock as pins */
static INT       pins_loaded;
static ID        pins_sem = -1;
static U1        myrec[4 + ARKP_REC_LEN];
static INT       myrec_ok, myrec_busy;
static volatile UW  ask_node = NO_ASK;
static volatile INT ask_done, ask_res;
static UW        unsolicited;
static INT       ask_busy;                /* who asks or forgets (both write ark.pins) */

static void con(const char *s) { INT n = 0; while (s[n]) n++; sio_send_frame((const UB *)s, n); }
static void put32(U1 *p, UW v) { p[0] = (U1)v; p[1] = (U1)(v >> 8); p[2] = (U1)(v >> 16); p[3] = (U1)(v >> 24); }
static UW   get32(const U1 *p) { return (UW)p[0] | (UW)p[1] << 8 | (UW)p[2] << 16 | (UW)p[3] << 24; }
static void cpy(void *d, const void *s, UW n) { U1 *a = d; const U1 *b = s; while (n--) *a++ = *b++; }
static void dec(char *b, UW v) { char t[12]; INT i = 0; do { t[i++] = (char)('0' + v % 10); v /= 10; } while (v); while (i) *b++ = t[--i]; *b = 0; }
static void hex(char *b, const U1 *p, UW n)
{
    static const char h[] = "0123456789abcdef";
    for (UW i = 0; i < n; i++) { b[2 * i] = h[p[i] >> 4]; b[2 * i + 1] = h[p[i] & 15]; }
    b[2 * n] = 0;
}
static void lock(void)   { if (pins_sem >= 0) tk_wai_sem(pins_sem, 1, TMO_FEVR); }
static void unlock(void) { if (pins_sem >= 0) tk_sig_sem(pins_sem, 1); }

/* ---- the pin file (never on the net task) -------------------------------- */
/* the shell, the custody task and the page (4e) all come here: one reads the file, under
 * the lock, so a second first-load cannot put old pins over one just taken */
static void pins_load(void)
{
    if (__atomic_load_n(&pins_loaded, __ATOMIC_ACQUIRE)) return;
    static U1 b[8 + sizeof pins.p];
    lock();
    if (pins_loaded) { unlock(); return; }
    INT n = pfs_dur_read(PINS_FILE, b, sizeof b);
    pins.n = 0;
    if (n >= 8 && get32(b) == PINS_MAGIC) {
        UW c = get32(b + 4);
        if (c <= ARKP_PIN_MAX && (UW)n == 8 + c * sizeof pins.p[0]) {
            cpy(pins.p, b + 8, c * sizeof pins.p[0]);
            pins.n = (int)c;
        }
    }
    static U1 m[8 + sizeof names.e];
    n = pfs_dur_read(NAMES_FILE, m, sizeof m);
    names.n = 0;
    if (n >= 8 && get32(m) == NAMES_MAGIC) {
        UW c = get32(m + 4);
        const arkp_name *e = (const arkp_name *)(m + 8);        /* bytes only: no alignment */
        if (c <= ARKP_PIN_MAX && (UW)n == 8 + c * sizeof names.e[0])
            for (UW i = 0; i < c; i++) (void)arkp_name_set(&names, e[i].ed_pub, e[i].s, e[i].len);   /* checked again */
    }
    __atomic_store_n(&pins_loaded, 1, __ATOMIC_RELEASE);
    unlock();
}
static INT pins_save(void)
{
    static U1 b[8 + sizeof pins.p];
    lock();
    UW c = (UW)pins.n;
    put32(b, PINS_MAGIC); put32(b + 4, c);
    cpy(b + 8, pins.p, c * sizeof pins.p[0]);
    unlock();
    return pfs_dur_write(PINS_FILE, b, 8 + c * sizeof pins.p[0]);
}

/* holds ask_busy (one writer of the file) */
static INT names_save(void)
{
#ifdef ARK_NAME_NC_NO_SAVE
    return 0;
#else
    static U1 b[8 + sizeof names.e];
    lock();
    UW c = (UW)names.n;
    put32(b, NAMES_MAGIC); put32(b + 4, c);
    cpy(b + 8, names.e, c * sizeof names.e[0]);
    unlock();
    return pfs_dur_write(NAMES_FILE, b, 8 + c * sizeof names.e[0]);
#endif
}
/* the key a name belongs to: the pinned Ed25519 key of the node. Under the lock */
static INT name_key(UW node, U1 k[32])
{
    for (int i = 0; i < pins.n; i++)
        if (pins.p[i].node == node) {
#ifndef ARK_NAME_NC_BY_NODE
            cpy(k, pins.p[i].ed_pub, 32);
#else
            for (INT j = 0; j < 32; j++) k[j] = 0;
            put32(k, node);
#endif
            return 0;
        }
    return -1;
}

/* ---- the net side --------------------------------------------------------- */
/* the answer, built once; 0 ok, -1 no ark key, -2 busy */
static INT myrec_get(void)
{
    if (myrec_ok) return 0;
    if (__atomic_exchange_n(&myrec_busy, 1, __ATOMIC_ACQ_REL)) return -2;
    INT r = -2;
    U1 apub[32];
    if (drpc_my_node != PK_NODE_NONE && sign_node_key_ensure()) {
        r = ark_rec_pub_try(apub);
        if (r == 0) {
            put32(myrec, ARKPEER_REC_MAGIC);
            arkp_body(myrec + 4, drpc_my_node, 1, apub, sign_node_pubkey());
            if (sign_artifact(myrec + 4, ARKP_BODY_LEN, myrec + 4 + ARKP_BODY_LEN)) myrec_ok = 1;
            else r = -2;
        }
    }
    __atomic_store_n(&myrec_busy, 0, __ATOMIC_RELEASE);
    return r;
}

static void rx(pk_node_t src, UH port, const UB *d, UH len)
{
    (void)port;
    char n[12];
    if (ark_cust_rx((UW)src, d, len)) return;           /* 4c-3a: the owner's sign of life */
    if (len == 8 && get32(d) == ARKPEER_ASK_MAGIC) {
        INT r = myrec_get();
        dec(n, src);
        if (r == 0) {
            pmesh_send(src, ARKPEER_PORT, myrec, sizeof myrec);
            con("[ark-peer] asked by "); con(n); con(": answered\r\n");
        } else {
            con("[ark-peer] asked by "); con(n); con(r == -1 ? ": no ark key\r\n" : ": busy\r\n");
        }
        return;
    }
    if (len == sizeof myrec && get32(d) == ARKPEER_REC_MAGIC) {
        if ((UW)src != ask_node || ask_done) { unsolicited++; return; }
        lock();
        INT r = arkp_accept(&pins, (uint32_t)src, d + 4);
        unlock();
        ask_res = r;
        __atomic_store_n(&ask_done, 1, __ATOMIC_RELEASE);
    }
}

void ark_peer_init(void)
{
    T_CSEM cs = { .exinf = NULL, .sematr = TA_TFIFO, .isemcnt = 1, .maxsem = 1 };
    pins_sem = tk_cre_sem(&cs);
    if (pmesh_bind(ARKPEER_PORT, rx) != 0) con("[ark-peer] pmesh port not bound (table full)\r\n");
    ark_cust_init();
}

/* 4c-3a: the pinned Ed25519 key of node (0), or -1 (not pinned) */
INT ark_peer_pin_ed(UW node, U1 ed[32])
{
    pins_load();
    INT r = -1;
    lock();
    for (int i = 0; i < pins.n; i++)
        if (pins.p[i].node == node) { cpy(ed, pins.p[i].ed_pub, 32); r = 0; }
    unlock();
    return r;
}

/* K2: see ark_peer.h (called by the custody task, ark_cust.c) */
static INT same32(const U1 *a, const U1 *b) { U1 d = 0; for (INT i = 0; i < 32; i++) d |= (U1)(a[i] ^ b[i]); return d == 0; }
INT ark_peer_by_ark(const U1 ark[32], UW *node, INT max)
{
    INT m = 0;
    pins_load();
    lock();
    for (int i = 0; i < pins.n && m < max; i++) if (same32(pins.p[i].ark_pub, ark)) node[m++] = pins.p[i].node;
    unlock();
    return m;
}
INT ark_peer_pin_ark(UW node, U1 ark[32])
{
    pins_load();
    lock();
    const U1 *x = arkp_ark_pub(&pins, node);
    if (x) cpy(ark, x, 32);
    unlock();
    return x ? 0 : -1;
}
INT ark_peer_same_ark(UW a, UW b)
{
    pins_load();
    lock();
    const U1 *x = arkp_ark_pub(&pins, a), *y = arkp_ark_pub(&pins, b);
    INT r = x && y && same32(x, y);
    unlock();
    return r;
}
INT ark_peer_move(UW node, const U1 ark[32], const U1 ed[32], U1 old_ed[32])
{
    for (INT i = 0; i < 32; i++) old_ed[i] = 0;
    if (__atomic_exchange_n(&ask_busy, 1, __ATOMIC_ACQ_REL)) return -3;
    pins_load();
    INT r = -4;
    lock();
    INT at = -1;
    for (int i = 0; i < pins.n; i++) if (pins.p[i].node == node) at = i;
    if (at >= 0 && !same32(pins.p[at].ark_pub, ark)) r = -2;
    else if (at >= 0 && same32(pins.p[at].ed_pub, ed)) r = 0;
    else if (at >= 0) { cpy(old_ed, pins.p[at].ed_pub, 32); cpy(pins.p[at].ed_pub, ed, 32); r = 1; }
    else if (pins.n < ARKP_PIN_MAX) {
        arkp_pin *p = &pins.p[pins.n++];
        p->node = node; p->seq = 1;                    /* the seq every record of a node has */
        cpy(p->ed_pub, ed, 32); cpy(p->ark_pub, ark, 32);
        r = 1;
    }
    unlock();
    if (r == 1 && pins_save() != 0) con("[ark-peer] warning: ark.pins not written (PKERNEL_PFS_DIR?)\r\n");
    __atomic_store_n(&ask_busy, 0, __ATOMIC_RELEASE);
    return r;
}

/* ---- the shell ----------------------------------------------------------- */
static const UB *skip(const UB *a, UW *al) { while (*al && (*a == ' ' || *a == '\t')) { a++; (*al)--; } return a; }
static UW wlen(const UB *a, UW al) { UW n = 0; while (n < al && a[n] != ' ' && a[n] != '\t') n++; return n; }
static INT is(const UB *a, UW n, const char *w) { UW i = 0; while (w[i] && i < n && a[i] == (UB)w[i]) i++; return i == n && w[i] == 0; }
static INT num(const UB *a, UW al, UW *v)
{
    a = skip(a, &al);
    UW n = wlen(a, al), x = 0;
    if (n == 0 || n > 5) return -1;
    for (UW i = 0; i < n; i++) { if (a[i] < '0' || a[i] > '9') return -1; x = x * 10 + (UW)(a[i] - '0'); }
    *v = x; return 0;
}

static void say_key(void (*pr)(const char *), const char *pre, UW node, const char *mid, const U1 *k)
{
    char n[12], h[65];
    dec(n, node); hex(h, k, 32);
    pr(pre); pr(n); pr(mid); pr(h); pr("\r\n");
}

static INT ask_open(UW node, void (*pr)(const char *))      /* holds ask_busy */
{
    char n[12]; dec(n, node);
    U1 q[8]; put32(q, ARKPEER_ASK_MAGIC); put32(q + 4, 1);
    __atomic_store_n(&ask_done, 0, __ATOMIC_RELEASE);
    ask_node = node;
    for (UW t = 0; t < ARKPEER_ASK_MS / 100; t++) {
        if (t % 10 == 0) pmesh_send((pk_node_t)node, ARKPEER_PORT, q, sizeof q);
        tk_dly_tsk(100);
        if (__atomic_load_n(&ask_done, __ATOMIC_ACQUIRE)) break;
    }
    INT done = __atomic_load_n(&ask_done, __ATOMIC_ACQUIRE);
    ask_node = NO_ASK;
    if (!done) { pr("[ark-peer] ask "); pr(n); pr(": no answer\r\n"); return -1; }
    INT r = ask_res;
    U1 k[32]; INT have = 0;
    lock();
    const U1 *p = arkp_ark_pub(&pins, node);
    if (p) { cpy(k, p, 32); have = 1; }
    unlock();
    if ((r == ARKP_NEW || r == ARKP_NEWER) && have) {
        INT w = pins_save();
        say_key(pr, "[ark-peer] ask ", node, r == ARKP_NEW ? ": NEW ark " : ": NEWER ark ", k);
        if (w != 0) pr("[ark-peer] warning: ark.pins not written (PKERNEL_PFS_DIR?)\r\n");
    } else if (r == ARKP_STALE && have) {
        say_key(pr, "[ark-peer] ask ", node, ": STALE ark ", k);
    } else if (r == ARKP_E_OTHER) {
        pr("[ark-peer] ask "); pr(n); pr(": refused (another node key; `ark peer forget "); pr(n); pr("` to take it)\r\n");
    } else {
        char c[12]; dec(c, (UW)(-r));
        pr("[ark-peer] ask "); pr(n); pr(": refused (bad record, -"); pr(c); pr(")\r\n");
    }
    return !have ? -2 : r == ARKP_NEW ? 1 : r == ARKP_NEWER || r == ARKP_STALE ? 0 : -2;
}

/* the shell and the custody task (4e, the page's deposit) both ask: one at a time */
INT ark_peer_ask(UW node, void (*pr)(const char *))
{
    if (drpc_my_node == PK_NODE_NONE) { pr("[ark-peer] ask: no network yet\r\n"); return -1; }
    if (node == drpc_my_node) { pr("[ark-peer] ask: that is this node (ark peer self)\r\n"); return -2; }
    if (__atomic_exchange_n(&ask_busy, 1, __ATOMIC_ACQ_REL)) { pr("[ark-peer] ask: another ask is open, try again\r\n"); return -3; }
    pins_load();
    INT r = ask_open(node, pr);
    __atomic_store_n(&ask_busy, 0, __ATOMIC_RELEASE);
    return r;
}

INT ark_peer_drop(UW node, void (*pr)(const char *))
{
    if (__atomic_exchange_n(&ask_busy, 1, __ATOMIC_ACQ_REL)) { pr("[ark-peer] forget: an ask is open, try again\r\n"); return -3; }
    pins_load();
    U1 k[32]; INT nm = 0;
    lock();
#ifndef ARK_NAME_NC_BY_NODE
    if (name_key(node, k) == 0 && arkp_name_get(&names, k)) { (void)arkp_name_set(&names, k, 0, 0); nm = 1; }
#else
    (void)k;
#endif
    INT f = arkp_forget(&pins, node);
    unlock();
    if (nm && names_save() != 0) pr("[ark-peer] warning: ark.names not written\r\n");
    char s[12]; dec(s, node);
    if (f) { INT w = pins_save(); pr("[ark-peer] forgot "); pr(s); pr(w == 0 ? "\r\n" : " (ark.pins not written)\r\n"); }
    else { pr("[ark-peer] no pin for "); pr(s); pr("\r\n"); }
    __atomic_store_n(&ask_busy, 0, __ATOMIC_RELEASE);
    return f ? 0 : -1;
}

/* 4b-2 (ark-handover.md §8): the pinned peers (node, ark key) for a deposit;
 * returns how many were copied (at most max) */
INT ark_peer_pinned(UW *node, U1 (*ark)[32], INT max)
{
    if (!node || !ark || max <= 0) return 0;
    pins_load();
    INT m = 0;
    lock();                        /* copied under it: the custody task and the page call this at once */
    for (int i = 0; i < pins.n && m < max; i++, m++) { node[m] = pins.p[i].node; cpy(ark[m], pins.p[i].ark_pub, 32); }
    unlock();
    return m;
}

INT ark_peer_name_set(UW node, const char *s, INT len)
{
    if (__atomic_exchange_n(&ask_busy, 1, __ATOMIC_ACQ_REL)) return -3;
    pins_load();
    U1 k[32]; INT r = -4;
    lock();
    if (name_key(node, k) == 0) r = arkp_name_set(&names, k, s, len) == 0 ? 0 : -5;
    unlock();
    if (r == 0 && names_save() != 0) r = -1;
    __atomic_store_n(&ask_busy, 0, __ATOMIC_RELEASE);
    return r;
}

INT ark_peer_name_http(const char *b, INT len)
{
    UW v = 0; INT i = 0;
    if (len > 0 && b[len - 1] == '\n') len--;                   /* a form tool's newline */
    while (i < len && i < 6 && b[i] >= '0' && b[i] <= '9') v = v * 10 + (UW)(b[i++] - '0');
    if (i == 0 || i > 5 || (i < len && b[i] != ' ')) return -5;
    while (i < len && b[i] == ' ') i++;
    while (len > i && b[len - 1] == ' ') len--;
    return ark_peer_name_set(v, b + i, len - i);
}

INT ark_peer_name_json(UW node, const U1 *ark, char out[ARKPEER_NAME_JSON])
{
    U1 k[32]; INT n = 0, have = 0;
    pins_load();
    lock();
    for (int i = 0; ark && !have && i < pins.n; i++) {
        INT same = 1;
        for (INT j = 0; j < 32; j++) if (pins.p[i].ark_pub[j] != ark[j]) same = 0;
        if (same) { node = pins.p[i].node; have = 1; }
    }
    const arkp_name *e = (!ark || have) && name_key(node, k) == 0 ? arkp_name_get(&names, k) : 0;
    for (INT i = 0; e && i < e->len; i++) {
        if (e->s[i] == '"' || e->s[i] == '\\') out[n++] = '\\';
        out[n++] = e->s[i];
    }
    unlock();
    out[n] = 0;
    return n;
}

void ark_peer_cmd(const UB *a, UW al, void (*pr)(const char *))
{
    a = skip(a, &al);
    UW n = wlen(a, al), v;
    if (is(a, n, "self")) {
        U1 k[32];
        INT r = ark_rec_pub_try(k);
        if (r == 0) say_key(pr, "[ark-peer] self node ", drpc_my_node, " ark ", k);
        else pr(r == -1 ? "[ark-peer] self: no ark key\r\n" : "[ark-peer] self: busy, try again\r\n");
    } else if (is(a, n, "ask") && num(a + n, al - n, &v) == 0) {
        (void)ark_peer_ask(v, pr);
    } else if (is(a, n, "list")) {
        pins_load();
        static arkp_pins c; static arkp_names cn;
        lock(); c = pins; cn = names; unlock();
        char s[12], q[12], h[65];
        for (int i = 0; i < c.n; i++) {
            dec(q, c.p[i].node); dec(s, c.p[i].seq); hex(h, c.p[i].ark_pub, 32);
            pr("[ark-peer] pin "); pr(q); pr(" seq "); pr(s); pr(" ark "); pr(h);
            U1 k[32]; char nm[ARKP_NAME_MAX + 1];
            lock(); INT kr = name_key(c.p[i].node, k); unlock();
            const arkp_name *e = kr == 0 ? arkp_name_get(&cn, k) : 0;
            if (e) { cpy(nm, e->s, e->len); nm[e->len] = 0; pr(" name \""); pr(nm); pr("\""); }
            pr("\r\n");
        }
        dec(s, (UW)c.n); dec(q, unsolicited);
        pr("[ark-peer] pins: "); pr(s); pr(" (unsolicited answers dropped: "); pr(q); pr(")\r\n");
    } else if (is(a, n, "forget") && num(a + n, al - n, &v) == 0) {
        (void)ark_peer_drop(v, pr);
    } else if (is(a, n, "name") && num(a + n, al - n, &v) == 0) {
        UW l = al - n; const UB *b = skip(a + n, &l);
        INT r = ark_peer_name_http((const char *)b, (INT)l);
        pr(r == 0 ? "[ark-peer] name: kept on this device only\r\n"
           : r == -3 ? "[ark-peer] name: an ask is open, try again\r\n"
           : r == -4 ? "[ark-peer] name: its key is not known yet (ark peer ask <node> first)\r\n"
           : r == -5 ? "[ark-peer] name: 1 to 48 bytes, no control characters or direction marks\r\n"
           : "[ark-peer] name: ark.names not written\r\n");
    } else {
        pr("usage: ark peer self | ask <node> | list | forget <node> | name <node> [name]\r\n");
    }
}
