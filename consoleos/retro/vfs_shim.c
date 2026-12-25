#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_abi.h"

/* Minimal libretro-common VFS implementation backed by ConsoleOS TCoreHostAPI. */
extern const TCoreHostAPI *consoleos_get_host(void);

typedef struct
{
    void *fp;
    int   hints;
    char *orig_path;
} TConsoleOSVfsFile;

#define VFS_FILE_ACCESS_READ           (1u << 0)
#define VFS_FILE_ACCESS_WRITE          (1u << 1)
#define VFS_FILE_ACCESS_READ_WRITE     (VFS_FILE_ACCESS_READ | VFS_FILE_ACCESS_WRITE)
#define VFS_FILE_ACCESS_UPDATE_EXISTING (1u << 2)

#define VFS_SEEK_POSITION_START        0
#define VFS_SEEK_POSITION_CURRENT      1
#define VFS_SEEK_POSITION_END          2

const char *retro_vfs_file_get_path_impl(TConsoleOSVfsFile *stream)
{
    return (stream && stream->orig_path) ? stream->orig_path : "";
}

TConsoleOSVfsFile *retro_vfs_file_open_impl(const char *path, unsigned mode, unsigned hints)
{
    const TCoreHostAPI *h = consoleos_get_host();
    if (!h || !h->fopen_fn || !path || path[0] == '\0')
        return 0;

    const char *mode_str = "rb";
    if ((mode & VFS_FILE_ACCESS_READ_WRITE) == VFS_FILE_ACCESS_READ_WRITE)
        mode_str = (mode & VFS_FILE_ACCESS_UPDATE_EXISTING) ? "r+b" : "w+b";
    else if (mode & VFS_FILE_ACCESS_WRITE)
        mode_str = (mode & VFS_FILE_ACCESS_UPDATE_EXISTING) ? "r+b" : "wb";

    void *fp = h->fopen_fn(path, mode_str);
    if (!fp)
        return 0;

    TConsoleOSVfsFile *f = (TConsoleOSVfsFile *) h->malloc_fn(sizeof(TConsoleOSVfsFile));
    if (!f)
    {
        h->fclose_fn(fp);
        return 0;
    }

    size_t len = strlen(path);
    f->orig_path = (char *) h->malloc_fn(len + 1);
    if (f->orig_path)
        memcpy(f->orig_path, path, len + 1);
    f->fp = fp;
    f->hints = (int) hints;
    return f;
}

int retro_vfs_file_close_impl(TConsoleOSVfsFile *stream)
{
    const TCoreHostAPI *h = consoleos_get_host();
    if (!stream || !h)
        return -1;
    int res = (stream->fp && h->fclose_fn) ? h->fclose_fn(stream->fp) : -1;
    if (stream->orig_path)
        h->free_fn(stream->orig_path);
    h->free_fn(stream);
    return res;
}

int64_t retro_vfs_file_size_impl(TConsoleOSVfsFile *stream)
{
    const TCoreHostAPI *h = consoleos_get_host();
    if (!stream || !stream->fp || !h || !h->fseek_fn || !h->ftell_fn)
        return -1;
    long cur = h->ftell_fn(stream->fp);
    h->fseek_fn(stream->fp, 0, SEEK_END);
    long sz = h->ftell_fn(stream->fp);
    h->fseek_fn(stream->fp, cur, SEEK_SET);
    return (int64_t) sz;
}

int64_t retro_vfs_file_tell_impl(TConsoleOSVfsFile *stream)
{
    const TCoreHostAPI *h = consoleos_get_host();
    if (!stream || !stream->fp || !h || !h->ftell_fn)
        return -1;
    return (int64_t) h->ftell_fn(stream->fp);
}

int64_t retro_vfs_file_seek_impl(TConsoleOSVfsFile *stream, int64_t offset, int seek_position)
{
    const TCoreHostAPI *h = consoleos_get_host();
    if (!stream || !stream->fp || !h || !h->fseek_fn)
        return -1;
    int whence = SEEK_SET;
    if (seek_position == VFS_SEEK_POSITION_CURRENT)
        whence = SEEK_CUR;
    else if (seek_position == VFS_SEEK_POSITION_END)
        whence = SEEK_END;
    return (int64_t) h->fseek_fn(stream->fp, (long) offset, whence);
}

int64_t retro_vfs_file_read_impl(TConsoleOSVfsFile *stream, void *s, uint64_t len)
{
    const TCoreHostAPI *h = consoleos_get_host();
    if (!stream || !stream->fp || !h || !h->fread_fn)
        return -1;
    return (int64_t) h->fread_fn(s, 1, (size_t) len, stream->fp);
}

int64_t retro_vfs_file_write_impl(TConsoleOSVfsFile *stream, const void *s, uint64_t len)
{
    const TCoreHostAPI *h = consoleos_get_host();
    if (!stream || !stream->fp || !h || !h->fwrite_fn)
        return -1;
    return (int64_t) h->fwrite_fn(s, 1, (size_t) len, stream->fp);
}

int retro_vfs_file_flush_impl(TConsoleOSVfsFile *stream)
{
    const TCoreHostAPI *h = consoleos_get_host();
    if (!stream || !stream->fp || !h || !h->fflush_fn)
        return -1;
    return h->fflush_fn(stream->fp);
}

int retro_vfs_file_error_impl(TConsoleOSVfsFile *stream)
{
    const TCoreHostAPI *h = consoleos_get_host();
    if (!stream || !stream->fp || !h || !h->ferror_fn)
        return -1;
    return h->ferror_fn(stream->fp);
}

int retro_vfs_file_remove_impl(const char *path)
{
    const TCoreHostAPI *h = consoleos_get_host();
    return (h && h->remove_fn && path) ? h->remove_fn(path) : -1;
}

int retro_vfs_file_rename_impl(const char *old_path, const char *new_path)
{
    const TCoreHostAPI *h = consoleos_get_host();
    return (h && h->rename_fn && old_path && new_path) ? h->rename_fn(old_path, new_path) : -1;
}

int retro_vfs_stat_impl(const char *path, int32_t *size)
{
    const TCoreHostAPI *h = consoleos_get_host();
    if (!h || !h->fopen_fn || !path)
        return 0;
    void *fp = h->fopen_fn(path, "rb");
    if (!fp)
        return 0;
    if (size && h->fseek_fn && h->ftell_fn)
    {
        h->fseek_fn(fp, 0, SEEK_END);
        *size = (int32_t) h->ftell_fn(fp);
    }
    h->fclose_fn(fp);
    return 1; /* RETRO_VFS_STAT_IS_VALID */
}

int retro_vfs_mkdir_impl(const char *dir)
{
    (void) dir;
    return -1;
}

void *retro_vfs_opendir_impl(const char *name, int include_hidden)
{
    (void) name;
    (void) include_hidden;
    return 0;
}

int retro_vfs_readdir_impl(void *rdir)
{
    (void) rdir;
    return 0;
}

const char *retro_vfs_dirent_get_name_impl(void *rdir)
{
    (void) rdir;
    return 0;
}

int retro_vfs_dirent_is_dir_impl(void *rdir)
{
    (void) rdir;
    return 0;
}

int retro_vfs_closedir_impl(void *rdir)
{
    (void) rdir;
    return -1;
}
