#include "config.h"
#include "log.h"
#include "server.h"

#include <stdio.h>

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
