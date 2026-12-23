/*
 *  fat32.c (x86)
 *  FAT32 filesystem (read + write)
 *
 *  Supports:
 *    - FAT32 (BPB type check)
 *    - 8.3 short filenames + Long File Names (LFN, UCS-2 → ASCII)
 *    - Absolute path traversal  ("/bin/hello.elf")
 *    - open / read / seek / close / readdir
 *    - create / write / unlink / mkdir / rename
 *
 *  Sector I/O via ide.c.
 */

#include "kernel.h"
#include "blk_ssy.h"
#include "fat32.h"
#include <tmonitor.h>

/* Block device used by this filesystem instance */
static const BLK_OPS *g_blk = NULL;

/* Called from vfs.c before fat32_mount() */
void fat32_set_blkdev(const BLK_OPS *ops) { g_blk = ops; }

#define blk_present()           (g_blk != NULL && g_blk->present())

/* Set by the first transfer that fails, cleared at the start of each call.
 * After a failed read the buffer holds another sector, so nothing more is
 * written until the call has returned its error. */
static BOOL io_err;

static void blk_read(UW lba, UW n, void *buf)
{
    if (g_blk->read(lba, n, buf) < 0) io_err = TRUE;
}

static void blk_write(UW lba, UW n, const void *buf)
{
    if (io_err || g_blk->write(lba, n, buf) < 0) io_err = TRUE;
}

/* ----------------------------------------------------------------- */
/* On-disk structures (little-endian)                                */
/* ----------------------------------------------------------------- */

typedef struct __attribute__((packed)) {
    UB  jmp_boot[3];
    UB  oem_name[8];
    UH  bytes_per_sector;
    UB  sectors_per_cluster;
    UH  reserved_sectors;
    UB  num_fats;
    UH  root_entry_count;   /* 0 for FAT32 */
    UH  total_sectors16;
    UB  media;
    UH  fat_size16;         /* 0 for FAT32 */
    UH  sectors_per_track;
    UH  num_heads;
    UW  hidden_sectors;
    UW  total_sectors32;
    /* FAT32 extended BPB */
    UW  fat_size32;
    UH  ext_flags;
    UH  fs_version;
    UW  root_cluster;
    UH  fs_info;
    UH  backup_boot_sector;
    UB  reserved[12];
    UB  drive_number;
    UB  reserved1;
    UB  boot_signature;
    UW  volume_id;
    UB  volume_label[11];
    UB  fs_type[8];         /* "FAT32   " */
} BPB;

/* Directory entry (32 bytes) */
typedef struct __attribute__((packed)) {
    UB  name[8];
    UB  ext[3];
    UB  attr;
    UB  nt_res;
    UB  crt_time_tenth;
    UH  crt_time;
    UH  crt_date;
    UH  lst_acc_date;
    UH  fst_clus_hi;
    UH  wrt_time;
    UH  wrt_date;
    UH  fst_clus_lo;
    UW  file_size;
} DIRENTRY;

/* LFN entry (13 UCS-2 chars) */
typedef struct __attribute__((packed)) {
    UB  order;
    UH  name1[5];
    UB  attr;           /* 0x0F */
    UB  type;
    UB  checksum;
    UH  name2[6];
    UH  fst_clus;       /* always 0 */
    UH  name3[2];
} LFNENTRY;

#define ATTR_READ_ONLY  0x01
#define ATTR_HIDDEN     0x02
#define ATTR_SYSTEM     0x04
#define ATTR_VOLUME_ID  0x08
#define ATTR_DIRECTORY  0x10
#define ATTR_ARCHIVE    0x20
#define ATTR_LFN        0x0F

/* ----------------------------------------------------------------- */
/* Filesystem state                                                   */
/* ----------------------------------------------------------------- */

BOOL fat32_mounted = FALSE;

static UW  fat_lba;         /* LBA of first FAT sector           */
static UW  fat_size32;      /* sectors per FAT (for FAT2 update) */
static UW  num_fats;        /* number of FAT copies (usually 2)  */
static UW  cluster_lba;     /* LBA of cluster 2 (data area)      */
static UW  sectors_per_cluster;
static UW  bytes_per_cluster;
static UW  root_cluster;
static UW  cluster_end;     /* first cluster number past the data area */
static UW  bytes_per_sector; /* always 512 for QEMU               */

/* I/O buffers (not re-entrant: vfs.c lets one task in at a time) */
#define MAX_SPC 8               /* sectors per cluster that fit the buffer */
static UB  sec_buf[512 * 8];    /* FAT / scratch         */
static UB  dir_sec_buf[512];    /* dir entry read/write  */
static UB  clus_rw_buf[512 * MAX_SPC]; /* data cluster R-M-W */

/* ----------------------------------------------------------------- */
/* File descriptor table                                              */
/* ----------------------------------------------------------------- */

typedef struct {
    BOOL  in_use;
    UW    first_cluster;
    UW    file_size;
    UW    offset;           /* current read/write position       */
    /* Cluster chain walk state */
    UW    cur_cluster;
    UW    cluster_offset;   /* byte offset within current cluster */
    /* Write support */
    BOOL  writable;
    UW    tail_cluster;     /* last cluster in chain (for append)*/
    UW    dir_lba;          /* LBA of sector holding dir entry   */
    UW    dir_off;          /* byte offset of DIRENTRY in sector */
} FD;

static FD fds[FAT32_MAX_FD];

/* ----------------------------------------------------------------- */
/* Helpers                                                            */
/* ----------------------------------------------------------------- */

static UW cluster_to_lba(UW cluster)
{
    return cluster_lba + (cluster - 2) * sectors_per_cluster;
}

/* Read FAT entry for given cluster number (end of chain on a disk error). */
static UW fat_read(UW cluster)
{
    UW fat_sector = fat_lba + (cluster * 4) / bytes_per_sector;
    UW fat_offset = (cluster * 4) % bytes_per_sector;
    blk_read(fat_sector, 1, sec_buf);
    if (io_err) return 0x0FFFFFFF;
    UW val = *(UW *)(sec_buf + fat_offset);
    return val & 0x0FFFFFFF;
}

/* End of chain, or a number that is no cluster of this volume. */
static BOOL fat_end(UW cluster)
{
    return cluster < 2 || cluster >= cluster_end;
}

/* Read one full cluster into buf. */
static void read_cluster(UW cluster, UB *buf)
{
    blk_read(cluster_to_lba(cluster), sectors_per_cluster, buf);
}

/* ----------------------------------------------------------------- */
/* UCS-2 to ASCII (for LFN)                                          */
/* ----------------------------------------------------------------- */

static char ucs2_to_ascii(UH c)
{
    return (c < 0x80) ? (char)c : '?';
}

/* ----------------------------------------------------------------- */
/* 8.3 name formatting                                                */
/* ----------------------------------------------------------------- */

/* Convert raw 8.3 name to "name.ext" (null-terminated). */
static void parse_83(const UB name[8], const UB ext[3], char *out)
{
    INT i = 0, oi = 0;
    for (i = 7; i >= 0 && name[i] == ' '; i--);
    INT name_len = i + 1;
    for (i = 0; i < name_len; i++) {
        char c = (char)name[i];
        out[oi++] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
    }
    /* Check if extension is non-empty */
    INT ext_len = 2;
    for (; ext_len >= 0 && ext[ext_len] == ' '; ext_len--);
    ext_len++;
    if (ext_len > 0 && ext[0] != ' ') {
        out[oi++] = '.';
        for (i = 0; i < ext_len; i++) {
            char c = (char)ext[i];
            out[oi++] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
        }
    }
    out[oi] = '\0';
}

/* ----------------------------------------------------------------- */
/* Mount                                                              */
/* ----------------------------------------------------------------- */

INT fat32_mount(void)
{
    if (!blk_present()) return -1;

    io_err = FALSE;
    blk_read(0, 1, sec_buf);
    if (io_err) return -1;
    BPB *bpb = (BPB *)sec_buf;

    /* Validate FAT32 signature */
    if (bpb->bytes_per_sector != 512 || bpb->num_fats == 0) {
        tm_putstring((UB *)"[fat32] invalid BPB\r\n");
        return -1;
    }
    if (bpb->fat_size32 == 0) {
        tm_putstring((UB *)"[fat32] not FAT32\r\n");
        return -1;
    }

    /* a cluster must fit clus_rw_buf */
    if (bpb->sectors_per_cluster == 0 || bpb->sectors_per_cluster > MAX_SPC) {
        tm_putstring((UB *)"[fat32] cluster size not supported (max 4 KB)\r\n");
        return -1;
    }

    bytes_per_sector    = bpb->bytes_per_sector;
    sectors_per_cluster = bpb->sectors_per_cluster;
    bytes_per_cluster   = sectors_per_cluster * bytes_per_sector;
    fat_lba             = bpb->hidden_sectors + bpb->reserved_sectors;
    fat_size32          = bpb->fat_size32;
    num_fats            = bpb->num_fats;
    cluster_lba         = fat_lba
                        + (UW)bpb->num_fats * bpb->fat_size32;
    root_cluster        = bpb->root_cluster;

    /* The FAT may have more entries than the data area has clusters. */
    cluster_end = fat_size32 * (bytes_per_sector / 4);
    UW meta = bpb->reserved_sectors + (UW)bpb->num_fats * bpb->fat_size32;
    if (bpb->total_sectors32 > meta) {
        UW n = 2 + (bpb->total_sectors32 - meta) / sectors_per_cluster;
        if (n < cluster_end) cluster_end = n;
    }

    for (INT i = 0; i < FAT32_MAX_FD; i++) fds[i].in_use = FALSE;

    fat32_mounted = TRUE;
    tm_putstring((UB *)"[fat32] mounted  root_cluster=2\r\n");
    return 0;
}

/* ----------------------------------------------------------------- */
/* Long file names                                                    */
/* ----------------------------------------------------------------- */

#define LFN_CHARS 13            /* characters per LFN entry */
#define LFN_MAX   19            /* entries whose name fits FAT32_MAX_NAME */

/* Byte offset of each character in an LFN entry */
static const UB lfn_off[LFN_CHARS] =
    { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

/* The LFN entries read so far for the 8.3 entry that must follow them */
typedef struct {
    char name[FAT32_MAX_NAME];
    INT  n;             /* entries in the run, 0 = none      */
    INT  left;          /* entries still to come             */
    UB   sum;           /* checksum of the 8.3 name they are for */
} LFN;

static UB lfn_checksum(const DIRENTRY *de)
{
    const UB *p = (const UB *)de;       /* name[8] + ext[3] */
    UB sum = 0;
    for (INT i = 0; i < 11; i++)
        sum = (UB)(((sum & 1) << 7) + (sum >> 1) + p[i]);
    return sum;
}

/* Take one LFN entry; anything out of sequence drops the whole run. */
static void lfn_add(LFN *l, const LFNENTRY *le)
{
    INT seq = le->order & 0x1F;
    if (seq < 1 || seq > LFN_MAX) { l->n = 0; return; }
    if (le->order & 0x40) {             /* last part, stored first */
        l->n = l->left = seq;
        l->sum = le->checksum;
        l->name[seq * LFN_CHARS] = '\0';
    } else if (l->n == 0 || seq != l->left || le->checksum != l->sum) {
        l->n = 0; return;
    }
    char *out = l->name + (seq - 1) * LFN_CHARS;
    const UB *raw = (const UB *)le;
    for (INT k = 0; k < LFN_CHARS; k++)
        out[k] = ucs2_to_ascii((UH)(raw[lfn_off[k]] | (raw[lfn_off[k] + 1] << 8)));
    l->left = seq - 1;
}

/* Name of `de` into l->name: the long one if a complete run belongs to it,
 * else the 8.3 one. Returns the number of LFN entries in front of it. */
static INT lfn_name(LFN *l, const DIRENTRY *de)
{
    INT n = l->n;
    if (n == 0 || l->left != 0 || l->sum != lfn_checksum(de)) {
        n = 0;
        parse_83(de->name, de->ext, l->name);
    }
    l->n = 0;
    return n;
}

static BOOL name_eq(const char *a, const char *b)     /* case-insensitive */
{
    for (;; a++, b++) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return FALSE;
        if (ca == '\0') return TRUE;
    }
}

/* ----------------------------------------------------------------- */
/* Directory traversal                                                */
/* ----------------------------------------------------------------- */

/*
 * Iterate entries in a directory cluster chain.
 * Calls `cb(de, lfn_buf, ud)` for each valid entry.
 * cb returns 0 to continue, non-zero to stop (returned to caller).
 */
typedef INT (*dir_cb)(const DIRENTRY *, const char *, void *);

static INT dir_iterate(UW dir_cluster, dir_cb cb, void *ud)
{
    LFN lfn;
    lfn.n = 0;

    UW cluster = dir_cluster;
    while (!fat_end(cluster)) {
        read_cluster(cluster, clus_rw_buf);
        if (io_err) return 0;
        UW entries = bytes_per_cluster / sizeof(DIRENTRY);
        DIRENTRY *de = (DIRENTRY *)clus_rw_buf;

        for (UW i = 0; i < entries; i++, de++) {
            if (de->name[0] == 0x00) return 0;  /* end of directory */
            if (de->name[0] == 0xE5) { lfn.n = 0; continue; } /* deleted */
            if (de->attr == ATTR_LFN) {
                lfn_add(&lfn, (const LFNENTRY *)de);
                continue;
            }
            if (de->attr & ATTR_VOLUME_ID) { lfn.n = 0; continue; }

            /* Real directory entry */
            lfn_name(&lfn, de);
            INT r = cb(de, lfn.name, ud);
            if (r != 0) return r;
        }
        cluster = fat_read(cluster);
    }
    return 0;
}

/* ----------------------------------------------------------------- */
/* Path resolver                                                      */
/* ----------------------------------------------------------------- */

typedef struct { const char *target; UW found_cluster; UW found_size; BOOL found_dir; } FindCtx;

static INT find_cb(const DIRENTRY *de, const char *fname, void *ud)
{
    FindCtx *ctx = (FindCtx *)ud;
    if (!name_eq(ctx->target, fname)) return 0;

    ctx->found_cluster = ((UW)de->fst_clus_hi << 16) | de->fst_clus_lo;
    ctx->found_size    = de->file_size;
    ctx->found_dir     = (de->attr & ATTR_DIRECTORY) ? TRUE : FALSE;
    /* ".." of a first-level directory holds 0, which means the root */
    if (ctx->found_dir && ctx->found_cluster == 0)
        ctx->found_cluster = root_cluster;
    return 1;  /* found */
}

/* Resolve path to (cluster, size, is_dir). Returns 0 on success. */
static INT resolve_path(const char *path, UW *cluster, UW *size, BOOL *is_dir)
{
    if (!fat32_mounted) return -1;

    /* Start from root */
    UW cur = root_cluster;
    *cluster = cur; *size = 0; *is_dir = TRUE;

    if (path[0] == '/') path++;
    if (path[0] == '\0') return 0;  /* root itself */

    char component[FAT32_MAX_NAME];
    while (*path) {
        /* Extract next path component */
        INT ci = 0;
        while (*path && *path != '/') component[ci++] = *path++;
        component[ci] = '\0';
        if (*path == '/') path++;

        FindCtx ctx = { component, 0, 0, FALSE };
        INT r = dir_iterate(cur, find_cb, &ctx);
        if (r == 0) return -1;  /* not found */

        cur = ctx.found_cluster;
        *cluster = cur;
        *size    = ctx.found_size;
        *is_dir  = ctx.found_dir;
    }
    return 0;
}

/* ----------------------------------------------------------------- */
/* open / read / seek / close                                         */
/* ----------------------------------------------------------------- */

INT fat32_open(const char *path)
{
    UW cluster, size; BOOL is_dir;
    io_err = FALSE;
    if (resolve_path(path, &cluster, &size, &is_dir) < 0) return -1;
    if (is_dir) return -1;

    for (INT i = 0; i < FAT32_MAX_FD; i++) {
        if (!fds[i].in_use) {
            fds[i].in_use        = TRUE;
            fds[i].first_cluster = cluster;
            fds[i].file_size     = size;
            fds[i].offset        = 0;
            fds[i].cur_cluster   = cluster;
            fds[i].cluster_offset = 0;
            fds[i].writable      = FALSE;   /* the slot may come from a writer */
            return i;
        }
    }
    return -1;  /* no free fd */
}

INT fat32_read(INT fd, void *buf, UW len)
{
    if (fd < 0 || fd >= FAT32_MAX_FD || !fds[fd].in_use) return -1;
    FD *f = &fds[fd];

    io_err = FALSE;
    if (f->offset >= f->file_size) return 0;  /* EOF */
    if (len > f->file_size - f->offset) len = f->file_size - f->offset;

    UW remaining = len;
    UB *out = (UB *)buf;

    while (remaining > 0) {
        if (fat_end(f->cur_cluster)) break;

        /* How much is left in the current cluster? */
        UW avail = bytes_per_cluster - f->cluster_offset;
        UW take  = (remaining < avail) ? remaining : avail;

        /* Read the cluster */
        read_cluster(f->cur_cluster, clus_rw_buf);
        if (io_err) return -1;
        UB *src = clus_rw_buf + f->cluster_offset;
        for (UW i = 0; i < take; i++) out[i] = src[i];

        out              += take;
        remaining        -= take;
        f->offset        += take;
        f->cluster_offset += take;

        if (f->cluster_offset >= bytes_per_cluster) {
            f->cur_cluster    = fat_read(f->cur_cluster);
            f->cluster_offset = 0;
        }
    }
    return (INT)(len - remaining);
}

INT fat32_seek(INT fd, UW offset)
{
    if (fd < 0 || fd >= FAT32_MAX_FD || !fds[fd].in_use) return -1;
    FD *f = &fds[fd];

    /* Walk cluster chain from beginning */
    io_err = FALSE;
    f->cur_cluster    = f->first_cluster;
    f->cluster_offset = 0;
    f->offset         = 0;

    while (f->offset + bytes_per_cluster <= offset && !fat_end(f->cur_cluster)) {
        f->offset        += bytes_per_cluster;
        f->cur_cluster    = fat_read(f->cur_cluster);
    }
    f->cluster_offset = offset - f->offset;
    f->offset         = offset;
    return io_err ? -1 : 0;
}

INT fat32_tell(INT fd)
{
    if (fd < 0 || fd >= FAT32_MAX_FD || !fds[fd].in_use) return -1;
    return (INT)fds[fd].offset;
}

UW fat32_fsize(INT fd)
{
    if (fd < 0 || fd >= FAT32_MAX_FD || !fds[fd].in_use) return 0;
    return fds[fd].file_size;
}

/* Duplicate fd: copy FD state to a new slot (independent seek position). */
INT fat32_dup(INT fd)
{
    if (fd < 0 || fd >= FAT32_MAX_FD || !fds[fd].in_use) return -1;
    for (INT i = 0; i < FAT32_MAX_FD; i++) {
        if (!fds[i].in_use) {
            fds[i] = fds[fd];   /* shallow copy — independent seek state */
            fds[i].writable = FALSE;  /* dup'd fd is read-only */
            return i;
        }
    }
    return -1;
}

/* Duplicate fd to a specific slot (dup2 semantics).
 * Closes new_fd first if already open. Returns new_fd on success, -1 on error. */
INT fat32_dup2(INT old_fd, INT new_fd)
{
    if (old_fd < 0 || old_fd >= FAT32_MAX_FD || !fds[old_fd].in_use) return -1;
    if (new_fd < 0 || new_fd >= FAT32_MAX_FD) return -1;
    if (old_fd == new_fd) return new_fd;
    if (fds[new_fd].in_use) fat32_close(new_fd);
    fds[new_fd] = fds[old_fd];   /* shallow copy — independent seek state */
    fds[new_fd].writable = FALSE;
    return new_fd;
}

/* Stat by path: fills *size and *is_dir.  Returns 0 on success, -1 on error. */
INT fat32_stat_path(const char *path, UW *size, BOOL *is_dir)
{
    UW cluster;
    io_err = FALSE;
    return resolve_path(path, &cluster, size, is_dir);
}

void fat32_close(INT fd)
{
    if (fd < 0 || fd >= FAT32_MAX_FD || !fds[fd].in_use) return;
    FD *f = &fds[fd];

    if (f->writable) {
        /* Flush file size and first cluster back to directory entry */
        io_err = FALSE;
        blk_read(f->dir_lba, 1, dir_sec_buf);
        DIRENTRY *de = (DIRENTRY *)(dir_sec_buf + f->dir_off);
        de->file_size   = f->file_size;
        de->fst_clus_lo = (UH)(f->first_cluster & 0xFFFF);
        de->fst_clus_hi = (UH)((f->first_cluster >> 16) & 0xFFFF);
        blk_write(f->dir_lba, 1, dir_sec_buf);
    }
    f->in_use = FALSE;
}

/* ----------------------------------------------------------------- */
/* readdir                                                            */
/* ----------------------------------------------------------------- */

typedef struct { FAT32_DIRENT *out; INT max; INT count; INT skip; } ReadDirCtx;

static INT readdir_cb(const DIRENTRY *de, const char *fname, void *ud)
{
    ReadDirCtx *ctx = (ReadDirCtx *)ud;
    if (ctx->count >= ctx->max) return -1;
    if (fname[0] == '.') return 0;  /* skip . and .. */
    if (ctx->skip > 0) { ctx->skip--; return 0; }

    FAT32_DIRENT *d = &ctx->out[ctx->count++];
    INT i;
    for (i = 0; fname[i] && i < FAT32_MAX_NAME-1; i++) d->name[i] = fname[i];
    d->name[i] = '\0';
    d->size   = de->file_size;
    d->is_dir = (de->attr & ATTR_DIRECTORY) ? TRUE : FALSE;
    return 0;
}

INT fat32_readdir(const char *path, FAT32_DIRENT *out, INT max)
{
    return fat32_readdir_from(path, 0, out, max);
}

INT fat32_readdir_from(const char *path, INT skip, FAT32_DIRENT *out, INT max)
{
    UW cluster, size; BOOL is_dir;
    io_err = FALSE;
    if (resolve_path(path, &cluster, &size, &is_dir) < 0) return -1;
    if (!is_dir) return -1;

    ReadDirCtx ctx = { out, max, 0, skip };
    dir_iterate(cluster, readdir_cb, &ctx);
    return io_err ? -1 : ctx.count;
}

/* ----------------------------------------------------------------- */
/* FAT write helpers                                                  */
/* ----------------------------------------------------------------- */

/* Write a single FAT entry (updates all FAT copies). */
static void fat_set(UW cluster, UW value)
{
    UW fat_sector = fat_lba + (cluster * 4) / bytes_per_sector;
    UW fat_offset = (cluster * 4) % bytes_per_sector;
    blk_read(fat_sector, 1, sec_buf);
    UW *entry = (UW *)(sec_buf + fat_offset);
    *entry = (*entry & 0xF0000000) | (value & 0x0FFFFFFF);
    blk_write(fat_sector, 1, sec_buf);
    if (num_fats > 1)
        blk_write(fat_sector + fat_size32, 1, sec_buf);
}

/* Scan FAT for a free cluster, mark EOC, return cluster number.
 * Returns 0 if disk is full. */
static UW fat_alloc(void)
{
    UW entries_per_sector = bytes_per_sector / 4;
    for (UW sect = 0; sect * entries_per_sector < cluster_end; sect++) {
        blk_read(fat_lba + sect, 1, sec_buf);
        if (io_err) return 0;
        UW *entries = (UW *)sec_buf;
        for (UW i = 0; i < entries_per_sector; i++) {
            UW cluster = sect * entries_per_sector + i;
            if (cluster < 2) continue;
            if (cluster >= cluster_end) return 0;
            if ((entries[i] & 0x0FFFFFFF) == 0) {
                entries[i] = (entries[i] & 0xF0000000) | 0x0FFFFFFF;
                blk_write(fat_lba + sect, 1, sec_buf);
                if (num_fats > 1)
                    blk_write(fat_lba + fat_size32 + sect, 1, sec_buf);
                return cluster;
            }
        }
    }
    return 0;  /* disk full */
}

/* Free entire cluster chain starting at `cluster`. */
static void fat_free_chain(UW cluster)
{
    while (!fat_end(cluster)) {
        UW next = fat_read(cluster);
        fat_set(cluster, 0);
        cluster = next;
    }
}

/* Write one full cluster to disk. */
static void write_cluster(UW cluster, const UB *buf)
{
    blk_write(cluster_to_lba(cluster), sectors_per_cluster, buf);
}

/* ----------------------------------------------------------------- */
/* 8.3 name helpers                                                   */
/* ----------------------------------------------------------------- */

/* Convert filename to FAT 8.3 (padded spaces, uppercase). */
static void make_83(const char *name, UB out_name[8], UB out_ext[3])
{
    for (INT i = 0; i < 8; i++) out_name[i] = ' ';
    for (INT i = 0; i < 3; i++) out_ext[i]  = ' ';

    INT dot = -1;
    for (INT i = 0; name[i]; i++) if (name[i] == '.') dot = i;

    INT ni = 0;
    for (INT i = 0; name[i] && (dot < 0 || i < dot) && ni < 8; i++) {
        char c = name[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        out_name[ni++] = (UB)c;
    }
    if (dot >= 0) {
        INT ei = 0;
        for (INT i = dot + 1; name[i] && ei < 3; i++) {
            char c = name[i];
            if (c >= 'a' && c <= 'z') c = (char)(c - 32);
            out_ext[ei++] = (UB)c;
        }
    }
}

/* Split "/path/to/file" into parent="/path/to" and fname="file". */
static void split_path(const char *path, char *parent, char *fname)
{
    INT last_slash = -1;
    for (INT i = 0; path[i]; i++) if (path[i] == '/') last_slash = i;

    if (last_slash <= 0) {
        parent[0] = '/'; parent[1] = '\0';
        INT i = (last_slash == 0) ? 1 : 0, j = 0;
        while (path[i]) fname[j++] = path[i++];
        fname[j] = '\0';
    } else {
        for (INT i = 0; i < last_slash; i++) parent[i] = path[i];
        parent[last_slash] = '\0';
        INT j = 0;
        for (INT i = last_slash + 1; path[i]; i++) fname[j++] = path[i];
        fname[j] = '\0';
    }
}

/* ----------------------------------------------------------------- */
/* Directory entries: find, add, erase                                */
/* ----------------------------------------------------------------- */

#define ENTRIES_PER_SECTOR  (512 / sizeof(DIRENTRY))

/* Where an 8.3 entry is */
typedef struct {
    UW   lba, off;      /* sector and byte offset in it         */
    UW   idx;           /* entry number in the directory        */
    INT  nlfn;          /* LFN entries directly in front of it  */
} DIRPOS;

static UW entry_cluster(const DIRENTRY *de)
{
    return ((UW)de->fst_clus_hi << 16) | de->fst_clus_lo;
}

static void entry_set_cluster(DIRENTRY *de, UW cluster)
{
    de->fst_clus_lo = (UH)(cluster & 0xFFFF);
    de->fst_clus_hi = (UH)((cluster >> 16) & 0xFFFF);
}

static void entry_init(DIRENTRY *de, UB attr, UW cluster)
{
    for (INT k = 0; k < (INT)sizeof(DIRENTRY); k++) ((UB *)de)[k] = 0;
    de->attr     = attr;
    de->wrt_date = 0x4A21;
    de->crt_date = 0x4A21;
    entry_set_cluster(de, cluster);
}

static void entry_write(const DIRPOS *pos, const DIRENTRY *de)
{
    blk_read(pos->lba, 1, dir_sec_buf);
    *(DIRENTRY *)(dir_sec_buf + pos->off) = *de;
    blk_write(pos->lba, 1, dir_sec_buf);
}

static void zero_cluster(UW cluster)
{
    for (UW k = 0; k < bytes_per_cluster; k++) clus_rw_buf[k] = 0;
    write_cluster(cluster, clus_rw_buf);
}

/* The entry at `pos` goes away: a writer still open on it must not flush its
 * size there later, the slot may belong to another file by then. */
static void fds_entry_gone(const DIRPOS *pos)
{
    for (INT i = 0; i < FAT32_MAX_FD; i++)
        if (fds[i].in_use && fds[i].writable &&
            fds[i].dir_lba == pos->lba && fds[i].dir_off == pos->off)
            fds[i].writable = FALSE;
}

/* Find an entry by name. Returns 0 and fills *pos (and *out_de) or -1. */
static INT dir_find(UW dir_cluster, const char *name,
                    DIRPOS *pos, DIRENTRY *out_de)
{
    LFN lfn;
    lfn.n = 0;
    UW idx = 0;

    for (UW cluster = dir_cluster; !fat_end(cluster); cluster = fat_read(cluster)) {
        for (UW sect = 0; sect < sectors_per_cluster; sect++) {
            UW lba = cluster_to_lba(cluster) + sect;
            blk_read(lba, 1, dir_sec_buf);
            if (io_err) return -1;
            DIRENTRY *de = (DIRENTRY *)dir_sec_buf;

            for (UW i = 0; i < ENTRIES_PER_SECTOR; i++, de++, idx++) {
                if (de->name[0] == 0x00) return -1;
                if (de->name[0] == 0xE5) { lfn.n = 0; continue; }
                if (de->attr == ATTR_LFN) {
                    lfn_add(&lfn, (const LFNENTRY *)de);
                    continue;
                }
                if (de->attr & ATTR_VOLUME_ID) { lfn.n = 0; continue; }

                INT nlfn = lfn_name(&lfn, de);
                if (!name_eq(name, lfn.name)) continue;
                pos->lba  = lba;
                pos->off  = i * sizeof(DIRENTRY);
                pos->idx  = idx;
                pos->nlfn = nlfn;
                if (out_de) *out_de = *de;
                return 0;
            }
        }
    }
    return -1;
}

/* Sector and offset of entry number `idx` of a directory. */
static INT dir_slot(UW cluster, UW idx, UW *lba, UW *off)
{
    UW per_cluster = sectors_per_cluster * ENTRIES_PER_SECTOR;
    for (; idx >= per_cluster && !fat_end(cluster); idx -= per_cluster)
        cluster = fat_read(cluster);
    if (fat_end(cluster)) return -1;
    *lba = cluster_to_lba(cluster) + idx / ENTRIES_PER_SECTOR;
    *off = (idx % ENTRIES_PER_SECTOR) * sizeof(DIRENTRY);
    return 0;
}

/* Mark an entry deleted together with its long name: LFN entries left behind
 * would stand in front of whatever takes the slot next. */
static void dir_erase(UW dir_cluster, const DIRPOS *pos)
{
    UW lba, off;
    for (UW i = pos->idx - (UW)pos->nlfn; i <= pos->idx; i++) {
        if (dir_slot(dir_cluster, i, &lba, &off) < 0) return;
        blk_read(lba, 1, dir_sec_buf);
        dir_sec_buf[off] = 0xE5;
        blk_write(lba, 1, dir_sec_buf);
    }
}

/* Find `need` free entries in a row, adding clusters to the directory when
 * there are none. Returns 0 and the number of the first one, or -1. */
static INT dir_free_run(UW dir_cluster, UW need, UW *first)
{
    UW cluster = dir_cluster, idx = 0, run = 0;
    BOOL end = FALSE;                   /* past the end mark all is free */

    while (!fat_end(cluster)) {
        for (UW sect = 0; sect < sectors_per_cluster; sect++) {
            blk_read(cluster_to_lba(cluster) + sect, 1, dir_sec_buf);
            if (io_err) return -1;
            for (UW i = 0; i < ENTRIES_PER_SECTOR; i++, idx++) {
                UB c = dir_sec_buf[i * sizeof(DIRENTRY)];
                if (c == 0x00) end = TRUE;
                run = (end || c == 0xE5) ? run + 1 : 0;
                if (run == need) { *first = idx + 1 - need; return 0; }
            }
        }
        UW next = fat_read(cluster);
        if (io_err) return -1;
        if (fat_end(next)) {
            next = fat_alloc();
            if (next == 0) return -1;
            zero_cluster(next);
            fat_set(cluster, next);
        }
        cluster = next;
    }
    return -1;
}

/* TRUE if the directory has an entry with the 8.3 name of `want`. */
static BOOL dir_has_83(UW cluster, const DIRENTRY *want)
{
    for (; !fat_end(cluster); cluster = fat_read(cluster)) {
        for (UW sect = 0; sect < sectors_per_cluster; sect++) {
            blk_read(cluster_to_lba(cluster) + sect, 1, dir_sec_buf);
            if (io_err) return TRUE;
            const DIRENTRY *de = (const DIRENTRY *)dir_sec_buf;
            for (UW i = 0; i < ENTRIES_PER_SECTOR; i++, de++) {
                if (de->name[0] == 0x00) return FALSE;
                if (de->name[0] == 0xE5 || de->attr == ATTR_LFN) continue;
                INT k = 0;
                while (k < 11 && ((const UB *)de)[k] == ((const UB *)want)[k]) k++;
                if (k == 11) return TRUE;
            }
        }
    }
    return FALSE;
}

/* Give `de` a short name that no other entry has, for a name that does not
 * fit 8.3: two characters, a hash of the whole name and ~1..~9. */
static INT make_alias(UW dir_cluster, const char *name, DIRENTRY *de)
{
    UW hash = 0;
    for (INT i = 0; name[i]; i++) hash = hash * 31 + (UB)name[i];

    make_83(name, de->name, de->ext);
    for (INT i = 0; i < 11; i++) {
        UB *c = (UB *)de + i;
        if (!((*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') ||
              (*c == ' ' && i >= 8)))
            *c = '_';
    }
    for (INT i = 0; i < 4; i++)
        de->name[2 + i] = (UB)"0123456789ABCDEF"[(hash >> (4 * i)) & 0xF];
    de->name[6] = '~';
    for (UB d = '1'; d <= '9'; d++) {
        de->name[7] = d;
        if (!dir_has_83(dir_cluster, de)) return 0;
    }
    return -1;
}

/* Add an entry called `name`; attributes, cluster and size come from *proto.
 * A name that 8.3 cannot hold gets LFN entries in front of it. */
static INT dir_add(UW dir_cluster, const char *name,
                   const DIRENTRY *proto, DIRPOS *pos)
{
    DIRENTRY de = *proto;
    char     back[13];
    INT      len = 0, nlfn = 0;

    while (name[len]) len++;
    if (name_eq(name, ".") || name_eq(name, "..")) return -1;

    make_83(name, de.name, de.ext);
    parse_83(de.name, de.ext, back);
    if (!name_eq(name, back)) {
        for (INT i = 0; i < len; i++)
            if ((UB)name[i] >= 0x80) return -1;     /* read back as '?' */
        nlfn = (len + LFN_CHARS - 1) / LFN_CHARS;
        if (nlfn > LFN_MAX) return -1;
        if (make_alias(dir_cluster, name, &de) < 0) return -1;
    }

    UW first;
    if (dir_free_run(dir_cluster, (UW)nlfn + 1, &first) < 0) return -1;

    UB sum = lfn_checksum(&de);
    for (INT seq = nlfn; seq >= 1; seq--) {
        UW lba, off;
        if (dir_slot(dir_cluster, first + (UW)(nlfn - seq), &lba, &off) < 0)
            return -1;
        blk_read(lba, 1, dir_sec_buf);
        UB *raw = dir_sec_buf + off;
        for (INT k = 0; k < (INT)sizeof(LFNENTRY); k++) raw[k] = 0;
        raw[0] = (UB)(seq | (seq == nlfn ? 0x40 : 0));
        ((LFNENTRY *)raw)->attr     = ATTR_LFN;
        ((LFNENTRY *)raw)->checksum = sum;
        for (INT k = 0; k < LFN_CHARS; k++) {
            INT at = (seq - 1) * LFN_CHARS + k;
            raw[lfn_off[k]]     = (at < len) ? (UB)name[at] : (at == len) ? 0 : 0xFF;
            raw[lfn_off[k] + 1] = (at > len) ? 0xFF : 0;
        }
        blk_write(lba, 1, dir_sec_buf);
    }

    pos->idx  = first + (UW)nlfn;
    pos->nlfn = nlfn;
    if (dir_slot(dir_cluster, pos->idx, &pos->lba, &pos->off) < 0) return -1;
    entry_write(pos, &de);
    return io_err ? -1 : 0;
}

/* ----------------------------------------------------------------- */
/* fat32_create_fd — create or truncate a file, return writable fd   */
/* ----------------------------------------------------------------- */

INT fat32_create_fd(const char *path)
{
    if (!fat32_mounted) return -1;

    char parent_path[FAT32_MAX_PATH];
    char fname[FAT32_MAX_NAME];
    split_path(path, parent_path, fname);
    if (fname[0] == '\0') return -1;

    /* No free fd: fail before the old content is gone */
    INT fd = 0;
    while (fd < FAT32_MAX_FD && fds[fd].in_use) fd++;
    if (fd == FAT32_MAX_FD) return -1;

    UW dir_cluster, dir_size; BOOL dir_is_dir;
    io_err = FALSE;
    if (resolve_path(parent_path, &dir_cluster, &dir_size, &dir_is_dir) < 0)
        return -1;
    if (!dir_is_dir) return -1;

    DIRPOS   pos;
    DIRENTRY de;
    UW       first_clus;

    if (dir_find(dir_cluster, fname, &pos, &de) == 0) {
        if (de.attr & ATTR_DIRECTORY) return -1;
        /* File exists: free old chain, reset size/cluster */
        fds_entry_gone(&pos);
        UW old_clus = entry_cluster(&de);
        de.file_size = 0;
        entry_set_cluster(&de, 0);
        entry_write(&pos, &de);
        fat_free_chain(old_clus);
        first_clus = fat_alloc();
        if (first_clus == 0) return -1;
        zero_cluster(first_clus);
        entry_set_cluster(&de, first_clus);
        entry_write(&pos, &de);
    } else {
        first_clus = fat_alloc();
        if (first_clus == 0) return -1;
        zero_cluster(first_clus);
        entry_init(&de, ATTR_ARCHIVE, first_clus);
        if (dir_add(dir_cluster, fname, &de, &pos) < 0) {
            fat_set(first_clus, 0);
            return -1;
        }
    }
    if (io_err) return -1;

    fds[fd].in_use         = TRUE;
    fds[fd].first_cluster  = first_clus;
    fds[fd].file_size      = 0;
    fds[fd].offset         = 0;
    fds[fd].cur_cluster    = first_clus;
    fds[fd].cluster_offset = 0;
    fds[fd].writable       = TRUE;
    fds[fd].tail_cluster   = first_clus;
    fds[fd].dir_lba        = pos.lba;
    fds[fd].dir_off        = pos.off;
    return fd;
}

/* ----------------------------------------------------------------- */
/* fat32_write                                                        */
/* ----------------------------------------------------------------- */

INT fat32_write(INT fd, const void *buf, UW len)
{
    if (fd < 0 || fd >= FAT32_MAX_FD || !fds[fd].in_use) return -1;
    FD *f = &fds[fd];
    if (!f->writable) return -1;
    if (len == 0) return 0;

    /* Position past the end: fill the gap with zeros first */
    if (f->offset > f->file_size) {
        static const UB zeros[512];
        UW want = f->offset;
        if (fat32_seek(fd, f->file_size) < 0) return -1;
        while (f->file_size < want) {
            UW n = want - f->file_size;
            if (n > sizeof(zeros)) n = sizeof(zeros);
            if (fat32_write(fd, zeros, n) != (INT)n) return -1;
        }
    }
    io_err = FALSE;

    const UB *in = (const UB *)buf;
    UW remaining = len;

    while (remaining > 0) {
        if (fat_end(f->cur_cluster)) {
            UW new_clus = fat_alloc();
            if (new_clus == 0) break;
            fat_set(f->tail_cluster, new_clus);
            fat_set(new_clus, 0x0FFFFFFF);
            zero_cluster(new_clus);
            f->cur_cluster    = new_clus;
            f->tail_cluster   = new_clus;
            f->cluster_offset = 0;
        }

        UW avail = bytes_per_cluster - f->cluster_offset;
        UW take  = (remaining < avail) ? remaining : avail;

        read_cluster(f->cur_cluster, clus_rw_buf);
        for (UW k = 0; k < take; k++)
            clus_rw_buf[f->cluster_offset + k] = in[k];
        write_cluster(f->cur_cluster, clus_rw_buf);
        if (io_err) return -1;

        in                += take;
        remaining         -= take;
        f->offset         += take;
        f->cluster_offset += take;
        if (f->offset > f->file_size) f->file_size = f->offset;

        if (f->cluster_offset >= bytes_per_cluster) {
            UW next = fat_read(f->cur_cluster);
            if (fat_end(next)) f->tail_cluster = f->cur_cluster;
            f->cur_cluster    = next;
            f->cluster_offset = 0;
        }
    }
    return (INT)(len - remaining);
}

/* ----------------------------------------------------------------- */
/* fat32_unlink                                                       */
/* ----------------------------------------------------------------- */

INT fat32_unlink(const char *path)
{
    if (!fat32_mounted) return -1;

    char parent_path[FAT32_MAX_PATH];
    char fname[FAT32_MAX_NAME];
    split_path(path, parent_path, fname);

    io_err = FALSE;
    UW dir_cluster, dir_size; BOOL dir_is_dir;
    if (resolve_path(parent_path, &dir_cluster, &dir_size, &dir_is_dir) < 0)
        return -1;
    if (!dir_is_dir) return -1;

    DIRPOS   pos;
    DIRENTRY de;
    if (dir_find(dir_cluster, fname, &pos, &de) < 0) return -1;
    if (de.attr & ATTR_DIRECTORY) return -1;

    fds_entry_gone(&pos);
    dir_erase(dir_cluster, &pos);
    fat_free_chain(entry_cluster(&de));
    return io_err ? -1 : 0;
}

/* ----------------------------------------------------------------- */
/* fat32_mkdir                                                        */
/* ----------------------------------------------------------------- */

INT fat32_mkdir(const char *path)
{
    if (!fat32_mounted) return -1;

    char parent_path[FAT32_MAX_PATH];
    char dname[FAT32_MAX_NAME];
    split_path(path, parent_path, dname);
    if (dname[0] == '\0') return -1;
    io_err = FALSE;

    UW dir_cluster, dir_size; BOOL dir_is_dir;
    if (resolve_path(parent_path, &dir_cluster, &dir_size, &dir_is_dir) < 0)
        return -1;
    if (!dir_is_dir) return -1;

    DIRPOS pos;
    if (dir_find(dir_cluster, dname, &pos, NULL) == 0)
        return -1;  /* already exists */

    UW new_clus = fat_alloc();
    if (new_clus == 0) return -1;

    /* Build "." and ".." entries in new cluster */
    for (UW k = 0; k < bytes_per_cluster; k++) clus_rw_buf[k] = 0;
    DIRENTRY *dot  = (DIRENTRY *)clus_rw_buf;
    DIRENTRY *dot2 = dot + 1;

    for (INT k = 0; k < 8; k++) dot->name[k]  = ' ';
    dot->name[0] = '.';
    for (INT k = 0; k < 3; k++) dot->ext[k]   = ' ';
    dot->attr = ATTR_DIRECTORY; dot->wrt_date = 0x4A21;
    dot->fst_clus_lo = (UH)(new_clus & 0xFFFF);
    dot->fst_clus_hi = (UH)((new_clus >> 16) & 0xFFFF);

    for (INT k = 0; k < 8; k++) dot2->name[k] = ' ';
    dot2->name[0] = '.'; dot2->name[1] = '.';
    for (INT k = 0; k < 3; k++) dot2->ext[k]  = ' ';
    dot2->attr = ATTR_DIRECTORY; dot2->wrt_date = 0x4A21;
    /* 0 = the root, as every other FAT32 writer stores it */
    entry_set_cluster(dot2, dir_cluster == root_cluster ? 0 : dir_cluster);

    write_cluster(new_clus, clus_rw_buf);

    DIRENTRY de;
    entry_init(&de, ATTR_DIRECTORY, new_clus);
    if (dir_add(dir_cluster, dname, &de, &pos) < 0) {
        fat_set(new_clus, 0);
        return -1;
    }
    return 0;
}

/* ----------------------------------------------------------------- */
/* fat32_rename                                                       */
/* ----------------------------------------------------------------- */

INT fat32_rename(const char *oldpath, const char *newpath)
{
    if (!fat32_mounted) return -1;

    char old_parent[FAT32_MAX_PATH], old_name[FAT32_MAX_PATH];
    char new_parent[FAT32_MAX_PATH], new_name[FAT32_MAX_PATH];
    split_path(oldpath, old_parent, old_name);
    split_path(newpath, new_parent, new_name);
    if (new_name[0] == '\0') return -1;
    io_err = FALSE;

    UW old_dir, od_sz; BOOL od_isdir;
    UW new_dir, nd_sz; BOOL nd_isdir;
    if (resolve_path(old_parent, &old_dir, &od_sz, &od_isdir) < 0) return -1;
    if (resolve_path(new_parent, &new_dir, &nd_sz, &nd_isdir) < 0) return -1;
    if (!od_isdir || !nd_isdir) return -1;

    DIRPOS   src, dst, add;
    DIRENTRY src_de, dst_de;
    if (dir_find(old_dir, old_name, &src, &src_de) < 0) return -1;

    /* An existing destination is replaced, except when it is the source
     * itself (same name, or only the case differs) or a directory. */
    BOOL replace = FALSE;
    if (dir_find(new_dir, new_name, &dst, &dst_de) == 0 &&
        !(dst.lba == src.lba && dst.off == src.off)) {
        if ((dst_de.attr | src_de.attr) & ATTR_DIRECTORY) return -1;
        replace = TRUE;
    }

    /* The new entry first: if that fails, both files are as they were. */
    if (dir_add(new_dir, new_name, &src_de, &add) < 0) return -1;
    if (replace) {
        fds_entry_gone(&dst);
        dir_erase(new_dir, &dst);
        fat_free_chain(entry_cluster(&dst_de));
    }
    dir_erase(old_dir, &src);

    /* A writer of the file flushes its size to the new entry */
    for (INT i = 0; i < FAT32_MAX_FD; i++) {
        if (fds[i].in_use && fds[i].writable &&
            fds[i].dir_lba == src.lba && fds[i].dir_off == src.off) {
            fds[i].dir_lba = add.lba;
            fds[i].dir_off = add.off;
        }
    }
    return io_err ? -1 : 0;
}
