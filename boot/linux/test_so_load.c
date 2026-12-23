/*
 * test_so_load.c — quick host-side check that libpkernel.so loads,
 * exports pkernel_main, and runs to the T-Kernel boot banner.
 *
 * Mimics what the Android JNI bridge does: dlopen + dlsym + spawn a
 * thread that pipes stdin/stdout. If this works on a normal Linux
 * box, the same .so should load fine under Android's Bionic.
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>

typedef int (*pkernel_main_fn)(int, char **);

static pkernel_main_fn pk_main;

static void *kernel_thread(void *arg)
{
    (void)arg;
    char *argv[] = { "libpkernel", NULL };
    pk_main(1, argv);
    return NULL;
}

/* Wait up to `secs` for `want` in the file behind fd, then copy the whole
 * file to stderr. 1 if it came. */
static int wait_for(int fd, const char *want, int secs)
{
    static char b[1 << 18];
    int found = 0;
    ssize_t n = 0;
    for (int i = 0; i <= secs * 10 && !found; i++) {
        usleep(100 * 1000);
        n = pread(fd, b, sizeof(b) - 1, 0);
        b[n > 0 ? n : 0] = '\0';
        found = strstr(b, want) != NULL;
    }
    fputs(b, stderr);
    return found;
}

int main(void)
{
    setenv("PKERNEL_NODE_ID", "1", 1);

    void *h = dlopen("./libpkernel.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 1; }

    pk_main = (pkernel_main_fn)dlsym(h, "pkernel_main");
    if (!pk_main) { fprintf(stderr, "dlsym: %s\n", dlerror()); return 1; }

    fprintf(stderr, "[test] libpkernel.so loaded, pkernel_main @ %p\n", (void*)pk_main);

    /* The kernel's stdout goes to a file, so the banner can be looked for. */
    FILE *out = tmpfile();
    if (!out || dup2(fileno(out), 1) < 0) { perror("stdout to a file"); return 1; }

    pthread_t t;
    pthread_create(&t, NULL, kernel_thread, NULL);

    int ok = wait_for(fileno(out), "T-Kernel is alive", 20);
    fprintf(stderr, "\n[test] %s: boot banner\n", ok ? "PASS" : "FAIL");
    fflush(NULL);
    _exit(ok ? 0 : 1);   /* the kernel thread is still running */
}
