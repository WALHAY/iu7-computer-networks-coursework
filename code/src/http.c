#include "http.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static bool token(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || (c && strchr("!#$%&'*+-.^_`|~", c));
}

static int parse_headers(char *line, bool http11, bool supported)
{
    bool host = false, content_length = false, transfer = false, expect = false;
    bool nonzero_body = false;
    while (*line) {
        char *line_end = strstr(line, "\r\n");
        if (!line_end) return 400;
        if (line == line_end) break;
        *line_end = '\0';
        char *colon = strchr(line, ':');
        if (!colon || colon == line) return 400;
        for (char *p = line; p != colon; ++p) {
            if (!token((unsigned char)*p)) return 400;
        }
        *colon = '\0';
        char *value = colon + 1;
        for (char *p = value; *p; ++p) {
            if (((unsigned char)*p < 32 && *p != '\t') || (unsigned char)*p == 127)
                return 400;
        }
        while (*value == ' ' || *value == '\t') ++value;
        char *end = value + strlen(value);
        while (end > value && (end[-1] == ' ' || end[-1] == '\t')) *--end = '\0';
        if (!strcasecmp(line, "Host")) {
            if (host || !*value || strpbrk(value, " \t,/@\\?#")) return 400;
            host = true;
        } else if (!strcasecmp(line, "Content-Length")) {
            if (content_length || !*value) return 400;
            content_length = true;
            for (char *p = value; *p; ++p) {
                if (*p < '0' || *p > '9') return 400;
                // Достаточно одной ненулевой цифры. Так даже очень длинное число не вызовет переполнения.
                nonzero_body |= *p != '0';
            }
        } else if (!strcasecmp(line, "Transfer-Encoding")) {
            if (transfer || !*value) return 400;
            transfer = true;
        } else if (!strcasecmp(line, "Expect")) {
            expect = true;
        }
        line = line_end + 2;
    }
    if (http11 && !host) return 400;
    // Два способа указать длину тела делают границы запроса неоднозначными.
    if (transfer && content_length) return 400;
    // После ответа 405 закроем соединение, поэтому тело неподдерживаемого запроса можно не читать.
    if (!supported) return 405;
    if (expect) return 417;
    if (transfer || nonzero_body) return 400;
    return 200;
}

int http_parse(char *header, struct http_request *request)
{
    memset(request, 0, sizeof(*request));
    char *line_end = strstr(header, "\r\n");
    if (!line_end) return 400;
    *line_end = '\0';
    char *target = strchr(header, ' ');
    if (!target) return 400;
    // Заменяем пробел нулевым байтом и сдвигаем указатель к началу пути.
    *target++ = '\0';
    request->head = strcmp(header, "HEAD") == 0;
    if (!*header) return 400;
    for (const unsigned char *p = (unsigned char *)header; *p; ++p) {
        if (!token(*p)) return 400;
    }
    snprintf(request->method, sizeof(request->method), "%s", header);
    bool supported = !strcmp(header, "GET") || request->head;
    char *version = strchr(target, ' ');
    if (!version) return 400;
    *version++ = '\0';
    if (!*target) return 400;
    if (strlen(target) >= sizeof(request->target)) return 414;
    for (const unsigned char *p = (unsigned char *)target; *p; ++p) {
        if (*p <= 32 || *p == 127) return 400;
    }
    strcpy(request->target, target);
    bool http11 = !strcmp(version, "HTTP/1.1");
    if (!http11 && strcmp(version, "HTTP/1.0")) return 400;

    int status = parse_headers(line_end + 2, http11, supported);
    if (status != 200) return status;
    if (target[0] != '/') return 400;
    return 200;
}

const char *http_reason(int status)
{
    switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 414: return "URI Too Long";
    case 417: return "Expectation Failed";
    case 431: return "Request Header Fields Too Large";
    case 503: return "Service Unavailable";
    default: return "Internal Server Error";
    }
}

int http_response(char *buffer, size_t capacity, int status,
                  const char *type, unsigned long long length)
{
    time_t now = time(NULL);
    struct tm utc;
    gmtime_r(&now, &utc);
    char date[64];
    strftime(date, sizeof(date), "%a, %d %b %Y %H:%M:%S GMT", &utc);
    int count = snprintf(buffer, capacity,
        "HTTP/1.1 %d %s\r\nDate: %s\r\nServer: coursework-http\r\n"
        "Content-Length: %llu\r\nContent-Type: %s\r\n"
        "Connection: close\r\nX-Content-Type-Options: nosniff\r\n%s\r\n",
        status, http_reason(status), date, length, type,
        status == 405 ? "Allow: GET, HEAD\r\n" : "");
    return count < 0 || (size_t)count >= capacity ? -1 : count;
}
