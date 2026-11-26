/* A silent, short-lived test of how MPC handles two identically named ALSA
 * clients. It creates two output ports, sends no events and closes them. */
#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>

typedef int (*Open)(void **, const char *, int, int);
typedef int (*Name)(void *, const char *);
typedef int (*Port)(void *, const char *, unsigned, unsigned);
typedef int (*Client)(void *);
typedef int (*Close)(void *);
int main(void) {
    void *lib = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return 1;
    Open open_seq = (Open)dlsym(lib, "snd_seq_open");
    Name set_name = (Name)dlsym(lib, "snd_seq_set_client_name");
    Port add_port = (Port)dlsym(lib, "snd_seq_create_simple_port");
    Client client_id = (Client)dlsym(lib, "snd_seq_client_id");
    Close close_seq = (Close)dlsym(lib, "snd_seq_close");
    if (!open_seq || !set_name || !add_port || !client_id || !close_seq) return 2;
    void *a = NULL, *b = NULL;
    if (open_seq(&a, "default", 1, 1) < 0 || open_seq(&b, "default", 1, 1) < 0) return 3;
    if (set_name(a, "TB Route Probe") < 0 || set_name(b, "TB Route Probe") < 0) return 4;
    int pa = add_port(a, "Output", (1u << 0) | (1u << 5), (1u << 1) | (1u << 20));
    int pb = add_port(b, "Output", (1u << 0) | (1u << 5), (1u << 1) | (1u << 20));
    if (pa < 0 || pb < 0) return 5;
    printf("Silent outputs: %d:%d and %d:%d\n", client_id(a), pa, client_id(b), pb);
    fflush(stdout); sleep(12);
    close_seq(b); close_seq(a); dlclose(lib);
    puts("Silent test outputs closed");
    return 0;
}
