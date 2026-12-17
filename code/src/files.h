#ifndef FILES_H
#define FILES_H

#include <sys/types.h>

struct static_file {
    int fd;
    off_t size;
    const char *type;
};

// При коде 200 вызывающий код обязан закрыть file->fd. При ошибке остаётся −1.
int files_open(int root_fd, const char *target, struct static_file *file);

#endif
