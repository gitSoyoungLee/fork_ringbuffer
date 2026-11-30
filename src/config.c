#define _GNU_SOURCE
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

int config_load(const char *path, ServerConfig *cfg)
{
    *cfg = (ServerConfig){ .port = 8080, .max_childs = 10, .max_idle = 6,
                           .min_idle = 3, .start_process = 5,
                           .max_history = 10, .interval = 10 };
    FILE *fp = fopen(path, "r");
    if (!fp) {
        perror(path);
        return -1;
    }
    struct { const char *key; int *dst; } table[] = {
        { "Port", &cfg->port },           { "MaxChilds", &cfg->max_childs },
        { "MaxIdleNum", &cfg->max_idle }, { "MinIdleNum", &cfg->min_idle },
        { "StartProcess", &cfg->start_process },
        { "MaxHistory", &cfg->max_history },
        { "HistoryInterval", &cfg->interval },
    };
    char line[256], key[64];
    int value;
    while (fgets(line, sizeof line, fp)) {
        char *p = line + strspn(line, " \t");
        if (*p == '#' || *p == '\n' || *p == '\0')
            continue;
        if (sscanf(p, "%63[^: \t] %*[:]%d", key, &value) != 2 &&
            sscanf(p, "%63[^: \t] %d", key, &value) != 2)
            continue;
        for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
            if (strcasecmp(key, table[i].key) == 0)
                *table[i].dst = value;
    }
    fclose(fp);
    if (cfg->max_history <= 0 || cfg->start_process <= 0 || cfg->interval <= 0) {
        fprintf(stderr, "invalid config: MaxHistory/StartProcess/HistoryInterval must be > 0\n");
        return -1;
    }
    return 0;
}
