#include "agent.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint64_t tt_agent_hash(const char *data, size_t len) {
    uint64_t hash = 0xcbf29ce484222325u;
    for (size_t i = 0; i < len; ++i) {
        if (data[i] == '\r') {
            continue;
        }
        hash ^= (uint64_t)(unsigned char)data[i];
        hash *= 0x100000001b3u;
    }
    return hash;
}

char *tt_agent_join(const char *root, const char *relative) {
    size_t total = strlen(root) + 1u + strlen(relative) + 1u;
    char *path = malloc(total);
    if (path != NULL) {
        snprintf(path, total, "%s/%s", root, relative);
    }
    return path;
}
