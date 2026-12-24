/*
 *  pfs_ark.c — ARK as p-fs's durable backend (hosted / Linux userspace).
 *
 *  The white-pearl integration (wave 13). Two wave-12 pieces existed but
 *  were not connected:
 *    - the p-fs P0 block store (arch/common/pfs_block.c): content-addressed,
 *      in-memory, with a flat-file durable backend (pfs_durable.c).
 *    - ARK (arch/common/arkfs.c): an Append-only / Replayable / Keep-
 *      everything log-structured filesystem, content-addressed in the SAME
 *      32-byte sha256 id space, atomic-commit + crc/sha self-verifying.
 *
 *  This file makes ARK *be* p-fs's durable store, so the local filesystem
 *  and the distributed content store are ONE thing (survival-fs.md §7):
 *
 *    put : a NEW p-fs block -> ark_block_put() + ark_checkpoint() (fsync'd).
 *          The checkpoint is what makes the bare block survive a remount.
 *    get : a P0 (in-memory) MISS falls through to ark_block_get(), whose
 *          bytes pfs_block.c re-hashes against the requested id before
 *          serving (a second, p-fs-level self-verify on top of ARK's own
 *          crc+sha check).
 *
 *  SELECTABLE BACKEND (so 23_durable keeps passing AND ARK is exercised):
 *      PKERNEL_PFS_BACKEND=ark   -> this ARK backend (image = $PKERNEL_ARK_IMG)
 *      (unset / anything else)   -> the flat-file backend (pfs_durable.c),
 *                                   driven by $PKERNEL_PFS_DIR as before.
 *  pfs_block.c routes puts/gets/restore to exactly one of the two; they are
 *  mutually exclusive at every seam.
 *
 *  Integration shape mirrors pfs_durable.c: a HOSTED-only TU (arch/linux/,
 *  shared by the aarch64- and x86_64-linux ports), reached from pfs_block.c
 *  via plain externs (never a header — keeps the arch/linux contract out of
 *  the bare-metal arch/common include chain). Bare-metal targets never build
 *  this file; their pfs_block.c ARK calls compile out under !_TK_HOSTED_LIBC_,
 *  so the store stays memory-only there and still links.
 *
 *  arch/linux discipline (see net_relay.c / pfs_durable.c): this TU is built
 *  with the hosted CFLAGS and must mix arkfs.h with POSIX system headers, so
 *  it defines ARK_HOST_TEST — that makes arkfs.h use the plain-C fixed-width
 *  typedefs (U1/U4/INT...) declared EXACTLY as include/typedef.h does, instead
 *  of pulling kernel.h (whose stddef/stdint shadows clash with <stdio.h> et
 *  al.). The on-disk layout is bit-identical to the kernel build of arkfs.c,
 *  and U4/INT/void* are ABI-identical across the two TUs, so the calls into
 *  arkfs.o (built without ARK_HOST_TEST) link and run correctly.
 */

#define ARK_HOST_TEST    /* plain-C fixed-width types; mixable with POSIX */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
/* mingw has no pread/pwrite (no atomic-offset I/O) and fsync is _commit.
 * Emulate positional I/O with _lseeki64 + _read/_write. The ark file is
 * accessed from a single task, so seek-then-io is race-free here. */
#include <io.h>
static ssize_t win_pread(int fd, void *buf, size_t n, long long off)
{
    if (_lseeki64(fd, off, SEEK_SET) < 0) return -1;
    return (ssize_t)_read(fd, buf, (unsigned)n);
}
static ssize_t win_pwrite(int fd, const void *buf, size_t n, long long off)
{
    if (_lseeki64(fd, off, SEEK_SET) < 0) return -1;
    return (ssize_t)_write(fd, buf, (unsigned)n);
}
#define pread(fd, buf, n, off)  win_pread((fd), (buf), (n), (long long)(off))
#define pwrite(fd, buf, n, off) win_pwrite((fd), (const void *)(buf), (n), (long long)(off))
#define fsync(fd)               _commit(fd)
#endif

#include "arkfs.h"

#define ARK_DEFAULT_SECTORS 8192u    /* 4 MiB image when first created */

static int      ark_fd    = -1;
static int      ark_state = -1;      /* -1 unknown, 0 inactive, 1 mounted/ready */
static void   (*ark_emit)(const char *);   /* the restore's emit, for the put path */
static int      ark_cfg   = -1;      /* -1 unknown, 0 no, 1 backend == "ark" */
static U4       ark_total = 0;
static ARK_BDEV ark_bd;

/* ------------------------------------------------------------------ */
/* file-backed block device (sector quantum = ARK_SECTOR = 512)         */
/* read/write are partial-IO safe; sync = fsync (the durability point).  */
/* ------------------------------------------------------------------ */

static INT ark_dev_read(void *ctx, U4 lba, U4 n, void *buf)
{
    (void)ctx;
    off_t  off = (off_t)lba * ARK_SECTOR;
    size_t len = (size_t)n * ARK_SECTOR, done = 0;
    unsigned char *p = (unsigned char *)buf;
    while (done < len) {
        ssize_t r = pread(ark_fd, p + done, len - done, off + (off_t)done);
        if (r < 0) return ARK_E_IO;
        if (r == 0) { memset(p + done, 0, len - done); break; }  /* sparse tail */
        done += (size_t)r;
    }
    return ARK_OK;
}

static INT ark_dev_write(void *ctx, U4 lba, U4 n, const void *buf)
{
    (void)ctx;
    off_t  off = (off_t)lba * ARK_SECTOR;
    size_t len = (size_t)n * ARK_SECTOR, done = 0;
    const unsigned char *p = (const unsigned char *)buf;
    while (done < len) {
        ssize_t w = pwrite(ark_fd, p + done, len - done, off + (off_t)done);
        if (w <= 0) return ARK_E_IO;
        done += (size_t)w;
    }
    return ARK_OK;
}

static INT ark_dev_sync(void *ctx)
{
    (void)ctx;
    return (fsync(ark_fd) == 0) ? ARK_OK : ARK_E_IO;
}

/* ------------------------------------------------------------------ */
/* backend selection + lifecycle                                       */
/* ------------------------------------------------------------------ */

/* 1 if PKERNEL_PFS_BACKEND selects ARK. Decided once. pfs_block.c uses this
 * (not pfs_ark_active) to ROUTE restore to ARK, before the mount happens. */
int pfs_ark_configured(void)
{
    if (ark_cfg < 0) {
        const char *be = getenv("PKERNEL_PFS_BACKEND");
        ark_cfg = (be && strcmp(be, "ark") == 0) ? 1 : 0;
    }
    return ark_cfg;
}

/* 1 only once the ARK image is mounted and ready to serve puts/gets. */
int pfs_ark_active(void)
{
    return ark_state == 1;
}

/* [arkfs-version-gap] — the production mount-or-REFORMAT policy
 * (compat-migration-chain-plan.md §3.3/§9.2). THE decision: arkfs is a
 * crash-safe APPEND-ONLY LOG, so v1 does NOT in-place migrate a foreign
 * record stream (in-place transcoding of a foreign record stream would
 * multiply the crash-window surface — forbidden). Instead, on a present
 * image whose superblock is a VALID ARK superblock of a NON-native format
 * version, we REJECT-and-REFORMAT: we do NOT replay the old log; we lay
 * down a fresh native image so the node still boots with working durable
 * storage. (Identity survives via the Self-lineage [selflineage-migrate] +
 * Path-E re-education; arkfs holds durable backing BYTES only, so those
 * bytes ARE lost across the gap — but the loss is HONEST and announced via
 * emit, never silent.) A truly CORRUPT image (no sound superblock at all)
 * keeps today's reject-and-disable (ark_mount returns negative).
 *
 * On success: bd is MOUNTED (ark_mount==ARK_OK), and *reformatted (if non-
 * NULL) is 1 iff a version gap triggered a reformat, else 0. Returns ARK_OK
 * or the negative error. The cert (compat_arkfs_gap.c) calls THIS exact
 * function on a RAM bdev so the version gate it proves is the shipped one.
 *
 * CROWN/byte-identity: this is a hosted-only TU (arch/linux/, never in the
 * bare-metal link). It uses only the public arkfs API + the hosted-only
 * ark_super_version_peek/ark_fmt_version, so arkfs.c's bare-metal .text and
 * the [smp-one-mind] crown are untouched. */
INT pfs_ark_mount_or_reformat(ARK_BDEV *bd, int *reformatted,
                              void (*emit)(const char *))
{
    if (reformatted) *reformatted = 0;
#if defined(ARKFS_GAP_SKIP_VERCHECK) && defined(_TK_HOSTED_LIBC_)
    /* [arkfs-version-gap] FALSIFIER ONLY: skip the version-gap detection
     * entirely and mount whatever superblock is on disk. Paired with the
     * super_valid() bypass in arkfs.c, this accepts a foreign-version image
     * and replays its foreign log (the cert asserts the resulting state is
     * NOT a clean valid arkfs -> FAIL). Never set in a shipping build. */
    return ark_mount(bd);
#else
    U4 disk_ver = ark_super_version_peek(bd);
    if (disk_ver != 0 && disk_ver != ark_fmt_version()) {
        /* VALID superblock of a FOREIGN format version -> version gap. */
        if (emit) {
            char msg[256];
            snprintf(msg, sizeof msg,
                     "[pfs] durable(ark): image format v%u != native v%u "
                     "— reject+reformat (durable bytes reset; identity "
                     "survives via Self-lineage + re-education)\r\n",
                     (unsigned)disk_ver, (unsigned)ark_fmt_version());
            emit(msg);
        }
        INT r = ark_format(bd);             /* fresh native image (NO replay) */
        if (r == ARK_OK) r = ark_mount(bd);
        if (r != ARK_OK && emit)
            emit("[pfs] durable(ark): reformat after version gap failed\r\n");
        if (r == ARK_OK && reformatted) *reformatted = 1;
        return r;
    }
    /* native (or true-corrupt) image -> mount as before; a non-ARK / rotted
     * superblock returns negative and the caller reject-and-disables. */
    return ark_mount(bd);
#endif /* ARKFS_GAP_SKIP_VERCHECK */
}

/* 1 if the whole image reads as zeros: a first boot that ended between the
 * ftruncate and the superblock write leaves the file at its full size and empty.
 * All of it is read (not only the superblocks), so nothing with data in it is
 * ever formatted here. */
static int ark_image_blank(void)
{
    static unsigned char b[64 * ARK_SECTOR];
    for (U4 lba = 0; lba < ark_total; ) {
        U4 n = ark_total - lba < 64u ? ark_total - lba : 64u;
        if (ark_dev_read(0, lba, n, b) != ARK_OK) return 0;
        for (size_t i = 0; i < (size_t)n * ARK_SECTOR; i++) if (b[i]) return 0;
        lba += n;
    }
    return 1;
}

/* Mount (or first-time format) the ARK image named by $PKERNEL_ARK_IMG and
 * arm the backend. Called from pfs_block.c::pfs_durable_restore at boot when
 * the ARK backend is selected. Blocks are served LAZILY through pfs_get's
 * fall-through (P0 stays a cache), so nothing is eagerly loaded here. Prints
 * a one-line summary via emit. Returns the block count, or 0 when disabled. */
int pfs_ark_restore(void (*emit)(const char *))
{
    if (!pfs_ark_configured()) return 0;
    ark_emit = emit;

    const char *path = getenv("PKERNEL_ARK_IMG");
    if (!path || !path[0]) {
        if (emit)
            emit("[pfs] durable(ark): PKERNEL_ARK_IMG unset — ARK backend "
                 "disabled (memory-only)\r\n");
        ark_state = 0;
        return 0;
    }

    struct stat st;
    int existed = (stat(path, &st) == 0 && st.st_size >= (off_t)(4 * ARK_SECTOR));

#ifdef _WIN32
    ark_fd = open(path, O_RDWR | O_CREAT | O_BINARY, 0600);  /* binary store */
#else
    ark_fd = open(path, O_RDWR | O_CREAT, 0600);
#endif
    if (ark_fd < 0) {
        if (emit) emit("[pfs] durable(ark): cannot open image — disabled\r\n");
        ark_state = 0;
        return 0;
    }

    if (existed) {
        ark_total = (U4)(st.st_size / ARK_SECTOR);
    } else {
        const char *se = getenv("PKERNEL_ARK_SECTORS");
        U4 n = ARK_DEFAULT_SECTORS;
        if (se && se[0]) { U4 v = (U4)strtoul(se, 0, 10); if (v >= 4) n = v; }
        ark_total = n;
        if (ftruncate(ark_fd, (off_t)n * ARK_SECTOR) != 0) {
            if (emit) emit("[pfs] durable(ark): cannot size image — disabled\r\n");
            close(ark_fd); ark_fd = -1; ark_state = 0;
            return 0;
        }
    }

    ark_bd.sector_size   = ARK_SECTOR;
    ark_bd.total_sectors = ark_total;
    ark_bd.read  = ark_dev_read;
    ark_bd.write = ark_dev_write;
    ark_bd.sync  = ark_dev_sync;
    ark_bd.ctx   = 0;

    INT r;
    if (existed) {
        /* [arkfs-version-gap]: detect a format-version gap and reject+
         * reformat (the production policy lives in pfs_ark_mount_or_reformat
         * so the cert can drive the SAME code on a RAM bdev). */
        int reformatted = 0;
        r = pfs_ark_mount_or_reformat(&ark_bd, &reformatted, emit);
        if (r != ARK_OK && ark_image_blank()) {
            r = ark_format(&ark_bd);
            if (r == ARK_OK) r = ark_mount(&ark_bd);
            reformatted = 1;
        }
        if (r != ARK_OK) {
            if (emit) {
                char msg[96];
                snprintf(msg, sizeof msg, "[pfs] durable(ark): cannot mount image (%d) "
                         "— disabled (memory-only)\r\n", (int)r);
                emit(msg);
            }
            close(ark_fd); ark_fd = -1; ark_state = 0;
            return 0;
        }
        if (reformatted) existed = 0;   /* report as freshly formatted below */
    } else {
        r = ark_format(&ark_bd);
        if (r == ARK_OK) r = ark_mount(&ark_bd);
        if (r != ARK_OK) {
            if (emit) emit("[pfs] durable(ark): format failed — disabled\r\n");
            close(ark_fd); ark_fd = -1; ark_state = 0;
            return 0;
        }
    }

    ark_state = 1;
    U4 nb = ark_block_count();
    if (emit) {
        char msg[256];
        snprintf(msg, sizeof msg,
                 "[pfs] durable(ark): %s image '%s' — %u block(s) in log "
                 "(crash-safe, sha256/crc self-verified)\r\n",
                 existed ? "mounted" : "formatted", path, (unsigned)nb);
        emit(msg);
    }
    return (int)nb;
}

/* ------------------------------------------------------------------ */
/* the put / get seam (called inline by pfs_block.c)                    */
/* ------------------------------------------------------------------ */

/* DUR-SWALLOW cert hook (ARK backend): when set non-zero the NEXT pfs_ark_put
 * FAILS (returns -1) WITHOUT mutating the log, then auto-clears. Mirrors
 * pfs_dur_force_fail so the cert exercises the eviction-skip on the one
 * backend that actually evicts (ARK has the pfs_get fall-through). */
static int ark_force_fail_once;
void pfs_ark_force_fail(int on) { ark_force_fail_once = on ? 1 : 0; }

/* Persist a NEW p-fs block into the ARK log: append + durable checkpoint.
 * ark_block_put dedups against the on-disk index for free. Returns 0 / -1. */
/* ark-entry.md 2.3: the product path that calls ark_compact. Every put appends
 * a checkpoint commit and nothing else reclaims old commits, so a small image
 * went write-dead with most of it holding superseded commits (64 sectors: 10
 * blocks). ark_compact writes the new log into FREE space (the tail, or the
 * front a previous compaction freed), so once the log is full the first
 * compaction has nowhere to go: compact BEFORE that, when the log span passes
 * half the image (the tail then still holds a copy of the blocks), and also on
 * ARK_E_FULL (the freed front). Crash-safe (old or new log, never half; every
 * indexed block is kept). After a failed try, wait until the span grows by an
 * eighth of the image (each try reads every block). A live set that does not
 * fit still fails (-1), and pfs_block.c pins the RAM copy as before.
 * The span is ark_dbg_livespan (head - log start): no arkfs.c change, so the
 * bare builds (which do not compile this file) are untouched. */
extern U4 ark_dbg_livespan(void);
static unsigned ark_compactions;
static U4 ark_compact_failed_span;        /* 0 = no failed try to wait out */
static U4 ark_compact_next_span;          /* a proactive try waits for this span */

static int ark_try_compact(const char *why)
{
#if defined(PFS_ARK_NO_AUTOCOMPACT)
    (void)why; (void)ark_compactions; (void)ark_compact_failed_span;
    (void)ark_compact_next_span;
    return 0;                                  /* negative control */
#else
    U4 span = ark_dbg_livespan();
    if (ark_compact_failed_span && span < ark_compact_failed_span + ark_total / 8u)
        return 0;
    char msg[112];
    INT c = ark_compact();
    if (c != ARK_OK) {
        ark_compact_failed_span = span ? span : 1u;
        ark_compact_next_span   = span + ark_total / 8u;
        if (ark_emit) {
            snprintf(msg, sizeof msg, "[pfs] durable(ark): %s, compaction did not help (%d)\r\n",
                     why, (int)c);
            ark_emit(msg);
        }
        return 0;
    }
    ark_compact_failed_span = 0;
    /* a compaction that left the span near half would run again on every put
     * (a full rewrite each time): the next proactive try waits for growth */
    ark_compact_next_span = ark_dbg_livespan() + ark_total / 8u;
    ark_compactions++;
    if (ark_emit) {
        snprintf(msg, sizeof msg, "[pfs] durable(ark): %s, compacted (%u, span %u -> %u)\r\n",
                 why, ark_compactions, (unsigned)span, (unsigned)ark_dbg_livespan());
        ark_emit(msg);
    }
    return 1;
#endif
}
#define ark_compact_on_full() ark_try_compact("log full")

/* p-fs's name table (pfs_dag.c refs_persist) in the image, as ARK's note: the
 * newest one only: name changes take no lasting room. 0 / -1. The get returns
 * the length, or -1: no table there (an image of an older version). */
int pfs_ark_note_put(const void *data, unsigned len)
{
    if (ark_state != 1) return -1;
    U4 span = ark_dbg_livespan();
    if (span > ark_total / 2u && span >= ark_compact_next_span)
        (void)ark_try_compact("log over half");
    INT r = ark_note_put(data, (U4)len);
    if (r == ARK_E_FULL && ark_compact_on_full())
        r = ark_note_put(data, (U4)len);
    return r == ARK_OK ? 0 : -1;
}

int pfs_ark_note_get(void *buf, unsigned maxlen)
{
    if (ark_state != 1) return -1;
    INT n = ark_note_get(buf, (U4)maxlen);
    return n < 0 ? -1 : (int)n;
}

int pfs_ark_put(const void *data, unsigned len)
{
    if (ark_state != 1) return -1;
    if (ark_force_fail_once) { ark_force_fail_once = 0; return -1; }
    {
        U4 span = ark_dbg_livespan();
        if (span > ark_total / 2u && span >= ark_compact_next_span)
            (void)ark_try_compact("log over half");
    }
    U1 id[ARK_ID_LEN];
    INT r = ark_block_put(data, (U4)len, id);
    if (r == ARK_E_FULL && ark_compact_on_full())
        r = ark_block_put(data, (U4)len, id);
    if (r != ARK_OK) return -1;
    /* Promote the appended block into the permanent index with a durable,
     * fsync'd commit so it survives a remount even though no file references
     * it yet. A torn checkpoint fails crc on replay and rolls the block back
     * (crash-safety preserved through the p-fs path). */
    r = ark_checkpoint();
    if (r == ARK_E_FULL && ark_compact_on_full()) {
        /* the block was appended but not committed; put it again (a no-op
         * if the compaction kept it) and commit on the compacted log */
        if (ark_block_put(data, (U4)len, id) != ARK_OK) return -1;
        r = ark_checkpoint();
    }
    if (r != ARK_OK) return -1;
    return 0;
}

/* Serve a p-fs get that missed the in-memory P0 store from the ARK log.
 * Returns the block length (>= 0) or -1 on miss/corruption. ARK self-verifies
 * (crc + sha) internally; pfs_block.c re-hashes the bytes too before serving. */
int pfs_ark_get(const unsigned char *id, void *buf, unsigned maxlen)
{
    if (ark_state != 1) return -1;
    INT r = ark_block_get(id, buf, (U4)maxlen);
    if (r < 0) return -1;            /* ARK_E_NOTFOUND or ARK_E_CORRUPT */
    return (int)r;
}
