#define _POSIX_C_SOURCE 200809L
#include "midi_devices.h"
#include <string.h>
#include <time.h>
#include <stdlib.h>

typedef struct { uint64_t id; unsigned address; char name[96]; } Found;

static uint64_t device_id(const char *client, const char *port) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (const char *p = client; *p; ++p) { h ^= (unsigned char)*p; h *= UINT64_C(1099511628211); }
    h ^= 0xff; h *= UINT64_C(1099511628211);
    for (const char *p = port; *p; ++p) { h ^= (unsigned char)*p; h *= UINT64_C(1099511628211); }
    return h ? h : 1;
}

static int find_id(TbDevices *d, uint64_t id) {
    unsigned count = atomic_load_explicit(&d->count, memory_order_acquire);
    for (unsigned i = 0; i < count; ++i) if (d->entry[i].id == id) return (int)i;
    return -1;
}

/* Adds only immutable IDs. The mutex is never waited for by the audio thread. */
int tb_devices_index(TbDevices *d, uint64_t id) {
    if (!id) return 0;
    int i = find_id(d, id);
    if (i >= 0) return i + 1;
    if (pthread_mutex_trylock(&d->lock)) return -1;
    i = find_id(d, id);
    unsigned count = atomic_load_explicit(&d->count, memory_order_relaxed);
    if (i < 0 && count < TB_DEVICE_LIMIT) {
        i = (int)count;
        d->entry[i].id = id;
        snprintf(d->entry[i].name, sizeof d->entry[i].name, "DEVICE OFFLINE");
        atomic_store_explicit(&d->entry[i].address, 0, memory_order_relaxed);
        atomic_store_explicit(&d->count, count + 1, memory_order_release);
    }
    pthread_mutex_unlock(&d->lock);
    return i < 0 ? -1 : i + 1;
}

uint64_t tb_devices_id(TbDevices *d, int index) {
    unsigned count = atomic_load_explicit(&d->count, memory_order_acquire);
    if (index <= 0 || (unsigned)index > count) return 0;
    return d->entry[index - 1].id;
}

unsigned tb_devices_address(TbDevices *d, uint64_t id) {
    int i = find_id(d, id);
    return i < 0 ? 0 : atomic_load_explicit(&d->entry[i].address, memory_order_relaxed);
}

void tb_devices_name(TbDevices *d, uint64_t id, char *out, int size) {
    if (!out || size < 1) return;
    if (!id) { snprintf(out, (size_t)size, "MPC"); return; }
    int i = find_id(d, id);
    if (i < 0 || pthread_mutex_trylock(&d->lock)) { snprintf(out, (size_t)size, "DEVICE OFFLINE"); return; }
    int online = atomic_load_explicit(&d->entry[i].address, memory_order_relaxed) != 0;
    snprintf(out, (size_t)size, "%.*s%s", online ? 23 : 19, d->entry[i].name, online ? "" : " OFF");
    pthread_mutex_unlock(&d->lock);
}

void tb_devices_scan(TbDevices *d, FILE *file) {
    Found found[TB_DEVICE_LIMIT]; unsigned nfound = 0;
    char line[512], client_name[128] = "";
    int client = -1, kernel = 0;
    while (fgets(line, sizeof line, file)) {
        int number; char name[128], caps[32];
        if (sscanf(line, " Client %d : \"%127[^\"]\"", &number, name) == 2) {
            client = number; kernel = strstr(line, "[Kernel") != NULL;
            snprintf(client_name, sizeof client_name, "%s", name);
        } else if (kernel && client >= 16 && client < 253 &&
                   sscanf(line, " Port %d : \"%127[^\"]\" (%31[^)])", &number, name, caps) == 3 &&
                   number >= 0 && number < 256 && strpbrk(caps, "wW") &&
                   !strstr(name, " Private") && !strstr(name, " Public")) {
            uint64_t id = device_id(client_name, name);
            unsigned address = 1u + (unsigned)client * 256u + (unsigned)number;
            unsigned i;
            for (i = 0; i < nfound; ++i) if (found[i].id == id) {
                if (found[i].address != address) found[i].address = 0; /* ambiguous identical devices */
                break;
            }
            if (i == nfound && nfound < TB_DEVICE_LIMIT) {
                found[nfound].id = id; found[nfound].address = address;
                snprintf(found[nfound].name, sizeof found[nfound].name, "%.95s", client_name);
                ++nfound;
            }
        }
    }
    pthread_mutex_lock(&d->lock);
    unsigned count = atomic_load_explicit(&d->count, memory_order_relaxed);
    for (unsigned j = 0; j < nfound; ++j) {
        int i = find_id(d, found[j].id);
        if (i < 0 && count < TB_DEVICE_LIMIT) {
            i = (int)count++; d->entry[i].id = found[j].id;
            atomic_store_explicit(&d->entry[i].address, 0, memory_order_relaxed);
            atomic_store_explicit(&d->count, count, memory_order_release);
        }
        if (i >= 0) {
            snprintf(d->entry[i].name, sizeof d->entry[i].name, "%s", found[j].name);
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        unsigned address = 0;
        for (unsigned j = 0; j < nfound; ++j) if (d->entry[i].id == found[j].id) { address = found[j].address; break; }
        atomic_store_explicit(&d->entry[i].address, address, memory_order_relaxed);
    }
    pthread_mutex_unlock(&d->lock);
}

static void *watch_devices(void *arg) {
    TbDevices *d = arg;
    while (atomic_load_explicit(&d->running, memory_order_relaxed)) {
        FILE *file = fopen(d->path, "r");
        if (file) { tb_devices_scan(d, file); fclose(file); }
        else {
            unsigned count = atomic_load_explicit(&d->count, memory_order_acquire);
            for (unsigned i = 0; i < count; ++i)
                atomic_store_explicit(&d->entry[i].address, 0, memory_order_relaxed);
        }
        for (int i = 0; i < 10 && atomic_load_explicit(&d->running, memory_order_relaxed); ++i) {
            struct timespec delay = {0, 100000000}; nanosleep(&delay, NULL);
        }
    }
    return NULL;
}

void tb_devices_init(TbDevices *d) {
    memset(d, 0, sizeof *d);
    pthread_mutex_init(&d->lock, NULL);
    const char *path = "/proc/asound/seq/clients";
#ifdef TB_TEST
    const char *test_path = getenv("TB_MIDI_DEVICES_TEST");
    if (test_path && *test_path) path = test_path;
#endif
    snprintf(d->path, sizeof d->path, "%s", path);
    FILE *file = fopen(d->path, "r");
    if (file) { tb_devices_scan(d, file); fclose(file); }
    atomic_store_explicit(&d->running, 1, memory_order_relaxed);
    if (!pthread_create(&d->thread, NULL, watch_devices, d)) d->threaded = 1;
}

void tb_devices_close(TbDevices *d) {
    atomic_store_explicit(&d->running, 0, memory_order_relaxed);
    if (d->threaded) pthread_join(d->thread, NULL);
    pthread_mutex_destroy(&d->lock);
}
