/* Small fake of the libasound functions TrackerBoy uses; never touches MIDI. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct { unsigned char client, port; } Addr;
typedef struct { unsigned char channel, note, velocity, off_velocity; unsigned int duration; } Note;
typedef struct { unsigned char channel, unused[3]; unsigned int param; int value; } Control;
typedef struct { unsigned int len; void *ptr; } __attribute__((packed)) Ext;
typedef union { Note note; Control control; unsigned char raw[12]; Ext ext; } Data;
typedef union { unsigned int tick; struct { unsigned int sec, nsec; } time; } Time;
typedef struct { unsigned char type, flags, tag, queue; Time time; Addr source, dest; Data data; } Event;

static Event events[1024];
static int n_events, n_ports, fail_off, fail_off_dest;
static char names[9][32];
static char client_name[32];

int snd_seq_open(void **seq, const char *name, int streams, int mode) {
    (void)name; (void)streams; (void)mode;
    *seq = (void *)(uintptr_t)1; n_events = n_ports = fail_off = 0; fail_off_dest = -1; return 0;
}
int snd_seq_set_client_name(void *seq, const char *name) {
    (void)seq; snprintf(client_name, sizeof client_name, "%s", name); return 0;
}
int snd_seq_client_id(void *seq) { (void)seq; return 130; }
int snd_seq_create_simple_port(void *seq, const char *name, unsigned int caps, unsigned int type) {
    (void)seq; (void)caps; (void)type;
    if (n_ports >= 9) return -1;
    strncpy(names[n_ports], name, sizeof names[0] - 1);
    return n_ports++;
}
int snd_seq_event_output_direct(void *seq, Event *event) {
    (void)seq;
    if (event->type == 7 && fail_off) { --fail_off; return -1; }
    if (event->type == 7 && event->dest.client == fail_off_dest) { fail_off_dest = -1; return -1; }
    if (n_events >= 1024) return -1;
    events[n_events++] = *event;
    return 0;
}
int snd_seq_close(void *seq) { (void)seq; return 0; }
int fake_ports(void) { return n_ports; }
const char *fake_port_name(int i) { return i >= 0 && i < n_ports ? names[i] : ""; }
const char *fake_client_name(void) { return client_name; }
int fake_count(void) { return n_events; }
int fake_type(int i) { return events[i].type; }
int fake_port(int i) { return events[i].source.port; }
int fake_channel(int i) { return events[i].data.note.channel; }
int fake_note(int i) { return events[i].data.note.note; }
int fake_velocity(int i) { return events[i].data.note.velocity; }
int fake_dest_client(int i) { return events[i].dest.client; }
int fake_dest_port(int i) { return events[i].dest.port; }
void fake_fail_note_off(int count) { fail_off = count; }
void fake_fail_note_off_dest(int client) { fail_off_dest = client; }
