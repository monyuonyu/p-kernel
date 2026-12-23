/*
 * sio_test.c — [sio]: the hosted console (arch/linux/<arch>/sio.c, SIO_C) on a
 * terminal whose reader is slow. stdin and stdout are one open terminal, so
 * sio_init's O_NONBLOCK is on stdout too.
 *   S1 every byte arrives when the reader pauses for a second
 *   S2 the terminal has its old flags back after exit()
 *   S3 sio_recv_frame returns the number of bytes it read
 *   S4 a terminal that never reads again does not hold the node for long
 */
#include SIO_C
#undef errno
#include <pty.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <signal.h>

int tk_dly_tsk(long ms) { return usleep((unsigned)ms * 1000); }
void console_ring_note(const unsigned char *b, int n) { (void)b; (void)n; }

#define LINES 4000
static int bad;
static void ck(int ok, const char *what)
{
    printf("[sio] %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) bad = 1;
}
static void on_alrm(int s) { (void)s; }

/* the "node": fd 0/1 are the terminal; what 1: print, 2: S3, 3: S4 */
static void node(int s, int what)
{
    UB line[64];
    struct sigaction sa = { .sa_handler = on_alrm, .sa_flags = SA_RESTART };
    struct itimerval it = { { 0, 10000 }, { 0, 10000 } };
    dup2(s, 0); dup2(s, 1); close(s);
    sio_init();
    sigaction(SIGALRM, &sa, NULL);
    setitimer(ITIMER_REAL, &it, NULL);             /* the kernel's tick */
    if (what == 2) {
        INT (*recv)(UB *, INT) = (INT (*)(UB *, INT))sio_recv_frame;
        for (int i = 0, n; i < 100; i++) {
            n = recv(line, 8);
            if (n != 0) exit(n == 3 && memcmp(line, "abc", 3) == 0 ? 0 : 1);
            usleep(20000);
        }
        exit(1);
    }
    memset(line, 'x', sizeof(line)); line[63] = '\n';
    for (int i = 0; i < LINES; i++) sio_send_frame(line, 64);
    exit(0);
}

int main(void)
{
    static char b[65536];
    int m, s, st;
    long got = 0;
    ssize_t n;
    pid_t p;
    struct termios raw;

    if (openpty(&m, &s, NULL, NULL, NULL)) { perror("openpty"); return 2; }
    tcgetattr(s, &raw); cfmakeraw(&raw); tcsetattr(s, TCSANOW, &raw);
    int before = fcntl(s, F_GETFL, 0);
    fflush(stdout);
    if ((p = fork()) == 0) { close(m); node(s, 1); }
    sleep(1);
    fcntl(m, F_SETFL, O_NONBLOCK);
    for (int idle = 0; idle < 50; ) {
        n = read(m, b, sizeof(b));
        if (n > 0) { got += n; idle = 0; }
        else { idle++; usleep(10000); }
    }
    waitpid(p, &st, 0);
    printf("[sio] %ld of %d bytes\n", got, LINES * 64);
    ck(st == 0 && got == LINES * 64, "S1 every byte arrives on a terminal that pauses 1 s");
    ck(fcntl(s, F_GETFL, 0) == before, "S2 the terminal's flags are back after exit");

    fflush(stdout);
    if ((p = fork()) == 0) { close(m); node(s, 2); }
    usleep(100000);
    (void)!write(m, "abc", 3);
    waitpid(p, &st, 0);
    ck(st == 0, "S3 sio_recv_frame returns the count (3)");
    fcntl(s, F_SETFL, before);

    struct timeval a, z;
    fflush(stdout);
    gettimeofday(&a, NULL);
    if ((p = fork()) == 0) { close(m); node(s, 3); }
    waitpid(p, &st, 0);
    gettimeofday(&z, NULL);
    ck(st == 0 && z.tv_sec - a.tv_sec <= 8, "S4 a terminal nobody reads holds the node once, for 5 s");
    return bad;
}
