/* Passive sequencer subscriber: observe, never grab or send hardware MIDI. */
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <sound/asequencer.h>
#include <stdio.h>
#include <time.h>

typedef int (*Open)(void **, const char *, int, int);
typedef int (*Name)(void *, const char *);
typedef int (*Port)(void *, const char *, unsigned, unsigned);
typedef int (*Connect)(void *, int, int, int);
typedef int (*Input)(void *, struct snd_seq_event **);
typedef int (*Close)(void *);
static double seconds(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
int main(void) {
    void *lib = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return 1;
    Open open_seq=(Open)dlsym(lib,"snd_seq_open"); Name name=(Name)dlsym(lib,"snd_seq_set_client_name");
    Port port_fn=(Port)dlsym(lib,"snd_seq_create_simple_port"); Connect connect=(Connect)dlsym(lib,"snd_seq_connect_from");
    Input input=(Input)dlsym(lib,"snd_seq_event_input"); Close close_seq=(Close)dlsym(lib,"snd_seq_close");
    if (!open_seq || !name || !port_fn || !connect || !input || !close_seq) return 2;
    void *seq=NULL;
    if (open_seq(&seq,"default",2,1)<0 || !seq) return 3;
    name(seq,"TB Shift Probe");
    int port=port_fn(seq,"Observe",(1u<<1)|(1u<<6),(1u<<1)|(1u<<20));
    if (port < 0) return 4;
    int rc=connect(seq,port,16,1);
    printf("Private-port subscription: %d\n",rc); fflush(stdout);
    if (rc<0) { close_seq(seq); dlclose(lib); return 5; }
    double start=seconds(); int total=0;
    while(seconds()-start<45) {
        struct snd_seq_event *event=NULL;
        while(input(seq,&event)>=0 && event) {
            if (event->type == SNDRV_SEQ_EVENT_NOTEON || event->type == SNDRV_SEQ_EVENT_NOTEOFF) {
                printf("type=%d channel=%u note=%u velocity=%u\n",event->type,event->data.note.channel,
                       event->data.note.note,event->data.note.velocity); fflush(stdout); ++total;
            }
            event=NULL;
        }
        struct timespec pause={0,10000000}; nanosleep(&pause,NULL);
    }
    printf("Observed %d note events\n",total);
    close_seq(seq); dlclose(lib); return 0;
}
