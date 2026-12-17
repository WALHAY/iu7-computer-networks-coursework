#include "config.h"

#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/select.h>

static int number(const char *text, unsigned max, unsigned *value)
{
    char *end = NULL;
    errno = 0;
    // strtoul читает десятичное число. end укажет на первый лишний символ, например x в 80x.
    unsigned long parsed = strtoul(text, &end, 10);
    if (text[0] < '0' || text[0] > '9' || errno || *end ||
        parsed == 0 || parsed > max) {
        fprintf(stderr, "Invalid number: %s (expected 1..%u)\n", text, max);
        return -1;
    }
    *value = (unsigned)parsed;
    return 0;
}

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
    // getopt_long за один вызов разбирает один параметр. Для --port 8080 получим код p
    // и строку 8080 в optarg. Когда параметры закончатся, функция вернёт −1.
    while ((option = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (option) {
        case 'a': config->address = optarg; break;
        case 'r': config->root = optarg; break;
        case 'l': config->log_path = optarg; break;
        case 'p': if (number(optarg, 65535, &config->port)) return -1; break;
        case 't': if (number(optarg, CONFIG_MAX_THREADS, &config->threads)) return -1; break;
        case 'c':
            // Оставляем запас номеров для служебных дескрипторов. Сам номер сокета проверяем при приёме.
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
