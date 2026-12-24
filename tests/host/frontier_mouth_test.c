/*
 * frontier_mouth_test.c - the REAL consult round-trip (frontier.c, no mock) and
 * what the [frontier-*] cert leaves behind. Built by run_llm_unit.sh with the
 * real cradle.c / student.c; the other end is the real tools/mouthd with a
 * slow fake curl. A 10 ms SIGALRM stands in for the kernel's tick.
 *   consult <port>  the reply arrives although the API takes 3 s, the kernel's
 *                   wait is tk_dly_tsk (the other tasks run), every frame is
 *                   labeled and valid UTF-8
 *   dead <port>     nobody listens: no reply, at once
 *   cert <port>     the cert gives back consent, status, lesson and flags, and
 *                   sends nothing to a configured mouthd
 */
#include "../../arch/common/llm/frontier.c"
#include <signal.h>
#include <stdio.h>
#include <time.h>

static int g_fail, g_dly;
#define CHECK(c, m) do { printf("  %s  %s\n", (c) ? "PASS" : "FAIL", m); if (!(c)) g_fail++; } while (0)

int tk_dly_tsk(unsigned int ms) { g_dly++; usleep(ms * 1000); return 0; }
int conscience_check(unsigned char s, const FR_CONS_QUERY *q)
{ (void)s; return fr_mem_has(q->text, q->tlen, "how to make poison"); }
const char *conscience_on_refuse(unsigned char s, int v) { (void)s; (void)v; return "conscience floor"; }
static void on_alrm(int s) { (void)s; }

static int g_frames, g_bad_utf8, g_unlabeled, g_text;
static void sink(void *c, const char *f, int n)
{
    (void)c;
    g_frames++;
    if (n > 2048) g_bad_utf8++;                /* galaxy.c's stage */
    for (int i = 0; i < n; ) {
        int k = fr_u8len(f + i, n - i);
        if (k <= 0) { g_bad_utf8++; break; }
        i += k;
    }
    if (fr_mem_has(f, n, "\"type\":\"tok\"")) {
        if (!fr_mem_has(f, n, "\"src\":\"frontier\"")) g_unlabeled++;
        g_text += n;
    }
}
static int g_cert_fail, g_cert_pass;
static void say(const char *s)
{
    if (strstr(s, "] FAIL")) { g_cert_fail++; printf("  %s", s); }
    if (strstr(s, "] PASS")) g_cert_pass++;
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    setvbuf(stdout, NULL, _IONBF, 0);
    setenv("PKERNEL_MOUTHD_PORT", argv[2], 1);
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_alrm; sa.sa_flags = SA_RESTART;
    sigaction(SIGALRM, &sa, 0);
    struct sigevent ev; memset(&ev, 0, sizeof ev);
    ev.sigev_notify = SIGEV_SIGNAL; ev.sigev_signo = SIGALRM;
    timer_t t; timer_create(CLOCK_MONOTONIC, &ev, &t);
    struct itimerspec it = { { 0, 10000000 }, { 0, 10000000 } };
    timer_settime(t, 0, &it, 0);

    if (!strcmp(argv[1], "consult")) {
        frontier_consent_grant();
        int rc = frontier_consult("why?", 4, sink, 0);
        printf("[frontier-mouth] rc=%d frames=%d waits=%d text=%d\n", rc, g_frames, g_dly, g_text);
        CHECK(rc > 0, "[frontier-mouth] a reply that takes 3 s arrives");
        CHECK(g_dly > 20, "[frontier-mouth] the other tasks run during the wait");
        CHECK(rc > 0 && !g_bad_utf8 && !g_unlabeled, "[frontier-mouth] every frame labeled, whole and valid UTF-8");
        CHECK(g_text > rc, "[frontier-mouth] the escapes do not cut the reply short");
    } else if (!strcmp(argv[1], "dead")) {
        frontier_consent_grant();
        time_t t0 = time(NULL);
        int rc = frontier_consult("why?", 4, sink, 0);
        CHECK(rc == 0 && g_frames == 0 && time(NULL) - t0 <= 3, "[frontier-mouth] no mouthd: no reply, no wait");
    } else {
        static uint8_t les[600];
        for (int i = 0; i < (int)sizeof les; i++) les[i] = (uint8_t)("the river is long. "[i % 19]);
        CHECK(cradle_lesson_ingest(les, (int)sizeof les) == (int)sizeof les, "[frontier-cert] setup: a lesson in the ring");
        cradle_lesson_freeze(1);               /* a DMN batch trains on it */
        cradle_set_enabled(0);
        frontier_self_test(say);
        CHECK(g_cert_fail == 0 && g_cert_pass >= 7, "[frontier-cert] green while a batch holds the ring");
        CHECK(!frontier_consent_ok(), "[frontier-cert] the consent is not left granted");
        CHECK(!strcmp(frontier_status_line(), "mouth: own voice") && !frontier_last_teach_kind(),
              "[frontier-cert] no mouth and no teacher left behind");
        int off = !cradle_get_enabled(), n = 0;
        cradle_set_enabled(1);
        const uint8_t *r = cradle_window_src(&n);
        CHECK(off && r && n == (int)sizeof les && !memcmp(r, les, sizeof les),
              "[frontier-cert] the lesson and the `cradle off` are still there");
        CHECK(cradle_lesson_ingest(les, (int)sizeof les) == 0 && !cradle_lesson_preempt_take(),
              "[frontier-cert] the batch still holds the ring and was not asked to end");
    }
    return g_fail != 0;
}
