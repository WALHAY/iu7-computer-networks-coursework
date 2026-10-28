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
