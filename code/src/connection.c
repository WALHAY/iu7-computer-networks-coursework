#include "connection.h"
#include "files.h"
#include "log.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

// Лимит на один проход не даёт большой передаче надолго занять поток.
#define WRITE_BUDGET (256 * 1024)

uint64_t monotonic_ms(void)
{
    struct timespec now;
    // CLOCK_MONOTONIC измеряет прошедшее время. Перевод системных часов не сдвинет тайм-аут.
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

struct connection *connection_create(int fd, unsigned worker, const char *peer)
{
    struct connection *connection = calloc(1, sizeof(*connection));
    if (!connection) return NULL;
    connection->fd = fd;
    connection->file_fd = -1;
    connection->worker = worker;
    connection->outcome = "closed";
    connection->started = connection->progress = monotonic_ms();
    snprintf(connection->peer, sizeof(connection->peer), "%s", peer);
    return connection;
}

void connection_destroy(struct connection *connection)
{
    log_event("INFO", "worker=%u peer=%s method=%s target=%.512s status=%d "
              "bytes=%llu duration_ms=%llu outcome=%s", connection->worker,
              connection->peer, connection->request.method,
              connection->request.target, connection->status,
              connection->bytes_sent,
              (unsigned long long)(monotonic_ms() - connection->started),
              connection->outcome);
    if (connection->file_fd >= 0) close(connection->file_fd);
    close(connection->fd);
    free(connection);
}

static bool prepare(struct connection *connection, int status,
                    const char *type, off_t size)
{
    connection->status = status;
    // Со следующего вызова pselect этот сокет будет ожидать записи.
    connection->writing = true;
    connection->progress = monotonic_ms();
    unsigned long long length = (unsigned long long)size;
    if (status != 200) {
        int count = snprintf(connection->error_body, sizeof(connection->error_body),
                             "%d %s\n", status, http_reason(status));
        connection->error_size = (size_t)count;
        length = connection->error_size;
        type = "text/plain; charset=utf-8";
    }
    int count = http_response(connection->header, sizeof(connection->header),
                              status, type, length);
    if (count < 0) {
        connection->outcome = "header_error";
        return false;
    }
    connection->header_size = (size_t)count;
    return true;
}

bool connection_read(struct connection *connection, int root_fd)
{
    // recv читает из сокета в свободную часть буфера. Один запрос может прийти за несколько чтений.
    // Результат — число байтов, 0 при завершении передачи клиентом или −1 при ошибке.
    ssize_t received = recv(connection->fd, connection->input + connection->input_size,
                            HTTP_HEADER_LIMIT - connection->input_size, 0);
    if (received < 0) {
        // При EAGAIN или EWOULDBLOCK данных пока нет, при EINTR чтение прервал сигнал.
        // Возвращаем true, чтобы поток сохранил клиента до следующего события.
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return true;
        connection->outcome = "read_error";
        return false;
    }
    if (received == 0) {
        connection->outcome = "peer_closed";
        return false;
    }
    connection->progress = monotonic_ms();
    connection->input_size += (size_t)received;
    connection->input[connection->input_size] = '\0';
    // Для HEAD исключаем тело даже при ошибке до полного разбора запроса.
    connection->request.head = connection->input_size >= 5 &&
                               !memcmp(connection->input, "HEAD ", 5);
    char *end = strstr(connection->input, "\r\n\r\n");
    size_t size = end ? (size_t)(end - connection->input) + 4 : connection->input_size;
    if (memchr(connection->input, '\0', size)) return prepare(connection, 400, NULL, 0);
    if (!end) {
        if (connection->input_size == HTTP_HEADER_LIMIT)
            return prepare(connection, 431, NULL, 0);
        return true;
    }
    // Обслуживаем один запрос на соединение. Всё после конца заголовков игнорируем.
    connection->input[size] = '\0';
    int status = http_parse(connection->input, &connection->request);
    if (status != 200) return prepare(connection, status, NULL, 0);
    struct static_file file;
    status = files_open(root_fd, connection->request.target, &file);
    if (status != 200) return prepare(connection, status, NULL, 0);
    connection->file_fd = file.fd;
    connection->file_size = file.size;
    return prepare(connection, 200, file.type, file.size);
}

static bool write_error(struct connection *connection)
{
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return true;
    connection->outcome = "write_error";
    return false;
}

static ssize_t send_file(struct connection *connection, size_t count)
{
    // sendfile просит ядро передать данные из файла в сокет начиная с file_offset.
    // На macOS через адрес sent задаём предел и получаем фактическое число переданных байтов.
    off_t sent = (off_t)count;
    int result = sendfile(connection->file_fd, connection->fd,
                          connection->file_offset, &sent, NULL, 0);
    // На macOS sendfile может передать часть файла даже при EAGAIN или EINTR.
    // Продвигаем смещение на фактическое число байтов, чтобы не отправить их повторно.
    if (sent > 0) {
        connection->file_offset += sent;
        return (ssize_t)sent;
    }
    return result < 0 ? -1 : 0;
}

bool connection_write(struct connection *connection)
{
    size_t budget = WRITE_BUDGET;
    while (budget) {
        ssize_t sent;
        // Сначала досылаем заголовки. Для HEAD на этом ответ заканчивается.
        if (connection->header_sent < connection->header_size) {
            // send возвращает число байтов, которые приняло ядро. Оно может быть меньше длины буфера.
            // Если из 100 байтов ушло 60, в следующий раз начнём со смещения 60 и запросим ещё 40.
            sent = send(connection->fd, connection->header + connection->header_sent,
                        connection->header_size - connection->header_sent, 0);
            if (sent < 0) return write_error(connection);
            connection->header_sent += (size_t)sent;
        } else if (connection->request.head) {
            connection->outcome = "complete";
            return false;
        } else if (connection->file_fd >= 0 &&
                   connection->file_offset < connection->file_size) {
            off_t remaining = connection->file_size - connection->file_offset;
            size_t count = remaining > (off_t)budget ? budget : (size_t)remaining;
            sent = send_file(connection, count);
            if (sent < 0) return write_error(connection);
            // Конец файла раньше заявленного Content-Length означает неполный ответ.
            if (sent == 0) {
                connection->outcome = "file_truncated";
                return false;
            }
            connection->bytes_sent += (unsigned long long)sent;
        } else if (connection->error_sent < connection->error_size) {
            sent = send(connection->fd, connection->error_body + connection->error_sent,
                        connection->error_size - connection->error_sent, 0);
            if (sent < 0) return write_error(connection);
            connection->error_sent += (size_t)sent;
            connection->bytes_sent += (unsigned long long)sent;
        } else {
            connection->outcome = "complete";
            return false;
        }
        if (sent == 0) {
            connection->outcome = "write_error";
            return false;
        }
        budget -= (size_t)sent;
        connection->progress = monotonic_ms();
    }
    return true;
}

bool connection_check_timeout(struct connection *connection, uint64_t now,
                              unsigned timeout_seconds)
{
    uint64_t limit = (uint64_t)timeout_seconds * 1000;
    // Срок чтения считаем от подключения, чтобы клиент не продлевал его по одному байту.
    if (!connection->writing && now - connection->started >= limit)
        return prepare(connection, 408, NULL, 0);
    // При отправке ограничиваем только простой с последней успешной записи.
    if (connection->writing && now - connection->progress >= limit) {
        connection->outcome = "write_timeout";
        return false;
    }
    return true;
}
