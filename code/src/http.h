#ifndef HTTP_H
#define HTTP_H

#include <stdbool.h>
#include <stddef.h>

#define HTTP_HEADER_LIMIT 8192
#define HTTP_TARGET_LIMIT 4096

struct http_request {
    bool head;
    char method[32];
    char target[HTTP_TARGET_LIMIT];
};

// Разбор меняет буфер заголовков на месте и возвращает 200 или код ошибки HTTP.
int http_parse(char *header, struct http_request *request);
const char *http_reason(int status);
int http_response(char *buffer, size_t capacity, int status,
                  const char *type, unsigned long long length);

#endif
