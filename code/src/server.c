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

// fd — дескриптор, то есть номер открытого файла или сокета в таблице процесса.
static int prepare_socket(int fd)
{
    if (fd < 0) return -1;
    // fcntl читает или меняет настройки по номеру fd. F_GETFL даёт режим ввода-вывода,
    // F_GETFD — флаги самого дескриптора. К старым флагам добавляем новые через побитовое ИЛИ.
    int status = fcntl(fd, F_GETFL);
    int flags = fcntl(fd, F_GETFD);
    // O_NONBLOCK позволяет сразу вернуть EAGAIN вместо ожидания данных.
    // FD_CLOEXEC закрывает fd, если процесс запускает другую программу через exec.
    if (status < 0 || flags < 0 ||
        fcntl(fd, F_SETFL, status | O_NONBLOCK) < 0 ||
        fcntl(fd, F_SETFD, flags | FD_CLOEXEC) < 0) {
        // При ошибке системный вызов обычно возвращает −1 и записывает причину в errno.
        // Сохраняем её до close, поскольку закрытие сокета тоже может изменить errno.
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

static int listen_socket(const struct config *config)
{
    // sockaddr_in хранит адрес IPv4 и порт. htons переводит порт в сетевой порядок байтов.
    struct sockaddr_in address = {.sin_family = AF_INET,
                                  .sin_port = htons((uint16_t)config->port)};
    // inet_pton переводит строку вроде 127.0.0.1 в четыре байта. Успех обозначается единицей.
    if (inet_pton(AF_INET, config->address, &address.sin_addr) != 1) {
        fprintf(stderr, "Invalid IPv4 bind address: %s\n", config->address);
        errno = EINVAL;
        return -1;
    }
    // socket возвращает новый дескриптор. Для IPv4 и потока байтов протокол по умолчанию — TCP.
    int fd = prepare_socket(socket(AF_INET, SOCK_STREAM, 0));
    if (fd < 0) return -1;
    // fd_set хранит по одному биту на номер сокета. За пределами FD_SETSIZE бита уже нет.
    if (fd >= FD_SETSIZE) {
        close(fd);
        errno = EMFILE;
        return -1;
    }
    int enabled = 1;
    // setsockopt включает SO_REUSEADDR, чтобы после перезапуска можно было снова занять адрес.
    // bind закрепляет за сокетом IP и порт. listen переводит его в режим приёма подключений.
    // 512 задаёт размер очереди ожидания accept, а число обслуживаемых клиентов ограничиваем отдельно.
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
        // За одну атомарную операцию сравниваем active с count и при совпадении прибавляем 1.
        // Если другой поток успел изменить active, получаем новое значение в count и повторяем попытку.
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
        // accept берёт клиента из очереди и возвращает отдельный сокет. listener остаётся слушать.
        // В address ядро запишет адрес клиента, в size вместо ёмкости буфера — длину адреса.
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
        // inet_ntop превращает адрес в строку для журнала, ntohs переводит порт в обычное число.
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
    // pselect усыпляет только этот поток до события или тайм-аута. После вызова в наборах
    // остаются только готовые сокеты, поэтому перед каждым ожиданием собираем наборы заново.
    while (!atomic_load(&server->stop)) {
        // FD_ZERO очищает набор, FD_SET добавляет номер сокета в readers или writers.
        // Например, для сокетов 4 и 9 первым аргументом pselect будет 10 — граница не включается.
        // Два NULL отключают проверку особых событий и оставляют маску сигналов без изменений.
        // Например, когда пришли данные на сокет 4, pselect вернёт его в readers для вызова recv.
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
        // Положительный результат — число готовых битов, 0 — истекла секунда ожидания, −1 — ошибка.
        // EINTR означает, что ожидание прервал сигнал. В этом случае можно начать проход заново.
        if (ready < 0) {
            if (errno == EINTR) continue;
            log_event("ERROR", "worker=%u pselect: %s", worker->id, strerror(errno));
            atomic_store(&server->failed, true);
            atomic_store(&server->stop, true);
            // kill отправляет сигнал процессу. getpid возвращает наш собственный номер процесса.
            kill(getpid(), SIGTERM);  // Будим главный поток, ожидающий в sigwait().
            break;
        }
        if (!ready) continue;
        for (int fd = 0; fd <= maximum; ++fd) {
            if (!clients[fd]) continue;
            bool alive = true;
            // FD_ISSET проверяет, оставило ли ядро этот сокет в наборе после pselect.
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
    // Создаём пустой набор и добавляем два сигнала остановки — Ctrl+C и запрос завершения.
    sigemptyset(signals);
    sigaddset(signals, SIGINT);
    sigaddset(signals, SIGTERM);
    // pthread_sigmask откладывает доставку этих сигналов. Новые потоки наследуют маску,
    // поэтому главный поток сможет сам забрать сигнал через sigwait.
    int error = pthread_sigmask(SIG_BLOCK, signals, NULL);
    if (error) {
        fprintf(stderr, "Cannot block signals: %s\n", strerror(error));
        return -1;
    }
    struct sigaction ignore = {.sa_handler = SIG_IGN};
    sigemptyset(&ignore.sa_mask);
    // Запись в закрытый сокет может вызвать SIGPIPE. Через sigaction задаём SIG_IGN,
    // чтобы процесс продолжил работу, а ошибку обработал код отправки.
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
    // open возвращает дескриптор каталога. O_DIRECTORY отвергает обычные файлы.
    // Этот дескриптор служит отправной точкой для всех вызовов openat.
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
        // pthread_create запускает worker_run в новом потоке и передаёт ему адрес workers[started].
        // Первый аргумент получает ID потока. Функция возвращает 0 при успехе или сам код ошибки.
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
        // sigwait останавливает главный поток до прихода одного из сигналов набора.
        // Номер сигнала попадёт в caught, а код возврата покажет, удалось ли ожидание.
        int error = sigwait(&signals, &caught);
        if (error) atomic_store(&server.failed, true);
        log_event("INFO", "shutdown signal=%d", caught);
        atomic_store(&server.stop, true);
    }
    // pthread_join ждёт завершения указанного потока. NULL означает, что результат нам не нужен.
    // Ждём только созданные потоки, чтобы не закрыть общий сокет и каталог во время работы.
    for (unsigned i = 0; i < started; ++i) pthread_join(threads[i], NULL);
    close(server.listener);
    close(server.root_fd);
    log_event("INFO", "server stopped active=%u", atomic_load(&server.active));
    return atomic_load(&server.failed) ? 1 : 0;
}
