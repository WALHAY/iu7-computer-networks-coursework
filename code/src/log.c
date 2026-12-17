#include "log.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static FILE *stream;

int log_open(const char *path)
{
    // O_APPEND добавляет записи в конец, O_CREAT создаёт файл при отсутствии.
    // Права 0600 разрешают чтение и запись только владельцу нового файла.
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW |
                        O_NONBLOCK, 0600);
    if (fd < 0) return -1;
    struct stat info;
    if (fstat(fd, &info) < 0 || !S_ISREG(info.st_mode)) {
        close(fd);
        return -1;
    }
    // fdopen даёт интерфейс FILE для того же дескриптора. Теперь его закроет fclose.
    stream = fdopen(fd, "a");
    if (!stream) {
        close(fd);
        return -1;
    }
    // При построчной буферизации перевод строки отправляет накопленный текст на запись.
    setvbuf(stream, NULL, _IOLBF, 0);
    return 0;
}

void log_close(void)
{
    if (stream) fclose(stream);
    stream = NULL;
}

void log_event(const char *level, const char *format, ...)
{
    char message[1536];
    va_list args;
    // va_start открывает доступ к аргументам после format. vsnprintf подставляет их в строку,
    // ограничивая запись размером message. va_end завершает работу со списком.
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    // Управляющие символы из запроса не должны создавать поддельные строки журнала.
    for (char *p = message; *p; ++p) {
        if ((unsigned char)*p < 32 || (unsigned char)*p == 127) *p = '?';
    }
    time_t now = time(NULL);
    struct tm utc;
    gmtime_r(&now, &utc);
    char stamp[32];
    strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &utc);
    // Один вызов fprintf удерживает блокировку потока вывода на время записи всей строки.
    if (stream && fprintf(stream, "%s %s %s\n", stamp, level, message) < 0) {
        fprintf(stderr, "Cannot write event log\n");
        clearerr(stream);
    }
}
