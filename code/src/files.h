#ifndef FILES_H
#define FILES_H

#include <sys/types.h>

struct static_file {
    int fd;
    off_t size;
    const char *type;
};

/* On 200, the caller owns file->fd. Errors leave it at -1. */
int files_open(int root_fd, const char *target, struct static_file *file);

#endif
