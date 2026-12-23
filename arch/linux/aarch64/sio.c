/*
 *  arch/linux/aarch64/sio.c
 *  Serial I/O for the Linux userspace port — wraps stdin/stdout in
 *  termios raw mode so the T-Kernel monitor (tm_putstring / tm_getline)
 *  sees them as a real UART.
 *
 *  Surface matches arch/aarch64/sio.c:
 *    sio_init()
 *    sio_send_frame(buf, size)         — used by tm_putstring
 *    sio_recv_frame(buf, size)         — used by tm_getchar
 *    sio_data_ready()
 *    sio_read_line(buf, maxlen)        — used by interactive shell
 *
 *  This TU is POSIX-only — T-Kernel headers are NOT included to avoid
 *  va_list / wchar_t collisions. The integer typedefs (INT, UB) are
 *  the same width as int / unsigned char at the ABI level, so linker
 *  resolution against T-Kernel callers works without sharing typedef.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#if defined(__ANDROID__)
/* Bionic's <termios.h> inlines bits/termios_inlines.h whose helpers do
 * `errno = EINVAL` textually — they need both names visible at parse
 * time. We can't just `#include <errno.h>` because the T-Kernel errno.h
 * shadow (used by the kernel-side sources) sits earlier on the include
 * path and provides neither symbol. Declare the Bionic accessor and the
 * one POSIX errno constant the inlines reference. */
extern int *__errno(void);
#define errno  (*__errno())
#define EINVAL 22
#endif
#include <termios.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>

/* the T-Kernel <errno.h> shadows the system one (see net_relay.c) */
#ifndef errno
extern int *__errno_location(void) __attribute__((__const__));
#define errno  (*__errno_location())
#endif
#ifndef EINTR
#define EINTR  4
#endif
#ifndef EAGAIN
#define EAGAIN 11
#endif

typedef int          INT;
typedef unsigned char UB;
typedef int          BOOL;
#define TRUE 1
#define FALSE 0
#define EXPORT

/* tk_dly_tsk lives in T-Kernel; forward-declare so we can yield while
 * polling stdin without blocking the whole Linux process (which would
 * starve every other T-Kernel task — including net_task). */
extern int tk_dly_tsk(long msec);

static struct termios original_termios;
static int            termios_saved = 0;
static int            stdin_flags   = -1;   /* before O_NONBLOCK; -1 = not changed */

static void sio_restore_termios(void)
{
    if (termios_saved) {
        tcsetattr(STDIN_FILENO, TCSANOW, &original_termios);
    }
    /* The flag is on the open terminal, not on this process: left set, the
     * shell's next program would get EAGAIN from its own reads. */
    if (stdin_flags >= 0) fcntl(STDIN_FILENO, F_SETFL, stdin_flags);
}

EXPORT void sio_init(void)
{
    if (isatty(STDIN_FILENO)) {
        if (tcgetattr(STDIN_FILENO, &original_termios) == 0) {
            termios_saved = 1;
            struct termios raw = original_termios;
            raw.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
            raw.c_iflag &= ~(IXON | ICRNL | INPCK | ISTRIP);
            raw.c_cflag |= CS8;
            raw.c_oflag &= ~OPOST;
            raw.c_cc[VMIN]  = 1;
            raw.c_cc[VTIME] = 0;
            tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        }
    }
    /* Make stdin non-blocking so sio_recv_frame / sio_read_line can
     * yield to other T-Kernel tasks while waiting for input. Without
     * this, a blocking read() halts the whole Linux process and
     * net_task / DRPC task / etc. never get scheduled. */
    int flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    if (flags >= 0) {
        stdin_flags = flags;
        fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK);
    }
    atexit(sio_restore_termios);
}

/* console_ring.c (hosted-only TU): tee every printed byte so the galaxy
 * can serve GET /console.txt — the remote-diagnosis API. */
extern void console_ring_note(const unsigned char *buf, int size);

static long long sio_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* stdout shares stdin's O_NONBLOCK when both are the terminal, so a slow
 * terminal gives EAGAIN: wait for it like a UART would, at most
 * SIO_STALL_MS. After that it counts as stalled (Ctrl-S, a hung ssh) and
 * output is dropped without waiting until it takes bytes again: the node must
 * not stand still for it. poll(), not tk_dly_tsk(): callers may print inside a
 * no-switch region or with dispatch disabled. */
#define SIO_STALL_MS 5000
static int sio_out_stalled = 0;

static int sio_wait_out(void)
{
    long long end = sio_now_ms() + SIO_STALL_MS;
    while (!sio_out_stalled) {
        struct pollfd p = { .fd = STDOUT_FILENO, .events = POLLOUT, .revents = 0 };
        long long left = end - sio_now_ms();
        int r = poll(&p, 1, left > 0 ? (int)left : 0);
        if (r > 0) return 1;
        if (r < 0 && errno != EINTR) return 0;   /* EINTR: the 100 Hz tick */
        if (left <= 0) sio_out_stalled = 1;
    }
    return 0;
}

EXPORT void sio_send_frame(const UB *buf, INT size)
{
    INT off = 0;
    console_ring_note(buf, size);
    while (off < size) {
        ssize_t n = write(STDOUT_FILENO, buf + off, (size_t)(size - off));
        if (n < 0) {
            if (errno == EAGAIN && sio_wait_out()) continue;
            return;
        }
        sio_out_stalled = 0;
        off += (INT)n;
    }
}

/* Returns the number of bytes read (tm_com.c counts them): fewer than size, or
 * 0, when stdin has no more right now. */
EXPORT INT sio_recv_frame(UB *buf, INT size)
{
    INT off = 0;
    /* Drain a byte stashed by sio_data_ready()'s non-destructive peek
     * FIRST. On a pipe (unlike a UART status bit) a peek is destructive,
     * so sio_data_ready() reads the byte and parks it in the single-slot
     * ungetch buffer. If sio_recv_frame ignored that slot it would read()
     * the byte AFTER the peeked one — silently dropping/reordering input
     * for any caller that pairs `if (sio_data_ready()) sio_recv_frame()`.
     * (Dormant in the current build — the Linux shell uses sio_read_line,
     * which already honours the slot, and never calls sio_data_ready —
     * but this keeps the two read paths consistent.) */
    extern UB  sio_ungetch_byte;
    extern int sio_ungetch_full;
    if (off < size && sio_ungetch_full) {
        buf[off++] = sio_ungetch_byte;
        sio_ungetch_full = 0;
    }
    while (off < size) {
        ssize_t n = read(STDIN_FILENO, buf + off, (size_t)(size - off));
        if (n <= 0) break;
        off += (INT)n;
    }
    return off;
}

EXPORT BOOL sio_data_ready(void)
{
    /* Non-destructive peek: temporarily switch stdin to non-blocking,
     * try to read one byte, restore. */
    int flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    if (flags < 0) return FALSE;
    if (fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) < 0) return FALSE;

    UB peek;
    ssize_t n = read(STDIN_FILENO, &peek, 1);
    fcntl(STDIN_FILENO, F_SETFL, flags);

    if (n == 1) {
        /* Push the byte back to be re-read by the next sio_recv_frame.
         * The simplest portable way is to keep a one-byte ungetch
         * buffer. We use a static slot here. */
        extern UB sio_ungetch_byte;
        extern int sio_ungetch_full;
        sio_ungetch_byte = peek;
        sio_ungetch_full = 1;
        return TRUE;
    }
    return FALSE;  /* n == 0 (EOF) or n < 0 (EAGAIN or real error) */
}

UB  sio_ungetch_byte = 0;
int sio_ungetch_full = 0;

/* node_ident.c calls this before it execs the node again */
EXPORT void sio_console_restore(void)
{
    sio_restore_termios();
}

/* the line did not fit: refuse all of it (its rest used to run as the next
 * command, and a cut `pfs put` stored a short block). Returns 0 = no line. */
static INT line_too_long(UB *buf, INT maxlen)
{
    char m[96];
    int n = snprintf(m, sizeof m, "[shell] line longer than %d bytes: not run\r\n",
                     maxlen - 1);
    sio_send_frame((const UB *)m, n);
    buf[0] = '\0';
    return 0;
}

EXPORT INT sio_read_line(UB *buf, INT maxlen)
{
    INT pos = 0;
    INT over = 0;            /* characters typed past the end of buf */
    int eof_polls = 0;
    for (;;) {
        UB ch;
        if (sio_ungetch_full) {
            ch = sio_ungetch_byte;
            sio_ungetch_full = 0;
        } else {
            ssize_t n = read(STDIN_FILENO, &ch, 1);
            if (n < 0) {
                /* EAGAIN — no data right now. Yield to other tasks
                 * for 10 ms then poll again. */
                tk_dly_tsk(10);
                continue;
            }
            if (n == 0) {
                /* True EOF on stdin (piped input drained). Don't
                 * exit immediately — give other tasks time to run
                 * (so a backgrounded node-2 keeps living after its
                 * stdin closes). After enough idle polls give up. */
                eof_polls++;
                if (eof_polls > 100) {
                    /* > 1 sec of no stdin and no input ever buffered
                     * → safe to call this a real EOF. */
                    if (over > 0) return line_too_long(buf, maxlen);
                    if (pos == 0) {
                        /* Keep running forever so the node stays
                         * alive even with no stdin. */
                        for (;;) tk_dly_tsk(1000);
                    }
                    buf[pos] = '\0';
                    return pos;
                }
                tk_dly_tsk(10);
                continue;
            }
            eof_polls = 0;
        }
        if (ch == '\r' || ch == '\n') {
            sio_send_frame((const UB *)"\r\n", 2);
            if (over > 0) return line_too_long(buf, maxlen);
            buf[pos] = '\0';
            return pos;
        }
        if (ch == 0x7F || ch == 0x08) {
            if (pos > 0) {
                if (over > 0) over--; else pos--;
                sio_send_frame((const UB *)"\b \b", 3);
            }
            continue;
        }
        sio_send_frame(&ch, 1);
        if (pos < maxlen - 1) buf[pos++] = ch; else over++;
    }
}
