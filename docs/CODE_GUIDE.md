# Как читать статический HTTP-сервер

**Начни с [main.c](../code/src/main.c#L7), затем открой [server_run](../code/src/server.c#L212) и [worker_run](../code/src/server.c#L135).** Это три разных масштаба работы программы. Первый отвечает за весь запуск, второй за время жизни пула, третий за то, что один поток делает много раз в секунду под нагрузкой.

Гид относится к версии сервера для macOS в ветке `master`. Под заголовком каждой функции приведён её полный код, а ниже — разбор. Ссылки у функций ведут к первой строке их определения в `code/src`. В ветке с комментариями номера строк отличаются, там удобнее искать по имени функции.

## Маршрут чтения

| Шаг | Что открыть | На какой вопрос найти ответ |
|---|---|---|
| 1 | [main.c](#start) | Кто запускает сервер и кто его закрывает? |
| 2 | [config.h](#settings) | Откуда берутся порт, число потоков и лимиты? |
| 3 | [server.c и server.h](#pool) | Как один поток выбирает, каким клиентом заняться? |
| 4 | [connection.h](#state) | Где хранится незаконченная работа? |
| 5 | [connection.c](#exchange) | Почему чтение и запись могут потребовать несколько проходов? |
| 6 | [http.c и http.h](#http) | Как из байтов получить метод, путь и статус? |
| 7 | [files.c и files.h](#files) | Как из пути получить открытый файл? |
| 8 | [log.c и log.h](#log) | Что произошло с конкретным запросом? |
| 9 | [config.c](#cli) | Как текст из терминала попал в структуру настроек? |
| 10 | [Практика](#practice) | Как увидеть всё это на своём компьютере? |

На первом проходе проследи успешный GET. При втором попробуй объяснить, что поменяется для HEAD, отсутствующего файла и клиента, который остановился посередине запроса.

## Карта одного запроса

Браузер запрашивает файл [style.css](../code/www/style.css). Ниже показан путь одного клиента. Между проходами цикла тот же поток может обслужить десятки других сокетов.

```text
main
 ├─ config_parse → log_open
 ├─ server_run
 │   ├─ setup_signals → open каталога → listen_socket
 │   ├─ pthread_create запускает worker_run в каждом рабочем потоке
 │   │
 │   │   worker_run повторяет цикл
 │   │   ├─ pselect → готов слушающий сокет
 │   │   │   └─ accept_clients → reserve → accept → prepare_socket → connection_create
 │   │   ├─ pselect → клиент прислал данные
 │   │   │   └─ connection_read → recv
 │   │   │       ├─ http_parse → parse_headers
 │   │   │       ├─ files_open → decode → openat → fstat → mime_type
 │   │   │       └─ prepare → http_response
 │   │   └─ pselect → клиентскому сокету можно передать данные
 │   │       ├─ connection_write → send заголовков → send_file → sendfile
 │   │       └─ drop → connection_destroy → log_event → close → free
 │   │
 │   └─ главный поток ждёт в sigwait → при остановке pthread_join → close
 └─ log_close
```

Главный поток может уже спать в `sigwait`, пока рабочие обрабатывают запросы. На схеме соседние строки с `pselect` показывают разные проходы одного цикла. В исходнике вызов `pselect` записан один раз.

### Что нужно знать о C и системных вызовах

**Системный вызов** — способ попросить ядро ОС выполнить действие, например принять подключение или прочитать данные. В C для этого вызывают функции вроде `accept` и `recv`. Другие знакомые имена, например `strlen` и `snprintf`, обозначают библиотечные функции для работы с памятью и строками. Функции `pthread_*` относятся к интерфейсу управления потоками.

**Дескриптор** (`fd`) — целое число, по которому ядро находит открытый объект процесса. Файл, каталог и сокет могут иметь дескрипторы. Например, `5` обозначает слушающий сокет, `6` — соединение с браузером, `7` — открытый CSS-файл. Это условные номера. После `close(6)` система может снова выдать номер 6 другому клиенту.

| Запись в исходнике | Как её прочитать |
|---|---|
| `struct config config;` | Создать переменную с набором полей настроек |
| `&config` | Передать адрес переменной, чтобы функция могла прочитать или изменить её |
| `struct connection *c` | В `c` хранится адрес объекта соединения |
| `c->fd` | Взять поле `fd` объекта по адресу `c`. То же, что `(*c).fd` |
| `clients[fd]` | Взять из таблицы указатель на клиента с номером сокета `fd` |
| `NULL` | Указатель никуда не указывает. В таблице так отмечают свободную ячейку |
| `static` перед функцией | Имя этой функции доступно только внутри своего файла реализации |
| `sizeof(buffer)` | Размер самого объекта в байтах. Для массива даёт его полный объём, для указателя — размер указателя |
| `size_t`, `ssize_t`, `off_t` | Размер без знака, размер со знаком для результата вроде `−1`, позиция или длина файла |
| `continue` и `break` | Перейти к следующей итерации либо выйти из ближайшего цикла или `switch` |

У разных функций **разные правила возврата**. Всегда смотри, что делает вызывающий код с результатом.

- `socket`, `open` и `accept` возвращают дескриптор при успехе и `-1` при ошибке. Номер 0 допустим.
- `errno` хранит причину ошибки для текущего потока. Читай его после того, как сам вызов сообщил о сбое. Успешный вызов может оставить там старое значение.
- `pthread_create` возвращает 0 либо сам код ошибки. Поэтому рядом увидишь `strerror(error)`.
- `http_parse` и `files_open` возвращают коды HTTP. Значение 200 здесь означает, что текущий этап прошёл успешно.
- `connection_read` и `connection_write` отвечают на вопрос «оставить ли клиента в таблице?». Даже **успешная** отправка заканчивается возвратом `false`.

<a id="start"></a>
## 1. main.c — от запуска до выхода

### [main()](../code/src/main.c#L7)

```c
int main(int argc, char **argv)
{
    struct config config;
    if (config_parse(&config, argc, argv) < 0) return 1;
    if (config.help) {
        config_usage(argv[0]);
        return 0;
    }
    if (log_open(config.log_path) < 0) {
        fprintf(stderr, "Cannot open log '%s' as a regular file\n", config.log_path);
        return 1;
    }
    int result = server_run(&config);
    log_close();
    return result;
}
```

Выполнение твоего кода начинается здесь. `argc` хранит количество аргументов, `argv` — массив строк. При запуске `./code/build/http-server --threads 1` в `argv[0]` лежит путь к программе, в `argv[1]` — `--threads`, в `argv[2]` — строка `1`.

1. `config_parse(&config, argc, argv)` заполняет настройки. При ошибке программа возвращает 1.
2. Если указан `--help`, вызывается `config_usage` и программа возвращает 0. Ни сокет, ни журнал ещё не открыты.
3. `log_open(config.log_path)` открывает журнал до создания потоков. Ошибка открытия отменяет запуск.
4. `server_run(&config)` работает до остановки сервера или ошибки. В этой строке проходит почти всё время жизни программы.
5. `log_close()` закрывает журнал. `main` возвращает оболочке результат `server_run`.

**Почему можно передать адрес локальной переменной потокам?** `main` ждёт возврата из `server_run`, а та ждёт завершения всех созданных потоков. К моменту удаления `config` со стека никто из них уже не пользуется этим адресом.

<a id="settings"></a>
## 2. config.h — какие настройки видит сервер

Открой [config.h](../code/src/config.h). Заголовочный файл описывает структуру и объявляет функции, а их код находится в [config.c](#cli). Строки `#ifndef`, `#define` и `#endif` защищают заголовок от повторного включения при компиляции одного файла.

```c
#ifndef CONFIG_H
#define CONFIG_H

#include <stdbool.h>

#define CONFIG_MAX_THREADS 64u

struct config {
    const char *address;
    const char *root;
    const char *log_path;
    unsigned port;
    unsigned threads;
    unsigned max_connections;
    unsigned timeout;
    bool help;
};

int config_parse(struct config *config, int argc, char **argv);
void config_usage(const char *program);

#endif
```

| Поле `struct config` | По умолчанию | Где используется |
|---|---|---|
| `address`, `port` | `127.0.0.1`, `8080` | `listen_socket` привязывает сервер к адресу и порту |
| `root` | `code/www` | `server_run` один раз открывает корневой каталог |
| `threads` | 4 | Число рабочих потоков сверх главного |
| `max_connections` | 256 | Общий предел занятых мест для всех рабочих потоков |
| `timeout` | 15 секунд | Срок получения заголовков и допустимый простой отправки |
| `log_path` | `server.log` | `main` передаёт путь в `log_open` |
| `help` | `false` | Позволяет напечатать справку без запуска |

`CONFIG_MAX_THREADS` равен 64. Это верхняя граница размера пула. При `--threads 1` один рабочий поток всё равно может вести несколько клиентов.

Пути считаются от текущего рабочего каталога. При прямом запуске из корня проекта подходит `code/www`. Команда `make run` переходит в `code/` и передаёт `--root www`, поэтому журнал в этом случае находится в `code/server.log`.

<a id="pool"></a>
## 3. server.c — как устроен пул потоков

[server.h](../code/src/server.h) открывает остальной программе одну функцию — `server_run`.

```c
#ifndef SERVER_H
#define SERVER_H

#include "config.h"

int server_run(const struct config *config);

#endif
```

Внутри [server.c](../code/src/server.c) определены две структуры для управления потоками.

```c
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
```

- `struct server` существует в одном экземпляре. Все потоки видят общие настройки, слушающий сокет `listener`, каталог `root_fd`, признаки `stop` и `failed`, счётчик `active`.
- `struct worker` создаётся для каждого рабочего потока. В ней его номер `id` и ссылка на общий сервер.
- Массив `clients` объявлен **внутри** `worker_run`. У каждого вызова функции собственная таблица. Потоки одного процесса видят общие дескрипторы, но по логике программы с конкретным клиентом работает только тот, кто его принял.

### [server_run()](../code/src/server.c#L212)

```c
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
    for (unsigned i = 0; i < started; ++i) pthread_join(threads[i], NULL);
    close(server.listener);
    close(server.root_fd);
    log_event("INFO", "server stopped active=%u", atomic_load(&server.active));
    return atomic_load(&server.failed) ? 1 : 0;
}
```

Эту функцию вызывает `main`. На входе указатель на настройки, на выходе код завершения 0 или 1. Прочитай функцию снизу файла до перехода к её помощникам.

1. `setup_signals` задаёт порядок остановки. `atomic_init` выставляет начальные значения общих флагов и счётчика.
2. `open(config->root, O_RDONLY | O_DIRECTORY | O_CLOEXEC)` открывает каталог только для чтения. Флаг `O_DIRECTORY` требует именно каталог. Полученный `root_fd` нужен для всех будущих поисков файлов.
3. `listen_socket` создаёт один общий сокет. Если это не удалось, уже открытый каталог закрывается.
4. Цикл создаёт рабочие потоки. Разбери ключевую строку по аргументам.

```c
pthread_create(&threads[started], NULL, worker_run, &workers[started]);
```

| Аргумент | Назначение |
|---|---|
| `&threads[started]` | Куда записать идентификатор созданного потока |
| `NULL` | Использовать стандартные атрибуты потока |
| `worker_run` | Адрес функции, с которой новый поток начнёт работу |
| `&workers[started]` | Что передать этой функции в качестве `argument` |

Каждый поток получает адрес **своего элемента массива**. Если передать всем адрес переменной цикла, она может измениться ещё до того, как поток её прочитает.

При полном запуске главный поток ждёт в `sigwait(&signals, &caught)`. При остановке он устанавливает `stop`. Если запустились только два потока из четырёх, код сразу выставляет `failed` и `stop`, пропускает ожидание сигнала и завершает эти два потока.

`pthread_join(threads[i], NULL)` ждёт выхода конкретного потока. Только после всех `join` главный поток закрывает `listener` и `root_fd`. Функция возвращает 1 при установленном `failed`, иначе 0.

### [setup_signals()](../code/src/server.c#L193)

```c
static int setup_signals(sigset_t *signals)
{
    sigemptyset(signals);
    sigaddset(signals, SIGINT);
    sigaddset(signals, SIGTERM);
    int error = pthread_sigmask(SIG_BLOCK, signals, NULL);
    if (error) {
        fprintf(stderr, "Cannot block signals: %s\n", strerror(error));
        return -1;
    }
    struct sigaction ignore = {.sa_handler = SIG_IGN};
    sigemptyset(&ignore.sa_mask);
    if (sigaction(SIGPIPE, &ignore, NULL) < 0) {
        perror("sigaction");
        return -1;
    }
    return 0;
}
```

Получает адрес набора сигналов. Сначала `sigemptyset` очищает набор, затем `sigaddset` добавляет `SIGINT` (Ctrl+C) и `SIGTERM` (просьба завершиться). `pthread_sigmask(SIG_BLOCK, signals, NULL)` блокирует их доставку обычным способом. Будущие потоки унаследуют эту маску. Главный поток сможет сам получить сигнал через `sigwait`.

Ещё одна ситуация — клиент закрыл сокет, когда сервер пишет ответ. `sigaction` устанавливает для `SIGPIPE` действие `SIG_IGN`. Тогда сервер может обработать ошибку записи у конкретного клиента и продолжить работу с остальными. Результат настройки — 0 или `-1`.

### [listen_socket()](../code/src/server.c#L47)

```c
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
```

Эту функцию вызывает `server_run`. Задача — получить сокет, на котором ОС принимает входящие подключения. Возвращает его номер либо `-1`.

| Вызов | Что делает именно здесь |
|---|---|
| `htons(port)` | Расставляет два байта номера порта в сетевом порядке |
| `inet_pton(AF_INET, address, &sin_addr)` | Превращает текст IPv4 в четыре байта. При успехе возвращает 1 |
| `socket(AF_INET, SOCK_STREAM, 0)` | Создаёт сокет IPv4 с потоком байтов. В этой комбинации система выбирает TCP |
| `prepare_socket(fd)` | Делает операции на сокете неблокирующими |
| `setsockopt(..., SO_REUSEADDR, ...)` | Облегчает повторную привязку адреса после перезапуска |
| `bind(fd, &address, sizeof(address))` | Закрепляет за сокетом локальный адрес и порт |
| `listen(fd, 512)` | Переводит сокет в слушающий режим и запрашивает у ядра очередь подключений |

`512` — параметр очереди ожидающих подключений. `256` — лимит занятых мест у программы по умолчанию. Клиент может уже установить TCP-соединение и всё ещё ждать, пока рабочий поток вызовет `accept`.

Условие `fd >= FD_SETSIZE` проверяет сам **номер**. Например, при `FD_SETSIZE = 1024` допустимы номера 0–1023. Даже если обслуживается всего один клиент, сокет с номером 1024 нельзя добавлять в такой набор.

### [prepare_socket()](../code/src/server.c#L31)

```c
static int prepare_socket(int fd)
{
    if (fd < 0) return -1;
    int status = fcntl(fd, F_GETFL);
    int flags = fcntl(fd, F_GETFD);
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
```

Применяется и к слушающему сокету после `socket`, и к клиентскому после `accept`. `fcntl` читает либо меняет параметры открытого объекта.

- `F_GETFL` читает режим ввода-вывода. `F_SETFL` записывает его с добавленным `O_NONBLOCK`. Теперь, если для чтения пока нет данных, функция может сразу вернуть `-1` с `errno == EAGAIN`.
- `F_GETFD` читает флаги дескриптора. `F_SETFD` добавляет `FD_CLOEXEC`, чтобы дескриптор закрывался при успешной замене программы через `exec`.

Выражение `status | O_NONBLOCK` включает нужный бит, сохраняя прежние флаги. При успехе возвращается тот же `fd`. При ошибке настройки функция сохраняет `errno`, закрывает сокет и восстанавливает причину ошибки. При уже отрицательном `fd` сразу возвращает `-1`.

### [worker_run()](../code/src/server.c#L135)

```c
static void *worker_run(void *argument)
{
    struct worker *worker = argument;
    struct server *server = worker->server;
    struct connection *clients[FD_SETSIZE] = {0};
    uint64_t retry_after = 0;
    log_event("INFO", "worker=%u started", worker->id);
    while (!atomic_load(&server->stop)) {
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
        if (ready < 0) {
            if (errno == EINTR) continue;
            log_event("ERROR", "worker=%u pselect: %s", worker->id, strerror(errno));
            atomic_store(&server->failed, true);
            atomic_store(&server->stop, true);
            kill(getpid(), SIGTERM); /* Wake the main thread in sigwait(). */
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
```

**Здесь реализован вариант «пул потоков + pselect()».** Каждый рабочий поток выполняет эту функцию с момента запуска до остановки. Из `void *argument` он получает адрес своей `struct worker`. В конце возвращает `NULL`.

Один проход цикла устроен так.

1. `FD_ZERO` очищает два набора. В `readers` попадут сокеты для чтения, в `writers` — для записи.
2. Поток проходит по своим клиентам. Проверяет время через `connection_check_timeout`. Если клиенту пора закрываться, вызывает `drop`.
3. Строка `FD_SET(fd, clients[fd]->writing ? &writers : &readers)` выбирает набор по состоянию. Если уже подготовлен ответ, ждём записи. Иначе ждём продолжения запроса.
4. Если есть свободные места и закончилась пауза после ошибки, поток добавляет `listener` в набор чтения.
5. Вызывает `pselect`, затем через `FD_ISSET` выясняет, какие события произошли. Сначала обслуживает принятых клиентов, затем вызывает `accept_clients` при готовности слушающего сокета.

```c
int ready = pselect(maximum + 1, &readers, &writers, NULL, &timeout, NULL);
```

| Аргумент | Как понимать |
|---|---|
| `maximum + 1` | Верхняя граница номеров, сама граница не включается. Для сокетов 5, 6 и 9 передаём 10 |
| `&readers` | На входе интересующие нас сокеты, на выходе готовые к чтению |
| `&writers` | То же для записи |
| Первый `NULL` | Отдельный набор исключительных событий не используется |
| `&timeout` | Ждать не более секунды за этот вызов. При событии можно проснуться раньше |
| Второй `NULL` | Сохранить маску сигналов текущего потока |

**Пример одного пробуждения.** Пусть слушающий сокет имеет номер 5. Клиент 6 ещё не дописал заголовки, клиенту 9 уже можно отправлять CSS.

```text
До pselect      readers = {5, 6}     writers = {9}
После pselect   readers = {5}        writers = {9}     ready = 2
```

Поток пропускает клиента 6, вызывает `connection_write` для 9, затем принимает новое подключение через 5. Клиент 6 остаётся в `clients[6]`. На следующем проходе поток снова добавит его в `readers`. **Именно поэтому наборы пересобираются каждый раз.**

- `ready > 0` означает число готовых битов во всех наборах. Готовность к чтению может означать и конец потока данных. Это выяснит `recv`.
- `ready == 0` означает, что время ожидания вышло. Цикл снова проверит тайм-ауты и флаг остановки. Секунда ожидания у `pselect` и 15 секунд у клиента решают разные задачи.
- `ready < 0` при `EINTR` означает прерывание сигналом. Поток начинает новый проход. При другой ошибке он ставит `failed` и `stop` и через `kill(getpid(), SIGTERM)` посылает сигнал своему процессу, чтобы разбудить главный поток.

Когда цикл закончился, оставшимся клиентам присваивается причина `shutdown`. Каждый удаляется через `drop`. Важно, что ожидание в `pselect` блокирует только этот рабочий поток. Открытие файла и запись журнала всё ещё могут задержать поток при медленном диске.

### [accept_clients()](../code/src/server.c#L92)

```c
static void accept_clients(struct worker *worker, struct connection **clients,
                           uint64_t *retry_after)
{
    struct server *server = worker->server;
    /* A burst of new clients must not starve existing transfers. */
    for (unsigned i = 0; i < 16 && !atomic_load(&server->stop); ++i) {
        if (!reserve(server)) break;
        struct sockaddr_in address;
        socklen_t size = sizeof(address);
        int fd = prepare_socket(accept(server->listener, (struct sockaddr *)&address, &size));
        if (fd < 0) {
            int error = errno;
            atomic_fetch_sub(&server->active, 1);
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
```

`worker_run` передаёт данные потока, таблицу клиентов и адрес `retry_after`. Функция возвращает `void`. Результат виден в новых ячейках таблицы или во времени следующей попытки.

1. Сначала `reserve` занимает место. За проход выполняется максимум 16 попыток, чтобы поток вернулся к текущим клиентам.
2. `accept(listener, &address, &size)` извлекает подключение из очереди. Он выдаёт **отдельный** сокет клиента. В `address` записывает адрес клиента, в `size` — его длину. Исходный `listener` продолжает слушать.
3. `prepare_socket` настраивает новый сокет. При слишком большом номере дескриптор закрывается до обращения к `clients[fd]`.
4. `inet_ntop` переводит IP в текст, `ntohs` переводит порт из сетевого порядка. `connection_create` получает эти данные и создаёт состояние клиента.

Если два потока увидели одно подключение, один успевает забрать его первым. У второго `accept` может вернуть `EAGAIN`. Благодаря неблокирующему режиму второй поток сразу вернётся к своим клиентам. При неудаче резерв снимается. После серьёзной ошибки, например нехватки памяти, приём в этом потоке откладывается на секунду.

### [reserve()](../code/src/server.c#L83)

```c
static bool reserve(struct server *server)
{
    unsigned count = atomic_load(&server->active);
    while (count < server->config->max_connections) {
        if (atomic_compare_exchange_weak(&server->active, &count, count + 1)) return true;
    }
    return false;
}
```

На входе общий сервер. На выходе `true`, если одно место занято успешно, или `false`, если лимит исчерпан. Счётчик `active` включает и места, зарезервированные до `accept`.

Представь лимит 4. Два потока одновременно прочитали `active == 3`. Если каждый отдельно проверит лимит и прибавит единицу, итог может стать равен 5. Здесь используется атомарное сравнение с заменой.

```c
atomic_compare_exchange_weak(&server->active, &count, count + 1)
```

Ядро идеи — «замени 3 на 4, только если там всё ещё 3». Первый поток успевает. Второй обнаруживает 4, получает это значение в `count` и выходит из цикла. Вариант `weak` иногда допускает неудачу даже при совпадении, поэтому операция выполняется в цикле.

### [drop()](../code/src/server.c#L75)

```c
static void drop(struct server *server, struct connection **slot)
{
    connection_destroy(*slot);
    *slot = NULL;
    atomic_fetch_sub(&server->active, 1);
}
```

`worker_run` вызывает `drop(server, &clients[fd])`. Передаётся адрес ячейки, поэтому параметр имеет тип `struct connection **`. Один уровень указателя нужен для самого объекта, второй позволяет изменить ячейку в таблице.

Функция вызывает `connection_destroy(*slot)`, записывает `NULL` в освободившуюся ячейку и атомарно уменьшает `active`. Она ничего не возвращает. Когда ОС повторно выдаст тот же номер сокета, в ячейке уже не будет адреса старого клиента.

**Проверь себя.** Где именно поток ждёт данные от клиента 6, пока клиент 9 скачивает файл? В `pselect` он ждёт любое событие для всего набора. Незавершённый запрос клиента 6 в это время хранится в памяти.


<a id="state"></a>

## 4. connection.h — что остаётся между двумя вызовами pselect

В [connection.h](../code/src/connection.h) описано состояние одного клиента. Представь, что функция чтения уже вернулась, а клиент успел прислать только `GET /sty`. Локальные переменные функции исчезли. Но объект `connection` выделен отдельно в памяти, и у потока в таблице по номеру сокета остался указатель на него. Именно там лежат первые восемь байтов.

```c
#ifndef CONNECTION_H
#define CONNECTION_H

#include "http.h"

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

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
bool connection_read(struct connection *connection, int root_fd);
bool connection_write(struct connection *connection);
bool connection_check_timeout(struct connection *connection, uint64_t now,
                              unsigned timeout_seconds);

#endif
```

| Поля | Что запомнил поток |
|---|---|
| `fd`, `file_fd` | Куда отправлять ответ и откуда брать файл. До открытия файла `file_fd == -1` |
| `worker`, `peer` | Номер обслуживающего потока и адрес клиента для журнала |
| `writing` | При `false` ждём чтения, при `true` ждём записи |
| `status`, `outcome` | HTTP-код подготовленного ответа и причина завершения соединения |
| `started`, `progress` | Время создания и время последнего продвижения в миллисекундах |
| `input`, `input_size` | Буфер запроса и количество занятых байтов. Ещё один байт выделен под конец строки |
| `request` | Результат разбора запроса, включая метод, адрес ресурса и признак HEAD |
| `header`, `header_size`, `header_sent` | Заголовок ответа, его длина и уже отправленная часть |
| `error_body`, `error_size`, `error_sent` | То же для короткого текста ошибки |
| `file_size`, `file_offset` | Размер файла и позиция, с которой продолжится передача |
| `bytes_sent` | Сколько байтов тела передано в сокет. Заголовок в это число не входит |

Проследи за `writing`. Это вся развилка между чтением и записью. После ответа поток удалит объект. Второго запроса на том же соединении здесь не будет.

<a id="exchange"></a>

## 5. connection.c — жизнь одного клиента

В [connection.c](../code/src/connection.c) начни с `connection_read` и `connection_write`. Для обеих функций и для проверки тайм-аута **`true` означает «оставь клиента в таблице», `false` означает «вызывай drop»**. Чтобы отличить успех от обрыва, смотри `outcome`.

```c
#define WRITE_BUDGET (256 * 1024)
```

### [connection_create()](../code/src/connection.c#L23)

```c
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
```

`accept_clients` передаёт новый сокет, номер потока и строку с адресом клиента. `calloc(1, sizeof(*connection))` выделяет память под одну структуру и заполняет её нулями. Поэтому чтение начинается с пустого буфера, `writing` равно `false`, все счётчики равны нулю.

Функция явно ставит `file_fd = -1`, поскольку ноль тоже может быть действительным дескриптором. Записывает начальную причину `closed`, запускает оба отсчёта времени и копирует адрес через `snprintf`. Теперь временный буфер адреса в `accept_clients` можно использовать для следующего клиента. При успехе возвращается указатель на объект. При нехватке памяти возвращается `NULL`, сокет закрывает вызывающий код.

### [monotonic_ms()](../code/src/connection.c#L16)

```c
uint64_t monotonic_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}
```

Нужна при создании клиента, чтении, записи, проверке времени и записи результата в журнал. `clock_gettime(CLOCK_MONOTONIC, &now)` просит ОС записать показания монотонных часов в структуру `now`. Перевод системных часов вручную не сдвигает этот отсчёт.

Функция возвращает `секунды × 1000 + наносекунды / 1 000 000`. Если при создании получили 12500, а сейчас 14200, прошло 1700 мс. Начальная точка отсчёта для этого вычисления не важна.

### [connection_read()](../code/src/connection.c#L74)

```c
bool connection_read(struct connection *connection, int root_fd)
{
    ssize_t received = recv(connection->fd, connection->input + connection->input_size,
                            HTTP_HEADER_LIMIT - connection->input_size, 0);
    if (received < 0) {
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
    /* Also suppress bodies for HEAD errors detected before full parsing. */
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
```

`worker_run` передаёт соединение и открытый корневой каталог. За один вызов выполняется один `recv`. ОС копирует доступные байты из сокета в память программы. TCP передаёт поток байтов, поэтому граница одного `recv` может попасть даже в середину слова.

Разбери аргументы `recv(fd, input + input_size, HTTP_HEADER_LIMIT - input_size, 0)` по порядку.

1. `fd` указывает, из какого сокета читать.
2. `input + input_size` указывает на первое свободное место. После `GET /sty` следующая порция попадёт в `input[8]`.
3. Разность задаёт число байтов, которые ещё поместятся в буфер.
4. Ноль означает обычный режим вызова. Неблокирующий режим уже установлен на самом сокете.

| Что вернул `recv` | Что делает сервер |
|---|---|
| Положительное число | Увеличивает `input_size` на это число, обновляет время и добавляет `'\0'` в конец |
| Ноль | Клиент закончил передачу до получения полного запроса. Ставим `peer_closed` и возвращаем `false` |
| −1 и `EAGAIN` или `EWOULDBLOCK` | Сейчас данных нет. Возвращаем `true` и снова ждём готовности |
| −1 и `EINTR` | Вызов прерван сигналом. Можно повторить позже |
| Другая ошибка | Ставим `read_error` и возвращаем `false` |

Допустим, второй кусок дополнил буфер до такой строки. Здесь `\r\n` обозначает два байта конца строки.

```text
GET /style.css HTTP/1.1\r\nHost: localhost\r\n\r\n
```

`strstr` ищет `\r\n\r\n`, то есть пустую строку после заголовков. Разность указателей `end - input` даёт число байтов до разделителя, ещё 4 байта занимает сам разделитель. `memchr` проверяет, не прислал ли клиент нулевой байт внутри этой части. Иначе строковые функции C могли бы закончить разбор раньше времени. Такой запрос получает 400.

Пока разделителя нет, функция возвращает `true`. Если уже заняты все 8192 байта, готовит 431. Префикс `HEAD ` проверяется заранее, чтобы даже при ранней ошибке пропустить тело ответа.

Когда заголовки собраны, функция ограничивает строку первым запросом и вызывает `http_parse`. При успехе передаёт путь в `files_open`. Любой код ошибки сразу уходит в `prepare`. При успехе сохраняются дескриптор и размер файла, а `prepare` получает 200, тип и длину. Для HEAD файл тоже открывается, ведь нужно узнать его размер.

### [prepare()](../code/src/connection.c#L50)

```c
static bool prepare(struct connection *connection, int status,
                    const char *type, off_t size)
{
    connection->status = status;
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
```

Сюда приходят из чтения запроса или проверки тайм-аута. Функция запоминает статус, переключает `writing` в `true` и обновляет `progress`. Для 200 длина тела равна размеру файла. Для ошибки в `error_body` записывается, например, `404 Not Found\n`. Это 14 байтов вместе с переводом строки, поэтому в заголовок попадёт `Content-Length: 14`.

`http_response` заполняет `header`. Если строка не поместилась, получаем `header_error` и `false`. Иначе запоминаем длину и возвращаем `true`. Пока в сеть не ушло ни одного байта. При следующей сборке наборов `worker_run` увидит `writing` и начнёт следить за готовностью сокета к записи.

### [connection_write()](../code/src/connection.c#L132)

```c
bool connection_write(struct connection *connection)
{
    size_t budget = WRITE_BUDGET;
    while (budget) {
        ssize_t sent;
        if (connection->header_sent < connection->header_size) {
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
```

Поток вызывает функцию, когда сокет готов принять данные. Готовность не гарантирует, что весь ответ поместится сразу. Внутри работает цикл с лимитом `WRITE_BUDGET` в 256 КиБ (262144 байта) на один вызов. В лимит входит и заголовок. Так большой файл отдаётся частями, а поток регулярно возвращается к остальным клиентам.

Читай ветки `if` сверху вниз. На каждой итерации срабатывает первая подходящая.

1. Пока `header_sent < header_size`, вызов `send` передаёт ОС оставшуюся часть заголовка. Возвращённое число увеличивает `header_sent`.
2. Если заголовок готов и метод HEAD, ставим `complete` и возвращаем `false`. Так же обрабатывается HEAD с ошибкой.
3. Если открыт файл и в нём остались данные, вызываем `send_file`. Запрашиваем меньшее из остатка файла и остатка лимита. Ноль при ожидаемых данных даёт `file_truncated`, например если файл успели укоротить.
4. Если есть текст ошибки, отправляем его через `send` со смещением `error_sent`.
5. Если больше отправлять нечего, ставим `complete` и возвращаем `false`. Теперь `drop` может закрыть соединение.

Представь, что заголовок уже отправлен, а из 2653 байтов CSS система приняла только 1000. Следующая попытка начнётся с позиции 1000, останется 1653 байта. Если сокет пока заполнен, эти числа сохранятся до следующего вызова. Когда лимит исчерпан, функция тоже возвращает `true`. Если последняя порция ровно исчерпала лимит, завершение обнаружится при следующем вызове.

`send` сообщает, сколько байтов приняла локальная сетевая подсистема. Это ещё не подтверждение, что браузер их прочитал. После каждого продвижения уменьшается `budget` и обновляется `progress`. В `bytes_sent` попадают только данные файла или текст ошибки.

### [send_file()](../code/src/connection.c#L119)

```c
static ssize_t send_file(struct connection *connection, size_t count)
{
    off_t sent = (off_t)count;
    int result = sendfile(connection->file_fd, connection->fd,
                          connection->file_offset, &sent, NULL, 0);
    /* macOS может передать часть данных даже при EAGAIN или EINTR. */
    if (sent > 0) {
        connection->file_offset += sent;
        return (ssize_t)sent;
    }
    return result < 0 ? -1 : 0;
}
```

Помощник `connection_write` принимает соединение и максимальное число байтов. В macOS вызов выглядит так.

```c
sendfile(connection->file_fd, connection->fd,
         connection->file_offset, &sent, NULL, 0)
```

Первые два аргумента задают источник и получателя. Третий задаёт позицию в файле. Ядро само передаёт данные из файла в сокет, поэтому в структуре клиента нет массива размером со скачиваемый файл. Последние два аргумента отключают дополнительные заголовки и специальные флаги.

Главное здесь — `&sent`. До вызова переменная содержит запрошенное количество, после вызова ОС записывает туда фактическое. В macOS возможен возврат −1 с `EAGAIN` даже после частичной передачи. Поэтому сначала код проверяет `sent > 0`, сдвигает `file_offset` и возвращает число байтов. Иначе возвращает −1 при ошибке либо 0 при отсутствии данных. Если забыть сдвиг, клиент получит повторный фрагмент файла.

### [write_error()](../code/src/connection.c#L112)

```c
static bool write_error(struct connection *connection)
{
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return true;
    connection->outcome = "write_error";
    return false;
}
```

`connection_write` вызывает этот помощник сразу после отрицательного результата передачи. Он читает `errno`. При `EAGAIN`, `EWOULDBLOCK` и `EINTR` возвращает `true`, чтобы попробовать позже. В остальных случаях записывает `write_error` и возвращает `false`. Например, получатель мог уже закрыть соединение.

### [connection_check_timeout()](../code/src/connection.c#L176)

```c
bool connection_check_timeout(struct connection *connection, uint64_t now,
                              unsigned timeout_seconds)
{
    uint64_t limit = (uint64_t)timeout_seconds * 1000;
    if (!connection->writing && now - connection->started >= limit)
        return prepare(connection, 408, NULL, 0);
    if (connection->writing && now - connection->progress >= limit) {
        connection->outcome = "write_timeout";
        return false;
    }
    return true;
}
```

`worker_run` передаёт клиента, текущее время в миллисекундах и лимит в секундах. Функция умножает лимит на 1000. Дальше важно, от какой точки считать.

- Во время чтения отсчёт идёт от `started`. При лимите 15 секунд байт, пришедший на 14-й секунде, не даёт ещё 15 секунд. При истечении срока вызывается `prepare` для ответа 408.
- Во время записи отсчёт идёт от `progress`. Пока передача продвигается, она может длиться дольше 15 секунд. При слишком долгой паузе получаем `write_timeout` и `false`. Второй HTTP-ответ посреди первого отправлять уже нельзя.

Если время есть, функция возвращает `true`.

### [connection_destroy()](../code/src/connection.c#L36)

```c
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
```

`drop` передаёт сюда объект клиента. Сначала функция пишет в журнал метод, путь (до 512 байтов благодаря формату `%.512s`), статус, объём тела, длительность и причину завершения. Затем закрывает файл, если он открыт, закрывает сокет и освобождает память через `free`. Возвращаемого значения нет. После `free` читать поля этого объекта уже нельзя.

**Проверь себя.** Может ли в журнале быть `status=200` и `outcome=write_error`? Да. Статус выбрали при подготовке ответа, а связь могла оборваться во время отправки.

<a id="http"></a>

## 6. http.c и http.h — как сервер понимает запрос

В [http.h](../code/src/http.h) описана структура `http_request`. Из всего запроса остаются три поля — `method` (32 байта), `target` (4096 байтов) и `head` (логический признак). Последний байт каждой строки нужен для `'\0'`. Общий предел для входных заголовков вместе со стартовой строкой равен 8192 байтам.

```c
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

/* Mutates a complete, NUL-terminated header. Returns 200 or an error status. */
int http_parse(char *header, struct http_request *request);
const char *http_reason(int status);
int http_response(char *buffer, size_t capacity, int status,
                  const char *type, unsigned long long length);

#endif
```

### [http_parse()](../code/src/http.c#L64)

```c
int http_parse(char *header, struct http_request *request)
{
    memset(request, 0, sizeof(*request));
    char *line_end = strstr(header, "\r\n");
    if (!line_end) return 400;
    *line_end = '\0';
    char *target = strchr(header, ' ');
    if (!target) return 400;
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
```

`connection_read` передаёт изменяемый буфер и адрес структуры, куда надо положить результат. `memset` обнуляет структуру. Затем функция находит первый конец строки и два пробела. Посмотри, как меняется память на примере первой строки.

```text
До      GET /style.css HTTP/1.1\r\n
После   GET\0/style.css\0HTTP/1.1\0\n
        ↑    ↑           ↑
        GET  путь        версия
```

В выражении `*target++ = '\0'` указатель пока стоит на пробеле. По старому адресу записывается нулевой байт, а сам указатель сдвигается на следующий символ. Теперь метод и путь можно читать как отдельные строки без выделения ещё двух буферов. Старый запрос целиком через `printf("%s", header)` уже не вывести.

Функция проверяет символы метода через `token`, запоминает метод и сравнивает его с `GET` и `HEAD` с учётом регистра. `strcmp` возвращает ноль при совпадении. Поэтому `!strcmp(header, "GET")` означает «метод равен GET».

Пустой адрес, пробельные и управляющие байты в нём дают 400. Если адрес длиннее 4095 байтов, получаем 414. Допустимы версии HTTP/1.0 и HTTP/1.1. После `parse_headers` проверяется начальная косая черта. При успехе функция возвращает 200. Файла по этому пути может и не оказаться, это проверит следующий модуль.

### [token()](../code/src/http.c#L8)

```c
static bool token(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || (c && strchr("!#$%&'*+-.^_`|~", c));
}
```

`http_parse` и `parse_headers` передают по одному байту. Функция возвращает `true` для латинских букв, цифр и разрешённых специальных символов. Например, дефис в `Content-Type` допустим, а пробел внутри имени заголовка даст `false`. Проверка `c &&` нужна, потому что `strchr` нашёл бы нулевой байт в конце строки разрешённых символов.

### [parse_headers()](../code/src/http.c#L14)

```c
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
    if (transfer && content_length) return 400;
    /* Unsupported methods need no body parsing: this connection is closed. */
    if (!supported) return 405;
    if (expect) return 417;
    if (transfer || nonzero_body) return 400;
    return 200;
}
```

Получает адрес первой строки после стартовой и два признака — используется ли HTTP/1.1 и поддерживается ли метод. Цикл ищет очередное `\r\n`, отделяет имя по двоеточию, проверяет символы и убирает пробелы и табуляцию по краям значения. Имена сравниваются через `strcasecmp`, поэтому `host` и `Host` равноправны.

Для `Host: localhost` функция запомнит `host = true`. Сохранять сам адрес здесь незачем, все запросы обслуживаются из одного корневого каталога. Для `Content-Length` проверяет каждую цифру. Выражение `nonzero_body |= *p != '0'` запоминает, встретилась ли хоть одна ненулевая цифра. Этого хватает, чтобы отличить пустое тело от непустого без перевода длинной строки в число.

Порядок проверок влияет на HTTP-код. Например, для POST сначала проверяется корректность заголовков.

| Условие | Результат |
|---|---|
| Некорректная строка, повтор Host, Content-Length или Transfer-Encoding, отсутствие Host в HTTP/1.1 | 400 |
| Одновременно Transfer-Encoding и Content-Length | 400 |
| Метод не поддерживается, например POST | 405 |
| Для поддерживаемого метода присутствует Expect | 417 |
| Есть Transfer-Encoding или ненулевая длина тела у GET или HEAD | 400 |
| Проверки пройдены | 200 |

### [http_reason()](../code/src/http.c#L98)

```c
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
```

Получает код и через `switch` возвращает указатель на постоянную строку. Например, 404 превращается в `Not Found`. Ветка `default` возвращает `Internal Server Error`, в том числе для 500. Строку используют `prepare` в тексте ошибки и `http_response` в первой строке ответа. Освобождать её через `free` не нужно.

### [http_response()](../code/src/http.c#L115)

```c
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
```

`prepare` передаёт буфер, его вместимость, статус, тип содержимого и длину тела. `time` получает календарное время, `gmtime_r` переводит его в UTC в локальной структуре, `strftime` форматирует дату. `snprintf` собирает текст ответа. Для нашего файла важны следующие строки (часть полей опущена).

```http
HTTP/1.1 200 OK
Content-Length: 2653
Content-Type: text/css; charset=utf-8
Connection: close
```

Ответ всегда начинается с HTTP/1.1. `Connection: close` предупреждает о закрытии после ответа. `X-Content-Type-Options: nosniff` просит браузер придерживаться указанного типа. Для 405 добавляется `Allow: GET, HEAD`. Пустая строка отделяет заголовки от тела.

`snprintf` возвращает длину, которая потребовалась бы без завершающего нуля. Если она равна вместимости или больше неё, строка обрезана. В этом случае и при ошибке функция возвращает −1. Иначе результат — число байтов заголовка для `send`. Не путай его с `Content-Length`, где указана длина тела.

<a id="files"></a>

## 7. files.c и files.h — как путь превращается в открытый файл

В [files.h](../code/src/files.h) посмотри на `struct static_file`. Через эту структуру `files_open` передаёт вызывающему коду сразу три результата — дескриптор, размер и тип. Отдельно через `return` передаётся HTTP-код.

```c
#ifndef FILES_H
#define FILES_H

#include <sys/types.h>

struct static_file {
    int fd;
    off_t size;
    const char *type;
};

/* On 200, the caller owns file->fd. Errors leave it at -1. */
int files_open(int root_fd, const char *target, struct static_file *file);

#endif
```

### [files_open()](../code/src/files.c#L73)

```c
int files_open(int root_fd, const char *target, struct static_file *file)
{
    *file = (struct static_file){.fd = -1};
    char path[HTTP_TARGET_LIMIT];
    int status = decode(target, path);
    if (status != 200) return status;
    size_t length = strlen(path);
    bool trailing_slash = length && path[length - 1] == '/';
    char *parts[HTTP_TARGET_LIMIT / 2];
    size_t count = 0;
    char *save = NULL;
    for (char *p = strtok_r(path, "/", &save); p; p = strtok_r(NULL, "/", &save)) {
        if (p[0] == '.') return 403;
        parts[count++] = p;
    }
    int directory = root_fd;
    int opened = -1;
    const char *name = "index.html";
    for (size_t i = 0; i < count; ++i) {
        name = parts[i];
        int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
        if (i + 1 < count || trailing_slash) flags |= O_DIRECTORY;
        opened = openat(directory, name, flags);
        int error = errno;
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
    if (fstat(opened, &info) < 0) {
        close(opened);
        return 500;
    }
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
```

`connection_read` передаёт открытый корневой каталог `root_fd`, адрес из запроса и указатель на результат. Для начала функция ставит `file->fd = -1`. Проследим более длинный условный путь `/img/logo.png?v=2`, чтобы увидеть работу цикла.

1. `decode` записывает `/img/logo.png` в локальный массив. До разбиения запоминается, был ли в конце `/`.
2. `strtok_r` разделяет строку по `/`. Первый вызов получает массив, следующие получают `NULL` и продолжают с позиции, сохранённой в `save`. В `parts` будут указатели на `img` и `logo.png`. Любой компонент, начинающийся с точки, даёт 403.
3. `openat(root_fd, "img", flags)` просит ОС открыть `img` внутри уже открытого корня. Результат — новый дескриптор каталога. Следующий `openat` ищет `logo.png` внутри этого каталога. Рабочий каталог процесса остаётся общим и неизменным.
4. После открытия следующего компонента предыдущий временный каталог закрывается. `errno` копируется до `close`, чтобы при сбое не потерять причину ошибки открытия. Общий `root_fd` остаётся у сервера.
5. `fstat(opened, &info)` записывает сведения об уже открытом объекте. Если это каталог, функция пробует открыть в нём `index.html` и повторяет `fstat`. Если индекса нет, получаем 403. Список файлов сервер не выдаёт.
6. `S_ISREG` проверяет, что объект является обычным файлом. Маска `0444` проверяет наличие хотя бы одного бита чтения в правах доступа. При отказе временный дескриптор закрывается. При успехе функция заполняет `fd`, `size` и `type`, возвращает 200. Теперь файл должен закрыть `connection_destroy`.

Для `/style.css` цикл выполняется один раз. Для `/` компонентов вообще нет. Тогда `openat(root_fd, ".", ...)` открывает отдельный дескриптор корня, который можно закрыть после поиска `index.html`.

| Флаг открытия | Зачем он здесь |
|---|---|
| `O_RDONLY` | Достаточно чтения файла |
| `O_CLOEXEC` | Дескриптор закроется при успешном запуске другой программы через `exec` |
| `O_NOFOLLOW` | Запрещает переход по символической ссылке на последнем компоненте вызова. Здесь каждый компонент открывается отдельно |
| `O_DIRECTORY` | Требует каталог для промежуточного компонента или пути с завершающим `/` |
| `O_NONBLOCK` | Помогает не застрять при открытии, например, именованного канала. Обычные операции с диском всё равно могут задержать поток |

### [decode()](../code/src/files.c#L20)

```c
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
```

Берёт адрес запроса и выходной массив. Идёт до первого обычного `?` или конца строки. В `/my%20file.css?v=1` последовательность `%20` даёт пробел, а параметры после вопросительного знака в имя файла не попадают. Результат — `/my file.css`.

Декодирование выполняется один раз. Некорректное кодирование, буквальный `#` в пути, управляющий байт или обратная косая черта дают 400. При нехватке места возвращается 414, при успехе 200. Проверка компонентов на начальную точку в `files_open` происходит уже после декодирования.

### [hex()](../code/src/files.c#L12)

```c
static int hex(unsigned char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
```

`decode` дважды вызывает функцию для пары символов после процента. Она переводит одну шестнадцатеричную цифру в число от 0 до 15 либо возвращает −1. Для `%20` получаем `2 × 16 + 0 = 32`, это код пробела. Буквы от A до F распознаются в обоих регистрах.

### [file_error()](../code/src/files.c#L43)

```c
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
```

`files_open` передаёт код ошибки ОС. Функция выбирает HTTP-статус для клиента.

| Ошибка ОС | Что произошло | Статус |
|---|---|---|
| `ENOENT` | Компонент пути не найден | 404 |
| `ENAMETOOLONG` | Слишком длинное имя | 414 |
| `EACCES`, `EPERM`, `ELOOP`, `ENOTDIR`, `ENXIO`, `ENODEV` | Нет доступа, встретилась ссылка или неподходящий объект | 403 |
| `EMFILE`, `ENFILE`, `ENOMEM` | Не хватает дескрипторов или памяти | 503 |
| Остальные | Непредусмотренная ошибка | 500 |

Особый случай с отсутствующим `index.html` обрабатывается в самой `files_open` до вызова этого помощника.

### [mime_type()](../code/src/files.c#L55)

```c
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
```

Для найденного файла `strrchr` ищет последнюю точку в имени. Затем `strcasecmp` сравнивает расширение с таблицей без учёта регистра. Выражение `sizeof(types) / sizeof(types[0])` делит размер всей таблицы на размер одной записи и даёт количество записей. Для `style.css` возвращается строка `text/css; charset=utf-8`, для неизвестного расширения — `application/octet-stream`. Эта строка попадёт в `Content-Type`.

<a id="log"></a>

## 8. log.c и log.h — как прочитать результат

[log.h](../code/src/log.h) объявляет три функции. Запись `format(printf, 2, 3)` позволяет компилятору сверять строку формата во втором аргументе `log_event` с подставляемыми значениями начиная с третьего. В [log.c](../code/src/log.c) переменная `static FILE *stream` хранит один общий поток вывода в файл. Здесь слово «поток» означает объект ввода-вывода библиотеки C.

```c
#ifndef LOG_H
#define LOG_H

int log_open(const char *path);
void log_close(void);
void log_event(const char *level, const char *format, ...)
    __attribute__((format(printf, 2, 3)));

#endif
```

```c
static FILE *stream;
```

### [log_open()](../code/src/log.c#L12)

```c
int log_open(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW |
                        O_NONBLOCK, 0600);
    if (fd < 0) return -1;
    struct stat info;
    if (fstat(fd, &info) < 0 || !S_ISREG(info.st_mode)) {
        close(fd);
        return -1;
    }
    stream = fdopen(fd, "a");
    if (!stream) {
        close(fd);
        return -1;
    }
    setvbuf(stream, NULL, _IOLBF, 0);
    return 0;
}
```

`main` передаёт путь к журналу. `open` открывает файл на запись с добавлением в конец (`O_APPEND`), при необходимости создаёт его (`O_CREAT`) с запрошенными правами `0600` — чтение и запись владельцу. `O_NOFOLLOW` запрещает открывать конечную символическую ссылку, `fstat` и `S_ISREG` проверяют, что открыт обычный файл.

`fdopen(fd, "a")` связывает дескриптор с объектом `FILE`, с которым умеет работать `fprintf`. `setvbuf` с `_IOLBF` включает построчную буферизацию, поэтому можно следить за журналом во время работы. При успехе функция возвращает 0. При ошибке открытия, проверки или `fdopen` возвращает −1 и закрывает дескриптор, если уже успела получить его.

### [log_event()](../code/src/log.c#L37)

```c
void log_event(const char *level, const char *format, ...)
{
    char message[1536];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    /* User-controlled strings must never inject another log line. */
    for (char *p = message; *p; ++p) {
        if ((unsigned char)*p < 32 || (unsigned char)*p == 127) *p = '?';
    }
    time_t now = time(NULL);
    struct tm utc;
    gmtime_r(&now, &utc);
    char stamp[32];
    strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%SZ", &utc);
    /* POSIX stdio locks the stream for this whole fprintf call. */
    if (stream && fprintf(stream, "%s %s %s\n", stamp, level, message) < 0) {
        fprintf(stderr, "Cannot write event log\n");
        clearerr(stream);
    }
}
```

Сервер и рабочие потоки передают уровень события, строку формата и значения. Например, `log_event("INFO", "worker=%u started", worker->id)` подставит номер потока вместо `%u`.

Многоточие в объявлении означает переменное число аргументов. `va_start` даёт доступ к ним, `vsnprintf` собирает сообщение в локальном массиве на 1536 байтов, `va_end` завершает работу со списком. Управляющие символы заменяются на `?`, чтобы присланная клиентом строка не могла создать ещё одну запись журнала.

Затем добавляется время UTC. Вся строка выводится одним `fprintf`. Библиотека блокирует общий `FILE` на время этого вызова, поэтому сообщения двух потоков не перемешиваются внутри строки. При ошибке выводится предупреждение в `stderr`, а `clearerr` сбрасывает признак ошибки потока вывода. Функция ничего не возвращает.

### [log_close()](../code/src/log.c#L31)

```c
void log_close(void)
{
    if (stream) fclose(stream);
    stream = NULL;
}
```

После выхода из `server_run` функция `main` вызывает `log_close` без аргументов. `fclose` сбрасывает остатки буфера и закрывает связанный дескриптор. Затем `stream` сбрасывается в `NULL`. Возвращаемого значения нет.

<a id="cli"></a>

## 9. config.c — как аргументы попадают в настройки

### [config_parse()](../code/src/config.c#L36)

```c
int config_parse(struct config *config, int argc, char **argv)
{
    *config = (struct config){
        .address = "127.0.0.1", .port = 8080, .root = "code/www",
        .threads = 4, .max_connections = 256, .timeout = 15,
        .log_path = "server.log"
    };
    static const struct option options[] = {
        {"address", required_argument, NULL, 'a'},
        {"port", required_argument, NULL, 'p'},
        {"root", required_argument, NULL, 'r'},
        {"threads", required_argument, NULL, 't'},
        {"max-connections", required_argument, NULL, 'c'},
        {"timeout", required_argument, NULL, 's'},
        {"log", required_argument, NULL, 'l'},
        {"help", no_argument, NULL, 'h'},
        {NULL, 0, NULL, 0}
    };
    int option;
    while ((option = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (option) {
        case 'a': config->address = optarg; break;
        case 'r': config->root = optarg; break;
        case 'l': config->log_path = optarg; break;
        case 'p': if (number(optarg, 65535, &config->port)) return -1; break;
        case 't': if (number(optarg, CONFIG_MAX_THREADS, &config->threads)) return -1; break;
        case 'c':
            if (number(optarg, FD_SETSIZE - 32, &config->max_connections)) return -1;
            break;
        case 's': if (number(optarg, 3600, &config->timeout)) return -1; break;
        case 'h': config->help = true; break;
        default: return -1;
        }
    }
    if (optind != argc) {
        fprintf(stderr, "Unexpected argument: %s\n", argv[optind]);
        return -1;
    }
    return 0;
}
```

Теперь вернись к первому вызову в `main`. Функция получает адрес структуры и аргументы командной строки. Сначала присваивает структуре значения по умолчанию из [config.c](../code/src/config.c). Неуказанные поля, включая `help`, обнуляются. Затем `getopt_long` ищет очередной параметр в таблице `options`.

Для `--threads 1` он возвращает символ `'t'`, а `optarg` указывает на строку `"1"`. Ветка `case 't'` передаёт её в `number` вместе с верхней границей и адресом `config->threads`. Буква здесь служит внутренним обозначением. Список коротких опций пуст, поэтому в терминале используй `--threads`.

| Параметр | Допустимые значения |
|---|---|
| `--port` | 1–65535 |
| `--threads` | 1–64 |
| `--max-connections` | От 1 до `FD_SETSIZE - 32` |
| `--timeout` | 1–3600 секунд |

Для адреса и путей сохраняются указатели на строки из `argv`. Адрес проверяется позже в `listen_socket`. Когда `getopt_long` возвращает −1, `optind` указывает на первый оставшийся аргумент. Если `optind != argc`, передано что-то лишнее. При ошибке разбора возвращается −1, при успехе 0.

### [number()](../code/src/config.c#L9)

```c
static int number(const char *text, unsigned max, unsigned *value)
{
    char *end = NULL;
    errno = 0;
    unsigned long parsed = strtoul(text, &end, 10);
    if (text[0] < '0' || text[0] > '9' || errno || *end ||
        parsed == 0 || parsed > max) {
        fprintf(stderr, "Invalid number: %s (expected 1..%u)\n", text, max);
        return -1;
    }
    *value = (unsigned)parsed;
    return 0;
}
```

Принимает текст, максимум и адрес, куда записать число. Перед `strtoul(text, &end, 10)` обнуляет `errno`, чтобы отличить новую ошибку от старой. Число 10 задаёт десятичную систему. Через `end` библиотека сообщает, где остановилась.

Для `12abc` число получится 12, но `*end` будет равно `'a'`. Поэтому такой ввод отвергается. Первая позиция должна быть цифрой, результат должен быть положительным и укладываться в предел. При ошибке функция печатает подсказку и возвращает −1. При успехе записывает число через `*value` и возвращает 0.

### [config_usage()](../code/src/config.c#L23)

```c
void config_usage(const char *program)
{
    printf("Usage: %s [options]\n"
           "  --address IPv4       Bind address (127.0.0.1)\n"
           "  --port N             TCP port (8080)\n"
           "  --root DIRECTORY     Document root (code/www)\n"
           "  --threads N          Worker threads, 1..%u (4)\n"
           "  --max-connections N  Global active connection limit (256)\n"
           "  --timeout SECONDS    Header deadline and idle timeout (15)\n"
           "  --log FILE           Append-only event log (server.log)\n"
           "  --help               Show this help\n", program, CONFIG_MAX_THREADS);
}
```

Если `config_parse` установила `help`, `main` передаёт сюда `argv[0]`. Функция подставляет имя программы и максимальное число потоков в справку и печатает её через `printf`. Ничего не возвращает. Посмотри результат командой `./code/build/http-server --help`.

<a id="practice"></a>

## 10. Практика — проверь себя на работающем сервере

Открой два терминала в корне проекта на macOS. В первом собери и запусти сервер с одним рабочим потоком. Оставь его работать.

```sh
make -C code
./code/build/http-server --root code/www --threads 1 --port 18080 --log code/build/guide.log
```

Во втором терминале по очереди выполни команды. Перед каждой попробуй предсказать статус и число байтов тела.

```sh
wc -c code/www/style.css
curl -v http://127.0.0.1:18080/style.css -o /dev/null
curl -I http://127.0.0.1:18080/style.css
curl -i http://127.0.0.1:18080/missing
curl -i -X POST http://127.0.0.1:18080/
tail -n 4 code/build/guide.log
```

`-v` показывает обмен заголовками, `-o /dev/null` отбрасывает уже скачанное тело. Заглавная `-I` выбирает HEAD. Строчная `-i` показывает заголовки вместе с телом. `-X POST` задаёт метод явно.

| Запрос | Что искать в журнале | Где принято решение |
|---|---|---|
| GET /style.css | `status=200 bytes=2653` для текущего файла | `files_open` нашла файл, `send_file` передала его |
| HEAD /style.css | `status=200 bytes=0` при том же `Content-Length` | `connection_write` остановилась после заголовка |
| GET /missing | `status=404 bytes=14` | `file_error` получила `ENOENT`, `prepare` создала текст ошибки |
| POST / | `status=405 bytes=23` | `parse_headers` отклонила метод до обращения к каталогу |

У всех четырёх завершённых ответов ожидай `outcome=complete`. Код 404 тоже означает, что сервер смог корректно ответить клиенту. Поле `duration_ms` включает ожидание запроса с момента создания объекта клиента.

### Как увидеть два соединения на одном рабочем потоке

Во втором терминале запусти этот пример целиком. Нужен Python 3 со стандартной библиотекой. Первый клиент специально оставит заголовок незавершённым. Второй успеет получить файл до того, как первый допишет запрос.

```sh
python3 - <<'PY'
import http.client
import socket

address = ("127.0.0.1", 18080)
with socket.create_connection(address, timeout=5) as slow:
    slow.sendall(b"GET / HTTP/1.1\r\nHost: localhost\r\n")
    print("1. Первый клиент ещё не прислал пустую строку")

    fast = http.client.HTTPConnection(*address, timeout=5)
    fast.request("GET", "/style.css")
    response = fast.getresponse()
    print("2. Второй клиент получил", response.status, len(response.read()), "байт")
    fast.close()

    slow.sendall(b"\r\n")
    with slow.makefile("rb") as stream:
        print("3. Первый клиент получил", stream.readline().decode().strip())
        stream.read()
PY
tail -n 2 code/build/guide.log
```

Найди в журнале одинаковый `worker` и разные `peer`. Первым должен завершиться запрос `/style.css`. В момент его обработки у первого клиента `writing == false`, а в `input` уже лежит начало запроса. После последнего `\r\n` функция `connection_read` находит разделитель, `files_open` открывает `index.html` и первый клиент тоже получает 200.

Останови сервер через Ctrl+C в первом терминале. В конце журнала посмотри на остановку рабочего потока. Теперь попробуй без подсказки объяснить три вещи.

1. Почему первый клиент не задержал второго? Найди в `worker_run` набор `readers` и в `connection_read` ветку `if (!end)`.
2. Где сервер запоминает, с какого байта продолжить отправку? Сравни `header_sent`, `file_offset` и `error_sent`.
3. Кто закрывает файл и сокет после успешной передачи? Проследи путь от `return false` при `complete` через `drop` до `connection_destroy`.
