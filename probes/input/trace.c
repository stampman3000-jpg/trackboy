/* Disposable probe only: record raw wheel values and RESET markers. */
#define _POSIX_C_SOURCE 200809L
#include "params.h"
#include <fcntl.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

void wrap_trace(int kind, int index, float value) {
    if (index < 0 || index >= NPARAMS) return;
    const char *key = PARAMS[index].key;
    if (strcmp(key, "row_cursor") && strcmp(key, "reset")) return;
    if (!strcmp(key, "reset") && kind != 0) return;
    static atomic_uint last_read = UINT32_MAX;
    if (kind == 1) {
        uint32_t bits; memcpy(&bits, &value, sizeof bits);
        if (atomic_exchange_explicit(&last_read, bits, memory_order_relaxed) == bits) return;
    }
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    char line[128]; int n = snprintf(line, sizeof line, "%lld %c %s %.8f\n",
        (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000, kind ? 'G' : 'S', key, value);
    int fd = open("/tmp/trackerboy-wheel-probe.log", O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd >= 0) { if (n > 0 && n < (int)sizeof line) (void)write(fd, line, (size_t)n); close(fd); }
}
