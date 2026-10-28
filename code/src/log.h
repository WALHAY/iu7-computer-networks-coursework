#ifndef LOG_H
#define LOG_H

int log_open(const char *path);
void log_close(void);
void log_event(const char *level, const char *format, ...)
    __attribute__((format(printf, 2, 3)));

#endif
