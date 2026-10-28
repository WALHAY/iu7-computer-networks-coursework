#include "files.h"
#include "http.h"
#include "log.h"

#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void parse(const char *text, int expected, bool head)
{
    char input[HTTP_HEADER_LIMIT + 1];
    snprintf(input, sizeof(input), "%s", text);
    struct http_request request;
    assert(http_parse(input, &request) == expected);
    assert(request.head == head);
}

static void parser_tests(void)
{
    parse("GET / HTTP/1.1\r\nHost: localhost\r\n\r\n", 200, false);
    parse("HEAD /missing HTTP/1.0\r\n\r\n", 200, true);
    parse("GET / HTTP/1.1\r\n\r\n", 400, false);
    parse("HEAD / HTTP/1.1\r\n\r\n", 400, true);
    parse("GET / HTTP/1.1\r\nHost: x\r\nHost: y\r\n\r\n", 400, false);
    parse("GET / HTTP/1.1\r\nHost : x\r\n\r\n", 400, false);
    parse("GET / HTTP/1.1\r\nHost: x\r\nX: a\nb\r\n\r\n", 400, false);
    parse("GET / HTTP/1.1\r\nHost: x\r\n folded\r\n\r\n", 400, false);
    parse("GET / HTTP/1.1\r\nHost: \r\n\r\n", 400, false);
    parse("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\n\r\n", 200, false);
    parse("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\n\r\n", 400, false);
    parse("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: -1\r\n\r\n", 400, false);
    parse("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\nContent-Length: 0\r\n\r\n", 400, false);
    parse("GET / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n", 400, false);
    parse("GET / HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\nTransfer-Encoding: chunked\r\n\r\n", 400, false);
    parse("POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\n\r\n", 405, false);
    parse("CUSTOM / HTTP/1.1\r\nHost: x\r\n\r\n", 405, false);
    parse("HEAD / HTTP/1.1\r\nHost: x\r\nExpect: 100-continue\r\n\r\n", 417, true);
    parse("GET / HTTP/2.0\r\n\r\n", 400, false);
    parse("GET  HTTP/1.1\r\nHost: x\r\n\r\n", 400, false);
    parse("HEAD  HTTP/1.1\r\nHost: x\r\n\r\n", 400, true);
    parse("GET / extra HTTP/1.1\r\nHost: x\r\n\r\n", 400, false);
    parse("GET http://x/ HTTP/1.1\r\nHost: x\r\n\r\n", 400, false);
    parse("GE(T / HTTP/1.1\r\nHost: x\r\n\r\n", 400, false);
    char header[1024];
    assert(http_response(header, sizeof(header), 405, "text/plain", 123) > 0);
    assert(strstr(header, "Allow: GET, HEAD\r\n"));
    assert(strstr(header, "Content-Length: 123\r\n"));
    assert(http_response(header, 5, 200, "text/plain", 0) == -1);
}

static void create_file(int root, const char *name)
{
    int fd = openat(root, name, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0);
    assert(write(fd, "hello", 5) == 5);
    close(fd);
}

static void check_path(int root, const char *target, int expected)
{
    struct static_file file;
    int status = files_open(root, target, &file);
    if (status != expected) fprintf(stderr, "%s: got %d, expected %d\n", target, status, expected);
    assert(status == expected);
    if (expected == 200) {
        assert(file.size == 5);
        char data[6] = {0};
        assert(read(file.fd, data, 5) == 5);
        assert(!strcmp(data, "hello"));
        close(file.fd);
    } else {
        assert(file.fd == -1);
    }
}

static void file_tests(void)
{
    char directory[] = "/tmp/coursework-unit-XXXXXX";
    assert(mkdtemp(directory));
    int root = open(directory, O_RDONLY | O_DIRECTORY);
    assert(root >= 0);
    create_file(root, "index.html");
    create_file(root, "hello world.txt");
    create_file(root, "%2e%2e");
    create_file(root, "private.txt");
    assert(fchmodat(root, "private.txt", 0, 0) == 0);
    assert(mkdirat(root, "empty", 0700) == 0);
    assert(mkfifoat(root, "pipe", 0600) == 0);
    assert(symlinkat("index.html", root, "link") == 0);
    assert(symlinkat("/etc", root, "outside") == 0);
    check_path(root, "/", 200);
    check_path(root, "/index.html?x=1", 200);
    check_path(root, "/hello%20world.txt", 200);
    check_path(root, "//index.html", 200);
    check_path(root, "/%252e%252e", 200); /* Exactly one decoding pass. */
    check_path(root, "/missing", 404);
    check_path(root, "/empty", 403);
    check_path(root, "/pipe", 403);
    check_path(root, "/private.txt", 403);
    check_path(root, "/../index.html", 403);
    check_path(root, "/%2e%2e/index.html", 403);
    check_path(root, "/missing/../index.html", 403);
    check_path(root, "/%2e/index.html", 403);
    check_path(root, "/.git/config", 403);
    check_path(root, "/link", 403);
    check_path(root, "/outside/passwd", 403);
    check_path(root, "/index.html/", 403);
    check_path(root, "/a%00.txt", 400);
    check_path(root, "/a%0d%0a.txt", 400);
    check_path(root, "/a%5cb.txt", 400);
    check_path(root, "/a%zz", 400);
    check_path(root, "/a%", 400);
    check_path(root, "/a%2", 400);
    check_path(root, "/a#b", 400);
    const char *files[] = {"index.html", "hello world.txt", "%2e%2e", "private.txt", "pipe", "link", "outside"};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i)
        assert(unlinkat(root, files[i], 0) == 0);
    assert(unlinkat(root, "empty", AT_REMOVEDIR) == 0);
    close(root);
    assert(rmdir(directory) == 0);
}

static void *write_log(void *argument)
{
    unsigned worker = *(unsigned *)argument;
    for (unsigned i = 0; i < 100; ++i)
        log_event("INFO", "worker=%u sequence=%u text=line\n\tend", worker, i);
    return NULL;
}

static void log_tests(void)
{
    char path[] = "/tmp/coursework-log-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    assert(log_open(path) == 0);
    pthread_t threads[8];
    unsigned workers[8];
    for (unsigned i = 0; i < 8; ++i) {
        workers[i] = i;
        assert(pthread_create(&threads[i], NULL, write_log, &workers[i]) == 0);
    }
    for (unsigned i = 0; i < 8; ++i) assert(pthread_join(threads[i], NULL) == 0);
    log_close();

    FILE *input = fopen(path, "r");
    assert(input);
    bool seen[8][100] = {{false}};
    unsigned count = 0;
    char line[256];
    while (fgets(line, sizeof(line), input)) {
        char *record = strstr(line, " INFO ");
        assert(record);
        unsigned worker, sequence;
        int consumed = 0;
        assert(sscanf(record, " INFO worker=%u sequence=%u text=line??end%n",
                      &worker, &sequence, &consumed) == 2);
        assert(consumed > 0 && !strcmp(record + consumed, "\n"));
        assert(worker < 8 && sequence < 100 && !seen[worker][sequence]);
        seen[worker][sequence] = true;
        ++count;
    }
    assert(!ferror(input) && count == 800);
    fclose(input);
    assert(unlink(path) == 0);
}

int main(void)
{
    parser_tests();
    file_tests();
    log_tests();
    puts("HTTP parser, filesystem and concurrent logging tests passed");
    return 0;
}
