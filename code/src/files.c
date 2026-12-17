#include "files.h"
#include "http.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static int hex(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int decode(const char *target, char *path)
{
    if (*target != '/') return 400;
    size_t size = 0;
    for (size_t i = 0; target[i] && target[i] != '?'; ++i) {
        unsigned char c = (unsigned char)target[i];
        if (c == '#') return 400;
        if (c == '%') {
            if (!target[i + 1] || !target[i + 2]) return 400;
            int a = hex((unsigned char)target[i + 1]);
            int b = hex((unsigned char)target[i + 2]);
            if (a < 0 || b < 0) return 400;
            c = (unsigned char)(a * 16 + b);
            i += 2;
        }
        if (c < 32 || c == 127 || c == '\\') return 400;
        if (size + 1 >= HTTP_TARGET_LIMIT) return 414;
        path[size++] = (char)c;
    }
    path[size] = '\0';
    return 200;
}

static int file_error(int error)
{
    switch (error) {
    case ENOENT: return 404;
    case ENAMETOOLONG: return 414;
    case EACCES: case EPERM: case ELOOP: case ENOTDIR: case ENXIO: case ENODEV:
        return 403;
    case EMFILE: case ENFILE: case ENOMEM: return 503;
    default: return 500;
    }
}

static const char *mime_type(const char *name)
{
    const char *ext = strrchr(name, '.');
    if (!ext) return "application/octet-stream";
    static const struct { const char *ext, *type; } types[] = {
        {".html", "text/html; charset=utf-8"}, {".htm", "text/html; charset=utf-8"},
        {".css", "text/css; charset=utf-8"}, {".js", "text/javascript; charset=utf-8"},
        {".txt", "text/plain; charset=utf-8"}, {".json", "application/json"},
        {".svg", "image/svg+xml"}, {".png", "image/png"}, {".jpg", "image/jpeg"},
        {".jpeg", "image/jpeg"}, {".gif", "image/gif"}, {".ico", "image/x-icon"},
        {".pdf", "application/pdf"}, {".webp", "image/webp"}
    };
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        if (!strcasecmp(ext, types[i].ext)) return types[i].type;
    }
    return "application/octet-stream";
}

int files_open(int root_fd, const char *target, struct static_file *file)
{
    *file = (struct static_file){.fd = -1};
    char path[HTTP_TARGET_LIMIT];
    // Сначала декодируем путь, чтобы проверка увидела и закодированные точки или разделители.
    int status = decode(target, path);
    if (status != 200) return status;
    size_t length = strlen(path);
    bool trailing_slash = length && path[length - 1] == '/';
    char *parts[HTTP_TARGET_LIMIT / 2];
    size_t count = 0;
    char *save = NULL;
    // strtok_r заменяет разделители нулевыми байтами. С NULL продолжает разбор с позиции save.
    for (char *p = strtok_r(path, "/", &save); p; p = strtok_r(NULL, "/", &save)) {
        if (p[0] == '.') return 403;
        parts[count++] = p;
    }
    int directory = root_fd;
    int opened = -1;
    const char *name = "index.html";
    for (size_t i = 0; i < count; ++i) {
        name = parts[i];
        // O_NOFOLLOW запрещает ссылки на каждом шаге, O_NONBLOCK не даёт зависнуть при открытии FIFO.
        int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
        if (i + 1 < count || trailing_slash) flags |= O_DIRECTORY;
        // openat ищет name внутри каталога directory и возвращает новый дескриптор или −1.
        // Для /img/a.png сначала открываем img от корня, затем a.png относительно img.
        opened = openat(directory, name, flags);
        int error = errno;
        // Корень общий для пула, а промежуточные каталоги принадлежат только этому запросу.
        if (directory != root_fd) close(directory);
        directory = -1;
        if (opened < 0) return file_error(error);
        if (i + 1 < count) directory = opened;
    }
    struct stat info;
    if (opened < 0) {
        opened = openat(root_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (opened < 0) return file_error(errno);
    }
    // fstat заполняет info по открытому дескриптору. Из st_mode узнаём тип и права, из st_size — размер.
    if (fstat(opened, &info) < 0) {
        close(opened);
        return 500;
    }
    // Для каталога выдаём только index.html. Если его нет, список файлов не показываем.
    if (S_ISDIR(info.st_mode)) {
        int index = openat(opened, "index.html", O_RDONLY | O_CLOEXEC |
                           O_NOFOLLOW | O_NONBLOCK);
        int error = errno;
        close(opened);
        if (index < 0) return error == ENOENT ? 403 : file_error(error);
        opened = index;
        name = "index.html";
        if (fstat(opened, &info) < 0) {
            close(opened);
            return 500;
        }
    }
    if (!S_ISREG(info.st_mode) || !(info.st_mode & 0444)) {
        close(opened);
        return 403;
    }
    file->fd = opened;
    file->size = info.st_size;
    file->type = mime_type(name);
    return 200;
}
