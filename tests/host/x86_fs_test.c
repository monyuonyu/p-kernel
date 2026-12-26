/*
 * x86_fs_test.c — the bare x86 file system on the host: fat32.c, vfs.c, fs_ssy.c,
 * persist.c and ide.c are included whole and run on a RAM disk that this file
 * formats. ide.c comes in as the copy run_x86_fs.sh makes, without its port
 * access. sfs.c is included too, for its version table and /shared/old. Each case is a child process with a fresh disk, so a crash (ASan) is
 * one FAIL. Run: tests/host/run_x86_fs.sh
 */
#include "../../arch/x86/fat32.c"
#include "../../arch/x86/vfs.c"
#include "../../arch/x86/persist.c"
#include "../../arch/x86/fs_ssy.c"
#undef POSIX_FD_OFFSET
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- the RAM disk ------------------------------------------------- */
#define DISK_SECT 8192
static UB  disk[DISK_SECT][512];
static UW  disk_n = DISK_SECT;
static INT fail_after = -1;             /* transfers until one fails, -1 = none does */
static INT locked, unlocked_io;         /* the vfs.c lock */
static INT sfs_locked[2];               /* sfs.c has its own two, taken outside it */
static INT sfs_making;
static BOOL need_lock;

static INT io_bad(UW l, UW n)
{
    if (need_lock && !locked) unlocked_io++;
    return l + n > disk_n || (fail_after >= 0 && fail_after-- == 0);
}
static INT rd(UW l, UW n, void *b)       { if (io_bad(l, n)) return -1; memcpy(b, disk[l], n * 512); return 0; }
static INT wr(UW l, UW n, const void *b) { if (io_bad(l, n)) return -1; memcpy(disk[l], b, n * 512); return 0; }
static UW   sc(void) { return disk_n; }
static BOOL pr(void) { return TRUE; }
static const BLK_OPS ops = { "ide0", 512, rd, wr, sc, pr };

/* ---- the kernel around it ----------------------------------------- */
#ifndef TX_IDE
INT ide_init(void) { return 0; }
#endif
const BLK_OPS *blk_ssy_lookup(const char *n) { (void)n; return &ops; }
INT ark_bdev_bind(ARK_BDEV *b, const BLK_OPS *o) { (void)b; (void)o; return -1; }
INT ark_format(ARK_BDEV *b) { (void)b; return -1; }
INT ark_mount(ARK_BDEV *b) { (void)b; return -1; }
INT ark_write_file(const char *p, const void *b, U4 n) { (void)p; (void)b; (void)n; return -1; }
INT ark_read_file(const char *p, void *b, U4 n) { (void)p; (void)b; (void)n; return -1; }
INT ark_readdir(const char *p, ARK_DIRENT *d, INT n) { (void)p; (void)d; (void)n; return -1; }
INT ark_stat(const char *p, U4 *s, INT *d, U4 *v) { (void)p; (void)s; (void)d; (void)v; return -1; }
ID  tk_cre_mtx(CONST T_CMTX *c) { (void)c; return sfs_making ? ++sfs_making : 1; }
ER  tk_loc_mtx(ID i, TMO t) { INT *l = i > 1 ? &sfs_locked[i - 2] : &locked; (void)t; if (*l || locked) abort(); *l = 1; return E_OK; }
ER  tk_unl_mtx(ID i) { *(i > 1 ? &sfs_locked[i - 2] : &locked) = 0; return E_OK; }
ER  tk_dly_tsk(RELTIM t) { (void)t; return E_OK; }
ER  tk_def_ssy(ID i, CONST T_DSSY *d) { (void)i; (void)d; return E_OK; }
INT tm_putstring(const UB *s) { (void)s; return 0; }
void pk_nosw_enter(void) {}
void pk_nosw_leave(void) {}
static TCB me;
TCB *knl_ctxtsk = &me;
ID user_proc_of(ID tid) { return tid; }        /* syscall.c: no child tasks here */
KDDS_TOPIC kdds_topics[KDDS_TOPIC_MAX];
BOOL paging_region_b_ok(void) { return 1; }            /* user_range.h; the test has one program */
void (*kdds_drop_hook)(const char *name);

/* ---- mkfs --------------------------------------------------------- */
static UW fatsz, data0;
static void mkfs(UW sectors, UB spc, UW fat_sectors)
{
    memset(disk, 0, sizeof disk);
    BPB *b = (BPB *)disk[0];
    b->bytes_per_sector = 512; b->sectors_per_cluster = spc;
    b->reserved_sectors = 32;  b->num_fats = 2;
    b->total_sectors32 = sectors; b->fat_size32 = fat_sectors; b->root_cluster = 2;
    fatsz = fat_sectors; data0 = 32 + 2 * fat_sectors; disk_n = sectors;
    for (int f = 0; f < 2; f++) {
        UW *t = (UW *)disk[32 + f * fatsz];
        t[0] = 0x0FFFFFF8; t[1] = t[2] = 0x0FFFFFFF;
    }
}
static DIRENTRY *raw_dir(UW cluster) { return (DIRENTRY *)disk[data0 + cluster - 2]; }  /* spc 1 */
static UW fat_of(UW c) { return ((UW *)disk[32])[c]; }
static UW used(void) { UW n = 0; for (UW c = 2; c < disk_n - data0 + 2; c++) n += fat_of(c) != 0; return n; }
static void start(void) { mkfs(DISK_SECT, 1, 64); if (vfs_init() < 0) abort(); }

/* ---- helpers ------------------------------------------------------ */
static int bad;
#define T(x) do { if (!(x)) { printf("    line %d: %s\n", __LINE__, #x); bad++; } } while (0)
static INT put(const char *p, const char *s)
{
    INT f = vfs_create(p); if (f < 0) return -1;
    INT n = vfs_write(f, s, (UW)strlen(s)); vfs_close(f); return n;
}
static BOOL is(const char *p, const char *s)          /* the file's whole content */
{
    static char b[9000]; INT f = vfs_open(p); if (f < 0) return FALSE;
    INT n = vfs_read(f, b, sizeof b); vfs_close(f);
    return n == (INT)strlen(s) && memcmp(b, s, n) == 0;
}
static INT count(const char *dir) { static VFS_DIRENT d[400]; return vfs_readdir(dir, d, 400); }

/* ---- FAT32 -------------------------------------------------------- */
static void t_stale_writer(void)
{
    put("/b.txt", "bbbb"); put("/a.txt", "AAAA");
    T(is("/b.txt", "bbbb")); T(is("/a.txt", "AAAA"));    /* closing a reader wrote b's entry over a's */
}
static void t_long_name(void)
{
    UW u0 = 0;
    for (int i = 0; i < 40; i++) {
        T(put("/kd_sensor_watchdog.dat", "v") == 1);
        T(put("/kd_sensor_temperature.dat", "w") == 1);
        if (i == 0) u0 = used();
    }
    T(is("/kd_sensor_watchdog.dat", "v")); T(is("/KD_SENSOR_TEMPERATURE.DAT", "w"));
    T(count("/") == 2); T(used() == u0);
    T(vfs_mkdir("/a long directory") == 0); T(put("/a long directory/x.y.z", "q") == 1);
    T(is("/a long directory/x.y.z", "q"));
    T(vfs_unlink("/kd_sensor_watchdog.dat") == 0); T(!is("/kd_sensor_watchdog.dat", "v"));
    T(is("/kd_sensor_temperature.dat", "w"));
    /* a run of entries that crosses sectors and clusters of the directory */
    for (int i = 0; i < 60; i++) { char n[80]; sprintf(n, "/file with a rather long name number %d.text", i); T(put(n, n) > 0); }
    for (int i = 0; i < 60; i++) { char n[80]; sprintf(n, "/file with a rather long name number %d.text", i); T(is(n, n)); }
    T(count("/") == 62);
}
static void t_rename(void)
{
    put("/b.txt", "bbbb"); put("/c.txt", "cc"); vfs_mkdir("/d"); put("/d/in", "in");
    vfs_rename("/b.txt", "/b.txt"); T(is("/b.txt", "bbbb"));
    vfs_rename("/b.txt", "/B.TXT"); T(is("/b.txt", "bbbb"));
    T(vfs_rename("/b.txt", "/d") < 0); T(is("/d/in", "in")); T(is("/b.txt", "bbbb"));
    T(vfs_rename("/b.txt", "/c.txt") == 0); T(is("/c.txt", "bbbb")); T(!is("/b.txt", "bbbb"));
    T(vfs_rename("/c.txt", "/d/a longer name.txt") == 0); T(is("/d/a longer name.txt", "bbbb"));
    T(count("/") == 1 && count("/d") == 2);
    INT f = vfs_create("/w"); vfs_write(f, "ab", 2); vfs_rename("/w", "/w2"); vfs_write(f, "c", 1); vfs_close(f);
    T(is("/w2", "abc"));
}
static void t_dir_as_file(void)
{
    vfs_mkdir("/etc"); put("/etc/rc", "rc");
    T(vfs_create("/etc") < 0); T(is("/etc/rc", "rc"));
}
/* "hello world.txt" as a PC writes it: two LFN entries and HELLOW~1.TXT */
static void pc_name(UB sum_xor)
{
    static const char n[] = "hello world.txt";
    DIRENTRY *d = raw_dir(2); while (d->name[0]) d++;
    memcpy(d[2].name, "HELLOW~1TXT", 11); d[2].attr = 0x20;
    UB s = 0; for (int i = 0; i < 11; i++) s = (UB)(((s & 1) << 7) + (s >> 1) + ((UB *)&d[2])[i]);
    for (int q = 2; q >= 1; q--) {
        UB *r = (UB *)&d[2 - q]; memset(r, 0xFF, 32);
        r[0] = (UB)(q | (q == 2 ? 0x40 : 0)); r[11] = 0x0F; r[12] = 0; r[13] = s ^ sum_xor; r[26] = r[27] = 0;
        static const int at[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
        for (int k = 0; k < 13; k++) { int i = (q - 1) * 13 + k; if (i <= 15) { r[at[k]] = (UB)n[i]; r[at[k] + 1] = 0; } }
    }
}
static void t_orphan_lfn(void)
{
    pc_name(0);
    T(is("/hello world.txt", "")); T(vfs_unlink("/hello world.txt") == 0);
    T(put("/n.txt", "new") == 3); T(is("/n.txt", "new")); T(count("/") == 1);
}
static void t_lfn_checksum(void) { pc_name(1); T(is("/hellow~1.txt", "")); T(!is("/hello world.txt", "")); }
static void t_bad_lfn(void)
{
    for (int o = 0; o < 32; o++) {
        memset(disk[data0], 0, 512);
        UB *r = disk[data0]; memset(r, 'x', 32); r[0] = (UB)(0x40 | o); r[11] = 0x0F;
        memcpy(r + 32, "A       TXT", 11); r[43] = 0x20;
        T(count("/") == 1); T(is("/a.txt", ""));
    }
}
static void t_mount(void)
{
    mkfs(DISK_SECT, 16, 64); T(fat32_mount() < 0);
    mkfs(DISK_SECT, 0, 64);  T(fat32_mount() < 0);
    mkfs(DISK_SECT, 8, 64);  T(fat32_mount() == 0); T(put("/a", "a") == 1); T(is("/a", "a"));
}
static void t_dotdot(void)
{
    vfs_mkdir("/etc"); put("/b.txt", "bbbb");
    DIRENTRY *dd = raw_dir(raw_dir(2)[0].fst_clus_lo) + 1;
    T(dd->name[0] == '.' && dd->name[1] == '.' && dd->fst_clus_lo == 0);
    dd->fst_clus_lo = 0;                                 /* as mmd and mkdir on a PC do */
    static UB fat2[64][512]; memcpy(fat2, disk[32 + 64], sizeof fat2);
    T(count("/etc/..") == 2); T(is("/etc/../b.txt", "bbbb"));
    T(put("/etc/../z.txt", "Z") == 1); T(is("/z.txt", "Z"));
    T(memcmp(disk[32], disk[32 + 64], sizeof fat2) == 0);  /* both FATs still agree */
}
static void t_disk_full(void)
{
    static char big[4096]; memset(big, 'x', sizeof big);
    mkfs(200, 1, 4); T(fat32_mount() == 0);               /* 160 clusters, 512 FAT entries */
    INT f = vfs_create("/big"), n, sum = 0;
    while ((n = vfs_write(f, big, sizeof big)) == (INT)sizeof big) { sum += n; if (sum > 200 * 512) break; }
    if (n > 0 && n < (INT)sizeof big) sum += n;
    vfs_close(f);
    T(sum == 159 * 512); T(vfs_create("/more") < 0);
    f = vfs_open("/big"); sum = 0; while ((n = vfs_read(f, big, sizeof big)) > 0) sum += n; vfs_close(f);
    T(sum == 159 * 512);
}
static void t_gap(void)
{
    INT f = vfs_create("/s"); vfs_write(f, "abc", 3); vfs_seek(f, 5000); T(vfs_write(f, "xyz", 3) == 3); vfs_close(f);
    static char b[6000]; f = vfs_open("/s"); INT n = vfs_read(f, b, sizeof b); vfs_close(f);
    T(n == 5003); T(memcmp(b, "abc", 3) == 0); T(memcmp(b + 5000, "xyz", 3) == 0);
    for (int i = 3; i < 5000; i++) if (b[i]) { T(!"zeros in the gap"); break; }
}
static void t_no_fd(void)
{
    put("/a", "keep"); put("/b", "b");
    for (int i = 0; i < FAT32_MAX_FD; i++) vfs_open("/b");
    T(vfs_create("/a") < 0);
    for (int i = 0; i < FAT32_MAX_FD; i++) vfs_close(i);
    T(is("/a", "keep"));
}
static void t_unlink_open(void)
{
    INT f = vfs_create("/a"); vfs_write(f, "aaaa", 4); vfs_unlink("/a");
    put("/b", "b"); vfs_close(f); T(is("/b", "b"));
}
static void t_io_error(void)
{
    /* whichever transfer fails: an error comes back and the FAT stays a FAT */
    INT k = 0;
    for (; k < 200; k++) {
        start(); put("/old.txt", "old"); fail_after = k;
        INT n = put("/a longer name.txt", "data");
        if (fail_after >= 0) { fail_after = -1; T(n == 4); break; }   /* k transfers were enough */
        T(is("/old.txt", "old")); T(fat_of(0) == 0x0FFFFFF8);
        T(used() <= 5); T(memcmp(disk[32], disk[32 + 64], 64 * 512) == 0 || n != 4);
    }
    T(k > 10 && k < 200);
}
static void t_lock(void)
{
    static VFS_DIRENT d[4]; UW s; BOOL i;
    need_lock = TRUE;
    vfs_mkdir("/d"); put("/a", "a"); is("/a", "a"); vfs_rename("/a", "/b"); vfs_readdir("/", d, 4);
    vfs_stat_path("/b", &s, &i); vfs_chdir("/d"); vfs_unlink("/b");
    INT f = vfs_create("/c"); vfs_write(f, "x", 1); INT g = vfs_dup(f); vfs_dup2(f, g); vfs_seek(g, 1); vfs_close(g); vfs_close(f);
    T(unlocked_io == 0); T(locked == 0);
}

/* ---- file syscalls ------------------------------------------------- */
static void t_lseek(void)
{
    char *u = mmap((void *)0x08000000, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (u == MAP_FAILED) { T(!"mmap"); return; }
    put("/a", "0123456789"); strcpy(u, "/a"); fs_ssy_init(); me.tskid = 7;
    W a = (W)(uintptr_t)u, fd = fs_ssy_call(SYS_OPEN, a, 0, 0); T(fd == 3);
    T(fs_ssy_call(SYS_LSEEK, fd, 0, 2) == 10);  T(fs_ssy_call(SYS_LSEEK, fd, -4, 2) == 6);
    T(fs_ssy_call(SYS_LSEEK, fd, 1, 1) == 7);   T(fs_ssy_call(SYS_LSEEK, fd, -8, 1) == -1);
    T(vfs_read(0, u + 100, 1) == 1 && u[100] == '7');
    T(fs_ssy_call(SYS_LSEEK, fd, 0, 9) == -1);  T(fs_ssy_call(SYS_LSEEK, 0, 0, 0) == -1);
    T(fs_ssy_call(SYS_LSEEK, fd, 3, 0) == 3);
    fs_cleanupfn(7); T(!fds[0].in_use);
    /* pointers outside the user regions */
    T(fs_ssy_call(SYS_OPEN, 0x00200000, 0, 0) == -1);
    T(fs_ssy_call(SYS_READDIR, a, 0x00200000, 1) == -1);
}

/* ---- persist ------------------------------------------------------- */
static void topic(int i, const char *n, int len, int v)
{
    KDDS_TOPIC *t = &kdds_topics[i]; memset(t, 0, sizeof *t);
    strcpy(t->name, n); t->open = 1; t->data_len = (UH)len; memset(t->data, v, sizeof t->data);
}
static KDDS_TOPIC *find(const char *n)
{
    for (int i = 0; i < KDDS_TOPIC_MAX; i++) if (kdds_topics[i].open && !strcmp(kdds_topics[i].name, n)) return &kdds_topics[i];
    return NULL;
}
static void reboot(void) { memset(kdds_topics, 0, sizeof kdds_topics); persist_restore_all(); }
static void t_persist(void)
{
    for (int i = 0; i < 40; i++) { char n[16]; sprintf(n, "/e%d.elf", i); put(n, "e"); }   /* as on disk.img: over 32 files first */
    topic(0, "sensor/watchdog", 5, 1); topic(1, "sensor/temperature", 192, 2); topic(2, "user/note", 128, 3);
    persist_checkpoint(); UW u = used(); INT c = count("/");
    for (int i = 0; i < 5; i++) persist_checkpoint();
    T(used() == u); T(count("/") == c); T(persist_stats.errors == 0);
    reboot();
    KDDS_TOPIC *a = find("sensor/watchdog"), *b = find("sensor/temperature"), *d = find("user/note");
    T(a && a->data_len == 5 && a->data[4] == 1); T(b && b->data_len == 192 && b->data[191] == 2);
    T(d && d->data_len == 128 && d->data[127] == 3);
    /* what only the running boot means is not kept, nor taken from an old disk */
    topic(3, "dtr/dkva/resp/1", 9, 4); topic(4, "ai/req", 9, 5); c = count("/"); persist_checkpoint(); T(count("/") == c);
    KDDS_TOPIC old = kdds_topics[4]; T(persist_save_one(&old)); T(count("/") == c + 1);
    reboot(); T(find("user/note") && !find("ai/req") && !find("dtr/dkva/resp/1"));
    /* a topic deleted in the cluster does not come back; one made again stays */
    kdds_drop_hook(find("user/note")->name); find("user/note")->open = 0;
    kdds_drop_hook("sensor/watchdog");
    persist_checkpoint(); reboot(); T(!find("user/note")); T(find("sensor/watchdog") != NULL);
    persist_clear(); T(count("/") == 40);
}
static void t_persist_full(void)
{
    mkfs(200, 1, 4); fat32_mount(); topic(0, "user/note", 5, 1); persist_checkpoint();
    static char big[512]; INT f = vfs_create("/big"); while (vfs_write(f, big, 512) == 512) if (used() > 300) break; vfs_close(f);
    kdds_topics[0].data[0] = 9; persist_checkpoint();
    T(persist_stats.errors == 1);
    reboot(); T(find("user/note") && find("user/note")->data[0] == 1);         /* the old copy is still there */
}
/* files of the version before: 168-byte records under names cut to 8.3 */
static void old_file(const char *name, int v)
{
    struct { UW m; UB ver, qos; UH len; char n[32]; UB d[128]; } __attribute__((packed)) r;
    memset(&r, 0, sizeof r); r.m = PERSIST_MAGIC; r.ver = 1; r.len = 4; strcpy(r.n, name); memset(r.d, v, 128);
    /* several entries with one name: written under another and renamed on the raw disk */
    INT f = vfs_create("/tmp0"); vfs_write(f, &r, sizeof r); vfs_close(f);
    for (DIRENTRY *e = raw_dir(2); e->name[0]; e++) if (!memcmp(e->name, "TMP0    ", 8)) memcpy(e->name, "KD_SENSODAT", 11);
}
static void t_persist_old(void)
{
    for (int i = 0; i < 5; i++) old_file("sensor/watchdog", 5 + i);
    T(count("/") == 5);
    reboot(); T(find("sensor/watchdog") && find("sensor/watchdog")->data_len == 4);
    topic(0, "sensor/watchdog", 4, 77); persist_checkpoint();
    T(count("/") == 1);
    reboot(); T(find("sensor/watchdog") && find("sensor/watchdog")->data[0] == 77);
}

/* ---- sfs.c on this disk: which copy stays is run_sfs_ver.sh's; here the renames into
 * /shared/old, over the old file and over the table, and what a reboot finds ---- */
#include "../../arch/common/sfs.c"
pk_node_t drpc_my_node = 0;
DNODE_TABLE_DEFINE
W    pmesh_send(pk_node_t d, UH p, const UB *b, UH n) { (void)d; (void)p; (void)b; (void)n; return 0; }
INT  pmesh_bind(UH p, pmesh_recv_fn f) { (void)p; (void)f; return 0; }
ER   tk_get_otm(SYSTIM *t) { t->hi = 0; t->lo = 5; return E_OK; }
int  sign_entropy(unsigned char *o, int n) { while (n--) *o++ = 7; return 0; }
void tk_ext_tsk(void) {}
void sio_send_frame(const UB *b, INT n) { (void)b; (void)n; }
static void sfs_up(void) { need_lock = FALSE; if (vfs_init() < 0) abort(); need_lock = TRUE; sfs_making = 1; sfs_init(); sfs_making = 0; }
/* node 1 sends version ver, its ver-th write: a file (s) or a delete mark (s NULL). base: made from
 * what was here (0: it never saw that) */
static void from1(const char *path, const char *s, UW ver, UW base)
{
    SFS_PKT p; memset(&p, 0, sizeof p);
    p.magic = SFS_MAGIC; p.version = SFS_VERSION; p.src_node = p.writer = 1; p.ver = p.c = ver; p.tab = 9; p.base = base;
    SFS_ENT *e = shown(path); if (base && e) { p.otab = e->tab; p.oc = e->c; }
    p.type = s ? SFS_FILE_START : SFS_FILE_DELETE; strcpy(p.path, path);
    if (s) { p.total_size = strlen(s); p.sum = sf_fnv(FNV0, (const UB *)s, p.total_size); }
    sfs_rx(1, SFS_PORT, (UB *)&p, sizeof p);
    for (UW at = 0; s && at < p.total_size; at += SFS_CHUNK_SIZE, p.chunk_idx++) {
        p.type = SFS_FILE_CHUNK; p.chunk_len = p.total_size - at < SFS_CHUNK_SIZE ? p.total_size - at : SFS_CHUNK_SIZE;
        memcpy(p.data, s + at, p.chunk_len);
        sfs_rx(1, SFS_PORT, (UB *)&p, sizeof p);
    }
    store_full();                                   /* sfs_boot_task writes what is over 2 KB */
}
static UW sum_of(const char *s) { return sf_fnv(FNV0, (const UB *)s, (UW)strlen(s)); }
static void t_sfs(void)
{
    static const char F[] = "/shared/a longer name.txt"; static char big[3000];
    memset(big, 'x', sizeof big - 1);
    sfs_up();
    vfs_mkdir("/shared"); put(F, "mine"); sfs_push(F);
    from1(F, "theirs", 5, 0);                       /* not made from mine: mine goes to old */
    T(is(F, "theirs")); T(count("/shared/old") == 1);
    char o[SFS_PATH_MAX + 24]; old_name(o, F, sum_of("mine"));
    T(is(o, "mine"));
    from1(F, big, 6, sum_of("theirs")); T(is(F, big)); T(count("/shared/old") == 1);
    UW u = 0;                                       /* the table and the file are rewritten: no cluster is lost */
    for (int i = 0; i < 40; i++) { from1(F, i & 1 ? big : "theirs", 7 + i, sum_of(i & 1 ? "theirs" : big)); if (i == 1) u = used(); }
    T(is(F, big)); T(used() == u); T(count("/shared/old") == 1);
    from1(F, NULL, 89, sum_of(big)); T(is(F, "mine"));   /* that delete never knew of mine: it is shown again */
    from1(F, NULL, 90, sum_of("mine")); T(!is(F, "mine"));
    sfs_work(); sfs_up();                           /* the task saves the table; a reboot: the mark is still there */
    from1(F, "theirs", 5, 0); T(!is(F, "theirs"));     /* it had this one */
    T(seen_has(sfs_tab.seen, 9, 90) && row_of(9, 90) && row_of(9, 90)->dead);
    from1(F, "again", 91, 0);  T(is(F, "again"));
    put(F, "mine again"); disk_n = 0;               /* the disk fails: nothing is taken, nothing crashes */
    from1(F, "theirs", 200, 0); disk_n = DISK_SECT; T(is(F, "mine again"));
    T(unlocked_io == 0); T(locked == 0 && !sfs_locked[0] && !sfs_locked[1]);
}

static const struct { const char *name; void (*fn)(void); } cases[] = {
    { "a reader does not write the dir entry of the last writer", t_stale_writer },
    { "long names: found again, one entry each", t_long_name },
    { "rename onto itself, a directory, a file", t_rename },
    { "create does not turn a directory into a file", t_dir_as_file },
    { "deleting a file takes its long name along", t_orphan_lfn },
    { "a long name with a wrong checksum is ignored", t_lfn_checksum },
    { "a bad LFN sequence number stays in its buffer", t_bad_lfn },
    { "a cluster size that does not fit is refused", t_mount },
    { ".. of a first-level directory is the root", t_dotdot },
    { "a full disk is reported, not written past", t_disk_full },
    { "a write past the end leaves zeros in the gap", t_gap },
    { "create without a free fd leaves the file", t_no_fd },
    { "closing an unlinked file leaves the next one", t_unlink_open },
    { "a failed transfer leaves the FAT and the other files", t_io_error },
    { "every disk access is under the vfs lock", t_lock },
    { "lseek returns the position, pointers are checked", t_lseek },
    { "persist: long topics, 192 bytes, over 32 files", t_persist },
    { "persist: a full disk keeps the old copy", t_persist_full },
    { "persist: files of the old version are read and cleaned up", t_persist_old },
    { "sfs: the losing copy goes to /shared/old, the delete mark outlives a reboot", t_sfs },
};

int main(void)
{
    int fails = 0;
    setbuf(stdout, NULL);
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        pid_t p = fork();
        if (p == 0) { alarm(20); start(); cases[i].fn(); _exit(bad != 0); }
        int st; waitpid(p, &st, 0);
        int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
        printf("[x86-fs] %s %s\n", ok ? "PASS" : "FAIL", cases[i].name);
        fails += !ok;
    }
    printf("[x86-fs] %s\n", fails ? "RED" : "ALL PASS");
    return fails != 0;
}
