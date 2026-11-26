/* Silent, short-lived ALSA client rename test for project-restored identities. */
#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>
typedef int (*Open)(void **, const char *, int, int);
typedef int (*Name)(void *, const char *);
typedef int (*Port)(void *, const char *, unsigned, unsigned);
typedef int (*Delete)(void *, int);
typedef int (*Close)(void *);
int main(void) {
    void *lib = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return 1;
    Open open_seq = (Open)dlsym(lib, "snd_seq_open");
    Name set_name = (Name)dlsym(lib, "snd_seq_set_client_name");
    Port add_port = (Port)dlsym(lib, "snd_seq_create_simple_port");
    Delete delete_port = (Delete)dlsym(lib, "snd_seq_delete_simple_port");
    Close close_seq = (Close)dlsym(lib, "snd_seq_close");
    if (!open_seq || !set_name || !add_port || !delete_port || !close_seq) return 2;
    void *seq = NULL;
    if (open_seq(&seq, "default", 1, 1) < 0 || set_name(seq, "TB Identity 001") < 0) return 3;
    int port = add_port(seq, "Output", (1u << 0) | (1u << 5), (1u << 1) | (1u << 20));
    if (port < 0) return 4;
    puts("initial"); fflush(stdout); sleep(3);
    if (set_name(seq, "TB Identity 002") < 0) return 5;
    puts("renamed"); fflush(stdout); sleep(3);
    if (delete_port(seq, port) < 0) return 6;
    port = add_port(seq, "Output", (1u << 0) | (1u << 5), (1u << 1) | (1u << 20));
    if (port < 0) return 7;
    puts("port recreated"); fflush(stdout); sleep(3);
    close_seq(seq); dlclose(lib);
    puts("closed");
    return 0;
}
