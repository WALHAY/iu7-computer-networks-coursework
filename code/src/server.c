#include "server.h"
#include "connection.h"
#include "log.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

struct server {
    const struct config *config;
    int listener;
    int root_fd;
    atomic_bool stop;
    atomic_bool failed;
    atomic_uint active;
};

struct worker {
    struct server *server;
    unsigned id;
};

static int prepare_socket(int fd)
{
    if (fd < 0) return -1;
    int status = fcntl(fd, F_GETFL);
    int flags = fcntl(fd, F_GETFD);
    // Неблокирующий сокет позволяет потоку вернуться к другим клиентам, если операция пока невозможна.
    if (status < 0 || flags < 0 ||
        fcntl(fd, F_SETFL, status | O_NONBLOCK) < 0 ||
        fcntl(fd, F_SETFD, flags | FD_CLOEXEC) < 0) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

static int listen_socket(const struct config *config)
{
    struct sockaddr_in address = {.sin_family = AF_INET,
                                  .sin_port = htons((uint16_t)config->port)};
    if (inet_pton(AF_INET, config->address, &address.sin_addr) != 1) {
        fprintf(stderr, "Invalid IPv4 bind address: %s\n", config->address);
        errno = EINVAL;
        return -1;
    }
    int fd = prepare_socket(socket(AF_INET, SOCK_STREAM, 0));
    if (fd < 0) return -1;
    if (fd >= FD_SETSIZE) {
        close(fd);
        errno = EMFILE;
        return -1;
    }
    int enabled = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled)) < 0 ||
        bind(fd, (struct sockaddr *)&address, sizeof(address)) < 0 ||
        listen(fd, 512) < 0) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

static void drop(struct server *server, struct connection **slot)
{
    connection_destroy(*slot);
    *slot = NULL;
    atomic_fetch_sub(&server->active, 1);
}

// Резервируем место до accept(), чтобы два потока не заняли последнее место одновременно.
static bool reserve(struct server *server)
{
    unsigned count = atomic_load(&server->active);
    while (count < server->config->max_connections) {
        // При несовпадении функция обновляет count. Проверяем лимит заново.
        if (atomic_compare_exchange_weak(&server->active, &count, count + 1)) return true;
    }
    return false;
}

static void accept_clients(struct worker *worker, struct connection **clients,
                           uint64_t *retry_after)
{
    struct server *server = worker->server;
    // Ограничиваем серию приёмов, чтобы новые подключения не задерживали текущие передачи.
    for (unsigned i = 0; i < 16 && !atomic_load(&server->stop); ++i) {
        if (!reserve(server)) break;
        struct sockaddr_in address;
        socklen_t size = sizeof(address);
        int fd = prepare_socket(accept(server->listener, (struct sockaddr *)&address, &size));
        if (fd < 0) {
            int error = errno;
            atomic_fetch_sub(&server->active, 1);
            // Другой поток мог первым забрать клиента из общей очереди. Тогда EAGAIN штатен.
            if (error != EAGAIN && error != EWOULDBLOCK && error != EINTR &&
                error != ECONNABORTED) {
                log_event("WARN", "worker=%u accept: %s", worker->id, strerror(error));
                *retry_after = monotonic_ms() + 1000;
            }
            break;
        }
        if (fd >= FD_SETSIZE) {
            close(fd);
            atomic_fetch_sub(&server->active, 1);
            log_event("WARN", "worker=%u socket exceeds FD_SETSIZE=%d",
                      worker->id, FD_SETSIZE);
            *retry_after = monotonic_ms() + 1000;
            break;
        }
        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &address.sin_addr, ip, sizeof(ip));
        char peer[64];
        snprintf(peer, sizeof(peer), "%s:%u", ip, ntohs(address.sin_port));
        clients[fd] = connection_create(fd, worker->id, peer);
        if (!clients[fd]) {
            close(fd);
            atomic_fetch_sub(&server->active, 1);
            log_event("ERROR", "worker=%u connection allocation failed", worker->id);
            *retry_after = monotonic_ms() + 1000;
            break;
        }
    }
}

static void *worker_run(void *argument)
{
    struct worker *worker = argument;
    struct server *server = worker->server;
    // Сокет обслуживает только принявший его поток. Индекс в таблице равен номеру сокета.
    struct connection *clients[FD_SETSIZE] = {0};
    uint64_t retry_after = 0;
    log_event("INFO", "worker=%u started", worker->id);
    // pselect оставляет в наборах только готовые сокеты, поэтому каждый раз собираем наборы заново.
    while (!atomic_load(&server->stop)) {
        // Для каждого клиента ждём либо данные запроса, либо возможность продолжить ответ.
        fd_set readers, writers;
        FD_ZERO(&readers);
        FD_ZERO(&writers);
        int maximum = -1;
        uint64_t now = monotonic_ms();
        for (int fd = 0; fd < FD_SETSIZE; ++fd) {
            if (!clients[fd]) continue;
            if (!connection_check_timeout(clients[fd], now, server->config->timeout)) {
                drop(server, &clients[fd]);
                continue;
            }
            FD_SET(fd, clients[fd]->writing ? &writers : &readers);
            maximum = fd;
        }
        if (now >= retry_after && atomic_load(&server->active) <
                                  server->config->max_connections) {
            FD_SET(server->listener, &readers);
            if (server->listener > maximum) maximum = server->listener;
        }
        struct timespec timeout = {.tv_sec = 1};
        int ready = pselect(maximum + 1, &readers, &writers, NULL, &timeout, NULL);
        // При ошибке ожидания останавливаем весь пул, кроме случая прерывания сигналом.
        if (ready < 0) {
            if (errno == EINTR) continue;
            log_event("ERROR", "worker=%u pselect: %s", worker->id, strerror(errno));
            atomic_store(&server->failed, true);
            atomic_store(&server->stop, true);
            kill(getpid(), SIGTERM);  // Будим главный поток, ожидающий в sigwait().
            break;
        }
        if (!ready) continue;
        for (int fd = 0; fd <= maximum; ++fd) {
            if (!clients[fd]) continue;
            bool alive = true;
            if (FD_ISSET(fd, &readers)) alive = connection_read(clients[fd], server->root_fd);
            else if (FD_ISSET(fd, &writers)) alive = connection_write(clients[fd]);
            if (!alive) drop(server, &clients[fd]);
        }
        if (FD_ISSET(server->listener, &readers))
            accept_clients(worker, clients, &retry_after);
    }
    for (int fd = 0; fd < FD_SETSIZE; ++fd) {
        if (clients[fd]) {
            clients[fd]->outcome = "shutdown";
            drop(server, &clients[fd]);
        }
    }
    log_event("INFO", "worker=%u stopped", worker->id);
    return NULL;
}

static int setup_signals(sigset_t *signals)
{
    sigemptyset(signals);
    sigaddset(signals, SIGINT);
    sigaddset(signals, SIGTERM);
    // Блокируем сигналы до создания пула. Потоки наследуют маску, а сигналы принимает главный поток.
    int error = pthread_sigmask(SIG_BLOCK, signals, NULL);
    if (error) {
        fprintf(stderr, "Cannot block signals: %s\n", strerror(error));
        return -1;
    }
    struct sigaction ignore = {.sa_handler = SIG_IGN};
    sigemptyset(&ignore.sa_mask);
    // При отключении клиента хотим получить ошибку записи без завершения всего процесса.
    if (sigaction(SIGPIPE, &ignore, NULL) < 0) {
        perror("sigaction");
        return -1;
    }
    return 0;
}

int server_run(const struct config *config)
{
    sigset_t signals;
    if (setup_signals(&signals) < 0) return 1;

    struct server server = {.config = config, .listener = -1, .root_fd = -1};
    atomic_init(&server.stop, false);
    atomic_init(&server.failed, false);
    atomic_init(&server.active, 0);
    server.root_fd = open(config->root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (server.root_fd < 0) {
        int error = errno;
        log_event("ERROR", "cannot open root=%s: %s", config->root, strerror(error));
        fprintf(stderr, "Cannot open root '%s': %s\n", config->root, strerror(error));
        return 1;
    }
    server.listener = listen_socket(config);
    if (server.listener < 0) {
        int error = errno;
        log_event("ERROR", "cannot listen: %s", strerror(error));
        fprintf(stderr, "Cannot listen: %s\n", strerror(error));
        close(server.root_fd);
        return 1;
    }
    pthread_t threads[CONFIG_MAX_THREADS];
    struct worker workers[CONFIG_MAX_THREADS];
    unsigned started = 0;
    for (; started < config->threads; ++started) {
        workers[started] = (struct worker){.server = &server, .id = started};
        int error = pthread_create(&threads[started], NULL, worker_run, &workers[started]);
        if (error) {
            log_event("ERROR", "pthread_create: %s", strerror(error));
            fprintf(stderr, "Cannot create worker: %s\n", strerror(error));
            atomic_store(&server.failed, true);
            atomic_store(&server.stop, true);
            break;
        }
    }
    if (started == config->threads) {
        log_event("INFO", "listening address=%s port=%u threads=%u limit=%u "
                  "timeout=%u root=%s FD_SETSIZE=%d", config->address, config->port,
                  config->threads, config->max_connections, config->timeout,
                  config->root, FD_SETSIZE);
        printf("Listening on http://%s:%u/ (%u workers)\n",
               config->address, config->port, config->threads);
        fflush(stdout);
        int caught = 0;
        int error = sigwait(&signals, &caught);
        if (error) atomic_store(&server.failed, true);
        log_event("INFO", "shutdown signal=%d", caught);
        atomic_store(&server.stop, true);
    }
    // Даже при неполном запуске пула ждём все созданные потоки до закрытия общих ресурсов.
    for (unsigned i = 0; i < started; ++i) pthread_join(threads[i], NULL);
    close(server.listener);
    close(server.root_fd);
    log_event("INFO", "server stopped active=%u", atomic_load(&server.active));
    return atomic_load(&server.failed) ? 1 : 0;
}
