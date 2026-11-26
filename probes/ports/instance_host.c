/* Silent native VST host: two real ALSA instances and reverse-order restore. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
typedef struct AEffect AEffect;
typedef intptr_t (*Master)(AEffect *, int32_t, int32_t, intptr_t, void *, float);
struct AEffect {
    int32_t magic;
    intptr_t (*dispatcher)(AEffect *, int32_t, int32_t, intptr_t, void *, float);
    void (*process)(AEffect *, float **, float **, int32_t);
    void (*setParameter)(AEffect *, int32_t, float);
    float (*getParameter)(AEffect *, int32_t);
    int32_t numPrograms, numParams, numInputs, numOutputs, flags;
    intptr_t resvd1, resvd2;
    int32_t initialDelay, realQualities, offQualities;
    float ioRatio;
    void *object, *user;
    int32_t uniqueID, version;
    void (*processReplacing)(AEffect *, float **, float **, int32_t);
    void (*processDoubleReplacing)(AEffect *, double **, double **, int32_t);
    char future[56];
};
static intptr_t master(AEffect *fx, int32_t op, int32_t index, intptr_t value, void *ptr, float opt) {
    (void)fx; (void)op; (void)index; (void)value; (void)ptr; (void)opt; return 0;
}
static intptr_t get_state(AEffect *fx, char *dst, size_t cap) {
    void *chunk = NULL; intptr_t n = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(n > 16 && (size_t)n < cap && chunk && !memcmp(chunk, "TBP:", 4));
    memcpy(dst, chunk, (size_t)n); return n;
}
static void name_from_state(const char *state, char *name, size_t cap) {
    char id[9]; memcpy(id, state + 4, 8); id[8] = 0;
    snprintf(name, cap, "TrackerBoy %s", id);
}
static int client_port_count(const char *name) {
    FILE *f = fopen("/proc/asound/seq/clients", "r"); CHECK(f);
    char line[512], needle[64]; snprintf(needle, sizeof needle, "\"%s\"", name);
    int found = 0, ports = 0, port_number;
    char port_name[128];
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "Client ", 7)) {
            if (found) break;
            found = strstr(line, needle) != NULL;
        } else if (found && sscanf(line, " Port %d : \"%127[^\"]\"", &port_number, port_name) == 2) {
            if (strcmp(port_name, "Output")) { fclose(f); return -2; }
            ++ports;
        }
    }
    fclose(f); return found ? ports : -1;
}
int main(int argc, char **argv) {
    CHECK(argc == 2);
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL); CHECK(lib);
    AEffect *(*entry)(Master) = (AEffect *(*)(Master))dlsym(lib, "VSTPluginMain"); CHECK(entry);
    AEffect *a = entry(master), *b = entry(master); CHECK(a && b);
    char state_a[65536], state_b[65536], check[65536], name_a[32], name_b[32];
    intptr_t len_a = get_state(a, state_a, sizeof state_a), len_b = get_state(b, state_b, sizeof state_b);
    name_from_state(state_a, name_a, sizeof name_a); name_from_state(state_b, name_b, sizeof name_b);
    CHECK(strcmp(name_a, name_b) && client_port_count(name_a) == 1 && client_port_count(name_b) == 1);
    printf("Two distinct outputs: %s / %s\n", name_a, name_b); fflush(stdout); sleep(2);
    a->dispatcher(a, 1, 0, 0, NULL, 0); b->dispatcher(b, 1, 0, 0, NULL, 0);
    a = entry(master); b = entry(master); CHECK(a && b);
    CHECK(a->dispatcher(a, 24, 0, len_b, state_b, 0));
    CHECK(b->dispatcher(b, 24, 0, len_a, state_a, 0));
    get_state(a, check, sizeof check); CHECK(!memcmp(check, state_b, 16));
    get_state(b, check, sizeof check); CHECK(!memcmp(check, state_a, 16));
    CHECK(client_port_count(name_a) == 1 && client_port_count(name_b) == 1);
    printf("Both names restored in reverse load order\n"); fflush(stdout); sleep(2);
    a->dispatcher(a, 1, 0, 0, NULL, 0); b->dispatcher(b, 1, 0, 0, NULL, 0);
    CHECK(client_port_count(name_a) == -1 && client_port_count(name_b) == -1);
    dlclose(lib); puts("Silent instance identity test passed"); return 0;
}
