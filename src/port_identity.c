#include "port_identity.h"
#include <stdio.h>
#include <string.h>

uint32_t tb_port_identity(FILE *clients, uint32_t preferred, int own_client) {
    uint32_t used[192]; unsigned count = 0;
    char line[512], name[128], extra;
    int client; unsigned id;
    if (clients) while (fgets(line, sizeof line, clients)) {
        if (sscanf(line, " Client %d : \"%127[^\"]\"", &client, name) != 2 || client == own_client) continue;
        if (strlen(name) == 19 && sscanf(name, "TrackerBoy %8x%c", &id, &extra) == 1 && id && count < 192)
            used[count++] = (uint32_t)id;
    }
    uint32_t candidate = preferred ? preferred : 1;
    for (unsigned tries = 0; tries <= count; ++tries) {
        unsigned i = 0;
        while (i < count && used[i] != candidate) ++i;
        if (i == count) return candidate;
        if (++candidate == 0) candidate = 1;
    }
    return 0;
}
