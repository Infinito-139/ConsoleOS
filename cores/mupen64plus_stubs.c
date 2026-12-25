#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

/* Minimal single-threaded stubs for rthreads / eventcount / POSIX helpers */
void *sthread_create(void (*thread_func)(void*), void *userdata) { (void)thread_func; (void)userdata; return NULL; }
void sthread_join(void *thread) { (void)thread; }
int sthread_detach(void *thread) { (void)thread; return 0; }
int sthread_isself(void *thread) { (void)thread; return 0; }
void *sthread_create_priority(void (*thread_func)(void*), void *userdata, int thread_priority) { (void)thread_func; (void)userdata; (void)thread_priority; return NULL; }

void *slock_new(void) { static int d; return &d; }
void slock_free(void *lock) { (void)lock; }
void slock_lock(void *lock) { (void)lock; }
int slock_try_lock(void *lock) { (void)lock; return 1; }
void slock_unlock(void *lock) { (void)lock; }

void *scond_new(void) { static int d; return &d; }
void scond_free(void *cond) { (void)cond; }
void scond_wait(void *cond, void *lock) { (void)cond; (void)lock; }
int scond_wait_timeout(void *cond, void *lock, int64_t timeout_us) { (void)cond; (void)lock; (void)timeout_us; return 1; }
void scond_signal(void *cond) { (void)cond; }
void scond_broadcast(void *cond) { (void)cond; }

int retro_eventcount_wait(void *ec, uint32_t expected) { (void)ec; (void)expected; return 0; }
void retro_eventcount_wake(void *ec) { (void)ec; }
void retro_eventcount_wake_all(void *ec) { (void)ec; }

long sysconf(int name) { (void)name; return 4096; }
int mkdir(const char *path, mode_t mode) { (void)path; (void)mode; return -1; }
int _fcntl(int fd, int cmd, int arg) { (void)fd; (void)cmd; (void)arg; return -1; }
void *retro_vfs_file_get_mapped_ptr_impl(void *stream) { (void)stream; return NULL; }
int retro_vfs_stat_impl(const char *path, int32_t *size);
int retro_vfs_stat_64_impl(const char *path, int64_t *size)
{
    int32_t sz32 = 0;
    int r = retro_vfs_stat_impl(path, &sz32);
    if (size) *size = (int64_t)sz32;
    return r;
}

int retro_eventcount_init(void *ec) { (void)ec; return 0; }
void retro_eventcount_free(void *ec) { (void)ec; }
uint32_t retro_eventcount_prepare_wait(void *ec) { (void)ec; return 0; }
void retro_eventcount_cancel_wait(void *ec) { (void)ec; }
int retro_eventcount_commit_wait(void *ec, uint32_t key) { (void)ec; (void)key; return 0; }
void retro_eventcount_notify(void *ec) { (void)ec; }
int cpu_features_get_core_amount_physical(void) { return 1; }
int cpu_features_get_core_amount(void) { return 1; }
int retro_vfs_set_readonly_impl(const char *path, int readonly) { (void)path; (void)readonly; return -1; }
int64_t retro_vfs_get_mtime_impl(const char *path) { (void)path; return 0; }
int retro_vfs_set_mtime_impl(const char *path, int64_t mtime) { (void)path; (void)mtime; return -1; }
void dirent_vfs_init(const void *vfs_info) { (void)vfs_info; }
