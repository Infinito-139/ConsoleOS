#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

extern int retro_vfs_stat_impl(const char *path, int32_t *size);

int retro_vfs_stat_64_impl(const char *path, int64_t *size)
{
    int32_t sz32 = 0;
    int r = retro_vfs_stat_impl(path, &sz32);
    if (size)
        *size = (int64_t) sz32;
    return r;
}

void *retro_vfs_file_get_mapped_ptr_impl(void *stream)
{
    (void) stream;
    return NULL;
}

void dirent_vfs_init(const void *vfs_info) { (void) vfs_info; }
void *retro_opendir(const char *dir) { (void) dir; return NULL; }
int retro_readdir(void *rdir) { (void) rdir; return 0; }
int retro_dirent_is_dir(void *rdir) { (void) rdir; return 0; }
const char *retro_dirent_get_name(void *rdir) { (void) rdir; return ""; }
void retro_closedir(void *rdir) { (void) rdir; }

long sysconf(int name) { (void) name; return 4096; }
int mkdir(const char *path, mode_t mode) { (void) path; (void) mode; return -1; }
int plat_get_root_dir(char *dst, int len)
{
    if (dst && len > 0)
        dst[0] = '\0';
    return 0;
}
