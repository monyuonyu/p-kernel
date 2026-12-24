/*
 *  galaxy.c — 銀河の観測窓 v1 kernel side (docs/architecture/30-module/galaxy.md)
 *
 *  The event ring (§4), the JSON builders (§3.4, hand-rolled — NO second
 *  JSON library), the minimal HTTP/1.0 server + SSE writer (§3.6), and
 *  the server task (§3.3). The teach/ask endpoints drive the LM-6
 *  production mouth `mind_cmd` (§6) — this file calls NO lower-level mind
 *  primitive (the fact-learn / consolidate / round / train symbols the
 *  LM-6 auditor greps for stay OUT of this TU), holds NO second node
 *  table (peers come from dnode_table[] + world_peer_*), and adds NO
 *  second event/stat system. The auditor greps all of this.
 *
 *  Transport is the 5-function galaxy_io_* ABI (galaxy_posix.c); this
 *  file uses NO sockets directly so the future netstack-tcp-server slice
 *  can carry bare-metal without touching galaxy.c.
 *
 *  Honesty (§1): every emitted event is a real organism event; overflow
 *  is COUNTED and reported, never hidden; a dead/stuck browser is dropped
 *  and can never wedge the server task — all client I/O is non-blocking.
 */

#include "galaxy.h"
#include "ui_api.h"      /* bounded substrate UI API for webd split      */
#include "drpc.h"        /* dnode_table[], drpc_my_node, DNODE_*           */
#include "world.h"       /* world_peer_* accessors — the galaxy's organs   */
#include "region.h"      /* region_id() — my constellation                 */
#include "swim.h"        /* swim_rtt_ms() — peer proximity for the page    */
#include "dmn.h"         /* dmn_state_get(), dmn_r3_rounds(), dmn_stats    */
#include "dtr.h"         /* r3_facts_pending(), mind_cmd, mind_last_answer,
                          * r3_round_busy_get/r3_retained_count/r3_merge_epoch,
                          * kernel_infer_count — living-body inspector vitals */
#include "moe.h"         /* moe_infer_last() — last reflex decision (vitals) */
#include "lm_consolidate.h" /* lm_ring_fill()/lm_ring_cap() — engram gauge   */
#include "r3_vocab.h"    /* LM-8 (IX.3/IX.10): word<->id, GET /vocab        */
#include "lm_self.h"     /* LM_SELF_REF / LM_SELF_ENTRY — /self.json       */
#include "pfs_dag.h"     /* pfs_dag_read — lazy self lineage read          */
#include "ark_peer.h"    /* the person's names for devices: /ark/peer/name  */
#include "ark_profile.h" /* ark-profile v1: /manifesto, /profile, consent  */
#include "swarm_stop.h"  /* 0-14 S2 stage 2b: POST /teach obeys the stop   */
#include "modver.h"      /* module-version registry — GET /modules.json    */
#include "interocept.h"  /* interoception: me.s_n / me.s_axis (the mood)    */
#include "gx_sha1.h"     /* §3.7 chat-ws: RFC 6455 handshake (SHA1+base64) */
#include "tool_pick.h"   /* track D, D1: "open the calculator" (a fixed table) */
#include "kernel.h"
#include <tmonitor.h>    /* tm_putstring — the boot-time KAT verdict line   */

#include "galaxy_page.h" /* GENERATED: galaxy_page[] + galaxy_page_len     */

/* the event ring's critical-section (the §4.1 DI/EI exclusion window) now
 * lives with the ring itself in ui_api.c (UI_LOCK/UNLOCK); galaxy.c is a
 * pure reader through the ui_event_* API and holds no lock of its own. */

extern char *getenv(const char *);
extern int   atoi(const char *);

/* the resident-baby chat bridge (arch/common/llm/student_shell.c; plain C ABI,
 * LLM tier — this file never sees a student header). Runs free-form byte-level
 * generation on the RESIDENT student and streams reply bytes back through the
 * callback (one or more chunks). Returns bytes produced (0 if there is no baby
 * to speak — caller streams a gentle placeholder). Step ⑥. */
extern int student_chat_generate(const char *intext, int inlen,
                                 void (*emit_chunk)(void *ctx, const char *bytes, int n),
                                 void *ctx);

/* ── Frontier Mouth CONSULT (arch/common/llm/frontier.c; hosted-only LLM tier).
 * The mind's OPTIONAL socket onto a stronger brain. frontier_consult prepends
 * the R3-fact context block, runs the localhost FM1 round-trip (or degrades),
 * gates the reply through the SAME floor (G-CHAT), and emits ALWAYS-labeled
 * `src:"frontier"` frames via the sink. HOSTED-guarded (galaxy.c is hosted-only,
 * so the bare-metal crown is untouched regardless — the guard is discipline +
 * couples the extern to the tier that actually links frontier.c). Return:
 *   >0 consult spoken (labeled) | 0 no mouth/consent ⇒ degrade to own voice |
 *   <0 conscience refused (refusal already emitted; do NOT degrade). */
#ifdef _TK_HOSTED_LIBC_
extern int  frontier_consult(const char *text, int len,
                             void (*frame)(void *ctx, const char *frame, int n),
                             void *ctx);
extern const char *frontier_degrade_note(void);
extern int  frontier_consent_ok(void);
extern void frontier_consent_grant(void);
#endif

/* the 5-function transport ABI (galaxy_posix.c; C ABI, no T-Kernel types) */
int  galaxy_io_init(int port);
int  galaxy_io_accept(void);
int  galaxy_io_pending(void);
int  galaxy_io_read(int slot, void *buf, int max);
int  galaxy_io_write(int slot, const void *buf, int len);
void galaxy_io_close(int slot);

/* small file-static string helpers (defined below; forward-declared so
 * the routing code above their definitions can use them). */
static INT gx_streq(const char *a, const char *b);
static INT gx_itoa(char *out, INT v);

/* ------------------------------------------------------------------ */
/* enablement (§D1): default ON for hosted; PKERNEL_GALAXY=0 disables.  */
/* port = 7800 + (node_id - 1), or PKERNEL_GALAXY_PORT override.        */
/* ------------------------------------------------------------------ */

volatile UB galaxy_on = 0;          /* set by galaxy_init / cleared if off */
static  int galaxy_port = 0;

/* ------------------------------------------------------------------ */
/* event ring ownership moved to ui_api.c. galaxy.c keeps only the legacy
 * hook name and browser-facing formatting. */
/* ------------------------------------------------------------------ */

UW galaxy_dropped(void)
{
    U4 d = 0;
    ui_event_dropped(&d);
    return (UW)d;
}

/* uptime ms (SYSTIM.lo) — same source as world.c now_ms(). */
static UW gx_now_ms(void)
{
    SYSTIM t; tk_get_otm(&t);
    return (UW)t.lo;
}

void galaxy_emit(UB type, pk_node_t src, pk_node_t dst, UH a, UH b)
{
    if (!galaxy_on) return;
    ui_event_emit(type, src, dst, a, b);
}

/* ------------------------------------------------------------------ */
/* output helpers — snprintf-free putdec, the wo_putdec style (§4.3)    */
/* ------------------------------------------------------------------ */

/* a small per-client out path: galaxy_io_write may short-write; we keep
 * a tiny buffer and drop the client if it backs up (§3.2). */
#define GX_OUTBUF 4096

typedef struct {
    INT  in_use;
    INT  is_sse;          /* held-open SSE event stream                   */
    INT  is_ws;           /* §3.7 held-open WebSocket (chat + events)     */
    U4   sse_cursor;      /* next UI event ring index this client sends   */
    UW   last_ping;       /* ms of last keepalive (SSE comment / WS ping) */
    UW   since;           /* ms it connected, or its SSE stream opened (the oldest gives way) */
    INT  ob_len;          /* pending bytes in ob[]                        */
    char ob[GX_OUTBUF];
} GX_CLIENT;

static GX_CLIENT g_cli[GALAXY_MAX_CLIENTS];

/* ark-profile: ARK_PROFILE is 1188 B — too large for the galaxy task's
 * bounded stack (the hosted-relay stack-overflow lesson). The server is a
 * SINGLE task, so one file-static scratch serves every route's head read. */
static ARK_PROFILE gx_prof;

/* the snapshot the /galaxy.json + /ws "state" payloads assemble from. The
 * web layer no longer reads world/dmn/mind tables directly: ui_snapshot()
 * (ui_api.c) returns this value-typed view and galaxy.c formats it. ~1.9 KB
 * — file-static, NEVER a task-stack local (the hosted-relay stack lesson);
 * the server is a SINGLE task so one scratch serves both builders. */
static UI_SNAPSHOT gx_snap;

/* queue bytes to a client's out-buffer; returns 0 ok, -1 overflow (drop) */
static INT gx_q(INT slot, const char *s, INT n)
{
    GX_CLIENT *c = &g_cli[slot];
    if (c->ob_len + n > GX_OUTBUF) return -1;     /* dead reader -> drop    */
    for (INT i = 0; i < n; i++) c->ob[c->ob_len + i] = s[i];
    c->ob_len += n;
    return 0;
}
static INT gx_qs(INT slot, const char *s)
{
    INT n = 0; while (s[n]) n++;
    return gx_q(slot, s, n);
}
static INT gx_qdec(INT slot, UW v)
{
    char buf[12]; INT i = 11; buf[11] = 0;
    if (v == 0) return gx_qs(slot, "0");
    while (v && i > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    return gx_qs(slot, &buf[i]);
}

/* flush a client's out-buffer to the socket (non-blocking, short-write
 * tolerant). Returns 0 ok / -1 closed-or-dropped. */
static INT gx_flush(INT slot)
{
    GX_CLIENT *c = &g_cli[slot];
    while (c->ob_len > 0) {
        INT w = galaxy_io_write(slot, c->ob, c->ob_len);
        if (w < 0) return -1;                     /* peer closed            */
        if (w == 0) break;                        /* EWOULDBLOCK: try later */
        if (w < c->ob_len)
            for (INT i = 0; i < c->ob_len - w; i++) c->ob[i] = c->ob[i + w];
        c->ob_len -= w;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* /galaxy.json — snapshot from dnode_table + world accessors (§3.4)    */
/* assembled with NO second node table (auditor grep).                 */
/* ------------------------------------------------------------------ */

static UB gx_my_id(void)
{
    return (UB)ui_node_id();
}

/* one UTF-8 character at s (n bytes left, n > 0): its length 1..4, 0 = s[0] does not begin a
 * valid one (RFC 3629), -1 = valid so far but cut by the end. */
static INT gx_utf8_len(const char *s, INT n)
{
    const unsigned char *p = (const unsigned char *)s;
    unsigned char c = p[0], lo = 0x80, hi = 0xBF;     /* the range of the second byte */
    if (c < 0x80) return 1;
    if (c < 0xC2 || c > 0xF4) return 0;
    INT len = c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    if (c == 0xE0) lo = 0xA0; else if (c == 0xED) hi = 0x9F;
    else if (c == 0xF0) lo = 0x90; else if (c == 0xF4) hi = 0x8F;
    for (INT i = 1; i < len; i++, lo = 0x80, hi = 0xBF) {
        if (i >= n) return -1;
        if (p[i] < lo || p[i] > hi) return 0;
    }
    return len;
}

/* emit a JSON-escaped string body (no surrounding quotes). Bounds: the
 * caller passes a length; control chars and "/\\ are escaped. Used for the
 * star-name (handle) + the human chapter's name/msg. The bytes are emitted
 * AS DECLARED — never verified (§3.3). */
static void gx_json_str(INT slot, const char *s, INT n)
{
    for (INT i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { char e[2] = {'\\', (char)c}; gx_q(slot, e, 2); }
        else if (c == '\n') gx_qs(slot, "\\n");
        else if (c == '\r') gx_qs(slot, "\\r");
        else if (c == '\t') gx_qs(slot, "\\t");
        else if (c < 0x20)  gx_qs(slot, " ");           /* drop other ctrl   */
        else { char e[1] = { (char)c }; gx_q(slot, e, 1); }
    }
}

/* emit the star handle (already truncated to ARK_HANDLE_MAX + NUL-terminated
 * by ui_snapshot) as a JSON-escaped string body. Empty -> nothing. */
static void gx_emit_star(INT slot, const char *star)
{
    INT n = 0; while (star[n]) n++;
    if (n > 0) gx_json_str(slot, star, n);
}

static void gx_build_galaxy_json(INT slot)
{
    /* the web layer reads NO world/dmn/mind table directly: the substrate
     * hands back a value-typed snapshot (ui_api.c) and we only format it. */
    ui_snapshot(&gx_snap);

    gx_qs(slot, "{\"me\":{\"id\":");           gx_qdec(slot, (UW)gx_snap.me_id);
    /* ark-profile §7.4: your star gains its name — the head profile's
     * handle iff the person chose to be named (handle_len>0); a consent-
     * only profile keeps the node label (empty star). */
    gx_qs(slot, ",\"star\":\"");
    gx_emit_star(slot, gx_snap.star);
    gx_qs(slot, "\"");
    gx_qs(slot, ",\"device\":");               gx_qdec(slot, (UW)gx_snap.device);
    gx_qs(slot, ",\"region\":");               gx_qdec(slot, (UW)gx_snap.region);
    gx_qs(slot, ",\"dmn\":");                  gx_qdec(slot, (UW)gx_snap.dmn);
    gx_qs(slot, ",\"pending\":");              gx_qdec(slot, (UW)gx_snap.pending);
    gx_qs(slot, ",\"rounds\":");               gx_qdec(slot, (UW)gx_snap.rounds);
    gx_qs(slot, ",\"pressure\":");             gx_qdec(slot, (UW)gx_snap.pressure);
    gx_qs(slot, ",\"threat\":");               gx_qdec(slot, (UW)gx_snap.threat);
    /* interoception.md §3.3: the REAL unified stress S_n (0..255) + dominant
     * axis. The browser drives the me-star hue/agitation from THIS, unifying
     * its old client-side pressure+threat estimate into one kernel-computed
     * mood. HONEST-GLOW: O(1) live read; on a frozen snapshot S_n flats -> calm. */
    gx_qs(slot, ",\"s_n\":");                  gx_qdec(slot, (UW)gx_snap.s_n);
    gx_qs(slot, ",\"s_axis\":");               gx_qdec(slot, (UW)gx_snap.s_axis);

    /* living-body inspector (living-body-inspector.md): the organism's REAL
     * vitals, all O(1) scalar reads — the browser differences successive
     * snaps for rates (idle_runs/min, infer/s). NO new buffer, NO rw[] L2
     * copy on the task stack; HONEST-GLOW: every byte is a live read. */
    gx_qs(slot, ",\"training\":");             gx_qdec(slot, (UW)gx_snap.training);
    gx_qs(slot, ",\"facts_learned\":");        gx_qdec(slot, (UW)gx_snap.facts_learned);
    gx_qs(slot, ",\"epoch\":");                gx_qdec(slot, (UW)gx_snap.epoch);
    gx_qs(slot, ",\"idle_runs\":");            gx_qdec(slot, (UW)gx_snap.idle_runs);
    gx_qs(slot, ",\"engram_fill\":");          gx_qdec(slot, (UW)gx_snap.engram_fill);
    gx_qs(slot, ",\"engram_cap\":");           gx_qdec(slot, (UW)gx_snap.engram_cap);
    gx_qs(slot, ",\"infer_count\":");          gx_qdec(slot, (UW)gx_snap.infer_count);
    /* the reflex brain's last decision — class + max-softmax confidence. */
    gx_qs(slot, ",\"last_class\":");           gx_qdec(slot, (UW)gx_snap.last_class);
    gx_qs(slot, ",\"last_conf\":");            gx_qdec(slot, (UW)gx_snap.last_conf);
    /* lineage = the self DAG sequence number (hash-chained, survives death);
     * 0 when no self entry yet. */
    gx_qs(slot, ",\"lineage\":");              gx_qdec(slot, (UW)gx_snap.lineage);
    gx_qs(slot, "},\"peers\":[");

    for (U4 i = 0; i < gx_snap.peer_count; i++) {
        UI_PEER *p = &gx_snap.peers[i];
        if (i) gx_qs(slot, ",");
        gx_qs(slot, "{\"id\":");        gx_qdec(slot, (UW)p->id);
        gx_qs(slot, ",\"state\":");     gx_qdec(slot, (UW)p->state);
        gx_qs(slot, ",\"region\":");    gx_qdec(slot, (UW)p->region);
        gx_qs(slot, ",\"fresh\":");     gx_qdec(slot, (UW)p->fresh_ms);
        gx_qs(slot, ",\"pressure\":");  gx_qdec(slot, (UW)p->pressure);
        gx_qs(slot, ",\"threat\":");    gx_qdec(slot, (UW)p->threat);
        gx_qs(slot, ",\"atrisk\":");    gx_qdec(slot, (UW)p->atrisk);
        gx_qs(slot, ",\"device\":");    gx_qdec(slot, (UW)p->device);
        /* rtt: the page's spatial-distance signal (interoception.md §3.3 —
         * S_n replaces this as the layout input once slice 1 ships; until
         * then the SWIM RTT EWMA is the honest proximity proxy). 0 = no
         * measurement yet; the page treats 0 as "far, unknown". */
        gx_qs(slot, ",\"rtt\":");       gx_qdec(slot, (UW)p->rtt_ms);
        gx_qs(slot, "}");
        /* 64 peers do not fit in one out-buffer (from about 38 the end was lost) */
        if (g_cli[slot].ob_len > GX_OUTBUF - 256) gx_flush(slot);
    }
    gx_qs(slot, "],\"dropped\":");  gx_qdec(slot, (UW)gx_snap.dropped);
    gx_qs(slot, "}");
}

/* ------------------------------------------------------------------ */
/* /self.json — lazy Self-lineage read (§D6, S10). v1 reports the HEAD   */
/* "self/lin" entry (the newest version) via pfs_dag_read; older         */
/* versions need a per-seq reader not yet public (flagged in the report).*/
/* ------------------------------------------------------------------ */

static void gx_hex8(INT slot, const U1 *b)
{
    static const char hx[] = "0123456789abcdef";
    char out[9];
    for (INT i = 0; i < 4; i++) {
        out[i*2]   = hx[(b[i] >> 4) & 0xF];
        out[i*2+1] = hx[b[i] & 0xF];
    }
    out[8] = 0;
    gx_qs(slot, out);
}

/* full 32-byte id as 64 lowercase hex (the content-id, X-Manifesto-Id +
 * /profile.json id). */
static void gx_hex_id(INT slot, const U1 *b)
{
    static const char hx[] = "0123456789abcdef";
    char out[2 * PFS_ID_LEN + 1];
    for (INT i = 0; i < PFS_ID_LEN; i++) {
        out[i*2]   = hx[(b[i] >> 4) & 0xF];
        out[i*2+1] = hx[b[i] & 0xF];
    }
    out[2 * PFS_ID_LEN] = 0;
    gx_qs(slot, out);
}

/* parse 64 hex chars at p into id (PFS_ID_LEN bytes). returns 1 ok. */
static INT gx_parse_hex_id(const char *p, INT n, U1 id[PFS_ID_LEN])
{
    if (n < 2 * PFS_ID_LEN) return 0;
    for (INT i = 0; i < PFS_ID_LEN; i++) {
        INT hi = -1, lo = -1;
        char a = p[i*2], b = p[i*2+1];
        if (a >= '0' && a <= '9') hi = a - '0';
        else if (a >= 'a' && a <= 'f') hi = a - 'a' + 10;
        else if (a >= 'A' && a <= 'F') hi = a - 'A' + 10;
        if (b >= '0' && b <= '9') lo = b - '0';
        else if (b >= 'a' && b <= 'f') lo = b - 'a' + 10;
        else if (b >= 'A' && b <= 'F') lo = b - 'A' + 10;
        if (hi < 0 || lo < 0) return 0;
        id[i] = (U1)((hi << 4) | lo);
    }
    return 1;
}

static void gx_build_self_json(INT slot)
{
    LM_SELF_ENTRY e;
    INT r = pfs_dag_read((const UB *)LM_SELF_REF, LM_SELF_REF_LEN,
                         &e, (UW)sizeof(e));
    /* dual-width: accept a v1 (116 B) or v2 (148 B) head. */
    if ((r != (INT)sizeof(e) && r != LM_SELF_ENTRY_V1_SIZE) || e.magic == 0) {
        gx_qs(slot, "{\"present\":false}");
        return;
    }
    gx_qs(slot, "{\"present\":true,\"self_id\":"); gx_qdec(slot, (UW)e.self_id);
    gx_qs(slot, ",\"seq\":");                      gx_qdec(slot, (UW)e.seq);
    gx_qs(slot, ",\"hash\":\"");                   gx_hex8(slot, e.eng_digest);
    gx_qs(slot, "\",\"prev\":\"");                 gx_hex8(slot, e.prev_entry);
    /* ark-profile §7.2/§7.4: the human chapter. human_ref hex is present
     * only on a v2 entry; the human{} object renders iff the person chose
     * to be named (handle_len>0). A consent-only profile -> 「名もなき同意」
     * (human:{named:false}). The standing footnote (改竄検出可・偽造不可で
     * はない) lives in the page, exactly as galaxy.md §5 carries it. */
    gx_qs(slot, "\",\"version\":");                gx_qdec(slot, (UW)e.version);
    if (r == (INT)sizeof(e)) {
        gx_qs(slot, ",\"human_ref\":\"");          gx_hex_id(slot, e.human_ref);
        gx_qs(slot, "\"");
    }
    if (ark_profile_head(&gx_prof) && gx_prof.consent_ack) {
        gx_qs(slot, ",\"human\":{\"prof_seq\":"); gx_qdec(slot, (UW)gx_prof.seq);
        gx_qs(slot, ",\"named\":");
        gx_qs(slot, gx_prof.handle_len > 0 ? "true" : "false");
        if (gx_prof.handle_len > 0) {
            gx_qs(slot, ",\"handle\":\"");
            gx_json_str(slot, gx_prof.handle,
                        gx_prof.handle_len > ARK_HANDLE_MAX ? ARK_HANDLE_MAX : gx_prof.handle_len);
            gx_qs(slot, "\"");
        }
        if (gx_prof.name_len > 0) {
            gx_qs(slot, ",\"name\":\"");
            gx_json_str(slot, gx_prof.name,
                        gx_prof.name_len > ARK_NAME_MAX ? ARK_NAME_MAX : gx_prof.name_len);
            gx_qs(slot, "\"");
        }
        if (gx_prof.msg_len > 0) {
            INT mn = (INT)gx_prof.msg_len; if (mn > ARK_MSG_MAX) mn = ARK_MSG_MAX;
            gx_qs(slot, ",\"msg\":\"");
            gx_json_str(slot, gx_prof.msg, mn);
            gx_qs(slot, "\"");
        }
        gx_qs(slot, "}");
    }
    gx_qs(slot, "}");
}

/* ------------------------------------------------------------------ */
/* SSE event serialization (§3.6 / §4.3) — JSON only at the edge        */
/* ------------------------------------------------------------------ */

static const char *gx_type_name(UB t)
{
    switch (t) {
    case EV_SWIM:        return "swim";
    case EV_DMN_WAKE:    return "dmn_wake";
    case EV_DMN_IDLE:    return "dmn_idle";
    case EV_CONSOLIDATE: return "consolidate";
    case EV_TEACH:       return "teach";
    case EV_ASK:         return "ask";
    case EV_DRPC_IN:     return "drpc_in";
    case EV_DRPC_OUT:    return "drpc_out";
    case EV_MOE:         return "moe";
    case EV_DKVA:        return "dkva";
    case EV_KDDS:        return "kdds";
    case EV_PMESH_TX:    return "pmesh_tx";
    case EV_PMESH_RX:    return "pmesh_rx";
    case EV_SUMMARY:     return "summary";
    case EV_REMOTE_TEACH:return "remote_teach";
    case EV_MERGE:       return "merge";
    case EV_WONDER:      return "wonder";   /* LM-14 curiosity (galaxy.md)  */
    case EV_REFUSE:      return "refuse";   /* 良心 conscience (conscience.md) */
    default:             return "ev";
    }
}

static void gx_sse_event(INT slot, const UI_EVENT *e)
{
    gx_qs(slot, "data:{\"type\":\"");  gx_qs(slot, gx_type_name(e->type));
    gx_qs(slot, "\",\"ms\":");         gx_qdec(slot, e->ms);
    if (e->src != GALAXY_NODE_NONE) { gx_qs(slot, ",\"src\":"); gx_qdec(slot, (UW)e->src); }
    if (e->dst != GALAXY_NODE_NONE) { gx_qs(slot, ",\"dst\":"); gx_qdec(slot, (UW)e->dst); }
    gx_qs(slot, ",\"a\":");            gx_qdec(slot, (UW)e->a);
    gx_qs(slot, ",\"b\":");            gx_qdec(slot, (UW)e->b);
    gx_qs(slot, "}\n\n");
}

/* ------------------------------------------------------------------ */
/* §3.7 WebSocket transport (RFC 6455) — a held-open chat+event stream  */
/* layered on the SAME 5-function galaxy_io_* byte ABI as everything     */
/* else. The SSE path (/events) stays fully working as the fallback;    */
/* /ws is the additive chat channel the page upgrades to when it can.    */
/*                                                                       */
/* CONTRACT (both the browser implementer and this file honor it         */
/* verbatim — the contract field; interoperability depends on it):       */
/*   handshake : GET /ws  with Upgrade: websocket + Sec-WebSocket-Key.   */
/*               server -> 101 + Sec-WebSocket-Accept =                  */
/*               base64(SHA1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))*/
/*   server->client (TEXT, unmasked) JSON objects, each its own frame:   */
/*     - on open, ONE  {"type":"state", ...galaxy.json fields... }       */
/*     - then each ring event:  {"type":"<name>","ms":..,"src"?:,"dst"?:,*/
/*       "a":..,"b":..}  (the SSE event body, verbatim shape) — the       */
/*       backdrop keeps streaming throughout a chat.                     */
/*     - a chat reply STREAM: zero or more {"type":"tok","text":"<chunk>"}*/
/*       frames (as the resident baby generates), then exactly one        */
/*       {"type":"done"}.  text is JSON-escaped UTF-8 (an invalid byte is */
/*       sent as U+FFFD: a TEXT frame that is not UTF-8 ends the          */
/*       connection, RFC 6455 8.1).                                       */
/*     - or, for a message that asks for a tool (tool_pick.c, a fixed    */
/*       table; the student is not asked and did not choose), one         */
/*       {"type":"tool","kind":"calc"|"note"|"timer","sec":N} then done.*/
/*   client->server (TEXT, MASKED per RFC 6455) JSON objects:            */
/*     - {"t":"chat","text":"<free-text message>"}  -> the resident       */
/*       student speaks (its OWN byte-level generation; pure-A, the       */
/*       SmolLM2 teacher is sleep-time only). FREE conversation — NO       */
/*       word->word verbs, NO vocab/OOV, NO consent gate on the chat box.*/
/*       (Step ⑥; the old {t:"say"}/{t:"teach"} toy verbs were removed.) */
/*   control: server answers PING with PONG; CLOSE -> echo + drop.       */
/* All client text is bounded; an oversize/over-fragmented frame drops    */
/* the client (never wedges the task). Masked frames are required from    */
/* the client (an unmasked client frame is a protocol error -> drop).    */
/* ------------------------------------------------------------------ */

#define WS_GUID  "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

/* WS opcodes */
#define WS_OP_CONT   0x0
#define WS_OP_TEXT   0x1
#define WS_OP_BIN    0x2
#define WS_OP_CLOSE  0x8
#define WS_OP_PING   0x9
#define WS_OP_PONG   0xA

/* one file-static staging buffer for building a server frame's JSON
 * payload (the server is a SINGLE task — the hosted-relay stack lesson:
 * never a task-stack buffer). 2 KB easily holds the state snapshot for
 * GALAXY_MAX_CLIENTS-bounded peer counts and any event/reply line. */
#define WS_STAGE_MAX 2048
static char  gx_ws_stage[WS_STAGE_MAX];
static INT   gx_ws_stagen;

static void ws_reset(void) { gx_ws_stagen = 0; }
static void ws_putc(char c) { if (gx_ws_stagen < WS_STAGE_MAX) gx_ws_stage[gx_ws_stagen++] = c; }
static void ws_s(const char *s) { while (*s) ws_putc(*s++); }
static void ws_dec(UW v)
{
    char buf[12]; INT i = 11; buf[11] = 0;
    if (v == 0) { ws_putc('0'); return; }
    while (v && i > 0) { buf[--i] = (char)('0' + v % 10); v /= 10; }
    ws_s(&buf[i]);
}
/* U+FFFD for a byte that is no UTF-8: the browser must close the connection on a
 * TEXT frame that is not valid UTF-8 (RFC 6455 8.1). */
static void ws_bad(void) { ws_s("\xEF\xBF\xBD"); }

/* JSON-escape a run of raw BYTES (length n) into the stage: the baby emits arbitrary
 * bytes, and an old profile may hold a handle cut inside a character. Control bytes
 * < 0x20 (other than the named ones) are shown as a space so they can't break the
 * frame. With `more` a character cut by the end is left for the next run. Returns
 * the bytes taken (n, or up to 3 less). */
static INT ws_strn(const char *s, INT n, INT more)
{
    INT i = 0;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
#ifdef GX_NC_RAW_UTF8               /* falsifier: the bytes as they are -> T4 red */
        INT len = 1; (void)more;
#else
        INT len = gx_utf8_len(s + i, n - i);
#endif
        if (len < 0 && more) break;
        if (len <= 0) { ws_bad(); i++; continue; }
        if (c == '"' || c == '\\') { ws_putc('\\'); ws_putc((char)c); }
        else if (c == '\n') ws_s("\\n");
        else if (c == '\r') ws_s("\\r");
        else if (c == '\t') ws_s("\\t");
        else if (c < 0x20)  ws_putc(' ');
        else for (INT k = 0; k < len; k++) ws_putc(s[i + k]);
        i += len;
    }
    return i;
}

/* frame the staged payload as ONE server TEXT frame (FIN=1, unmasked) and
 * queue it. Server frames are NEVER masked (RFC 6455 §5.1). Payload <=
 * WS_STAGE_MAX so the 2-byte (or 4-byte) length header suffices. Returns
 * 0 ok / -1 outbuf overflow (caller drops the client). */
static INT gx_ws_send_stage(INT slot)
{
    INT n = gx_ws_stagen;
    char hdr[4]; INT hn = 0;
    hdr[hn++] = (char)(0x80 | WS_OP_TEXT);          /* FIN + text           */
    if (n < 126) {
        hdr[hn++] = (char)n;                         /* 7-bit length         */
    } else {
        hdr[hn++] = (char)126;                       /* 16-bit length follows*/
        hdr[hn++] = (char)((n >> 8) & 0xFF);
        hdr[hn++] = (char)(n & 0xFF);
    }
    /* all or nothing: a header without its payload would break the stream */
    if (g_cli[slot].ob_len + hn + n > GX_OUTBUF) return -1;
    gx_q(slot, hdr, hn);
    return gx_q(slot, gx_ws_stage, n);
}

/* queue a tiny control frame (close/pong) with an optional payload that is
 * already small (<125). Server control frames are unmasked. */
static INT gx_ws_send_ctrl(INT slot, UB opcode, const char *payload, INT n)
{
    char hdr[2];
    hdr[0] = (char)(0x80 | opcode);
    hdr[1] = (char)n;                                /* control payload <125 */
    if (g_cli[slot].ob_len + 2 + n > GX_OUTBUF) return -1;   /* all or nothing */
    gx_q(slot, hdr, 2);
    if (n > 0) return gx_q(slot, payload, n);
    return 0;
}

/* build the {"type":"state",...} snapshot into the stage. Same field set
 * as /galaxy.json's me{} + peers[] (NO second node table — reuses the same
 * dnode_table + world accessors), tagged so the page routes it like an
 * event. */
static void gx_ws_build_state(void)
{
    /* same value-typed snapshot as /galaxy.json (no direct table reads); the
     * WS "state" payload is a SUBSET of the fields the page routes like an
     * event. */
    ui_snapshot(&gx_snap);

    ws_reset();
    ws_s("{\"type\":\"state\",\"me\":{\"id\":"); ws_dec((UW)gx_snap.me_id);
    ws_s(",\"star\":\"");
    { INT sn = 0; while (gx_snap.star[sn]) sn++; (void)ws_strn(gx_snap.star, sn, 0); }
    ws_s("\",\"device\":");  ws_dec((UW)gx_snap.device);
    ws_s(",\"region\":");    ws_dec((UW)gx_snap.region);
    ws_s(",\"dmn\":");       ws_dec((UW)gx_snap.dmn);
    ws_s(",\"pending\":");   ws_dec((UW)gx_snap.pending);
    ws_s(",\"rounds\":");    ws_dec((UW)gx_snap.rounds);
    ws_s(",\"pressure\":");  ws_dec((UW)gx_snap.pressure);
    ws_s(",\"threat\":");    ws_dec((UW)gx_snap.threat);
    ws_s(",\"s_n\":");       ws_dec((UW)gx_snap.s_n);          /* interoception §3.3 */
    ws_s(",\"s_axis\":");    ws_dec((UW)gx_snap.s_axis);
    ws_s("},\"peers\":[");
    INT first = 1;
    for (U4 i = 0; i < gx_snap.peer_count; i++) {
        UI_PEER *p = &gx_snap.peers[i];
        if (gx_ws_stagen > WS_STAGE_MAX - 160) break;  /* stay bounded       */
        if (!first) ws_s(",");
        first = 0;
        ws_s("{\"id\":");        ws_dec((UW)p->id);
        ws_s(",\"state\":");     ws_dec((UW)p->state);
        ws_s(",\"region\":");    ws_dec((UW)p->region);
        ws_s(",\"pressure\":");  ws_dec((UW)p->pressure);
        ws_s(",\"threat\":");    ws_dec((UW)p->threat);
        ws_s(",\"rtt\":");       ws_dec((UW)p->rtt_ms);
        ws_s("}");
    }
    ws_s("],\"dropped\":"); ws_dec((UW)gx_snap.dropped);
    ws_s("}");
}

/* build a single ring event into the stage (the SSE body shape, verbatim).*/
static void gx_ws_build_event(const UI_EVENT *e)
{
    ws_reset();
    ws_s("{\"type\":\""); ws_s(gx_type_name(e->type));
    ws_s("\",\"ms\":");   ws_dec(e->ms);
    if (e->src != GALAXY_NODE_NONE) { ws_s(",\"src\":"); ws_dec((UW)e->src); }
    if (e->dst != GALAXY_NODE_NONE) { ws_s(",\"dst\":"); ws_dec((UW)e->dst); }
    ws_s(",\"a\":"); ws_dec((UW)e->a);
    ws_s(",\"b\":"); ws_dec((UW)e->b);
    ws_s("}");
}

/* ------------------------------------------------------------------ */
/* GET /log.txt — the recent event history as plain text, one event    */
/* per line, so a node owner can one-tap copy it for diagnosis. This is */
/* a LAZY read of the SAME event ring the SSE stream drains (NO second  */
/* ring, NO recording when nobody asks — the §4.1 honesty stance): the  */
/* line format is "<ms>ms <type> src=<n> dst=<n> a=<n> b=<n>". Scope is  */
/* EVENTS ONLY (galaxy_emit's organism events); raw kernel console lines */
/* are NOT captured — tm_putstring is a per-char T-Kernel-core path with */
/* no cheap whole-line chokepoint, and hooking it would be a cross-      */
/* cutting core edit the bare-metal targets don't want. Stated honestly  */
/* in the served header and the docs.                                   */
/* ------------------------------------------------------------------ */

/* one ring event -> one text line into the out-buffer. Same field set as
 * gx_sse_event, but human-readable. NONE node ids are omitted. */
static void gx_log_line(INT slot, const UI_EVENT *e)
{
    gx_qdec(slot, e->ms);              gx_qs(slot, "ms ");
    gx_qs(slot, gx_type_name(e->type));
    if (e->src != GALAXY_NODE_NONE) { gx_qs(slot, " src="); gx_qdec(slot, (UW)e->src); }
    if (e->dst != GALAXY_NODE_NONE) { gx_qs(slot, " dst="); gx_qdec(slot, (UW)e->dst); }
    gx_qs(slot, " a=");               gx_qdec(slot, (UW)e->a);
    gx_qs(slot, " b=");               gx_qdec(slot, (UW)e->b);
    gx_qs(slot, "\n");
}

/* stream the whole ring (oldest-surviving .. newest) as text/plain. The
 * body can exceed GX_OUTBUF (256 events), so flush as it fills — the same
 * best-effort streaming /galaxy.html and /manifesto use. A snapshot of
 * the UI event head is taken once so a concurrent producer can't make us walk past
 * the end; events that arrive mid-stream simply show up on the next copy. */
static void gx_serve_log(INT slot)
{
    U4 tail = 0, head = 0, dropped = 0, cap = 0;
    ui_event_bounds(&tail, &head, &dropped, &cap);
    U4 cursor = tail;
    U4 count = head - tail;

    gx_qs(slot, "HTTP/1.0 200 OK\r\nContent-Type: text/plain; charset=utf-8"
                "\r\nConnection: close\r\n\r\n");
    gx_qs(slot, "# p-kernel galaxy log (events only) node=");
    gx_qdec(slot, (UW)gx_my_id());
    gx_qs(slot, " events=");      gx_qdec(slot, (UW)count);
    gx_qs(slot, " dropped=");     gx_qdec(slot, (UW)dropped);
    gx_qs(slot, "\n");
    gx_flush(slot);

    while (cursor < head) {
        UI_EVENT ev;
        unsigned got = 0, lost = 0;
        if (ui_event_read(&cursor, &ev, 1, &got, &lost) < 0 || got == 0) break;
        gx_log_line(slot, &ev);
        if (g_cli[slot].ob_len > GX_OUTBUF - 128) {
            if (gx_flush(slot) < 0) return;
        }
    }
    gx_flush(slot);
}

static U4 gx_event_now_cursor(void)
{
    U4 head = 0;
    ui_event_bounds(0, &head, 0, 0);
    return head;
}

static INT gx_next_event(U4 *cursor, UI_EVENT *ev, U4 *retry)
{
    unsigned got = 0, lost = 0;
    U4 before = *cursor;
    U4 next = before;
    if (ui_event_read(&next, ev, 1, &got, &lost) < 0) return -1;
    if (retry) *retry = lost ? before + (U4)lost : before;
    *cursor = next;
    return got ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* HTTP request parsing (§3.6) — first line + Content-Length only       */
/* ------------------------------------------------------------------ */

/* request-line guard + headers + body. The one large POST here is /profile
 * (ark-profile.md §7.2): handle+name+1 KB msg, and URL-encoded every byte of a
 * kana or a Cyrillic letter is 3 (a 2 KB limit refused 230 kana). The rest of
 * GX_REQ_MAX is for the request line + headers. /teach and /ask stay bounded at
 * GX_POST_SMALL (256). */
#define GX_POST_SMALL  256     /* /teach, /ask body cap                   */
#define GX_POST_PROF   (3 * (ARK_HANDLE_MAX + ARK_NAME_MAX + ARK_MSG_MAX) + 128) /* /profile body cap: the fields full + ack, mid, names */
#define GX_REQ_MAX     (GX_POST_PROF + 2048)
#define GX_REQ_MS      20000   /* a whole request must be here by then       */

typedef struct {
    INT  is_post;
    char path[64];
    char query[64];     /* raw query string after '?' (i18n: lang=xx)     */
    char accept_lang[64];/* Accept-Language header value (i18n auto-detect)*/
    INT  clen;
    const char *body;   /* into the read buffer (POST form)               */
    INT  body_len;
} GX_REQ;

/* very small, fixed parser (the relay's "from scratch" discipline). */
static INT gx_parse(const char *buf, INT len, GX_REQ *q)
{
    q->is_post = 0; q->clen = 0; q->body = 0; q->body_len = 0; q->path[0] = 0;
    q->query[0] = 0; q->accept_lang[0] = 0;

    INT i = 0;
    /* method */
    if (len >= 4 && buf[0]=='G' && buf[1]=='E' && buf[2]=='T' && buf[3]==' ') {
        i = 4;
    } else if (len >= 5 && buf[0]=='P' && buf[1]=='O' && buf[2]=='S' &&
               buf[3]=='T' && buf[4]==' ') {
        q->is_post = 1; i = 5;
    } else {
        return -1;                              /* unsupported method      */
    }
    /* path up to space; split off the query string at '?' (i18n lang=xx). */
    INT p = 0, inq = 0, qp = 0;
    while (i < len && buf[i] != ' ' && buf[i] != '\r' && buf[i] != '\n') {
        if (!inq && buf[i] == '?') { inq = 1; i++; continue; }
        if (inq) { if (qp < (INT)sizeof(q->query) - 1) q->query[qp++] = buf[i]; }
        else     { if (p  < (INT)sizeof(q->path)  - 1) q->path[p++]   = buf[i]; }
        i++;
    }
    q->path[p] = 0; q->query[qp] = 0;
    if (i >= len) return -1;

    /* find header end (\r\n\r\n) and scan for Content-Length on POST. */
    INT hdr_end = -1;
    for (INT j = 0; j + 3 < len; j++) {
        if (buf[j]=='\r' && buf[j+1]=='\n' && buf[j+2]=='\r' && buf[j+3]=='\n') {
            hdr_end = j + 4; break;
        }
    }

    /* i18n: capture Accept-Language (case-insensitive header name) so GET
     * /manifesto with no ?lang= can auto-default to the browser language. We
     * store the raw value; the route runs a minimal q-less prefix matcher. */
    for (INT j = 0; j + 16 < len; j++) {
        if (j != 0 && !(buf[j-1]=='\n')) continue;   /* header line start */
        const char *k = "accept-language:";
        INT m = 0;
        for (; k[m]; m++) {
            char ch = buf[j+m];
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
            if (ch != k[m]) break;
        }
        if (k[m] == 0) {
            INT z = j + m;
            while (z < len && (buf[z]==' ' || buf[z]=='\t')) z++;
            INT a = 0;
            while (z < len && buf[z] != '\r' && buf[z] != '\n'
                   && a < (INT)sizeof(q->accept_lang) - 1)
                q->accept_lang[a++] = buf[z++];
            q->accept_lang[a] = 0;
            break;
        }
    }
    if (q->is_post) {
        for (INT j = 0; j + 15 < len; j++) {
            /* case-insensitive "Content-Length:" */
            const char *k = "content-length:";
            INT m = 0;
            for (; k[m]; m++) {
                char ch = buf[j+m];
                if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
                if (ch != k[m]) break;
            }
            if (k[m] == 0) {
                INT z = j + m;
                while (z < len && (buf[z]==' ' || buf[z]=='\t')) z++;
                INT v = 0;
                while (z < len && buf[z] >= '0' && buf[z] <= '9') {
                    v = v*10 + (buf[z]-'0'); z++;
                }
                q->clen = v;
                break;
            }
        }
        if (hdr_end >= 0) {
            q->body = buf + hdr_end;
            q->body_len = len - hdr_end;
        }
    }
    return 0;
}

/* parse k=<int>[&v=<int>] from a POST form body. returns 1 ok. LM-8: the
 * teach/ask routes now use gx_form_field + r3_vocab (WORDS); kept for the
 * numeric-id path / future callers. */
__attribute__((unused))
static INT gx_form_kv(const char *b, INT n, INT *k, INT *v)
{
    *k = -1; *v = -1;
    for (INT i = 0; i + 1 < n; i++) {
        if (b[i] == 'k' && b[i+1] == '=') {
            INT j = i + 2, x = 0, got = 0;
            while (j < n && b[j] >= '0' && b[j] <= '9') { x = x*10 + (b[j]-'0'); j++; got = 1; }
            if (got) *k = x;
        } else if (b[i] == 'v' && b[i+1] == '=') {
            INT j = i + 2, x = 0, got = 0;
            while (j < n && b[j] >= '0' && b[j] <= '9') { x = x*10 + (b[j]-'0'); j++; got = 1; }
            if (got) *v = x;
        }
    }
    return (*k >= 0);
}

/* one hex nibble or -1 */
static INT gx_hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Extract a URL-encoded form field `name=value` from a &-delimited body
 * into out (NUL-terminated, bounded by outmax-1; a longer one is cut between
 * characters, never inside one). Returns the decoded length, or -1 if the
 * field is absent. '+' -> space, %XX -> byte. The profile fields
 * (handle/name/msg) are stored AS DECODED — never verified
 * (ark-profile.md §3.3: 誰もそれを検証しません). */
static INT gx_form_field(const char *b, INT n, const char *name,
                         char *out, INT outmax)
{
    INT nl = 0; while (name[nl]) nl++;
    for (INT i = 0; i < n; i++) {
        /* field starts at i if (i==0 or b[i-1]=='&') and matches name '=' */
        if (i != 0 && b[i-1] != '&') continue;
        INT m = 0;
        while (m < nl && i + m < n && b[i+m] == name[m]) m++;
        if (m != nl || i + m >= n || b[i+m] != '=') continue;
        INT j = i + m + 1, o = 0;
        while (j < n && b[j] != '&' && o < outmax - 1) {
            char c = b[j];
            if (c == '+') { out[o++] = ' '; j++; }
            else if (c == '%' && j + 2 < n) {
                INT hi = gx_hexv(b[j+1]), lo = gx_hexv(b[j+2]);
                if (hi >= 0 && lo >= 0) { out[o++] = (char)((hi<<4)|lo); j += 3; }
                else { out[o++] = c; j++; }
            } else { out[o++] = c; j++; }
        }
        if (j < n && b[j] != '&')                     /* cut by outmax */
            for (INT k = o > 3 ? o - 3 : 0; k < o; k++)
                if (gx_utf8_len(out + k, o - k) < 0) { o = k; break; }
        out[o] = 0;
        return o;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* i18n language resolution (ark-profile.md §7.5)                       */
/* ------------------------------------------------------------------ */

/* copy a token (up to a delimiter / NUL) into out, NUL-terminated. */
static void gx_copy_tok(const char *s, INT n, char *out, INT outmax)
{
    INT o = 0;
    for (INT i = 0; i < n && s[i] && o < outmax - 1; i++) {
        char c = s[i];
        if (c == ',' || c == ';' || c == ' ' || c == '&' || c == '\r' || c == '\n') break;
        out[o++] = c;
    }
    out[o] = 0;
}

/* a language tag -> table index, or -1. Browsers name Chinese by region (zh-CN, zh-TW),
 * the table by script (zh-Hans, zh-Hant); a bare "zh" stays unmapped (§7.5). The page's
 * bestLang does the same. */
static INT gx_lang_find(const char *tag)
{
    static const struct { const char *sub, *code; } zh[] = {
        { "hans", "zh-Hans" }, { "hant", "zh-Hant" }, { "cn", "zh-Hans" }, { "sg", "zh-Hans" },
        { "tw", "zh-Hant" }, { "hk", "zh-Hant" }, { "mo", "zh-Hant" } };
    char t[24]; INT n = 0;
    for (; tag[n] && n < (INT)sizeof t - 1; n++)
        t[n] = tag[n] >= 'A' && tag[n] <= 'Z' ? (char)(tag[n] + 32) : tag[n] == '_' ? '-' : tag[n];
    t[n] = 0;
    if (t[0] == 'z' && t[1] == 'h' && t[2] == '-')
        for (UW k = 0; k < sizeof zh / sizeof zh[0]; k++)      /* the script subtag first */
            for (INT i = 2; t[i]; i++) {
                if (t[i] != '-') continue;
                INT m = 0; while (zh[k].sub[m] && t[i + 1 + m] == zh[k].sub[m]) m++;
                if (!zh[k].sub[m] && (t[i + 1 + m] == 0 || t[i + 1 + m] == '-')) return ark_manifesto_find(zh[k].code);
            }
    return ark_manifesto_find(tag);
}

/* extract lang=<code> from a raw query string -> idx, or -1 if absent. */
static INT gx_lang_from_query(const char *qy)
{
    for (INT i = 0; qy[i]; i++) {
        if ((i == 0 || qy[i-1] == '&') &&
            qy[i]=='l' && qy[i+1]=='a' && qy[i+2]=='n' && qy[i+3]=='g' && qy[i+4]=='=') {
            char code[24]; gx_copy_tok(qy + i + 5, 23, code, (INT)sizeof code);
            return gx_lang_find(code);
        }
    }
    return -1;
}

/* best language for an Accept-Language value: scan comma-separated tags in
 * order (a minimal q-less matcher — the FIRST tag whose code or primary
 * subtag resolves wins). Returns a table index, or -1 if none match. */
static INT gx_lang_from_accept(const char *al)
{
    INT i = 0;
    while (al[i]) {
        while (al[i] == ' ' || al[i] == ',') i++;
        if (!al[i]) break;
        char tag[24]; gx_copy_tok(al + i, 23, tag, (INT)sizeof tag);
        if (tag[0]) {
            INT idx = gx_lang_find(tag);
            if (idx >= 0) return idx;
        }
        /* advance past this tag to the next comma */
        while (al[i] && al[i] != ',') i++;
    }
    return -1;
}

/* resolve the language a /manifesto request wants: ?lang= first, then
 * Accept-Language, then fall back en (index found via "en"), then row 0. */
static INT gx_resolve_lang(const GX_REQ *q)
{
    INT idx = gx_lang_from_query(q->query);
    if (idx >= 0) return idx;
    idx = gx_lang_from_accept(q->accept_lang);
    if (idx >= 0) return idx;
    idx = ark_manifesto_find("en");
    if (idx >= 0) return idx;
    return 0;                                 /* canonical (ja) last resort */
}

/* ------------------------------------------------------------------ */
/* response writers                                                     */
/* ------------------------------------------------------------------ */

static void gx_resp_head(INT slot, const char *status, const char *ctype)
{
    gx_qs(slot, "HTTP/1.0 "); gx_qs(slot, status);
    gx_qs(slot, "\r\nContent-Type: "); gx_qs(slot, ctype);
    gx_qs(slot, "\r\nConnection: close\r\n\r\n");
}

static void gx_serve_page(INT slot)
{
    /* the page can exceed GX_OUTBUF; write headers then stream the body
     * straight through galaxy_io_write in chunks (best-effort; a browser
     * reads it).
     * frame-src 'none' (track D, D1): a tool runs in a srcdoc frame. Its sandbox and
     * its own CSP do not stop it from moving ITSELF to another address, with data in
     * the URL; the page's frame-src does (measured in Chromium 151, audit-306). */
    gx_qs(slot, "HTTP/1.0 200 OK\r\nContent-Type: text/html\r\n"
#ifndef TOOL_NC_NO_FRAME_SRC        /* falsifier -> T5-nav red */
                "Content-Security-Policy: frame-src 'none'\r\n"
#endif
                "Connection: close\r\n\r\n");
    gx_flush(slot);
    UW off = 0;
    while (off < galaxy_page_len) {
        INT chunk = (INT)(galaxy_page_len - off);
        if (chunk > 1024) chunk = 1024;
        INT w = galaxy_io_write(slot, galaxy_page + off, chunk);
        if (w < 0) return;
        if (w == 0) { tk_dly_tsk(5); continue; }
        off += (UW)w;
    }
}

/* the per-slot request scratch (defined below, near galaxy_task) — the
 * /ws route needs the RAW request bytes to read Sec-WebSocket-Key, which
 * gx_parse does not keep. */
static char  g_req[GALAXY_MAX_CLIENTS][GX_REQ_MAX];
static INT   g_reqn[GALAXY_MAX_CLIENTS];

/* ------------------------------------------------------------------ */
/* §3.7 WebSocket handshake. Extract Sec-WebSocket-Key from the raw      */
/* request (gx_parse keeps only the request line + Content-Length, so we */
/* scan the buffer here), compute the accept, write the 101.            */
/* ------------------------------------------------------------------ */

/* case-insensitive scan for header `name:` at a line start; copy its
 * value (trimmed) into out. returns the value length, or -1 if absent. */
static INT gx_header_val(const char *buf, INT len, const char *name,
                         char *out, INT outmax)
{
    INT nl = 0; while (name[nl]) nl++;
    for (INT j = 0; j + nl < len; j++) {
        if (j != 0 && buf[j-1] != '\n') continue;    /* header line start    */
        INT m = 0;
        for (; m < nl; m++) {
            char ch = buf[j+m];
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
            char nc = name[m];
            if (nc >= 'A' && nc <= 'Z') nc = (char)(nc + 32);
            if (ch != nc) break;
        }
        if (m != nl || j + m >= len || buf[j+m] != ':') continue;
        INT z = j + m + 1;
        while (z < len && (buf[z] == ' ' || buf[z] == '\t')) z++;
        INT a = 0;
        while (z < len && buf[z] != '\r' && buf[z] != '\n' && a < outmax - 1)
            out[a++] = buf[z++];
        out[a] = 0;
        return a;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* who may call (ark-entry.md §7.2 6, audit-183/184). A loopback bind is */
/* not a caller check: on Android every app on the phone can reach       */
/* 127.0.0.1:7800, and a page in the phone's browser can POST text/plain */
/* there with no preflight. So galaxy makes a pass at each boot (32 B,   */
/* 64 hex), writes it to PKERNEL_PFS_DIR/galaxy.token (0600) BEFORE it   */
/* binds, and wants it back in X-Galaxy-Token on every POST and on every */
/* GET that carries the person. /events and /ws cannot set a header, so  */
/* they alone take ?t=. A custom header cannot be sent cross-origin      */
/* without an OPTIONS preflight, and gx_parse answers OPTIONS with 400.  */
/* Host must be this node's loopback name:port (DNS rebinding) and an    */
/* Origin, when sent, must be this page's own origin.                    */
/* -DGALAXY_NO_TOKEN / -DGALAXY_NO_ORIGIN are the test falsifiers        */
/* (tests/host/run_ark_app.sh). galaxy.c is hosted-only.                 */
/* ------------------------------------------------------------------ */

#ifdef _WIN32
/* the hosted Windows port: sign_entropy.c reads /dev/urandom, which Windows
 * does not have (its weak path would hand out a guessable pass). rand_s is
 * the CRT's RtlGenRandom; 0 = ok. */
extern int rand_s(unsigned int *v);
static int gx_entropy(unsigned char *out, int n)
{
    for (int i = 0; i < n; i += 4) {
        unsigned int v;
        if (rand_s(&v) != 0) return 0;
        for (int k = 0; k < 4 && i + k < n; k++) out[i + k] = (unsigned char)(v >> (8 * k));
    }
    return 1;
}
#else
extern int sign_entropy(unsigned char *out, int n);
#define gx_entropy sign_entropy    /* 1 = strong (the OS RNG), 0 = weak */
#endif
extern int pfs_dur_write(const char *fname, const void *data, unsigned len);
extern const char *pfs_dur_dir(void);

#define GX_TOK_HEX 64
static char gx_tok[GX_TOK_HEX + 1];
static INT  gx_tok_ok;                 /* 0: no pass (no entropy) -> 503   */

static void gx_tok_make(void)
{
    unsigned char rb[GX_TOK_HEX / 2];
    static const char hx[] = "0123456789abcdef";
    gx_tok_ok = 0;
    if (gx_entropy(rb, (int)sizeof rb) != 1) {
        /* fail closed: no weak pass; guarded routes answer 503 */
        tm_putstring((UB *)"[galaxy] WARN no entropy for the pass; guarded routes refuse\r\n");
        for (INT i = 0; i < (INT)sizeof rb; i++) rb[i] = 0;
        return;
    }
    for (INT i = 0; i < (INT)sizeof rb; i++) {
        gx_tok[2 * i]     = hx[rb[i] >> 4];
        gx_tok[2 * i + 1] = hx[rb[i] & 15];
        rb[i] = 0;
    }
    gx_tok[GX_TOK_HEX] = 0;
    gx_tok_ok = 1;

    static char line[600];
    INT n = 0;
    const char *d = pfs_dur_dir();
#define GX_LCAT(s) do { const char *_s = (s); while (*_s && n < (INT)sizeof line - 1) line[n++] = *_s++; } while (0)
    if (d) {
        if (pfs_dur_write("galaxy.token", gx_tok, GX_TOK_HEX) == 0) {
            GX_LCAT("[galaxy] pass: "); GX_LCAT(d); GX_LCAT("/galaxy.token (0600, new each boot)\r\n");
        } else {
            GX_LCAT("[galaxy] WARN could not write "); GX_LCAT(d);
            GX_LCAT("/galaxy.token; the page needs the pass in #t=\r\n");
        }
    } else {
        /* no data dir = no file to read it from: the owner's own console is the
         * only place left. Not on /console.txt for anyone without the pass. */
        char pb[12]; INT pn = gx_itoa(pb, (INT)galaxy_port); pb[pn] = 0;
        GX_LCAT("[galaxy] open http://127.0.0.1:"); GX_LCAT(pb); GX_LCAT("/#t=");
        GX_LCAT(gx_tok); GX_LCAT("\r\n");
    }
#undef GX_LCAT
    line[n] = 0;
    tm_putstring((UB *)line);
}

/* 1 if s (n bytes) is exactly the pass; the compare looks at every byte. */
static INT gx_tok_eq(const char *s, INT n)
{
    if (!gx_tok_ok || n != GX_TOK_HEX) return 0;
    UB d = 0;
#ifndef GALAXY_TOK_SKIP_FIRST              /* falsifier (test-holes H30) */
    for (INT i = 0; i < GX_TOK_HEX; i++) d |= (UB)(s[i] ^ gx_tok[i]);
#else
    for (INT i = 1; i < GX_TOK_HEX; i++) d |= (UB)(s[i] ^ gx_tok[i]);
#endif
    return d == 0;
}

/* the value of t= in the raw request line's query (not GX_REQ.query: 64 B
 * cannot hold "t=" + 64 hex, audit-184 condition 1). -1 if absent. */
static INT gx_query_tok(const char *raw, INT rawn, const char **v)
{
    INT i = 0;
    while (i < rawn && raw[i] != ' ' && raw[i] != '\r' && raw[i] != '\n') i++;   /* method */
    i++;
    while (i < rawn && raw[i] != '?' && raw[i] != ' ' && raw[i] != '\r' && raw[i] != '\n') i++;
    if (i >= rawn || raw[i] != '?') return -1;
    i++;
    while (i < rawn && raw[i] != ' ' && raw[i] != '\r' && raw[i] != '\n') {
        INT s = i;
        while (i < rawn && raw[i] != '&' && raw[i] != ' ' && raw[i] != '\r' && raw[i] != '\n') i++;
        if (i - s >= 2 && raw[s] == 't' && raw[s + 1] == '=') { *v = raw + s + 2; return i - s - 2; }
        if (i < rawn && raw[i] == '&') i++;
    }
    return -1;
}

/* the routes anyone on the box may read: the page shell and public words. */
static INT gx_is_public(const GX_REQ *q)
{
    if (q->is_post) return 0;
    const char *p = q->path;
    return (p[0] == '/' && p[1] == 0) || gx_streq(p, "/galaxy.json") ||
           gx_streq(p, "/modules.json") || gx_streq(p, "/manifesto") ||
           gx_streq(p, "/vocab") || gx_streq(p, "/langs");
}

/* "127.0.0.1:<port>" / "localhost:<port>" (with an optional "http://"). */
static INT gx_is_self_name(const char *v, INT with_scheme)
{
    char pb[12]; INT pn = gx_itoa(pb, (INT)galaxy_port); pb[pn] = 0;
    static const char *const hosts[2] = { "127.0.0.1:", "localhost:" };
    for (INT h = 0; h < 2; h++) {
        char want[48]; INT n = 0;
        const char *a = with_scheme ? "http://" : "";
        while (*a) want[n++] = *a++;
        a = hosts[h]; while (*a) want[n++] = *a++;
        for (INT k = 0; k < pn; k++) want[n++] = pb[k];
        want[n] = 0;
        if (gx_streq(v, want)) return 1;
    }
    return 0;
}

static void gx_refuse(INT slot, const char *status, const char *why)
{
    gx_resp_head(slot, status, "text/plain; charset=utf-8");
    gx_qs(slot, why);
}

/* returns 1 when the request was refused (the answer is queued), 0 to route. */
static INT gx_guard(INT slot, const GX_REQ *q, const char *raw, INT rawn)
{
#ifndef GALAXY_NO_ORIGIN
    char hv[96];
    INT hn = gx_header_val(raw, rawn, "host", hv, (INT)sizeof hv);
    if (hn <= 0 || hn >= (INT)sizeof hv - 1 || !gx_is_self_name(hv, 0)) {
        gx_refuse(slot, "403 Forbidden", "host is not this node\n");
        return 1;
    }
    INT on = gx_header_val(raw, rawn, "origin", hv, (INT)sizeof hv);
    if (on >= 0 && (on >= (INT)sizeof hv - 1 || !gx_is_self_name(hv, 1))) {
        gx_refuse(slot, "403 Forbidden", "origin is not this page\n");
        return 1;
    }
#endif
    if (gx_is_public(q)) return 0;
#ifndef GALAXY_NO_TOKEN
    if (!gx_tok_ok) { gx_refuse(slot, "503 Service Unavailable", "no pass this boot\n"); return 1; }
    char tv[GX_TOK_HEX + 2];
    INT tn = gx_header_val(raw, rawn, "x-galaxy-token", tv, (INT)sizeof tv);
    INT ok = (tn >= 0 && gx_tok_eq(tv, tn));
    if (!ok && !q->is_post && (gx_streq(q->path, "/events") || gx_streq(q->path, "/ws"))) {
        const char *qv = 0;
        INT qn = gx_query_tok(raw, rawn, &qv);
        ok = (qn >= 0 && gx_tok_eq(qv, qn));
    }
    if (!ok) { gx_refuse(slot, "401 Unauthorized", "this route wants the pass (X-Galaxy-Token)\n"); return 1; }
#endif
    return 0;
}

/* perform the RFC 6455 §1.3 opening handshake on slot, using the raw
 * request bytes in `raw` (g_req[slot]). returns 1 on a successful upgrade
 * (the 101 is queued; caller flips is_ws and keeps the slot), 0 if this
 * was not a valid WS upgrade (caller falls through to normal routing). */
static INT gx_ws_handshake(INT slot, const char *raw, INT rawn)
{
    char key[64];
    INT kn = gx_header_val(raw, rawn, "sec-websocket-key", key, (INT)sizeof key);
    if (kn <= 0) return 0;                            /* not a WS request     */

    /* accept = base64(SHA1(key + GUID)). Bounded concat scratch. */
    char concat[64 + 40];
    INT cn = 0;
    for (INT i = 0; i < kn && cn < (INT)sizeof concat - 40; i++) concat[cn++] = key[i];
    const char *g = WS_GUID;
    while (*g && cn < (INT)sizeof concat - 1) concat[cn++] = *g++;
    char accept[40];
    gx_sha1_base64(concat, (unsigned)cn, accept, (unsigned)sizeof accept);

    gx_qs(slot, "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                "Sec-WebSocket-Accept: ");
    gx_qs(slot, accept);
    gx_qs(slot, "\r\n\r\n");
    return 1;
}

/* ------------------------------------------------------------------ */
/* §3.7 incoming WS message handling — JSON {"t":..,"k":..,"v":..}.     */
/* Drives the SAME production mouth (mind_cmd) + SAME consent/vocab     */
/* gates as POST /ask and POST /teach (NO second mind path). The reply  */
/* is queued as a server TEXT frame; on overflow the caller drops.       */
/* ------------------------------------------------------------------ */

/* extract a JSON string field "name":"value" from a flat object into out.
 * Minimal (no nesting); handles the \" and \\ escapes the page can send.
 * returns the value length, or -1 if absent. */
static INT gx_json_field(const char *b, INT n, const char *name,
                         char *out, INT outmax)
{
    INT nl = 0; while (name[nl]) nl++;
    for (INT i = 0; i + nl + 2 < n; i++) {
        if (b[i] != '"') continue;
        INT m = 0;
        while (m < nl && b[i+1+m] == name[m]) m++;
        if (m != nl) continue;
        INT z = i + 1 + nl;
        if (b[z] != '"') continue;                    /* end of key quote     */
        z++;
        while (z < n && (b[z] == ' ' || b[z] == '\t')) z++;
        if (z >= n || b[z] != ':') continue;
        z++;
        while (z < n && (b[z] == ' ' || b[z] == '\t')) z++;
        if (z >= n || b[z] != '"') continue;          /* string values only   */
        z++;
        INT o = 0;
        while (z < n && b[z] != '"' && o < outmax - 1) {
            if (b[z] == '\\' && z + 1 < n) {           /* unescape \" \\ \n... */
                char c = b[z+1];
                if (c == 'n') out[o++] = '\n';
                else if (c == 'r') out[o++] = '\r';
                else if (c == 't') out[o++] = '\t';
                else out[o++] = c;
                z += 2;
            } else out[o++] = b[z++];
        }
        out[o] = 0;
        return o;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* free-form chat with the RESIDENT baby (step ⑥).                      */
/*                                                                      */
/* The old word->word toy verbs ({t:"say"}/{t:"teach"} and the reply/   */
/* taught/refused/oov responses) are GONE: the chat is now free         */
/* conversation. The client sends {"t":"chat","text":"<message>"}; the  */
/* server runs the resident student's own byte-level generation and     */
/* streams the reply as zero or more {"type":"tok","text":"<chunk>"}    */
/* frames, then exactly one {"type":"done"}. The galaxy event frames    */
/* (state/dmn_idle/teach/consolidate/...) still stream the backdrop.    */
/* ------------------------------------------------------------------ */

/* the slot the in-flight chat is streaming to. The galaxy server is a SINGLE
 * task and a chat message is handled synchronously to completion, so a plain
 * file-static is safe (no reentrancy) and keeps the byte callback's signature
 * to the minimal (void*,bytes,n) the LLM bridge expects. */
static INT g_chat_slot = -1;

/* the chunk sink the resident-baby bridge calls as it generates: frame this run
 * of reply bytes as ONE {"type":"tok"} WS frame and FLUSH it, so the slow
 * baby's text appears progressively on the page rather than all at the end.
 * Bytes are JSON-escaped (arbitrary byte stream -> ws_strn); a character cut by the
 * end of a chunk waits in g_chat_tail for the next one (each frame must be UTF-8 by
 * itself), and one cut by the end of the reply is not shown. On an outbuf-full we
 * simply stop flushing this chunk (the next drain retries); we never wedge the task. */
static char g_chat_tail[4];
static INT  g_chat_tailn;                   /* 0 when a reply starts (gx_chat_say) */
static void gx_chat_chunk(void *ctx, const char *bytes, INT n)
{
    (void)ctx;
    static char run[512];                   /* escaped or U+FFFD: 3 times this fits the stage */
    INT slot = g_chat_slot;
    if (slot < 0) return;
    while (n > 0) {
        INT m = 0;
        while (m < g_chat_tailn) { run[m] = g_chat_tail[m]; m++; }
        while (n > 0 && m < (INT)sizeof run) { run[m++] = *bytes++; n--; }
        ws_reset();
        ws_s("{\"type\":\"tok\",\"text\":\"");
        INT took = ws_strn(run, m, 1);
        ws_s("\"}");
        g_chat_tailn = m - took;
        for (INT i = 0; i < g_chat_tailn; i++) g_chat_tail[i] = run[took + i];
        if (took == 0) continue;
        if (gx_ws_send_stage(slot) < 0) return;       /* outbuf full: drop chunk */
        gx_flush(slot);                               /* progressive: push now   */
    }
}

/* the resident baby answers text[0..tl) on slot; the bytes it made, <= 0 = no baby */
static INT gx_chat_say(INT slot, const char *text, INT tl)
{
    g_chat_slot = slot; g_chat_tailn = 0;
    int produced = student_chat_generate(text, (int)tl, gx_chat_chunk, 0);
    g_chat_slot = -1;
    return (INT)produced;
}

#ifdef _TK_HOSTED_LIBC_
/* CONSULT frame sink: frontier.c hands us COMPLETE WS-JSON frames (it owns the
 * framing incl. the load-bearing src:"frontier" label). We stage each frame RAW
 * (no re-escaping; only bytes that are no UTF-8, such as a reply cut inside a
 * character, are replaced) and flush it progressively — the SAME staged sink the student
 * uses (gx_ws_send_stage → the /ws pipe). */
static void gx_consult_frame(void *ctx, const char *frame, INT n)
{
    (void)ctx;
    INT slot = g_chat_slot;
    if (slot < 0 || n <= 0) return;
    ws_reset();
    for (INT i = 0; i < n; ) {
        INT len = gx_utf8_len(frame + i, n - i);
        if (len <= 0) { ws_bad(); i++; continue; }
        while (len-- > 0) ws_putc(frame[i++]);
    }
    if (gx_ws_send_stage(slot) < 0) return;           /* outbuf full: drop frame */
    gx_flush(slot);
}
#endif

/* handle one decoded WS text message (the unmasked payload, len n). For the
 * chat verb this may queue several frames (the streamed reply) then done. */
static void gx_ws_on_message(INT slot, const char *msg, INT n)
{
    /* 240 characters of #chatin, 3 bytes each at most; static: the stack lesson */
    static char text[240 * 3 + 1];
    char t[16];
    INT tn = gx_json_field(msg, n, "t", t, (INT)sizeof t);
    if (tn <= 0) return;                              /* no verb -> ignore    */

    if (gx_streq(t, "chat")) {
        /* free-form conversation with the resident baby. Pull the user's text,
         * stream the student's own generation back as tok frames, then done.
         * NO consent gate / NO vocab / NO OOV: this is the baby talking, not a
         * fact being written (teaching happens via the existing /teach path
         * and DMN sleep, not the chat box). */
        INT tl = gx_json_field(msg, n, "text", text, (INT)sizeof text);
        if (tl < 0) tl = 0;

        /* track D, D1: a message that asks for a tool gets the tool. A fixed table
         * decides (tool_pick.c); the frame carries no words, so nothing here can
         * pass for the student's own voice. */
        int sec = 0, kind = tool_pick(text, (int)tl, &sec);
        if (kind != TOOL_NONE) {
            ws_reset();
            ws_s("{\"type\":\"tool\",\"kind\":\"");
            ws_s(kind == TOOL_CALC ? "calc" : kind == TOOL_NOTE ? "note" : "timer");
            ws_s("\",\"sec\":"); ws_dec((UW)sec);
            ws_s("}");
            gx_ws_send_stage(slot);
            ws_reset();
#ifndef TOOL_NC_SPEAKS_TOO   /* falsifier: the star answers as well -> T1 T2 T3 red */
            ws_s("{\"type\":\"done\"}");
            gx_ws_send_stage(slot);
            return;
#endif
        }

        INT produced = gx_chat_say(slot, text, tl);

        if (produced <= 0) {
            /* no resident baby (or a hard error): a single gentle placeholder
             * so the page shows the mouth is there but quiet — never a crash. */
            ws_reset();
            ws_s("{\"type\":\"tok\",\"text\":\"…\"}");
            gx_ws_send_stage(slot);
        }
        ws_reset();
        ws_s("{\"type\":\"done\"}");
        gx_ws_send_stage(slot);
        return;
    }

#ifdef _TK_HOSTED_LIBC_
    if (gx_streq(t, "consult")) {
        /* the OPTIONAL borrowed voice (design §2.1). A SECOND, explicit, labeled
         * act — the student already answered via {"t":"chat"}; the human chose
         * to open the second mouth. Every frontier byte arrives LABELED; the
         * mind's own voice is never pre-empted by the rented one (§2.3). */
        INT tl = gx_json_field(msg, n, "text", text, (INT)sizeof text);
        if (tl < 0) tl = 0;

        /* first-use consent (design §1.4): the human's words leave the galaxy to
         * an external company. An explicit {"consent":"1"} in the verb records
         * it (the UI surfaces これはあなたの言葉を外部の会社に送ります first). */
        char cons[4];
        if (gx_json_field(msg, n, "consent", cons, (INT)sizeof cons) > 0 && cons[0] == '1')
            frontier_consent_grant();

        g_chat_slot = slot;
        int spoke = frontier_consult(text, (int)tl, gx_consult_frame, 0);
        g_chat_slot = -1;

        if (spoke == 0) {
            /* NO MOUTH / not consented: the honest degrade (design §1.3). ONE
             * absence print to the console, then the student answers ALONE in its
             * own voice — never a fake citation, never a wedge. */
            tm_putstring((UB *)frontier_degrade_note());
            tm_putstring((UB *)"\r\n");
            INT produced = gx_chat_say(slot, text, tl);
            if (produced <= 0) {
                ws_reset();
                ws_s("{\"type\":\"tok\",\"text\":\"…\"}");
                gx_ws_send_stage(slot);
            }
        }
        /* spoke > 0 (labeled frontier frames already streamed) or < 0 (a
         * conscience refusal already emitted) — either way just close. */
        ws_reset();
        ws_s("{\"type\":\"done\"}");
        gx_ws_send_stage(slot);
        return;
    }
#endif
    /* unknown verb -> silently ignored (forward-compatible). */
}

/* ------------------------------------------------------------------ */
/* route one fully-read request. Returns 1 if the slot is now a held-    */
/* open SSE stream (keep it), 0 if it should be closed after flush.      */
/* ------------------------------------------------------------------ */

#if defined(_TK_HOSTED_LIBC_) && !defined(_WINDOWS_X86_64_)
/* ==== ark-entry.md 7.2 1-4: the record routes (ark_rec.c does the work; hosted, not
 * Windows, which does not build ark_rec.c). gx_guard has already checked the pass,
 * Host and Origin. Order: 413 (too long) -> 403 (no consent, writes) -> 409 (the key
 * backup not written down yet) -> the route. ==== */
#define GX_ARK_POST_MAX 16384
IMPORT INT ark_rec_http_put(INT no, const U1 *b, UW len, UW *out_no, UW *out_seq);
IMPORT INT ark_rec_http_flag(UW no, INT vis, INT learn, UW *out_seq);
IMPORT INT ark_rec_http_get(UW no, const U1 **out, UW *len);
IMPORT INT ark_rec_http_list(UW from, char *o, UW cap);
IMPORT INT r3_moments_json(char *o, UW cap);       /* r3_incontext.c, the moment card M7 */
IMPORT INT ark_key_backup_hex(char out[65]);
IMPORT INT ark_key_backup_done(void);
IMPORT INT ark_key_backup_is_done(void);
IMPORT INT ark_heir_http_set(const char *hex);
IMPORT INT ark_heir_http_get(char out[65], char name[ARKPEER_NAME_JSON]);
IMPORT INT ark_heir_http_dep(char *o, UW cap);
IMPORT INT ark_heir_http_give(const char *b, INT len);
IMPORT INT ark_heir_http_peers(char *o, UW cap);
static char gx_arkjson[65536];
#ifdef GALAXY_ARK_NORMALIZE
static U1 gx_arknorm[GX_ARK_POST_MAX];
#endif

/* bytes straight to the socket after the head (the body can exceed GX_OUTBUF) */
static void gx_send_raw(INT slot, const char *ctype, const void *b, UW len)
{
    gx_resp_head(slot, "200 OK", ctype);
    gx_flush(slot);
    UW off = 0;
    while (off < len) {
        INT chunk = (INT)(len - off);
        if (chunk > 1024) chunk = 1024;
        INT w = galaxy_io_write(slot, (const char *)b + off, chunk);
        if (w < 0) return;
        if (w == 0) { tk_dly_tsk(5); continue; }
        off += (UW)w;
    }
}
static void gx_ark_status(INT slot, const char *st, const char *msg)
{
    gx_resp_head(slot, st, "text/plain"); gx_qs(slot, msg); gx_qs(slot, "\n");
}
static void gx_ark_written(INT slot, INT r, UW no, UW seq)
{
    if (r == 0) {
        gx_resp_head(slot, "200 OK", "application/json");
        gx_qs(slot, "{\"no\":"); gx_qdec(slot, no); gx_qs(slot, ",\"seq\":"); gx_qdec(slot, seq); gx_qs(slot, "}\n");
    } else if (r == -9) gx_ark_status(slot, "503 Service Unavailable", "the shell is using the records; try again");
    else if (r == -4)   gx_ark_status(slot, "404 Not Found", "no such record");
    else                gx_ark_status(slot, "500 Internal Server Error", "not written (see the console)");
}
static INT gx_body_is(const GX_REQ *q, const char *w)
{
    INT n = 0; while (w[n]) n++;
    INT bl = q->body_len;
    while (bl > 0 && (q->body[bl - 1] == '\n' || q->body[bl - 1] == '\r')) bl--;   /* a form tool's newline */
    if (bl != n) return 0;
    for (INT i = 0; i < n; i++) if (q->body[i] != w[i]) return 0;
    return 1;
}

static void gx_ark_route(INT slot, GX_REQ *q)
{
    const char *p = q->path + 4;                    /* after "/ark" */
    if (gx_streq(p, "/key/backup")) {
        if (!q->is_post) { gx_ark_status(slot, "405 Method Not Allowed", "POST only (the key is shown once)"); return; }
        char hx[65];
        INT r = ark_key_backup_hex(hx);
        if (r == 0) { gx_resp_head(slot, "200 OK", "text/plain"); gx_qs(slot, hx); gx_qs(slot, "\n"); for (INT i = 0; i < 65; i++) hx[i] = 0; }
        else if (r == -2) gx_ark_status(slot, "410 Gone", "the key was shown once already");
        else if (r == -9) gx_ark_status(slot, "503 Service Unavailable", "the shell is using the records; try again");
        else gx_ark_status(slot, "500 Internal Server Error", "no ark key");
        return;
    }
    if (gx_streq(p, "/key/backup/done")) {
        if (!q->is_post) { gx_ark_status(slot, "405 Method Not Allowed", "POST only"); return; }
        if (ark_key_backup_done() == 0) gx_ark_status(slot, "200 OK", "ok");
        else gx_ark_status(slot, "409 Conflict", "the key has not been shown");
        return;
    }
    if (gx_streq(p, "/moments.json")) {             /* ark-moment-card.md M7: behind the pass only */
        if (q->is_post) { gx_ark_status(slot, "405 Method Not Allowed", "GET only"); return; }
        INT n = r3_moments_json(gx_arkjson, sizeof gx_arkjson);
        if (n < 0) gx_ark_status(slot, "500 Internal Server Error", "the list is not ready");
        else gx_send_raw(slot, "application/json", gx_arkjson, (UW)n);
        return;
    }
    INT is_heir = gx_streq(p, "/heir") ? 1 : gx_streq(p, "/heir/peers") ? 2 : gx_streq(p, "/heir/deposit") ? 3
                : gx_streq(p, "/peer/name") ? 4 : 0;
    if (!is_heir && !(p[0]=='/'&&p[1]=='r'&&p[2]=='e'&&p[3]=='c'&&(p[4]==0||p[4]=='/'||p[4]=='.'))) {
        gx_ark_status(slot, "404 Not Found", "not found"); return;
    }
    if (q->is_post && (q->clen > GX_ARK_POST_MAX || q->body_len > GX_ARK_POST_MAX)) {
        gx_ark_status(slot, "413 Payload Too Large", "16 KB at most in one POST; split a long record"); return;
    }
    if (q->is_post && q->body_len < q->clen) { gx_ark_status(slot, "400 Bad Request", "the body is short"); return; }
#ifndef GALAXY_ARK_NO_GATE
    if (q->is_post && !ark_consent_ok()) { gx_ark_status(slot, "403 Forbidden", "consent first (the manifesto)"); return; }
#endif
#ifndef GALAXY_ARK_NO_BACKUP_GATE
    if (!ark_key_backup_is_done()) { gx_ark_status(slot, "409 Conflict", "write down the key backup first"); return; }
#endif
    if (is_heir == 2) {                             /* 4e: the devices one can deposit with */
        if (q->is_post) { gx_ark_status(slot, "405 Method Not Allowed", "GET only"); return; }
        INT n = ark_heir_http_peers(gx_arkjson, sizeof gx_arkjson);
        if (n < 0) gx_ark_status(slot, "500 Internal Server Error", "the list is not ready");
        else gx_send_raw(slot, "application/json", gx_arkjson, (UW)n);
        return;
    }
    if (is_heir == 3) {                             /* 4e: deposit over the devices picked */
        if (!q->is_post) { gx_ark_status(slot, "405 Method Not Allowed", "POST the node numbers"); return; }
        INT r = ark_heir_http_give(q->body, q->clen);
        if (r == 0) gx_ark_status(slot, "200 OK", "ok");
        else if (r == -3) gx_ark_status(slot, "400 Bad Request", "3 to 5 different devices, not this one");
        else if (r == -5) gx_ark_status(slot, "409 Conflict", "choose the heir first");
        else if (r == -6) gx_ark_status(slot, "409 Conflict", "a deposit is running");
        else gx_ark_written(slot, r, 0, 0);
        return;
    }
    if (is_heir == 4) {                             /* the person's name for a device: "<node> <name>" */
        if (!q->is_post) { gx_ark_status(slot, "405 Method Not Allowed", "POST only; the names are in /ark/heir/peers"); return; }
        INT r = ark_peer_name_http(q->body, q->clen);
        if (r == 0) gx_ark_status(slot, "200 OK", "ok");
        else if (r == -5) gx_ark_status(slot, "400 Bad Request", "<node> <name>: 1 to 48 bytes, no control characters or direction marks");
        else if (r == -4) gx_ark_status(slot, "409 Conflict", "the key of that device is not known yet");
        else if (r == -3) gx_ark_status(slot, "503 Service Unavailable", "a device is being asked; try again");
        else gx_ark_status(slot, "500 Internal Server Error", "not written");
        return;
    }
    if (is_heir) {                                  /* /ark/heir: the heir's public key */
        char hx[65], nm[ARKPEER_NAME_JSON];
        nm[0] = 0;
        if (q->is_post) {
            INT r = gx_body_is(q, "clear") ? ark_heir_http_set(0)
                  : (q->body_len >= 64 && (q->body_len == 64 || q->body[64] == '\n' || q->body[64] == '\r'))
                    ? ark_heir_http_set(q->body) : -3;
            if (r == 0) gx_ark_status(slot, "200 OK", "ok");
            else if (r == -3) gx_ark_status(slot, "400 Bad Request", "64 hex (the heir's public key) or clear");
            else gx_ark_written(slot, r, 0, 0);
        } else {
            INT r = ark_heir_http_get(hx, nm);
            char dp[160];                           /* the deposit: n k epoch stale alive checked */
            INT dr = r < 0 ? r : ark_heir_http_dep(dp, sizeof dp);
            if (r < 0 || dr < 0) gx_ark_written(slot, r < 0 ? r : dr, 0, 0);
            else {
                gx_resp_head(slot, "200 OK", "application/json");
                if (r == 1) { gx_qs(slot, "{\"heir\":\""); gx_qs(slot, hx); gx_qs(slot, "\"");
                              if (nm[0]) { gx_qs(slot, ",\"name\":\""); gx_qs(slot, nm); gx_qs(slot, "\""); } }
                else gx_qs(slot, "{\"heir\":null");
                gx_qs(slot, ",\"deposit\":"); gx_qs(slot, dp); gx_qs(slot, "}\n");
            }
        }
        return;
    }
    p += 4;                                         /* after "/rec" */
    if (gx_streq(p, ".json")) {
        if (q->is_post) { gx_ark_status(slot, "405 Method Not Allowed", "GET only"); return; }
        UW from = 0;                                /* ?from=<no>: the "next" of the page before */
        const char *f = q->query;
        if (f[0]=='f'&&f[1]=='r'&&f[2]=='o'&&f[3]=='m'&&f[4]=='=')
            for (f += 5; *f >= '0' && *f <= '9' && from < 100000000u; f++) from = from * 10 + (UW)(*f - '0');
        INT n = ark_rec_http_list(from, gx_arkjson, sizeof gx_arkjson);
        if (n < 0) gx_ark_status(slot, n == -9 ? "503 Service Unavailable" : "500 Internal Server Error", "the list is not ready");
        else gx_send_raw(slot, "application/json", gx_arkjson, (UW)n);
        return;
    }
    UW no = 0; INT has_no = 0;
    if (p[0] == '/') {
        p++;
        while (*p >= '0' && *p <= '9' && no < 100000000u) { no = no * 10 + (UW)(*p - '0'); p++; has_no = 1; }
        if (!has_no) { gx_ark_status(slot, "404 Not Found", "not found"); return; }
    } else if (p[0] != 0) { gx_ark_status(slot, "404 Not Found", "not found"); return; }
    UW ono = 0, oseq = 0;
    if (!has_no) {                                  /* /ark/rec */
        if (!q->is_post) { gx_ark_status(slot, "405 Method Not Allowed", "POST a record; the list is /ark/rec.json"); return; }
        const U1 *b = (const U1 *)q->body; UW bl = (UW)q->clen;
#ifdef GALAXY_ARK_NORMALIZE
        { UW o = 0;                                 /* negative control: line-end blanks cut */
          for (UW i = 0; i < bl; i++) {
              if (b[i] == '\r' || b[i] == '\n')
                  while (o && (gx_arknorm[o - 1] == ' ' || gx_arknorm[o - 1] == '\t')) o--;
              gx_arknorm[o++] = b[i];
          }
          b = gx_arknorm; bl = o; }
#endif
        INT r = ark_rec_http_put(-1, b, bl, &ono, &oseq);   /* before ono/oseq are read */
        gx_ark_written(slot, r, ono, oseq);
        return;
    }
    if (p[0] == 0) {                                /* /ark/rec/<no> */
        if (q->is_post) {
            INT r = ark_rec_http_put((INT)no, (const U1 *)q->body, (UW)q->clen, &ono, &oseq);
            gx_ark_written(slot, r, no, oseq);
        } else {
            const U1 *b = 0; UW bl = 0;
            INT r = ark_rec_http_get(no, &b, &bl);
            if (r == 0) gx_send_raw(slot, "application/octet-stream", b, bl);
            else gx_ark_written(slot, r, 0, 0);
        }
        return;
    }
    if (q->is_post && gx_streq(p, "/vis")) {
        INT v = gx_body_is(q, "self") ? 0 : gx_body_is(q, "heir") ? 1 : gx_body_is(q, "public") ? 2 : -1;
        if (v < 0) { gx_ark_status(slot, "400 Bad Request", "self, heir or public"); return; }
        INT r = ark_rec_http_flag(no, v, -1, &oseq);
        gx_ark_written(slot, r, no, oseq);
        return;
    }
    if (q->is_post && gx_streq(p, "/learn")) {
        INT v = gx_body_is(q, "yes") ? 1 : gx_body_is(q, "no") ? 0 : -1;
        if (v < 0) { gx_ark_status(slot, "400 Bad Request", "yes or no"); return; }
        INT r = ark_rec_http_flag(no, -1, v, &oseq);
        gx_ark_written(slot, r, no, oseq);
        return;
    }
    gx_ark_status(slot, "404 Not Found", "not found");
}
#endif

static INT gx_route(INT slot, GX_REQ *q)
{
    const char *path = q->path;

#if defined(_TK_HOSTED_LIBC_) && !defined(_WINDOWS_X86_64_)
    if (path[0]=='/'&&path[1]=='a'&&path[2]=='r'&&path[3]=='k'&&path[4]=='/') { gx_ark_route(slot, q); return 0; }
#endif

    if (!q->is_post && path[0]=='/' && path[1]==0) {
        gx_serve_page(slot);
        return 0;
    }
    if (!q->is_post && gx_streq(path, "/galaxy.json")) {
        gx_resp_head(slot, "200 OK", "application/json");
        gx_build_galaxy_json(slot);
        return 0;
    }
    if (!q->is_post && gx_streq(path, "/self.json")) {
        gx_resp_head(slot, "200 OK", "application/json");
        gx_build_self_json(slot);
        return 0;
    }
    /* GET /log.txt — the recent event ring as copy-pasteable text so a
     * node owner can one-tap share their node's history with a diagnoser.
     * Lazy (no recording beyond the existing ring); events-only (see
     * gx_serve_log). */
#ifdef _TK_HOSTED_LIBC_
    /* GET /console.txt — the node's recent CONSOLE output (tm_putstring
     * tee, console_ring.c). The remote-diagnosis API: the [mind] teach
     * gates, boot banners, every printed line — curl-able. Hosted ports
     * only (bare metal has no console ring; route absent there = 404). */
    if (!q->is_post && gx_streq(path, "/console.txt")) {
        static char cr_snap[32768 + 1];     /* file-static: stack lesson  */
        INT n = ui_console_read(cr_snap, (unsigned)sizeof cr_snap - 1);
        cr_snap[n] = 0;
        gx_qs(slot, "HTTP/1.0 200 OK\r\nContent-Type: text/plain; "
                    "charset=utf-8\r\nConnection: close\r\n\r\n");
        gx_qs(slot, "# p-kernel console (newest 32KB) node=");
        gx_qdec(slot, (UW)gx_my_id());
        gx_qs(slot, "\n");
        gx_flush(slot);
        /* emit in bounded chunks so one gx_qs never overruns the outbuf */
        for (INT off = 0; off < n; ) {
            INT room = GX_OUTBUF - (INT)g_cli[slot].ob_len - 16;
            if (room < 256) { if (gx_flush(slot) < 0) return 0; continue; }
            INT take = n - off; if (take > room) take = room;
            char saved = cr_snap[off + take];
            cr_snap[off + take] = 0;
            gx_qs(slot, cr_snap + off);
            cr_snap[off + take] = saved;
            off += take;
        }
        gx_flush(slot);
        return 0;
    }
    /* GET /modules.json — the fine-grained MODULE-VERSION REGISTRY
     * (modver.c). The observability side of the compatibility/evolution
     * architecture (compatibility.md): every subsystem's contract version,
     * made visible so the engineer page can show exactly which versions this
     * node speaks. Hosted-only (the engine-module rows are host-side), takes
     * NO input, emits a BOUNDED static table — no path/user data anywhere.
     * Loopback-bound like every other endpoint (galaxy_posix binds lo). */
    if (!q->is_post && gx_streq(path, "/modules.json")) {
        static UI_MODULE mods[UI_MODULE_MAX];
        static char build[UI_BUILD_ID_MAX];
        unsigned mcount = 0;
        ui_modules_read(mods, UI_MODULE_MAX, &mcount, build, sizeof build);
        gx_resp_head(slot, "200 OK", "application/json");
        gx_qs(slot, "{\"node\":");   gx_qdec(slot, (UW)gx_my_id());
        gx_qs(slot, ",\"build\":\"");
        {
            INT bn = 0; while (build[bn]) bn++;
            gx_json_str(slot, build, bn);
        }
        gx_qs(slot, "\",\"modules\":[");
        for (unsigned mi = 0; mi < mcount; mi++) {
            if (mi) gx_qs(slot, ",");
            gx_qs(slot, "{\"name\":\"");
            INT nn = 0; while (mods[mi].name[nn]) nn++;
            gx_json_str(slot, mods[mi].name, nn);
            gx_qs(slot, "\",\"version\":");
            gx_qdec(slot, (UW)mods[mi].version);
            gx_qs(slot, "}");
        }
        gx_qs(slot, "]}");
        return 0;
    }
#endif

    if (!q->is_post && gx_streq(path, "/log.txt")) {
        gx_serve_log(slot);
        return 0;
    }
    /* ark-profile.md §7.2: GET /manifesto — the embedded bytes + the
     * content-id they hash to, so the consent ack binds to the exact words
     * (the cert computes sha256 host-side and matches X-Manifesto-Id). */
    if (!q->is_post && gx_streq(path, "/manifesto")) {
        /* i18n (§7.5): ?lang=xx, else Accept-Language, else en, else ja.
         * Each version is its own byte string -> its own content-id; the
         * X-Manifesto-Id advertised is THIS version's id, and the ack binds
         * to exactly the words served. X-Manifesto-Lang names the version. */
        INT li = gx_resolve_lang(q);
        const U1 *mb = 0; UW ml = 0; U1 mid[PFS_ID_LEN];
        if (!ark_manifesto_at((UW)li, &mb, &ml, mid)) {
            ark_manifesto_at(0, &mb, &ml, mid); li = 0;   /* defensive */
        }
        gx_qs(slot, "HTTP/1.0 200 OK\r\nContent-Type: text/plain; charset=utf-8"
                    "\r\nX-Manifesto-Id: ");
        gx_hex_id(slot, mid);
        gx_qs(slot, "\r\nX-Manifesto-Lang: ");
        gx_qs(slot, ark_manifesto_code((UW)li));
        gx_qs(slot, "\r\nConnection: close\r\n\r\n");
        gx_flush(slot);
        UW off = 0;
        while (off < ml) {
            INT chunk = (INT)(ml - off); if (chunk > 1024) chunk = 1024;
            INT w = galaxy_io_write(slot, mb + off, chunk);
            if (w < 0) return 0;
            if (w == 0) { tk_dly_tsk(5); continue; }
            off += (UW)w;
        }
        return 0;
    }
    /* LM-8 (living-mind.md IX.3): GET /vocab — the embedded word lists +
     * their content-ids, so the UI and the kernel PROVABLY share the same
     * vocabulary (a mismatch is a detectable id disagreement, not a silent
     * fake binding). The page's datalists are populated from this. */
    if (!q->is_post && gx_streq(path, "/vocab")) {
        gx_resp_head(slot, "200 OK", "application/json");
        U1 kid[PFS_ID_LEN], vid[PFS_ID_LEN];
        r3_vocab_key_id_blob(kid); r3_vocab_val_id_blob(vid);
        gx_qs(slot, "{\"lang\":\"en\",\"v\":1,\"kid\":\"");
        gx_hex_id(slot, kid);
        gx_qs(slot, "\",\"vid\":\"");
        gx_hex_id(slot, vid);
        gx_qs(slot, "\",\"keys\":[");
        for (UW i = 0; i < r3_vocab_key_count(); i++) {
            if (i) gx_qs(slot, ",");
            gx_qs(slot, "\""); gx_qs(slot, r3_vocab_key_word((INT)i)); gx_qs(slot, "\"");
        }
        gx_qs(slot, "],\"vals\":[");
        for (UW i = 0; i < r3_vocab_val_count(); i++) {
            if (i) gx_qs(slot, ",");
            gx_qs(slot, "\""); gx_qs(slot, r3_vocab_val_word((INT)i)); gx_qs(slot, "\"");
        }
        gx_qs(slot, "]}");
        return 0;
    }
    /* §7.5: GET /langs — the available languages as {code:endonym,...} JSON,
     * each name in its OWN language; the UI populates its selector from this
     * and picks navigator.language. */
    if (!q->is_post && gx_streq(path, "/langs")) {
        gx_resp_head(slot, "200 OK", "application/json");
        gx_qs(slot, "{");
        UW n = ark_manifesto_count();
        for (UW li = 0; li < n; li++) {
            if (li) gx_qs(slot, ",");
            const char *code = ark_manifesto_code(li);
            const char *endo = ark_manifesto_endonym(li);
            gx_qs(slot, "\""); gx_qs(slot, code); gx_qs(slot, "\":\"");
            INT en = 0; while (endo[en]) en++;
            gx_json_str(slot, endo, en);
            gx_qs(slot, "\"");
        }
        gx_qs(slot, "}");
        return 0;
    }
    /* §7.2: GET /profile.json — the head profile, or {none:true}. */
    if (!q->is_post && gx_streq(path, "/profile.json")) {
        gx_resp_head(slot, "200 OK", "application/json");
        if (!ark_profile_head(&gx_prof)) { gx_qs(slot, "{\"none\":true}"); return 0; }
        U1 pid[PFS_ID_LEN]; pfs_id_compute(&gx_prof, (UW)sizeof gx_prof, pid);
        gx_qs(slot, "{\"seq\":");        gx_qdec(slot, (UW)gx_prof.seq);
        gx_qs(slot, ",\"node\":");       gx_qdec(slot, (UW)gx_prof.self_id);
        gx_qs(slot, ",\"handle_len\":"); gx_qdec(slot, (UW)gx_prof.handle_len);
        gx_qs(slot, ",\"name_len\":");   gx_qdec(slot, (UW)gx_prof.name_len);
        gx_qs(slot, ",\"msg_len\":");    gx_qdec(slot, (UW)gx_prof.msg_len);
        gx_qs(slot, ",\"consent\":{\"acked\":");
        gx_qdec(slot, (UW)(gx_prof.consent_ack ? 1 : 0));
        gx_qs(slot, ",\"manifesto_id\":\""); gx_hex_id(slot, gx_prof.manifesto_id);
        gx_qs(slot, "\"},\"id\":\""); gx_hex_id(slot, pid);
        gx_qs(slot, "\"}");
        return 0;
    }
    /* §7.2: POST /profile — validate mid, build + save, link the chapter. */
    if (q->is_post && gx_streq(path, "/profile")) {
        if (q->clen > GX_POST_PROF || q->body_len > GX_POST_PROF) {
            gx_resp_head(slot, "413 Payload Too Large", "application/json");
            gx_qs(slot, "{\"ok\":false}");
            return 0;
        }
        /* ack=1 required, mid must equal the served manifesto id. */
        char ackbuf[8];
        INT acked = (gx_form_field(q->body, q->body_len, "ack", ackbuf, 8) >= 0
                     && ackbuf[0] == '1');
        static char midhex[2 * PFS_ID_LEN + 8];
        INT mlen = gx_form_field(q->body, q->body_len, "mid", midhex,
                                 (INT)sizeof midhex);
        U1 mid[PFS_ID_LEN], cur[PFS_ID_LEN];
        ark_manifesto_id(cur);
        INT mid_ok = (mlen >= 2 * PFS_ID_LEN)
                  && gx_parse_hex_id(midhex, mlen, mid);
        /* §7.3: a wrong/absent mid -> 409 + the current id (consent is to
         * the exact words, not a brand). */
        if (!acked || !mid_ok) {
            gx_resp_head(slot, "409 Conflict", "application/json");
            gx_qs(slot, "{\"ok\":false,\"reason\":\"mid\",\"manifesto_id\":\"");
            gx_hex_id(slot, cur); gx_qs(slot, "\"}");
            return 0;
        }
        /* pseudonymous first-class: every disclosure field optional. */
        static char hbuf[ARK_HANDLE_MAX + 1], nbuf[ARK_NAME_MAX + 1];
        static char mbuf[ARK_MSG_MAX + 1];
        INT hl = gx_form_field(q->body, q->body_len, "handle", hbuf, sizeof hbuf);
        INT nl = gx_form_field(q->body, q->body_len, "name",   nbuf, sizeof nbuf);
        INT ml = gx_form_field(q->body, q->body_len, "msg",    mbuf, sizeof mbuf);
        U1 pid[PFS_ID_LEN]; U4 seq = 0;
        INT rc = ark_profile_save(1, mid,
                                  hl > 0 ? hbuf : 0, hl > 0 ? (UW)hl : 0,
                                  nl > 0 ? nbuf : 0, nl > 0 ? (UW)nl : 0,
                                  ml > 0 ? mbuf : 0, ml > 0 ? (UW)ml : 0,
                                  pid, &seq);
        if (rc != 1) {
            gx_resp_head(slot, "409 Conflict", "application/json");
            gx_qs(slot, "{\"ok\":false,\"reason\":\"mid\",\"manifesto_id\":\"");
            gx_hex_id(slot, cur); gx_qs(slot, "\"}");
            return 0;
        }
        gx_resp_head(slot, "200 OK", "application/json");
        gx_qs(slot, "{\"ok\":true,\"seq\":"); gx_qdec(slot, (UW)seq);
        gx_qs(slot, ",\"id\":\""); gx_hex_id(slot, pid); gx_qs(slot, "\"}");
        return 0;
    }
    /* §3.7 GET /ws — the additive WebSocket chat+event channel. The SSE
     * /events route above stays the fallback; /ws upgrades the SAME byte
     * transport. On a valid handshake we keep the slot, send ONE state
     * snapshot, and stream ring events as WS text frames. */
    if (!q->is_post && gx_streq(path, "/ws")) {
        if (!gx_ws_handshake(slot, g_req[slot], g_reqn[slot])) {
            /* a /ws GET without the Upgrade headers -> 400 (not a stream). */
            gx_resp_head(slot, "400 Bad Request", "text/plain");
            gx_qs(slot, "expected websocket upgrade\n");
            return 0;
        }
        g_cli[slot].is_ws      = 1;
        g_cli[slot].sse_cursor = gx_event_now_cursor(); /* start at "now"    */
        g_cli[slot].last_ping  = gx_now_ms();
        gx_ws_build_state();                 /* one snapshot on open       */
        gx_ws_send_stage(slot);
        return 1;
    }
    if (!q->is_post && gx_streq(path, "/events")) {
        gx_qs(slot, "HTTP/1.0 200 OK\r\nContent-Type: text/event-stream\r\n"
                    "Cache-Control: no-cache\r\nConnection: close\r\n\r\n");
        gx_qs(slot, ": galaxy stream open\n\n");
        g_cli[slot].is_sse     = 1;
        g_cli[slot].sse_cursor = gx_event_now_cursor(); /* start at "now"    */
        g_cli[slot].last_ping  = gx_now_ms();
        g_cli[slot].since      = g_cli[slot].last_ping;
        return 1;
    }
    if (q->is_post && gx_streq(path, "/teach")) {
        if (q->clen > GX_POST_SMALL || q->body_len > GX_POST_SMALL) {
            gx_resp_head(slot, "413 Payload Too Large", "application/json");
            gx_qs(slot, "{\"ok\":false}");
            return 0;
        }
#ifndef GALAXY_NO_STOP_GATE
        /* ROADMAP 0-14 S2 stage 2b (swarm-stop.md): a stopped node takes
         * no teaching from the web either - the same refusal as the shell's
         * `mind teach`. Red with -DGALAXY_NO_STOP_GATE ([stop-galaxy] G3). */
        if (swarm_stop_is_stopped()) {
            gx_resp_head(slot, "403 Forbidden", "application/json");
            gx_qs(slot, "{\"refused\":\"stopped\",\"see\":\"stop\"}");
            return 0;
        }
#endif
        /* ark-profile.md §7.3: the 共感 gate. The mind will not take a
         * human's words into permanent memory from someone who has not
         * been told what permanent means. consent != disclosure: an
         * ack-only empty profile unlocks teach (ark_consent_ok honors it).
         * /ask is NOT gated; the SHELL mouth is NOT gated (operator trust). */
        if (!ark_consent_ok()) {
            gx_resp_head(slot, "403 Forbidden", "application/json");
            gx_qs(slot, "{\"refused\":\"manifesto\",\"see\":\"/manifesto\"}");
            return 0;
        }
        /* LM-8 (IX.10): the form carries WORDS (k=sky&v=blue). Resolve to
         * token ids via the SHARED vocab BEFORE building the command; an
         * OOV word is REFUSED (403) with the word named — never hashed. */
        char kw[40], vw[40];
        INT kl = gx_form_field(q->body, q->body_len, "k", kw, sizeof kw);
        INT vl = gx_form_field(q->body, q->body_len, "v", vw, sizeof vw);
        INT k = (kl > 0) ? r3_vocab_key_id(kw, (UW)kl) : -1;
        INT v = (vl > 0) ? r3_vocab_val_id(vw, (UW)vl) : -1;
        if (kl > 0 && k < 0) {
            gx_resp_head(slot, "403 Forbidden", "application/json");
            gx_qs(slot, "{\"refused\":\"oov\",\"which\":\"key\",\"word\":\"");
            gx_json_str(slot, kw, kl); gx_qs(slot, "\"}");
            return 0;
        }
        if (vl > 0 && v < 0) {
            gx_resp_head(slot, "403 Forbidden", "application/json");
            gx_qs(slot, "{\"refused\":\"oov\",\"which\":\"answer\",\"word\":\"");
            gx_json_str(slot, vw, vl); gx_qs(slot, "\"}");
            return 0;
        }
        if (k >= 0 && v >= 0) {
            /* §6: build "teach k v" (token ids) and drive THE production
             * mouth. §5: tag the provenance as a WEB teach. */
            ark_teach_src_set(ARK_PROV_SRC_WEB);
            char cmd[24]; INT cn = 0;
            cmd[cn++]='t';cmd[cn++]='e';cmd[cn++]='a';cmd[cn++]='c';cmd[cn++]='h';cmd[cn++]=' ';
            cn += gx_itoa(cmd+cn, k); cmd[cn++]=' ';
            cn += gx_itoa(cmd+cn, v);
            mind_cmd((const UB *)cmd, (UW)cn);
        }
        gx_resp_head(slot, "200 OK", "application/json");
        gx_qs(slot, "{\"ok\":true,\"pending\":"); gx_qdec(slot, (UW)r3_facts_pending());
        gx_qs(slot, ",\"rounds\":");              gx_qdec(slot, dmn_r3_rounds());
        gx_qs(slot, "}");
        return 0;
    }
    if (q->is_post && gx_streq(path, "/ask")) {
        if (q->clen > GX_POST_SMALL || q->body_len > GX_POST_SMALL) {
            gx_resp_head(slot, "413 Payload Too Large", "application/json");
            gx_qs(slot, "{\"ok\":false}");
            return 0;
        }
        /* LM-8 (IX.10): ask carries a key WORD; resolve to a token id, OOV
         * refused (403); the answer is returned as a WORD. */
        UB ak = 0, av = 0; UW ash = 0;
        char kw[40];
        INT kl = gx_form_field(q->body, q->body_len, "k", kw, sizeof kw);
        INT k = (kl > 0) ? r3_vocab_key_id(kw, (UW)kl) : -1;
        if (kl > 0 && k < 0) {
            gx_resp_head(slot, "403 Forbidden", "application/json");
            gx_qs(slot, "{\"refused\":\"oov\",\"which\":\"key\",\"word\":\"");
            gx_json_str(slot, kw, kl); gx_qs(slot, "\"}");
            return 0;
        }
        if (k >= 0) {
            char cmd[16]; INT cn = 0;
            cmd[cn++]='a';cmd[cn++]='s';cmd[cn++]='k';cmd[cn++]=' ';
            cn += gx_itoa(cmd+cn, k);
            mind_cmd((const UB *)cmd, (UW)cn);        /* §6: production mouth */
            mind_last_answer(&ak, &av, &ash);         /* read the snapshot   */
        }
        gx_resp_head(slot, "200 OK", "application/json");
        gx_qs(slot, "{\"pred\":"); gx_qdec(slot, (UW)av);
        gx_qs(slot, ",\"word\":\""); gx_qs(slot, r3_vocab_val_word((INT)av));
        gx_qs(slot, "\",\"share\":"); gx_qdec(slot, ash);
        gx_qs(slot, "}");
        return 0;
    }

    /* §3.4: anything else is 404. NO file serving, NO directory walks. */
    gx_resp_head(slot, "404 Not Found", "text/plain");
    gx_qs(slot, "not found\n");
    return 0;
}

/* ------------------------------------------------------------------ */
/* small string helpers (file-static; no libc dependency beyond ours)   */
/* ------------------------------------------------------------------ */

static INT gx_streq(const char *a, const char *b)
{
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return (*a == 0 && *b == 0);
}
static INT gx_itoa(char *out, INT v)
{
    if (v == 0) { out[0]='0'; return 1; }
    char t[12]; INT i = 0, n = 0;
    if (v < 0) { out[n++]='-'; v = -v; }
    while (v) { t[i++] = (char)('0' + v % 10); v /= 10; }
    while (i) out[n++] = t[--i];
    return n;
}

/* ------------------------------------------------------------------ */
/* the server task (§3.3)                                               */
/* ------------------------------------------------------------------ */

void galaxy_init(void)
{
    const char *off = getenv("PKERNEL_GALAXY");
    if (off && off[0] == '0') { galaxy_on = 0; galaxy_port = 0; return; }

    const char *pe = getenv("PKERNEL_GALAXY_PORT");
    if (pe && atoi(pe) > 0) {
        galaxy_port = atoi(pe);
    } else {
        UB id = gx_my_id();
        galaxy_port = 7800 + (INT)id - 1;          /* §D1 per-node offset   */
    }
    /* §3.7 honesty: certify the WebSocket handshake math at boot (two
     * SHA-1 vectors + the exact RFC 6455 §1.3 accept example). A miscompiled
     * hash would silently break /ws; this prints the verdict so it can never
     * ship unnoticed. The SSE fallback is unaffected either way. */
    if (gx_sha1_self_test() == 0)
        tm_putstring((UB *)"[galaxy] ws handshake KAT ok (sha1+base64)\r\n");
    else
        tm_putstring((UB *)"[galaxy] WARN ws handshake KAT FAILED — /ws disabled-equivalent\r\n");

    gx_tok_make();                                  /* the pass, before bind */
    galaxy_on = 1;                                 /* hooks live from here  */
}

/* g_req[]/g_reqn[] (the per-slot request scratch — static, never a task
 * stack buffer, the hosted-relay stack-overflow lesson) are defined above,
 * before gx_route, because the /ws handshake reads the raw bytes there. */

/* ark-entry.md 7.2 3: one big receive buffer for a /ark/rec POST (16 KB), taken by one
 * slot at a time; the others get 503 while it is in use. */
#if defined(_TK_HOSTED_LIBC_) && !defined(_WINDOWS_X86_64_)
static char gx_big[GX_ARK_POST_MAX + GX_REQ_MAX];
static INT  gx_big_slot = -1;
#define GX_RQ(i)     ((i) == gx_big_slot ? gx_big : g_req[i])
#define GX_RQCAP(i)  ((i) == gx_big_slot ? (INT)sizeof gx_big : GX_REQ_MAX)
#define GX_BIG_FREE(s) do { if ((s) == gx_big_slot) gx_big_slot = -1; } while (0)
static INT gx_is_arkrec(const GX_REQ *q)
{
    const char *p = q->path;
    return p[0]=='/'&&p[1]=='a'&&p[2]=='r'&&p[3]=='k'&&p[4]=='/'&&p[5]=='r'&&p[6]=='e'&&p[7]=='c';
}
/* the headers are complete in the full slot buffer: let the parse decide (a /ark/rec
 * POST moves to the big buffer instead of the old 400) */
static INT gx_hdr_in(const char *b, INT n)
{
    for (INT j = 0; j + 3 < n; j++)
        if (b[j]=='\r'&&b[j+1]=='\n'&&b[j+2]=='\r'&&b[j+3]=='\n') return 1;
    return 0;
}
#define GX_ARK_HDR_IN(b, n) gx_hdr_in((b), (n))
/* a full buffer is fine only in the big one, or for an oversize /ark/rec POST (413) */
#define GX_ARK_FULL_OK(i, q) ((i) == gx_big_slot || ((q)->is_post && gx_is_arkrec(q)))
static INT gx_big_take(INT i)
{
    if (gx_big_slot >= 0 && gx_big_slot != i && g_cli[gx_big_slot].in_use) return 0;
    for (INT k = 0; k < g_reqn[i]; k++) gx_big[k] = g_req[i][k];
    gx_big_slot = i;
    return 1;
}
#else
#define GX_RQ(i)     (g_req[i])
#define GX_RQCAP(i)  GX_REQ_MAX
#define GX_BIG_FREE(s) do { } while (0)
#define GX_ARK_HDR_IN(b, n) 0
#define GX_ARK_FULL_OK(i, q) 0
#endif

void galaxy_task(INT stacd, void *exinf)
{
    (void)stacd; (void)exinf;
    if (!galaxy_on) return;                         /* opted out             */

    if (galaxy_io_init(galaxy_port) < 0) {
        /* a bind failure (e.g. port busy) must not destabilize the node;
         * just report and stop serving. */
        galaxy_on = 0;
        return;
    }
    for (INT i = 0; i < GALAXY_MAX_CLIENTS; i++) { g_cli[i].in_use = 0; g_reqn[i] = 0; }

    for (;;) {
#ifndef GX_NC_NO_EVICT
        /* 11-21 (ark-entry 7.14, tests/host/run_galaxy_slots.sh S2): every slot
         * taken and a connection waiting -> the oldest SSE stream gives way (an
         * EventSource opens again by itself); before, the new one was reset. */
        {
            INT used = 0, old = -1;
            for (INT i = 0; i < GALAXY_MAX_CLIENTS; i++) {
                if (!g_cli[i].in_use) continue;
                used++;
                if (g_cli[i].is_sse && (old < 0 || (W)(g_cli[i].since - g_cli[old].since) < 0)) old = i;
            }
            if (used == GALAXY_MAX_CLIENTS && old >= 0 && galaxy_io_pending() > 0) {
                galaxy_io_close(old); g_cli[old].in_use = 0;
            }
        }
#endif
        /* accept up to one new connection per tick. */
        INT s = galaxy_io_accept();
        if (s >= 0) {
            GX_BIG_FREE(s);
            g_cli[s].in_use = 1; g_cli[s].is_sse = 0; g_cli[s].is_ws = 0;
            g_cli[s].ob_len = 0; g_reqn[s] = 0;
            g_cli[s].since = gx_now_ms();
        }

        UW now = gx_now_ms();

        for (INT i = 0; i < GALAXY_MAX_CLIENTS; i++) {
            if (!g_cli[i].in_use) continue;

            if (!g_cli[i].is_sse && !g_cli[i].is_ws) {
                /* a connection that never finishes its request holds one of the few
                 * slots: four silent ones shut everybody out */
                if (now - g_cli[i].since > GX_REQ_MS) {
                    galaxy_io_close(i); g_cli[i].in_use = 0; continue;
                }
                /* read request bytes into the slot scratch (or the one big
                 * buffer a /ark/rec POST took, ark-entry.md 7.2 3) */
                char *rq = GX_RQ(i);
                INT  rcap = GX_RQCAP(i);
                INT room = rcap - 1 - g_reqn[i];
                if (room > 0) {
                    INT n = galaxy_io_read(i, rq + g_reqn[i], room);
                    if (n < 0) { galaxy_io_close(i); g_cli[i].in_use = 0; continue; }
                    if (n > 0) g_reqn[i] += n;
                }
                rq[g_reqn[i]] = 0;
                INT full = g_reqn[i] >= rcap - 1;
                if (full && !GX_ARK_HDR_IN(rq, g_reqn[i])) {
                    /* over-long request line -> 400, close (§3.6). */
                    gx_resp_head(i, "400 Bad Request", "text/plain");
                    gx_qs(i, "bad request\n"); gx_flush(i);
                    galaxy_io_close(i); g_cli[i].in_use = 0; continue;
                }
                /* a request is complete once we have the header terminator
                 * (and, for POST, the declared body). */
                INT have_hdr = 0, hdr_end = 0;
                for (INT j = 0; j + 3 < g_reqn[i]; j++)
                    if (rq[j]=='\r'&&rq[j+1]=='\n'&&
                        rq[j+2]=='\r'&&rq[j+3]=='\n') { have_hdr=1; hdr_end=j+4; break; }
                if (!have_hdr) continue;            /* wait for more         */

                GX_REQ q;
                if (gx_parse(rq, g_reqn[i], &q) < 0) {
                    gx_resp_head(i, "400 Bad Request", "text/plain");
                    gx_qs(i, "bad request\n"); gx_flush(i);
                    galaxy_io_close(i); g_cli[i].in_use = 0; continue;
                }
                if (q.is_post && (g_reqn[i] - hdr_end) < q.clen
                    && q.clen <= GX_POST_PROF && !full)
                    continue;                       /* wait for the body     */
#if defined(_TK_HOSTED_LIBC_) && !defined(_WINDOWS_X86_64_)
                /* a /ark/rec POST up to 16 KB: wait for all of it in the big buffer */
                if (q.is_post && (g_reqn[i] - hdr_end) < q.clen && q.clen <= GX_ARK_POST_MAX
                    && gx_is_arkrec(&q)) {
                    if (gx_big_slot == i || gx_big_take(i)) continue;
                    gx_ark_status(i, "503 Service Unavailable", "another record is being received; try again");
                    gx_flush(i); galaxy_io_close(i); g_cli[i].in_use = 0; continue;
                }
#endif
                if (full && !GX_ARK_FULL_OK(i, &q)) {          /* the old rule: too long -> 400 */
                    gx_resp_head(i, "400 Bad Request", "text/plain");
                    gx_qs(i, "bad request\n"); gx_flush(i);
                    galaxy_io_close(i); g_cli[i].in_use = 0; continue;
                }

                if (gx_guard(i, &q, rq, g_reqn[i])) {   /* §7.2 6       */
                    gx_flush(i);
                    galaxy_io_close(i); g_cli[i].in_use = 0; continue;
                }
                INT keep = gx_route(i, &q);
                gx_flush(i);
                if (!keep) { galaxy_io_close(i); g_cli[i].in_use = 0; }
                /* a /ws upgrade flips is_ws and KEEPS the slot; reset the
                 * scratch so the WS frame reader starts clean (the consumed
                 * HTTP request bytes are no longer needed). */
                else if (g_cli[i].is_ws) g_reqn[i] = 0;
                continue;
            }

            /* §3.7 WebSocket: read masked client frames + drain the ring as
             * server text frames. Frame reassembly accumulates into the same
             * per-slot scratch; an oversize/over-fragmented frame drops the
             * client (it can never wedge the task). */
            if (g_cli[i].is_ws) {
                /* read available bytes into the slot scratch. */
                INT room = GX_REQ_MAX - g_reqn[i];
                if (room > 0) {
                    INT n = galaxy_io_read(i, g_req[i] + g_reqn[i], room);
                    if (n < 0) { galaxy_io_close(i); g_cli[i].in_use = 0; continue; }
                    if (n > 0) g_reqn[i] += n;
                }
                /* decode as many complete frames as the buffer holds. */
                INT closed = 0;
                for (;;) {
                    INT avail = g_reqn[i];
                    if (avail < 2) break;                  /* need the 2-byte hdr */
                    const unsigned char *p = (const unsigned char *)g_req[i];
                    UB op   = (UB)(p[0] & 0x0F);
                    INT mask = (p[1] & 0x80) ? 1 : 0;
                    INT hlen = 2;
                    UW  plen = (UW)(p[1] & 0x7F);
                    if (plen == 126) {
                        if (avail < 4) break;
                        plen = ((UW)p[2] << 8) | (UW)p[3];
                        hlen = 4;
                    } else if (plen == 127) {
                        /* 64-bit length: anything this big is a protocol abuse
                         * on a loopback chat channel -> drop. */
                        galaxy_io_close(i); g_cli[i].in_use = 0; closed = 1; break;
                    }
                    /* RFC 6455 §5.1: a client frame MUST be masked. */
                    if (!mask) { galaxy_io_close(i); g_cli[i].in_use = 0; closed = 1; break; }
                    INT need = hlen + 4 + (INT)plen;       /* + 4-byte mask key   */
                    if (plen > (UW)(GX_REQ_MAX - hlen - 4)) {
                        /* a frame too big to ever buffer -> drop the client.   */
                        galaxy_io_close(i); g_cli[i].in_use = 0; closed = 1; break;
                    }
                    if (avail < need) break;               /* wait for the rest  */

                    const unsigned char *mk = p + hlen;
                    unsigned char *pl = (unsigned char *)g_req[i] + hlen + 4;
                    for (UW b = 0; b < plen; b++) pl[b] ^= mk[b & 3];  /* unmask  */

                    if (op == WS_OP_CLOSE) {
                        gx_ws_send_ctrl(i, WS_OP_CLOSE, 0, 0); gx_flush(i);
                        galaxy_io_close(i); g_cli[i].in_use = 0; closed = 1; break;
                    } else if (op == WS_OP_PING) {
                        INT cn = (INT)plen; if (cn > 125) cn = 125;
                        gx_ws_send_ctrl(i, WS_OP_PONG, (const char *)pl, cn);
                    } else if (op == WS_OP_TEXT || op == WS_OP_CONT) {
                        gx_ws_on_message(i, (const char *)pl, (INT)plen);
                    }   /* WS_OP_PONG / WS_OP_BIN: ignored                       */

                    /* slide the consumed frame off the front of the scratch. */
                    INT consumed = need;
                    INT rest = g_reqn[i] - consumed;
                    for (INT b = 0; b < rest; b++) g_req[i][b] = g_req[i][consumed + b];
                    g_reqn[i] = rest;
                }
                if (closed) continue;

                /* drain the UI event ring into this client as WS text frames
                 * (the SAME ring the SSE path drains; NO second ring). */
                GX_CLIENT *c = &g_cli[i];
                for (;;) {
                    UI_EVENT ev;
                    U4 retry = c->sse_cursor;
                    INT er = gx_next_event(&c->sse_cursor, &ev, &retry);
                    if (er <= 0) break;
                    gx_ws_build_event(&ev);
                    if (gx_ws_send_stage(i) < 0) {
                        c->sse_cursor = retry;
                        break;                            /* outbuf full: later */
                    }
                    if (c->ob_len > GX_OUTBUF - 256) break;
                }
                /* keepalive PING every 15s so dead clients fail on write. */
                if (now - c->last_ping >= 15000) {
                    c->last_ping = now;
                    gx_ws_send_ctrl(i, WS_OP_PING, 0, 0);
                }
                if (gx_flush(i) < 0) { galaxy_io_close(i); c->in_use = 0; }
                continue;
            }

            /* SSE: drain the UI event ring into this client. */
            GX_CLIENT *c = &g_cli[i];
#ifndef GX_NC_SSE_NO_READ
            /* 11-21 (run_galaxy_slots.sh S1): read (and drop) what the client
             * sends, so a closed stream frees its slot now, not when a keepalive
             * write fails 15-30 s later */
            {
                INT n = galaxy_io_read(i, g_req[i], GX_REQ_MAX - 1);
                if (n < 0) { galaxy_io_close(i); c->in_use = 0; continue; }
            }
#endif
            for (;;) {
                UI_EVENT ev;
                /* room first: an event taken without it would be cut in half */
                if (c->ob_len > GX_OUTBUF - 256) break;
                INT er = gx_next_event(&c->sse_cursor, &ev, 0);
                if (er <= 0) break;
                gx_sse_event(i, &ev);
            }
            /* keepalive comment every 15s so dead clients fail on write. */
            if (now - c->last_ping >= 15000) {
                c->last_ping = now;
                gx_qs(i, ": ping\n\n");
            }
            if (gx_flush(i) < 0) { galaxy_io_close(i); c->in_use = 0; }
        }

        tk_dly_tsk(50);                             /* §3.3: <=20 drains/s   */
    }
}
