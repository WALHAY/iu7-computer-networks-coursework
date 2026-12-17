#ifndef CONNECTION_H
#define CONNECTION_H

#include "http.h"

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

// Храним состояние между событиями pselect, включая позиции частично отправленных данных.
struct connection {
    int fd;
    int file_fd;
    unsigned worker;
    char peer[64];
    bool writing;
    int status;
    const char *outcome;
    uint64_t started;
    uint64_t progress;
    unsigned long long bytes_sent;
    char input[HTTP_HEADER_LIMIT + 1];
    size_t input_size;
    struct http_request request;
    char header[1024];
    size_t header_size;
    size_t header_sent;
    char error_body[96];
    size_t error_size;
    size_t error_sent;
    off_t file_size;
    off_t file_offset;
};

uint64_t monotonic_ms(void);
struct connection *connection_create(int fd, unsigned worker, const char *peer);
void connection_destroy(struct connection *connection);
// Функции чтения, записи и проверки тайм-аута возвращают false, когда поток должен закрыть сокет.
bool connection_read(struct connection *connection, int root_fd);
bool connection_write(struct connection *connection);
bool connection_check_timeout(struct connection *connection, uint64_t now,
                              unsigned timeout_seconds);

#endif
