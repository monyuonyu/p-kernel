/*
 *  fat32.h (x86)
 *  FAT32 filesystem (read + write)
 */
#pragma once
#include "kernel.h"
#include "blk_ssy.h"

/* Set the block device before calling fat32_mount(). */
void fat32_set_blkdev(const BLK_OPS *ops);

#define FAT32_MAX_FD        8       /* max open file descriptors   */
#define FAT32_MAX_PATH      128
#define FAT32_MAX_NAME      256     /* LFN support                 */

typedef struct {
    char  name[FAT32_MAX_NAME];     /* UTF-8 filename              */
    UW    size;                     /* file size in bytes          */
    BOOL  is_dir;
} FAT32_DIRENT;

/* Mount FAT32 from the IDE drive.
 * Returns 0 on success, -1 on error. */
INT fat32_mount(void);

/* Open a file by absolute path (e.g. "/bin/hello.elf").
 * Returns fd ≥ 0 on success, negative on error. */
INT fat32_open(const char *path);

/* Read up to `len` bytes from an open fd.
 * Returns bytes read (0 = EOF), negative on error. */
INT fat32_read(INT fd, void *buf, UW len);

/* Seek to absolute byte offset. */
INT fat32_seek(INT fd, UW offset);

/* Return file size for open fd. */
UW  fat32_fsize(INT fd);

/* Close fd. */
void fat32_close(INT fd);

/* List directory entries.
 * `path` = "/" for root.
 * Stores up to `max` entries in `out[]`.
 * Returns entry count, negative on error. */
INT fat32_readdir(const char *path, FAT32_DIRENT *out, INT max);

/* The same, without the first `skip` entries (to read a directory in parts). */
INT fat32_readdir_from(const char *path, INT skip, FAT32_DIRENT *out, INT max);

/* Create or truncate a file; return a writable fd >= 0, or -1 on error.
 * On close the file size is written back to the directory entry. */
INT fat32_create_fd(const char *path);

/* Write `len` bytes at the current position of a writable fd.
 * Returns bytes written, or -1 on error. */
INT fat32_write(INT fd, const void *buf, UW len);

/* Delete a file (not a directory). */
INT fat32_unlink(const char *path);

/* Create an empty directory. */
INT fat32_mkdir(const char *path);

/* Rename / move a file or directory. */
INT fat32_rename(const char *oldpath, const char *newpath);

/* Duplicate an open fd (independent seek position, read-only copy).
 * Returns new fd >= 0 on success, -1 on error. */
INT fat32_dup(INT fd);
/* Duplicate old_fd to new_fd (dup2 semantics). Returns new_fd or -1. */
INT fat32_dup2(INT old_fd, INT new_fd);

/* Current offset of an open fd, -1 = bad fd */
INT fat32_tell(INT fd);

/* Stat by path: fills *size and *is_dir.  Returns 0 on success, -1. */
INT fat32_stat_path(const char *path, UW *size, BOOL *is_dir);

extern BOOL fat32_mounted;
