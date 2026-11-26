/* Temporary ALSA subscriber: prints note-ons only; it never sends MIDI. */
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <sound/asequencer.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef int (*Open)(void **, const char *, int, int);
typedef int (*Name)(void *, const char *);
typedef int (*Port)(void *, const char *, unsigned, unsigned);
typedef int (*Connect)(void *, int, int, int);
typedef int (*Input)(void *, struct snd_seq_event **);
typedef int (*Close)(void *);

static double sec(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv) {
    if (argc != 4) return 1;
    void *lib = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return 2;
    Open open_seq = (Open)dlsym(lib, "snd_seq_open");
    Name name = (Name)dlsym(lib, "snd_seq_set_client_name");
    Port port_fn = (Port)dlsym(lib, "snd_seq_create_simple_port");
    Connect connect = (Connect)dlsym(lib, "snd_seq_connect_from");
    Input input = (Input)dlsym(lib, "snd_seq_event_input");
    Close close_seq = (Close)dlsym(lib, "snd_seq_close");
    if (!open_seq || !name || !port_fn || !connect || !input || !close_seq) return 3;
    void *seq = NULL;
    if (open_seq(&seq, "default", 2, 1) < 0 || !seq) return 4;
    name(seq, "TB Velocity Test");
    int port = port_fn(seq, "Monitor", (1u << 1) | (1u << 6), (1u << 1) | (1u << 20));
    if (port < 0 || connect(seq, port, atoi(argv[1]), atoi(argv[2])) < 0) {
        close_seq(seq); dlclose(lib); return 5;
    }
    puts("READY (passive, no MIDI sent)"); fflush(stdout);
    double start = sec(), seconds = atof(argv[3]);
    if (seconds < 1 || seconds > 120) seconds = 30;
    int count = 0;
    while (sec() - start < seconds) {
        struct snd_seq_event *event = NULL;
        while (input(seq, &event) >= 0 && event) {
            if (event->type == SNDRV_SEQ_EVENT_NOTEON && event->data.note.velocity && count++ < 1024) {
                printf("%.3f ch=%d note=%d vel=%d\n", sec() - start,
                       event->data.note.channel + 1, event->data.note.note, event->data.note.velocity);
                fflush(stdout);
            }
            event = NULL;
        }
        struct timespec pause = {0, 5000000}; nanosleep(&pause, NULL);
    }
    printf("DONE %d note-ons\n", count);
    close_seq(seq); dlclose(lib); return 0;
}
