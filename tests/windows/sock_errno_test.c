/*
 * tests/windows/sock_errno_test.c — the Winsock shim gives the shared network
 * files the errno they decide on (arch/windows/x86_64/compat/win_net.h).
 * Winsock reports errors in WSAGetLastError() only, so "nothing to read yet"
 * looked like a closed connection to galaxy_posix.c, and net_relay_tcp.c took
 * a connect in progress for a failed one.
 * Links arch/linux/x86_64/galaxy_posix.c as is:
 *   E1 a read with nothing there is 0, not -1; then the bytes arrive
 *   E2 a write to a full socket is 0, not -1
 *   E3 a read after the peer closed is -1
 *   E4 a non-blocking connect says EINPROGRESS and completes
 * CI: the windows-durable job. Build (MinGW), from the repo root:
 *   gcc -O1 -std=gnu11 -Wno-incompatible-pointer-types \
 *     -include arch/windows/x86_64/win_predef.h \
 *     -idirafter arch/windows/x86_64/compat -o sock_errno_test.exe \
 *     tests/windows/sock_errno_test.c arch/linux/x86_64/galaxy_posix.c \
 *     arch/windows/x86_64/net_win.c -lws2_32
 * Run: sock_errno_test.exe [port]. Prints PASS/FAIL lines, exit 0 when all pass.
 */
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the shim defines it; the old one did not */
#ifndef EINPROGRESS
#define EINPROGRESS 115
#endif
extern int *__errno_location(void);

void win_net_startup(void);
int galaxy_io_init(int port);
int galaxy_io_accept(void);
int galaxy_io_read(int slot, void *buf, int max);
int galaxy_io_write(int slot, const void *buf, int len);

static int fails;
static void check(int ok, const char *id, const char *what)
{
    printf("  %s  [%s] %s\n", ok ? "PASS" : "FAIL", id, what);
    if (!ok) fails++;
}

/* the first answer that is not 0, or 0 after 3 s */
static int read_wait(int slot, char *b, int max)
{
    for (int i = 0; i < 300; i++) {
        int n = galaxy_io_read(slot, b, max);
        if (n != 0) return n;
        Sleep(10);
    }
    return 0;
}

int main(int argc, char **argv)
{
    int port = argc > 1 ? atoi(argv[1]) : 30800;
    win_net_startup();
    if (galaxy_io_init(port) < 0) { printf("  FAIL  [E0] cannot listen on port %d\n", port); return 2; }

    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7F000001);
    a.sin_port = htons((unsigned short)port);
    int c = socket(AF_INET, SOCK_STREAM, 0);
    fcntl(c, F_SETFL, O_NONBLOCK);
    *__errno_location() = 0;
    int r = connect(c, (struct sockaddr *)&a, sizeof a), e = *__errno_location();
    struct pollfd p = { .fd = c, .events = POLLOUT, .revents = 0 };
    int up = poll(&p, 1, 3000);
    printf("  connect rc=%d errno=%d, then poll=%d\n", r, e, up);
    check((r == 0 || e == EINPROGRESS) && up == 1, "E4", "a connect in progress says EINPROGRESS and completes");

    int s = -1;
    for (int i = 0; i < 300 && s < 0; i++) { s = galaxy_io_accept(); if (s < 0) Sleep(10); }
    if (s < 0) { printf("  FAIL  [E0] nothing to accept\n"); return 2; }

    char b[8] = "";
    int r1 = galaxy_io_read(s, b, sizeof b);
    send(c, "GET", 3, 0);
    int r2 = read_wait(s, b, sizeof b);
    printf("  read with nothing there: %d, after a send: %d\n", r1, r2);
    check(r1 == 0 && r2 == 3 && !memcmp(b, "GET", 3), "E1", "nothing to read yet is not a closed connection");

    static char big[65536];
    int w = 1;
    for (int i = 0; i < 4000 && w > 0; i++) w = galaxy_io_write(s, big, sizeof big);
    printf("  last write to a full socket: %d\n", w);
    check(w == 0, "E2", "a full socket is not a closed connection");

    close(c);
    check(read_wait(s, b, sizeof b) == -1, "E3", "a closed peer is still an error");
    printf("[sock-errno] %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}
