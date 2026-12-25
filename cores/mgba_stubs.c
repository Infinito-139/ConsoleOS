#include <stddef.h>
#include <sys/types.h>

char *getcwd(char *buf, size_t size)
{
    (void) buf;
    (void) size;
    return NULL;
}

int mkdir(const char *path, mode_t mode)
{
    (void) path;
    (void) mode;
    return -1;
}
