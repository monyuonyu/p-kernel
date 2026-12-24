/*
 * galaxy_unit_test.c — what galaxy.c puts on the wire (arch/common/galaxy.c is
 * included whole; the socket and the node behind it are stand-ins, everything the
 * test does not reach is left unresolved by the linker).
 * Run: tests/host/run_galaxy_unit.sh
 */
#include <stdio.h>
#include <string.h>
#include "../../arch/common/galaxy.c"

static char out[1 << 17]; static int outn;
int  galaxy_io_write(int s, const void *b, int n) { (void)s; memcpy(out + outn, b, (size_t)n); outn += n; return n; }
static UI_SNAPSHOT snap;
int  ui_snapshot(UI_SNAPSHOT *o) { *o = snap; return 0; }
ER   tk_dly_tsk(RELTIM t) { (void)t; return E_OK; }

static int fails;
static void check(const char *what, int ok) { printf("[gx-unit] %s %s\n", ok ? "PASS" : "FAIL", what); fails += !ok; }

/* strict UTF-8 (RFC 3629), written apart from the one in galaxy.c */
static int utf8(const char *p, int n)
{
    const unsigned char *s = (const unsigned char *)p;
    for (int i = 0; i < n; ) {
        unsigned c = s[i], cp; int k;
        if (c < 0x80) { i++; continue; }
        if (c >> 5 == 6) { k = 1; cp = c & 31; } else if (c >> 4 == 14) { k = 2; cp = c & 15; }
        else if (c >> 3 == 30) { k = 3; cp = c & 7; } else return 0;
        if (i + k >= n + 0 && i + k > n - 1) return 0;
        for (int j = 1; j <= k; j++) { if (s[i + j] >> 6 != 2) return 0; cp = cp << 6 | (s[i + j] & 63); }
        if (cp < (k == 1 ? 0x80u : k == 2 ? 0x800u : 0x10000u) || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000)) return 0;
        i += k + 1;
    }
    return 1;
}
/* every frame in out[] is a TEXT frame of valid UTF-8; the payloads joined in txt */
static char txt[1 << 16];
static int frames_ok(void)
{
    int i = 0, tn = 0, ok = 1;
    while (i + 2 <= outn) {
        int n = out[i + 1] & 127, h = 2;
        if (n == 126) { n = ((unsigned char)out[i + 2] << 8) | (unsigned char)out[i + 3]; h = 4; }
        if ((unsigned char)out[i] != 0x81 || !utf8(out + i + h, n)) ok = 0;
        memcpy(txt + tn, out + i + h, (size_t)n); tn += n;
        i += h + n;
    }
    txt[tn] = 0;
    return ok && i == outn;
}

static int got_len;
static const char *reply[8]; static int reply_n[8], nreply;
int student_chat_generate(const char *t, int n, void (*emit)(void *, const char *, int), void *c)
{
    (void)t; got_len = n;
    for (int i = 0; i < nreply; i++) emit(c, reply[i], reply_n[i]);
    return nreply;
}
int frontier_consult(const char *t, int n, void (*f)(void *, const char *, int), void *c)
{
    static const char fr[] = "{\"type\":\"tok\",\"src\":\"frontier\",\"text\":\"\xE3\x81\x82\xE3\x81\"}";
    (void)t; got_len = n;
    f(c, fr, (int)sizeof fr - 1);
    return 1;
}
static int chat(const char *msg) { outn = 0; g_cli[0].ob_len = 0; gx_ws_on_message(0, msg, (INT)strlen(msg)); gx_flush(0); return frames_ok(); }

int main(void)
{
    /* /galaxy.json with a full peer table */
    snap.peer_count = UI_PEER_MAX;
    for (int i = 0; i < UI_PEER_MAX; i++)
        snap.peers[i] = (UI_PEER){ .id = 60000 + i, .state = 1, .region = 60000, .fresh_ms = 4000000000u, .pressure = 100,
                                   .threat = 100, .atrisk = 1, .device = 3, .rtt_ms = 60000 };
    gx_build_galaxy_json(0); gx_flush(0);
    int np = 0; out[outn] = 0;
    for (char *p = out; (p = strstr(p, "\"rtt\":")) != 0; p++) np++;
    check("/galaxy.json holds all 64 peers and its end", np == UI_PEER_MAX && outn > 2 && !strcmp(out + outn - 1, "}") && strstr(out, "\"dropped\":"));
    snap.peer_count = 0;

    /* a handle stored cut in the middle of a letter (before the fix) */
    memcpy(snap.star, "\xD0\x9F\xD1\x83\xD1", 5);
    outn = 0; gx_ws_build_state(); gx_ws_send_stage(0); gx_flush(0);
    check("the state frame is UTF-8 with a cut handle", frames_ok() && strstr(txt, "\xD0\x9F\xD1\x83\xEF\xBF\xBD\""));

    /* the student's bytes: a letter over two chunks, garbage, a letter cut at the end */
    reply[0] = "a\xE3\x81"; reply_n[0] = 3; reply[1] = "\x82" "b\xFF\xC0\x80\xED\xA0\x80"; reply_n[1] = 8;
    reply[2] = "\xF0\x9F\x98"; reply_n[2] = 3; nreply = 3;
    int ok = chat("{\"t\":\"chat\",\"text\":\"hi\"}");
    check("a chat reply is UTF-8 frames", ok);
    check("a letter over two chunks arrives whole", strstr(txt, "\xE3\x81\x82") != 0);
    check("the reply ends with done", strstr(txt, "{\"type\":\"done\"}") != 0);

    check("a consult frame cut in a letter is UTF-8", chat("{\"t\":\"consult\",\"text\":\"hi\"}") && strstr(txt, "\"src\":\"frontier\"") && strstr(txt, "\"}"));

    /* 240 kana, what #chatin allows */
    char m[1024] = "{\"t\":\"chat\",\"text\":\"";
    for (int i = 0; i < 240; i++) strcat(m, "\xE3\x81\x82");
    strcat(m, "\"}");
    chat(m);
    check("the mind gets all 240 kana of a message", got_len == 720);

    /* POST fields: the cut is between letters */
    char f[25];
    const char *b = "handle=%D0%90%D0%BB%D0%B5%D0%BA%D1%81%D0%B0%D0%BD%D0%B4%D1%80+%D0%9F%D1%83%D1%88%D0%BA%D0%B8%D0%BD&x=1";
    INT n = gx_form_field(b, (INT)strlen(b), "handle", f, sizeof f);
    check("a handle is cut between letters", n == 23 && utf8(f, n));
    return fails != 0;
}
