/* MPC integration: VST parameter bridge plus one ALSA output per instance. The
 * musical model and scheduler in tracker.c know nothing about ALSA or VST. */
#include "tracker.h"
#include "relationship_math.h"
#include "midi_devices.h"
#include "mpc_ext_client.h"
#include "port_identity.h"
#include "remote_keys.h"
#include "engine.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The ALSA sequencer event ABI used by the proven Steps plugin. */
typedef struct { unsigned char client, port; } SeqAddr;
typedef struct { unsigned char channel, note, velocity, off_velocity; unsigned int duration; } SeqNote;
typedef struct { unsigned char channel, unused[3]; unsigned int param; int value; } SeqControl;
typedef struct { unsigned int len; void *ptr; } __attribute__((packed)) SeqExt;
typedef union { SeqNote note; SeqControl control; unsigned char raw[12]; SeqExt ext; } SeqData;
typedef union { unsigned int tick; struct { unsigned int sec, nsec; } time; } SeqTime;
typedef struct {
    unsigned char type, flags, tag, queue;
    SeqTime time;
    SeqAddr source, dest;
    SeqData data;
} SeqEvent;

enum { EV_NOTEON = 6, EV_NOTEOFF = 7, EV_PITCHBEND = 13,
       SEQ_DIRECT = 253, SEQ_SUBS = 254, SEQ_UNKNOWN = 253,
       PORTS = TB_TRACKS + 1, ECHO_CAP = 128, ECHO_FRAMES = 1764 };

#if defined(__linux__)
#include <sound/asequencer.h>
_Static_assert(sizeof(SeqEvent) == sizeof(struct snd_seq_event), "ALSA event size mismatch");
_Static_assert(offsetof(SeqEvent, data) == offsetof(struct snd_seq_event, data), "ALSA event layout mismatch");
_Static_assert(offsetof(SeqControl, value) == offsetof(struct snd_seq_ev_ctrl, value), "ALSA pitch bend layout mismatch");
_Static_assert(EV_NOTEON == SNDRV_SEQ_EVENT_NOTEON && EV_NOTEOFF == SNDRV_SEQ_EVENT_NOTEOFF &&
               EV_PITCHBEND == SNDRV_SEQ_EVENT_PITCHBEND, "ALSA event type mismatch");
#endif

typedef int (*OpenFn)(void **, const char *, int, int);
typedef int (*NameFn)(void *, const char *);
typedef int (*PortFn)(void *, const char *, unsigned int, unsigned int);
typedef int (*ClientIdFn)(void *);
typedef int (*SendFn)(void *, SeqEvent *);
typedef int (*CloseFn)(void *);

static OpenFn seq_open;
static NameFn seq_name;
static PortFn seq_port;
static ClientIdFn seq_client_id;
static SendFn seq_send;
static CloseFn seq_close;
static pthread_once_t alsa_once = PTHREAD_ONCE_INIT;

static void bind_alsa(void) {
    void *lib = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return;
    seq_open = (OpenFn)dlsym(lib, "snd_seq_open");
    seq_name = (NameFn)dlsym(lib, "snd_seq_set_client_name");
    seq_port = (PortFn)dlsym(lib, "snd_seq_create_simple_port");
    seq_client_id = (ClientIdFn)dlsym(lib, "snd_seq_client_id");
    seq_send = (SendFn)dlsym(lib, "snd_seq_event_output_direct");
    seq_close = (CloseFn)dlsym(lib, "snd_seq_close");
}

typedef struct { uint8_t status, a, b; uint64_t at; int live; } Echo;
typedef struct {
    TbEngine engine;
    TbGrooveWorkspace groove;
    TbDevices devices;
    TbMpcExt mpc_ext;
    TbMpcExtSnap mpc_snap;
    unsigned mpc_snap_gen;
    int mpc_play_row[TB_MPC_EXT_MAX_COLS];
    int mpc_playing;
    double mpc_ppq;
    uint64_t native_chord_ms;
    int native_chord_track, native_chord_step;
    TbMpcLane native_base[TB_MPC_EXT_MAX_COLS];
    uint32_t native_base_epoch, native_base_row, native_ruled_mask;
    uint64_t native_rule_sig;
    uint64_t native_last_out_hash[TB_MPC_EXT_MAX_COLS];
    void *seq;
    int port[PORTS];
    Echo echo[ECHO_CAP];
    unsigned echo_next;
    uint64_t frames;
    int audition_note, audition_input_note, audition_channel, audition_release_pending;
    uint64_t audition_destination;
    uint8_t note_routes[PORTS], bend_routes[PORTS]; /* direct device and shared MPC output */
    int cycle_valid;
    double cycle_start, cycle_end;
    int bar_valid, time_sig_numerator, time_sig_denominator;
    double bar_start;
    uint64_t changed, rule_changed;
    int view_mode; /* 0 = eight columns, 1 = four columns */
    uint32_t port_id;
    int port_conflict;
    int ui_mode, track_page, selection_age, advance_saved, rule_slot, rule_view;
    int rule_lamp;
    uint64_t rule_lamp_at;
    int keyboard_nav_pending;
    uint64_t keyboard_nav_at;
    uint64_t keyboard_shift_until_ms;
    int range_active, range_anchor, range_track, range_slot;
    int clipboard_notice, clipboard_notice_frames;
    int launch_progress;
    int eu_pulses[TB_TRACKS], eu_rotate[TB_TRACKS], eu_note[TB_TRACKS], eu_velocity[TB_TRACKS];
} Adapter;

static const char *CHANGED_KEYS[] = {
    "pitch", "velocity", "gate", "bend", "channel", "mute", "advance", "audition",
    "length", "division", "hits", "rate", "period", "offset", "default_vel", "default_gate",
    "bend_range", "page", "follow", "view", "group", "track_select",
    "cycle_1", "cycle_2", "cycle_3", "cycle_4", "timing", "pattern", "destination",
    "scale", "root", "swing", "ui_mode", "popup_step", "popup_track", "advance_mode", "advance_by",
    "eu_pulses", "eu_rotate", "eu_note", "eu_velocity", "roll_length", "roll_end_velocity", "key_scope", "input_scale",
    "velocity_mode", "velocity_scale", "velocity_fixed", "launch_target", "launch_mode", "launch_bars", "launch_seed", "launch_status", "track_page", "screen_mode", "row_cursor"
};
enum { CHANGED_COUNT = (int)(sizeof CHANGED_KEYS / sizeof CHANGED_KEYS[0]) };
#define CHANGED_ALL ((UINT64_C(1) << CHANGED_COUNT) - 1)
#define CHANGED_NO_CURSOR (CHANGED_ALL & ~(UINT64_C(1) << (CHANGED_COUNT - 1)))

static const char *RULE_KEYS[] = {
    "rule_page", "rule_slot", "rule_view", "rule_enabled", "rule_action", "rule_source", "rule_target",
    "rule_amount", "rule_chance", "rule_interval", "rule_int_unit", "rule_pitch", "rule_contour",
    "rule_every", "rule_every_unit", "rule_for", "rule_for_unit", "rule_offset", "rule_offset_unit",
    "rule_clock", "rule_apply", "rule_source_mode", "rule_seed", "rule_vary", "rule_vary_every",
    "rule_vary_unit", "rule_low", "rule_high", "rule_status",
    "rule_groove_amount", "rule_reach", "rule_reach_unit", "rule_direction", "rule_groove_view", "rule_lamp"
};
enum { RULE_COUNT = (int)(sizeof RULE_KEYS / sizeof RULE_KEYS[0]) };
enum { RULE_LAMP_OFF, RULE_LAMP_READY, RULE_LAMP_QUEUED, RULE_LAMP_WINDOW, RULE_LAMP_NOTICE };
#define RULE_ALL ((UINT64_C(1) << RULE_COUNT) - 1)
static void refresh_rules(Adapter *s) {
    s->rule_changed |= RULE_ALL;
    s->rule_lamp_at = 0;
}

static void refresh_rule_edit(Adapter *s, const char *key) {
    if (!strcmp(key,"rule_action")) { refresh_rules(s); return; }
    s->rule_lamp_at = 0;
    for (int i=0; i<RULE_COUNT; ++i)
        if (!strcmp(RULE_KEYS[i],key) || !strcmp(RULE_KEYS[i],"rule_status") ||
            ((!strcmp(key,"rule_enabled") || !strcmp(key,"rule_action")) &&
             (!strcmp(RULE_KEYS[i],"rule_action") || !strcmp(RULE_KEYS[i],"rule_amount") || !strcmp(RULE_KEYS[i],"rule_enabled"))))
            s->rule_changed |= UINT64_C(1)<<i;
}

static int limit(int n, int lo, int hi) { return n < lo ? lo : n > hi ? hi : n; }

static const char *rule_unit_name(int unit) {
    static const char *names[] = {"STEPS", "BEATS", "BARS", "SRC LOOPS", "DST LOOPS", "SRC NOTES", "DST NOTES"};
    return names[limit(unit, 0, 6)];
}

static const char *rule_unit_count(int unit, unsigned count) {
    static const char *singular[] = {"STEP", "BEAT", "BAR", "SRC LOOP", "DST LOOP", "SRC NOTE", "DST NOTE"};
    return count==1 ? singular[limit(unit,0,6)] : rule_unit_name(unit);
}

static const char *rule_direction_name(int direction) {
    static const char *names[] = {"EITHER", "BEFORE", "AFTER"};
    return names[direction];
}

static const char *rule_boundary_name(int boundary) {
    static const char *names[] = {"NEXT STEP", "NEXT BEAT", "NEXT BAR"};
    return names[boundary];
}

static const char *rule_action_name(int action) {
    switch (action) {
    case TB_REL_GROOVE: return "AVOID / LOCK";
    case TB_REL_BORROW: return "BORROW RHYTHM";
    case TB_REL_INTERVAL: return "INTERVAL";
    case TB_REL_CONTOUR: return "CONTOUR";
    case TB_REL_SWAP_DESTINATION: return "SWAP ROUTES";
    case TB_REL_SWAP_PITCH: return "BORROW PITCH";
    default: return "EMPTY";
    }
}

static int rule_schedule_supported(const TbRelRule *r) {
    if (r->period_unit < TB_REL_SOURCE_EVENTS) return 1;
    return r->period_unit >= TB_REL_SOURCE_EVENTS && (!r->offset || r->offset_unit == r->period_unit);
}

static int rule_source_ready(const Adapter *s, const TbRelRule *r) {
    if (r->behaviour!=TB_REL_INTERVAL && r->behaviour!=TB_REL_CONTOUR) return 1;
    const TbRelSource *notes=r->source_mode==TB_REL_PLAYED ? s->engine.relationships.played_source[r->source_track] :
                                                            s->engine.relationships.written_source[r->source_track];
    return notes[0].valid && (r->behaviour!=TB_REL_CONTOUR || notes[1].valid);
}

/* All controls edit the desired copy. The engine applies the complete rule at
 * its selected musical boundary, rather than exposing half an edit at once. */
static void native_apply_rules(Adapter *s);
static int set_rule_param(Adapter *s, const char *key, int v) {
    if (!strncmp(key, "ruleline_", 9)) {
        char *end; long row = strtol(key + 9, &end, 10);
        if (end == key + 9 || row < 1 || row > 40 || (*end && strcmp(end, "_on"))) return 1;
        if (!*end && v) {
            int slot=(s->rule_slot / 8) * 8 + ((int)row - 1) / 5;
            if (slot != s->rule_slot) { s->rule_slot=slot; refresh_rules(s); }
        }
        return 1;
    }
    if (strncmp(key, "rule_", 5)) return 0;
    if (!strcmp(key,"rule_slot") || !strcmp(key,"rule_page")) {
        int slot = !strcmp(key,"rule_slot") ? limit(v,1,TB_REL_RULES)-1 : limit(v,0,1)*8 + s->rule_slot%8;
        if (slot != s->rule_slot) { s->rule_slot=slot; refresh_rules(s); }
        return 1;
    }
    if (!strcmp(key,"rule_view")) {
        v=limit(v,0,2); if (s->rule_view != v) { s->rule_view=v; refresh_rules(s); }
        return 1;
    }
    TbRelRule r=s->engine.relationships.desired.rule[s->rule_slot];
    if (!strcmp(key,"rule_enabled")) {
        r.enabled=v!=0;
        if (r.enabled && r.behaviour==TB_REL_NONE) { r.behaviour=TB_REL_INTERVAL; if (!r.amount) r.amount=100; }
    } else if (!strcmp(key,"rule_action")) {
        static const uint8_t actions[]={TB_REL_NONE,TB_REL_INTERVAL,TB_REL_CONTOUR,TB_REL_SWAP_DESTINATION,TB_REL_SWAP_PITCH,TB_REL_GROOVE,TB_REL_BORROW};
        uint8_t action=actions[limit(v,0,6)];
        if (action==TB_REL_GROOVE && r.behaviour!=TB_REL_GROOVE) r.amount=0;
        else if (action!=TB_REL_NONE && action!=r.behaviour) {
            /* Avoid/Lock's centre is neutral. It is not an intentional 0%
             * setting for the new action. Preserve any nonzero strength. */
            if ((r.behaviour==TB_REL_NONE || r.behaviour==TB_REL_GROOVE) && !r.amount) r.amount=100;
            else if (r.behaviour==TB_REL_GROOVE && r.amount<0) r.amount=(int8_t)-r.amount;
        }
        if (action==TB_REL_SWAP_PITCH && r.behaviour!=TB_REL_SWAP_PITCH) r.match_mode=0;
        r.behaviour=action;
        if (action==TB_REL_NONE) r.enabled=0;
    } else if (!strcmp(key,"rule_source")) r.source_track=(uint8_t)(limit(v,1,8)-1);
    else if (!strcmp(key,"rule_target")) r.target_track=(uint8_t)(limit(v,1,8)-1);
    else if (!strcmp(key,"rule_amount")) {
        if (r.behaviour==TB_REL_GROOVE || (r.amount<0 && v==-r.amount)) return 1;
        r.amount=(int8_t)limit(v,0,100);
    }
    else if (!strcmp(key,"rule_groove_amount") && r.behaviour==TB_REL_GROOVE) r.amount=(int8_t)limit(v,-100,100);
    else if (!strcmp(key,"rule_reach") && r.behaviour==TB_REL_GROOVE) {
        if (r.reach>TB_GROOVE_REACH && v==TB_GROOVE_REACH) return 1;
        r.reach=(uint16_t)limit(v,0,TB_GROOVE_REACH);
    }
    else if (!strcmp(key,"rule_reach_unit") && r.behaviour==TB_REL_GROOVE) r.reach_unit=(uint8_t)limit(v,0,2);
    else if (!strcmp(key,"rule_direction") && r.behaviour==TB_REL_GROOVE) r.direction=(uint8_t)limit(v,0,2);
    else if (!strcmp(key,"rule_chance")) r.chance=(uint8_t)limit(v,0,100);
    else if (!strcmp(key,"rule_interval")) r.interval=(int16_t)limit(v,-127,127);
    else if (!strcmp(key,"rule_int_unit")) r.interval_unit=(uint8_t)limit(v,0,1);
    else if (!strcmp(key,"rule_pitch")) r.pitch_mode=(uint8_t)limit(v,0,1);
    else if (!strcmp(key,"rule_contour")) r.contour_mode=(uint8_t)limit(v,0,1);
    else if (!strcmp(key,"rule_every")) { if (r.every>64 && v==64) return 1; r.every=(uint16_t)limit(v,1,64); }
    else if (!strcmp(key,"rule_every_unit")) r.period_unit=(uint8_t)limit(v,0,6);
    else if (!strcmp(key,"rule_for")) { if (r.duration>64 && v==64) return 1; r.duration=(uint16_t)limit(v,1,64); }
    else if (!strcmp(key,"rule_for_unit")) r.duration_unit=(uint8_t)limit(v,0,6);
    else if (!strcmp(key,"rule_offset")) { if (r.offset>64 && v==64) return 1; r.offset=(uint16_t)limit(v,0,64); }
    else if (!strcmp(key,"rule_offset_unit")) r.offset_unit=(uint8_t)limit(v,0,6);
    else if (!strcmp(key,"rule_clock")) r.clock_track=(uint8_t)(limit(v,1,8)-1);
    else if (!strcmp(key,"rule_apply")) r.apply_boundary=(uint8_t)limit(v,0,2);
    else if (!strcmp(key,"rule_source_mode")) r.source_mode=(uint8_t)limit(v,0,1);
    else if (!strcmp(key,"rule_seed")) { if (r.seed>65535 && v==65535) return 1; r.seed=(uint32_t)limit(v,1,65535); }
    else if (!strcmp(key,"rule_vary")) r.variation_mode=(uint8_t)limit(v,0,1);
    else if (!strcmp(key,"rule_vary_every")) { if (r.variation_every>64 && v==64) return 1; r.variation_every=(uint16_t)limit(v,1,64); }
    else if (!strcmp(key,"rule_vary_unit")) r.variation_unit=(uint8_t)limit(v,0,6);
    else if (!strcmp(key,"rule_low")) r.note_low=(uint8_t)limit(v,0,r.note_high);
    else if (!strcmp(key,"rule_high")) r.note_high=(uint8_t)limit(v,r.note_low,127);
    else return 1;
    if (!tb_rel_rule_equal(&r,&s->engine.relationships.desired.rule[s->rule_slot]) &&
        tb_relationship_edit(&s->engine,s->rule_slot,&r)) {
        refresh_rule_edit(s,key);
        if (s->mpc_snap.connected) native_apply_rules(s);
    }
    return 1;
}

static uint64_t monotonic_ms(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return 0;
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static int keyboard_shift_active(const Adapter *s) {
    uint64_t now = monotonic_ms();
    return now && s->keyboard_shift_until_ms >= now;
}

static unsigned port_id_check(uint32_t id) {
    return (unsigned)(id ^ (id >> 8) ^ (id >> 16) ^ (id >> 24) ^ 0xa5u) & 0xffu;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 16-byte identity envelope; the enclosed pattern bank has its own CRC. */
static int parse_port_envelope(const char *text, uint32_t *id) {
    if (strlen(text) < 17 || strncmp(text, "TBP:", 4) || text[12] != ':' || text[15] != ':') return 0;
    uint32_t value = 0;
    for (int i = 4; i < 12; ++i) { int h = hex_digit(text[i]); if (h < 0) return 0; value = (value << 4) | (unsigned)h; }
    int hi = hex_digit(text[13]), lo = hex_digit(text[14]);
    if (!value || hi < 0 || lo < 0 || (unsigned)(hi * 16 + lo) != port_id_check(value)) return 0;
    *id = value;
    return 1;
}

static int send_one(Adapter *s, int port, uint64_t destination, uint8_t status, uint8_t a, uint8_t b) {
    if (!s->seq || !seq_send || port < 0 || port >= PORTS || s->port[port] < 0) return 0;
    SeqEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.queue = SEQ_DIRECT;
    ev.source.port = (unsigned char)s->port[port];
    if (destination) {
        unsigned address = tb_devices_address(&s->devices, destination);
        if (!address) return 0;
        --address; ev.dest.client = (unsigned char)(address >> 8); ev.dest.port = (unsigned char)address;
    } else { ev.dest.client = SEQ_SUBS; ev.dest.port = SEQ_UNKNOWN; }
    int ch = status & 15;
    switch (status & 0xf0) {
    case 0x80: case 0x90:
        ev.type = (status & 0xf0) == 0x80 ? EV_NOTEOFF : EV_NOTEON;
        ev.data.note.channel = (unsigned char)ch;
        ev.data.note.note = a;
        ev.data.note.velocity = b;
        break;
    case 0xe0:
        ev.type = EV_PITCHBEND;
        ev.data.control.channel = (unsigned char)ch;
        ev.data.control.value = (((int)b << 7) | a) - 8192;
        break;
    default: return 0;
    }
    if (seq_send(s->seq, &ev) < 0) return 0;
    Echo *e = &s->echo[s->echo_next++ % ECHO_CAP];
    *e = (Echo){status, a, b, s->frames, 1};
    return 1;
}

/* A direct device does not replace the shared instance output. Remember which
 * endpoints accepted each note/bend so a partial failure can be retried without
 * repeatedly releasing a note that has already been released on the other. */
static int send_destination(Adapter *s, int port, uint64_t destination, uint8_t status, uint8_t a, uint8_t b) {
    if (port < 0 || port >= PORTS) return 0;
    enum { DIRECT = 1, SHARED = 2 };
    int kind = status & 0xf0;
    int releasing = kind == 0x80 || (kind == 0x90 && !b) ||
                    (kind == 0xe0 && a == 0 && b == 64);
    uint8_t *routes = kind == 0xe0 ? &s->bend_routes[port] : &s->note_routes[port];
    if (releasing) {
        if ((*routes & DIRECT) && send_one(s, port, destination, status, a, b)) *routes &= ~DIRECT;
        if ((*routes & SHARED) && send_one(s, port, 0, status, a, b)) *routes &= ~SHARED;
        return *routes == 0;
    }
    uint8_t sent = 0;
    if (destination && send_one(s, port, destination, status, a, b)) sent |= DIRECT;
    if (send_one(s, port, 0, status, a, b)) sent |= SHARED;
    *routes = sent;
    return sent != 0;
}

static int send_midi(void *ctx, int port, uint8_t status, uint8_t a, uint8_t b, int offset) {
    Adapter *s = ctx;
    (void)offset; /* ALSA direct delivery has block, not sample, resolution. */
    uint64_t destination = 0;
    if (port >= 0 && port < TB_TRACKS) {
        TbVoice *voice = &s->engine.voice[port];
        destination = voice->destination;
    }
    return send_destination(s, port, destination, status, a, b);
}

static int is_echo(Adapter *s, const uint8_t *m) {
    for (int i = 0; i < ECHO_CAP; ++i) {
        Echo *e = &s->echo[i];
        if (e->live && s->frames - e->at <= ECHO_FRAMES &&
            e->status == m[0] && e->a == m[1] && e->b == m[2])
            return 1;
    }
    return 0;
}

static void audition_off(Adapter *s) {
    if (s->audition_note < 0) return;
    if (send_destination(s, TB_TRACKS, s->audition_destination,
                         0x80 | s->audition_channel, s->audition_note, 0)) {
        s->audition_note = -1;
        s->audition_input_note = -1;
        s->audition_release_pending = 0;
    } else {
        s->audition_release_pending = 1;
    }
}

static pthread_mutex_t port_identity_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t random_port_identity(void) {
    uint32_t id = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) { if (read(fd, &id, sizeof id) != (ssize_t)sizeof id) id = 0; close(fd); }
    if (!id) {
        struct timespec now = {0};
        clock_gettime(CLOCK_MONOTONIC, &now);
        id = (uint32_t)now.tv_nsec ^ ((uint32_t)now.tv_sec << 12) ^ ((uint32_t)getpid() << 3);
    }
    return id ? id : 1;
}

/* MPC detects a client rename. A saved ID is restored while ignoring our own
 * client; if another instance already owns it, choose a different ID safely. */
static int assign_port_identity(Adapter *s, uint32_t preferred) {
    pthread_mutex_lock(&port_identity_lock);
    int own = s->seq && seq_client_id ? seq_client_id(s->seq) : -1;
    FILE *clients = fopen("/proc/asound/seq/clients", "r");
    uint32_t chosen = tb_port_identity(clients, preferred, own);
    if (clients) fclose(clients);
    int ok = chosen != 0;
    if (ok && s->seq && seq_name) {
        char name[32]; snprintf(name, sizeof name, "TrackerBoy %08x", (unsigned)chosen);
        ok = seq_name(s->seq, name) >= 0;
    }
    if (ok) { s->port_conflict = preferred && chosen != preferred; s->port_id = chosen; }
    pthread_mutex_unlock(&port_identity_lock);
    return ok;
}

static void open_ports(Adapter *s) {
    for (int i = 0; i < PORTS; ++i) s->port[i] = -1;
    pthread_once(&alsa_once, bind_alsa);
    if (!seq_open || !seq_name || !seq_port || !seq_send || !seq_close || !seq_client_id) return;
    /* SND_SEQ_NONBLOCK: never wait for a full MIDI output pool. */
    if (seq_open(&s->seq, "default", 1, 1) < 0 || !s->seq) { s->seq = NULL; return; }
    if (!assign_port_identity(s, s->port_id)) return;
    int port = seq_port(s->seq, "Output", (1u << 0) | (1u << 5), (1u << 1) | (1u << 20));
    if (port >= 0) for (int i = 0; i < PORTS; ++i) s->port[i] = port;
}

static int sync_mpc_ext(Adapter *s) {
    tb_mpc_ext_set_row(&s->mpc_ext, (unsigned)s->engine.active_slot); /* P1 = Row 0 (Main), P2..P8 = Clip Matrix R1..R7 */
    if (!tb_mpc_ext_active(&s->mpc_ext)) {
        if (s->mpc_snap.connected) {
            memset(&s->mpc_snap, 0, sizeof s->mpc_snap);
            s->native_ruled_mask = 0;
            s->native_rule_sig = 0;
            s->changed |= CHANGED_ALL;
        }
        return 0;
    }
    unsigned gen = tb_mpc_ext_generation(&s->mpc_ext);
    if (gen != s->mpc_snap_gen || !s->mpc_snap.connected) {
        TbMpcExtSnap fresh;
        if (tb_mpc_ext_snapshot(&s->mpc_ext, &fresh)) {
            int context_reset = (!s->mpc_snap.connected ||
                                 fresh.epoch != s->native_base_epoch ||
                                 fresh.row != s->native_base_row);
            s->mpc_snap = fresh;
            s->mpc_snap_gen = gen;
            if (context_reset) {
                s->native_base_epoch = fresh.epoch;
                s->native_base_row = fresh.row;
                s->native_ruled_mask = 0;
                s->native_rule_sig = 0;
                memset(s->native_last_out_hash, 0, sizeof s->native_last_out_hash);
                for (int t = 0; t < TB_MPC_EXT_MAX_COLS; ++t) {
                    s->native_base[t] = fresh.lane[t];
                }
            } else {
                for (int t = 0; t < TB_MPC_EXT_MAX_COLS; ++t) {
                    if (!(s->native_ruled_mask & (1u << t))) {
                        s->native_base[t] = fresh.lane[t];
                    } else {
                        /* Keep original pre-rule notes frozen, but track metadata/length. */
                        s->native_base[t].valid = fresh.lane[t].valid;
                        s->native_base[t].mpc_col = fresh.lane[t].mpc_col;
                        s->native_base[t].length = fresh.lane[t].length;
                        s->native_base[t].has_clip = fresh.lane[t].has_clip;
                        memcpy(s->native_base[t].track_name, fresh.lane[t].track_name, sizeof s->native_base[t].track_name);
                        memcpy(s->native_base[t].track_type, fresh.lane[t].track_type, sizeof s->native_base[t].track_type);
                    }
                }
            }
            native_apply_rules(s);
            s->changed |= CHANGED_ALL;
        }
    }
    return s->mpc_snap.connected != 0;
}

static TbMpcLane *native_selected_lane(Adapter *s) {
    TbPattern *p = &s->engine.pattern;
    if (!s->mpc_snap.connected || p->selected_track >= TB_MPC_EXT_MAX_COLS) return NULL;
    TbMpcLane *ml = &s->mpc_snap.lane[p->selected_track];
    return ml->valid ? ml : NULL;
}

static void native_step_range(int step, int64_t *t0, int64_t *t1) {
    int64_t lo = (int64_t)step * 240 - 120;
    if (lo < 0) lo = 0;
    *t0 = lo;
    *t1 = (int64_t)step * 240 + 120;
}

static TbMpcVoice native_make_voice(int step, int note, int vel, int gate, int timing_pct, int prob) {
    TbMpcVoice v;
    memset(&v, 0, sizeof v);
    int off_ticks = (int)lround((double)limit(timing_pct, -50, 50) * 240.0 / 100.0);
    int64_t tick = (int64_t)step * 240 + (int64_t)off_ticks;
    if (tick < 0) {
        off_ticks = -step * 240;
        timing_pct = (int)lround((double)off_ticks * 100.0 / 240.0);
    }
    v.note = (int16_t)limit(note, 0, 127);
    v.velocity = (uint8_t)limit(vel, 1, 127);
    v.gate = (uint8_t)limit(gate, 1, 200);
    v.prob = (uint8_t)limit(prob, 0, 100);
    v.timing = (int8_t)limit(timing_pct, -50, 50);
    v.timing_set = (uint8_t)(off_ticks != 0 ? 1 : 0);
    v.tick_off = (int16_t)limit(off_ticks, -120, 119);
    return v;
}

static void native_voice_to_raw(int step, const TbMpcVoice *v, TbMpcRawNote *rn) {
    int64_t tick = (int64_t)step * 240 + (int64_t)v->tick_off;
    if (tick < 0) tick = 0;
    int64_t len = (int64_t)lround((double)limit(v->gate ? v->gate : 100, 1, 200) * 240.0 / 100.0);
    if (len < 1) len = 1;
    rn->tick = tick;
    rn->length = len;
    rn->note = (uint8_t)limit(v->note, 0, 127);
    rn->vel = (uint8_t)limit(v->velocity ? v->velocity : 100, 1, 127);
    rn->prob = (uint8_t)limit(v->prob, 0, 100);
}

static int native_cell_insert_voice(TbMpcCell *mc, const TbMpcVoice *v) {
    for (unsigned i = 0; i < mc->count; ++i) {
        if (mc->voice[i].note == v->note) return 0; /* duplicate pitch */
    }
    if (mc->count >= TB_MPC_EXT_MAX_VOICES) return 0;
    unsigned pos = mc->count;
    while (pos > 0 && mc->voice[pos - 1].note > v->note) {
        mc->voice[pos] = mc->voice[pos - 1];
        pos--;
    }
    mc->voice[pos] = *v;
    mc->count++;
    return 1;
}

static void native_commit_cell(Adapter *s, TbMpcLane *ml, int step, const TbMpcCell *next_cell) {
    if (!ml || step < 0 || step >= TB_MPC_EXT_MAX_STEPS) return;
    TbMpcCell *mc = &ml->step[step];
    int64_t del_t0 = 0, del_t1 = 0;
    if (mc->count > 0) native_step_range(step, &del_t0, &del_t1);

    TbMpcRawNote adds[TB_MPC_EXT_MAX_VOICES];
    unsigned cnt = next_cell ? next_cell->count : 0;
    if (cnt > TB_MPC_EXT_MAX_VOICES) cnt = TB_MPC_EXT_MAX_VOICES;
    for (unsigned i = 0; i < cnt; ++i) {
        native_voice_to_raw(step, &next_cell->voice[i], &adds[i]);
    }

    if (next_cell && cnt > 0) {
        *mc = *next_cell;
        mc->count = (uint8_t)cnt;
        ml->has_clip = 1;
    } else {
        memset(mc, 0, sizeof *mc);
        for (int i = 0; i < TB_MPC_EXT_MAX_VOICES; ++i) mc->voice[i].note = -1;
    }

    if (del_t1 > del_t0 || cnt > 0) {
        int ti = (int)(ml - s->mpc_snap.lane);
        if (ti >= 0 && ti < TB_MPC_EXT_MAX_COLS) {
            s->native_base[ti].step[step] = *mc;
            s->native_base[ti].has_clip = ml->has_clip;
            s->native_rule_sig = 0;
        }
        (void)tb_mpc_ext_queue_replace(&s->mpc_ext, ml->mpc_col, s->mpc_snap.row,
                                       s->mpc_snap.epoch, -1, del_t0, del_t1,
                                       cnt, cnt ? adds : NULL);
        s->changed |= CHANGED_ALL;
        native_apply_rules(s);
    }
}

static void native_stack_voice(Adapter *s, TbMpcLane *ml, int step, const TbMpcVoice *v) {
    if (!ml || step < 0 || step >= TB_MPC_EXT_MAX_STEPS) return;
    TbMpcCell *mc = &ml->step[step];
    if (!native_cell_insert_voice(mc, v)) return;
    ml->has_clip = 1;
    int ti = (int)(ml - s->mpc_snap.lane);
    if (ti >= 0 && ti < TB_MPC_EXT_MAX_COLS) {
        s->native_base[ti].step[step] = *mc;
        s->native_base[ti].has_clip = 1;
        s->native_rule_sig = 0;
    }
    TbMpcRawNote rn;
    native_voice_to_raw(step, v, &rn);
    (void)tb_mpc_ext_queue_replace(&s->mpc_ext, ml->mpc_col, s->mpc_snap.row,
                                   s->mpc_snap.epoch, -1, 0, 0, 1, &rn);
    s->changed |= CHANGED_ALL;
    native_apply_rules(s);
}

static int native_is_host_track_note(const Adapter *s, uint8_t note, uint8_t vel) {
    if (!s->mpc_snap.connected || !s->mpc_playing) return 0;
    if (s->mpc_snap.self_note_count == 0 || s->mpc_snap.self_len_ticks <= 0) return 0;
    int64_t len_t = s->mpc_snap.self_len_ticks;
    int64_t cur_t = (int64_t)llround(s->mpc_ppq * 960.0);
    cur_t = ((cur_t % len_t) + len_t) % len_t;
    for (uint32_t i = 0; i < s->mpc_snap.self_note_count; ++i) {
        const TbMpcSelfNote *sn = &s->mpc_snap.self_note[i];
        if (sn->note != note || sn->vel != vel) continue;
        int64_t st = ((sn->tick % len_t) + len_t) % len_t;
        int64_t d = llabs(cur_t - st);
        if (d > len_t / 2) d = len_t - d;
        if (d <= 180) return 1;
    }
    return 0;
}

static uint64_t fnv_mix(uint64_t h, const void *data, size_t len) {
    const uint8_t *p = data;
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint64_t)p[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static uint32_t native_lane_to_raw(const TbMpcLane *ml, TbMpcRawNote *out, uint32_t cap) {
    uint32_t n = 0;
    int max_s = ml->length > 0 && ml->length <= TB_MPC_EXT_MAX_STEPS ? ml->length : TB_MPC_EXT_MAX_STEPS;
    for (int st = 0; st < max_s; ++st) {
        const TbMpcCell *mc = &ml->step[st];
        for (unsigned k = 0; k < mc->count && n < cap; ++k) {
            native_voice_to_raw(st, &mc->voice[k], &out[n++]);
        }
    }
    return n;
}

static uint64_t native_raw_hash(uint8_t length, const TbMpcRawNote *notes, uint32_t count) {
    uint64_t h = UINT64_C(14695981039346656037);
    h = fnv_mix(h, &length, sizeof length);
    h = fnv_mix(h, &count, sizeof count);
    if (count > 0) h = fnv_mix(h, notes, (size_t)count * sizeof *notes);
    return h ? h : 1u;
}

static size_t native_lane_to_rel(const TbMpcLane *ml, int track_idx, TbRelNote *out, size_t cap) {
    size_t n = 0;
    int max_s = ml->length > 0 && ml->length <= TB_MPC_EXT_MAX_STEPS ? ml->length : TB_MPC_EXT_MAX_STEPS;
    for (int st = 0; st < max_s && n < cap; ++st) {
        const TbMpcCell *mc = &ml->step[st];
        if (mc->count == 0) continue;
        const TbMpcVoice *v0 = &mc->voice[0];
        TbRelNote *rn = &out[n++];
        memset(rn, 0, sizeof *rn);
        rn->beat = (double)st * 0.25 + (double)v0->tick_off / 960.0;
        if (rn->beat < 0.0) rn->beat = 0.0;
        rn->track = (uint8_t)track_idx;
        rn->row = (uint8_t)st;
        rn->step.note = v0->note;
        rn->step.velocity = v0->velocity;
        rn->step.gate = v0->gate;
        rn->step.timing = v0->timing;
        rn->step.timing_set = v0->timing_set;
        rn->sounding_note = v0->note;
    }
    return n;
}

static double native_unit_beats(const Adapter *s, const TbRelRule *r, uint8_t unit) {
    double bar_b = (s->time_sig_numerator > 0 && s->time_sig_denominator > 0)
        ? 4.0 * (double)s->time_sig_numerator / (double)s->time_sig_denominator : 4.0;
    switch (unit) {
    case 0: return 0.25; /* STEPS */
    case 1: return 1.0;  /* BEATS */
    case 2: return bar_b;/* BARS */
    case 3: {
        int st = r->source_track < TB_MPC_EXT_MAX_COLS && s->native_base[r->source_track].length
            ? s->native_base[r->source_track].length : 16;
        return (double)st * 0.25;
    }
    case 4: {
        int dt = r->target_track < TB_MPC_EXT_MAX_COLS && s->native_base[r->target_track].length
            ? s->native_base[r->target_track].length : 16;
        return (double)dt * 0.25;
    }
    default: return 0.25;
    }
}

static void native_rule_window_epoch(const Adapter *s, const TbRelRule *r, int *in_window, uint32_t *epoch) {
    *in_window = 0;
    *epoch = 0;
    if (!r->enabled || r->behaviour == TB_REL_NONE || !r->chance) return;
    if (r->behaviour == TB_REL_GROOVE ? (r->amount == 0) : (r->amount <= 0)) return;
    if (!s->mpc_playing) {
        *in_window = 1;
        return;
    }
    double ppq = s->mpc_ppq >= 0.0 ? s->mpc_ppq : 0.0;
    double period_b = (double)(r->every ? r->every : 1u) * native_unit_beats(s, r, r->period_unit);
    double dur_b = (double)(r->duration ? r->duration : 1u) * native_unit_beats(s, r, r->duration_unit);
    double off_b = (double)r->offset * native_unit_beats(s, r, r->offset_unit);
    int win = 1;
    if (period_b > 0.0) {
        if (ppq + 1e-6 < off_b) win = 0;
        else {
            double phase = fmod(ppq - off_b + 1e-9, period_b);
            if (phase < 0.0) phase += period_b;
            win = (phase < dur_b - 1e-6);
        }
    }
    uint32_t ep = 0;
    if (r->variation_mode == TB_REL_EVOLVE) {
        double vb = (double)(r->variation_every ? r->variation_every : 1u) * native_unit_beats(s, r, r->variation_unit);
        if (vb > 0.0) ep = (uint32_t)(ppq / vb);
    }
    if (win && r->chance < 100 &&
        !tb_rel_selected(r->seed ^ 0x5a3cu, ep, r->target_track, 0, r->chance)) {
        win = 0;
    }
    *in_window = win;
    *epoch = ep;
}

static void native_place_cell_at_beat(TbMpcLane *dst, double beat, const TbMpcCell *src_cell) {
    int len_steps = dst->length > 0 && dst->length <= TB_MPC_EXT_MAX_STEPS ? dst->length : 16;
    int64_t len_ticks = (int64_t)len_steps * 240;
    int64_t tick = (int64_t)llround(beat * 960.0);
    tick = ((tick % len_ticks) + len_ticks) % len_ticks;
    int step = (int)((tick + 120) / 240) % len_steps;
    int off = (int)(tick - (int64_t)step * 240);
    if (off < -120) off = -120;
    if (off > 119) off = 119;
    int timing_pct = limit((int)lround((double)off * 100.0 / 240.0), -50, 50);
    TbMpcCell *target = &dst->step[step];
    for (unsigned k = 0; k < src_cell->count; ++k) {
        TbMpcVoice v = src_cell->voice[k];
        v.tick_off = (int16_t)off;
        v.timing = (int8_t)timing_pct;
        v.timing_set = (uint8_t)(off != 0 ? 1 : 0);
        (void)native_cell_insert_voice(target, &v);
    }
}

static void native_apply_rules(Adapter *s) {
    if (!s->mpc_snap.connected) return;

    /* Populate relationship source history from native baselines so rule_source_ready()
     * and rule_status reflect live native clips cleanly. */
    for (int t = 0; t < TB_MPC_EXT_MAX_COLS; ++t) {
        const TbMpcLane *bl = &s->native_base[t];
        int found = 0;
        memset(s->engine.relationships.written_source[t], 0, sizeof s->engine.relationships.written_source[t]);
        memset(s->engine.relationships.played_source[t], 0, sizeof s->engine.relationships.played_source[t]);
        if (bl->valid) {
            int max_s = bl->length > 0 && bl->length <= TB_MPC_EXT_MAX_STEPS ? bl->length : 16;
            for (int st = 0; st < max_s && found < 2; ++st) {
                if (bl->step[st].count > 0) {
                    TbRelSource src = { (double)st * 0.25, bl->step[st].voice[0].note, 1 };
                    s->engine.relationships.written_source[t][found] = src;
                    s->engine.relationships.played_source[t][found] = src;
                    found++;
                }
            }
        }
    }

    int win[TB_REL_RULES];
    uint32_t ep[TB_REL_RULES];
    uint64_t sig = UINT64_C(14695981039346656037);
    sig = fnv_mix(sig, &s->mpc_snap.epoch, sizeof s->mpc_snap.epoch);
    sig = fnv_mix(sig, &s->mpc_snap.row, sizeof s->mpc_snap.row);
    for (int i = 0; i < TB_REL_RULES; ++i) {
        const TbRelRule *r = &s->engine.relationships.active.rule[i];
        native_rule_window_epoch(s, r, &win[i], &ep[i]);
        sig = fnv_mix(sig, r, sizeof *r);
        sig = fnv_mix(sig, &win[i], sizeof win[i]);
        sig = fnv_mix(sig, &ep[i], sizeof ep[i]);
    }
    for (int t = 0; t < TB_MPC_EXT_MAX_COLS; ++t) {
        sig = fnv_mix(sig, &s->native_base[t].length, sizeof s->native_base[t].length);
        sig = fnv_mix(sig, s->native_base[t].step, sizeof s->native_base[t].step);
        sig = fnv_mix(sig, &s->engine.pattern.track[t].scale, sizeof s->engine.pattern.track[t].scale);
        sig = fnv_mix(sig, &s->engine.pattern.track[t].root, sizeof s->engine.pattern.track[t].root);
    }
    sig = fnv_mix(sig, &s->engine.pattern.global_key, sizeof s->engine.pattern.global_key);
    sig = fnv_mix(sig, &s->engine.pattern.global_scale, sizeof s->engine.pattern.global_scale);
    sig = fnv_mix(sig, &s->engine.pattern.global_root, sizeof s->engine.pattern.global_root);
    if (!sig) sig = 1u;
    if (sig == s->native_rule_sig) return;
    s->native_rule_sig = sig;

    TbMpcLane work[TB_MPC_EXT_MAX_COLS];
    for (int t = 0; t < TB_MPC_EXT_MAX_COLS; ++t) work[t] = s->native_base[t];

    uint32_t new_ruled = 0;
    TbRelNote src_n[TB_STEPS], dst_n[TB_STEPS], out_n[TB_STEPS];
    for (int i = 0; i < TB_REL_RULES; ++i) {
        if (!win[i]) continue;
        const TbRelRule *r = &s->engine.relationships.active.rule[i];
        int src = r->source_track, dst = r->target_track;
        if (src >= TB_MPC_EXT_MAX_COLS || dst >= TB_MPC_EXT_MAX_COLS) continue;
        if (!work[src].valid || !work[dst].valid) continue;

        size_t ns = native_lane_to_rel(&work[src], src, src_n, TB_STEPS);
        size_t nd = native_lane_to_rel(&work[dst], dst, dst_n, TB_STEPS);

        if (r->behaviour == TB_REL_INTERVAL || r->behaviour == TB_REL_CONTOUR ||
            r->behaviour == TB_REL_SWAP_PITCH) {
            if (ns == 0 || nd == 0) continue;
            size_t no = tb_rel_apply_pitch(r, &s->engine.pattern, src_n, ns, dst_n, nd,
                                           NULL, out_n, TB_STEPS, ep[i]);
            for (size_t k = 0; k < no && k < nd; ++k) {
                int st = out_n[k].row;
                if (st < 0 || st >= TB_MPC_EXT_MAX_STEPS) continue;
                int delta = out_n[k].sounding_note - dst_n[k].sounding_note;
                if (delta != 0) {
                    TbMpcCell *mc = &work[dst].step[st];
                    for (unsigned v = 0; v < mc->count; ++v) {
                        mc->voice[v].note = (int16_t)limit(mc->voice[v].note + delta, 0, 127);
                    }
                }
            }
            new_ruled |= (1u << dst);
        } else if (r->behaviour == TB_REL_GROOVE) {
            if (src == dst || ns == 0 || nd == 0) continue;
            unsigned reach_steps = r->reach;
            if (r->reach_unit == 1) reach_steps *= 4u;
            else if (r->reach_unit == 2) reach_steps *= 16u;
            if (reach_steps < 1u) reach_steps = 1u;
            if (reach_steps > TB_GROOVE_REACH) reach_steps = TB_GROOVE_REACH;
            size_t no = tb_rel_canonical_groove(r, src_n, ns, dst_n, nd, NULL,
                                                out_n, TB_STEPS, 0.25, reach_steps, ep[i]);
            if (no == nd) {
                TbMpcLane moved = work[dst];
                for (int st = 0; st < TB_MPC_EXT_MAX_STEPS; ++st) {
                    moved.step[st].count = 0;
                    for (int v = 0; v < TB_MPC_EXT_MAX_VOICES; ++v) moved.step[st].voice[v].note = -1;
                }
                for (size_t k = 0; k < no; ++k) {
                    int old_st = dst_n[k].row;
                    if (old_st >= 0 && old_st < TB_MPC_EXT_MAX_STEPS && work[dst].step[old_st].count > 0) {
                        native_place_cell_at_beat(&moved, out_n[k].beat, &work[dst].step[old_st]);
                    }
                }
                work[dst] = moved;
                new_ruled |= (1u << dst);
            }
        } else if (r->behaviour == TB_REL_BORROW) {
            if (src == dst || ns == 0 || nd == 0) continue;
            size_t no = tb_rel_borrow(src_n, ns, dst_n, nd, out_n, TB_STEPS);
            if (no <= TB_STEPS) {
                TbMpcLane moved = work[dst];
                for (int st = 0; st < TB_MPC_EXT_MAX_STEPS; ++st) {
                    moved.step[st].count = 0;
                    for (int v = 0; v < TB_MPC_EXT_MAX_VOICES; ++v) moved.step[st].voice[v].note = -1;
                }
                unsigned amt = (unsigned)abs(r->amount);
                for (size_t k = 0; k < no; ++k) {
                    int old_st = out_n[k].row;
                    if (old_st < 0 || old_st >= TB_MPC_EXT_MAX_STEPS) continue;
                    double target_beat = tb_rel_selected(r->seed, ep[i], (uint8_t)dst, (uint8_t)k, amt)
                        ? out_n[k].beat : (double)old_st * 0.25;
                    native_place_cell_at_beat(&moved, target_beat, &work[dst].step[old_st]);
                }
                work[dst] = moved;
                new_ruled |= (1u << dst);
            }
        } else if (r->behaviour == TB_REL_SWAP_DESTINATION) {
            if (src == dst) continue;
            unsigned amt = (unsigned)abs(r->amount);
            int max_s = work[dst].length > work[src].length ? work[dst].length : work[src].length;
            if (max_s <= 0 || max_s > TB_MPC_EXT_MAX_STEPS) max_s = 16;
            for (int st = 0; st < max_s; ++st) {
                if (tb_rel_selected(r->seed, ep[i], (uint8_t)dst, (uint8_t)st, amt)) {
                    TbMpcCell tmp = work[src].step[st];
                    work[src].step[st] = work[dst].step[st];
                    work[dst].step[st] = tmp;
                }
            }
            new_ruled |= (1u << src) | (1u << dst);
        }
    }

    uint32_t affected = new_ruled | s->native_ruled_mask;
    TbMpcRawNote raw[TB_MPC_EXT_MAX_NOTES];
    for (int t = 0; t < TB_MPC_EXT_MAX_COLS; ++t) {
        if (!(affected & (1u << t))) continue;
        const TbMpcLane *chosen = (new_ruled & (1u << t)) ? &work[t] : &s->native_base[t];
        if (!chosen->valid) continue;
        uint32_t cnt = native_lane_to_raw(chosen, raw, TB_MPC_EXT_MAX_NOTES);
        uint64_t h = native_raw_hash(chosen->length, raw, cnt);
        if (h != s->native_last_out_hash[t]) {
            int64_t del_end = (int64_t)TB_MPC_EXT_MAX_STEPS * 240;
            if ((int64_t)chosen->length * 240 > del_end) del_end = (int64_t)chosen->length * 240;
            (void)tb_mpc_ext_queue_replace_clip(&s->mpc_ext, chosen->mpc_col, s->mpc_snap.row,
                                                s->mpc_snap.epoch, 0, del_end, raw, cnt);
            s->native_last_out_hash[t] = h;
            s->mpc_snap.lane[t] = *chosen;
            s->changed |= CHANGED_ALL;
        }
    }
    s->native_ruled_mask = new_ruled;
}

static void *create(const char *dir) {
    (void)dir;
    Adapter *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->audition_note = s->audition_input_note = -1;
    s->native_chord_track = s->native_chord_step = -1;
    for (int i = 0; i < TB_MPC_EXT_MAX_COLS; ++i) s->mpc_play_row[i] = -1;
    s->port_id = random_port_identity();
    s->selection_age = 44100; s->advance_saved = 1;
    for (int i = 0; i < TB_TRACKS; ++i) {
        s->eu_pulses[i] = 4; s->eu_note[i] = 60; s->eu_velocity[i] = 100;
    }
    tb_init(&s->engine, send_midi, s);
    s->engine.groove = &s->groove;
    open_ports(s);
    tb_devices_init(&s->devices);
    tb_mpc_ext_init(&s->mpc_ext);
    return s;
}

static void destroy(void *inst) {
    Adapter *s = inst;
    if (!s) return;
    tb_stop(&s->engine);
    audition_off(s);
    tb_mpc_ext_close(&s->mpc_ext);
    tb_devices_close(&s->devices);
    if (s->seq && seq_close) (void)seq_close(s->seq);
    free(s);
}

static void set_param(void *inst, const char *key, const char *val);

static void midi(void *inst, const uint8_t *m, int n) {
    Adapter *s = inst;
    if (!s || !m || n < 3) return;
    /* Two-message private navigation gesture from the optional Mac keyboard.
     * Requiring a prefix limits collisions with ordinary controller CCs. */
    if (m[0] == TB_REMOTE_STATUS && m[1] == TB_REMOTE_CC) {
        int command = m[2];
        if (command == TB_REMOTE_PREFIX) {
            s->keyboard_nav_pending = 1;
            s->keyboard_nav_at = s->frames;
        } else if (s->keyboard_nav_pending && s->frames - s->keyboard_nav_at <= 8820) {
            s->keyboard_nav_pending = 0;
            if (command == TB_REMOTE_SHIFT_DOWN) {
                uint64_t now = monotonic_ms();
                s->keyboard_shift_until_ms = now ? now + 1000 : 0;
            } else if (command == TB_REMOTE_SHIFT_UP) {
                s->keyboard_shift_until_ms = 0;
            } else if (command == TB_REMOTE_CLOSE_POPUP) {
                set_param(s, "popup_close", "1");
            } else if (s->ui_mode != 2 && (command == TB_REMOTE_UP || command == TB_REMOTE_DOWN) && keyboard_shift_active(s)) {
                TbPattern *p = &s->engine.pattern;
                TbMpcLane *ml = native_selected_lane(s);
                if (ml) {
                    const TbMpcCell *mc = &ml->step[p->selected_step];
                    if (mc->count > 0) {
                        int cur = mc->voice[0].note;
                        int next = limit(cur + (command == TB_REMOTE_UP ? 1 : -1), 0, 127);
                        if (next != cur) {
                            char value[8]; snprintf(value, sizeof value, "%d", next);
                            s->range_active = 0;
                            set_param(s, "pitch", value);
                        }
                    }
                } else {
                    TbStep *step = &p->track[p->selected_track].step[p->selected_step];
                    if (step->note >= 0) {
                        int current = tb_pattern_step_pitch(p, p->selected_track, step);
                        int next = limit(current + (command == TB_REMOTE_UP ? 1 : -1), 0, 127);
                        if (next != current) {
                            char value[8]; snprintf(value, sizeof value, "%d", next);
                            s->range_active = 0;
                            set_param(s, "pitch", value);
                        }
                    }
                }
            } else if (s->ui_mode == 2) {
                return;
            } else if (command == TB_REMOTE_OPEN_STEP) {
                set_param(s, "popup_step", "1");
            } else if (command == TB_REMOTE_UNDO || command == TB_REMOTE_REDO) {
                set_param(s, command == TB_REMOTE_UNDO ? "undo" : "redo", "1");
            } else if (command >= TB_REMOTE_CLEAR && command <= TB_REMOTE_PASTE) {
                const char *key = command == TB_REMOTE_CLEAR ? "clear" : command == TB_REMOTE_COPY ? "copy_step" : "paste_step";
                set_param(s, key, "1");
            } else if (command >= TB_REMOTE_LEFT && command <= TB_REMOTE_DOWN) {
                int track_delta = (command == TB_REMOTE_RIGHT) - (command == TB_REMOTE_LEFT);
                int row_delta = (command == TB_REMOTE_DOWN) - (command == TB_REMOTE_UP);
                tb_navigate(&s->engine, track_delta, row_delta);
                s->range_active = 0; s->selection_age = 0;
                s->changed |= CHANGED_ALL;
            }
        } else s->keyboard_nav_pending = 0;
        return;
    }
    int kind = m[0] & 0xf0;
    int is_note_off = kind == 0x80 || (kind == 0x90 && !m[2]);
    if (is_note_off && s->audition_note >= 0 && m[1] == s->audition_input_note) {
        audition_off(s);
        return;
    }
    if (is_echo(s, m)) return;
    if (kind == 0x90 && m[2]) {
        if (s->mpc_snap.connected) {
            if (native_is_host_track_note(s, m[1], m[2])) return;
            s->range_active = 0;
            TbMpcLane *ml = native_selected_lane(s);
            if (ml) {
                TbPattern *p = &s->engine.pattern;
                int note = tb_pattern_input_pitch(p, p->selected_track, m[1]);
                uint64_t now_ms = monotonic_ms();
                int is_chord = (now_ms > 0 && s->native_chord_ms > 0 &&
                                now_ms >= s->native_chord_ms &&
                                (now_ms - s->native_chord_ms) <= 80 &&
                                s->native_chord_track == p->selected_track &&
                                s->native_chord_step >= 0 &&
                                s->native_chord_step < TB_MPC_EXT_MAX_STEPS);
                if (is_chord) {
                    int step_idx = s->native_chord_step;
                    const TbMpcCell *mc = &ml->step[step_idx];
                    int gate = (mc->count > 0 && mc->voice[0].gate) ? mc->voice[0].gate : 100;
                    int timing = (mc->count > 0 && mc->voice[0].timing_set) ? mc->voice[0].timing : 0;
                    int prob = (mc->count > 0) ? mc->voice[0].prob : 100;
                    TbMpcVoice v = native_make_voice(step_idx, note, m[2], gate, timing, prob);
                    native_stack_voice(s, ml, step_idx, &v);
                    s->native_chord_ms = now_ms;
                } else {
                    int step_idx = p->selected_step;
                    const TbMpcCell *mc = &ml->step[step_idx];
                    int gate = (mc->count > 0 && mc->voice[0].gate) ? mc->voice[0].gate : 100;
                    int timing = (mc->count > 0 && mc->voice[0].timing_set) ? mc->voice[0].timing : 0;
                    int prob = (mc->count > 0) ? mc->voice[0].prob : 100;
                    TbMpcCell next_cell;
                    memset(&next_cell, 0, sizeof next_cell);
                    next_cell.count = 1;
                    next_cell.voice[0] = native_make_voice(step_idx, note, m[2], gate, timing, prob);
                    native_commit_cell(s, ml, step_idx, &next_cell);
                    s->native_chord_ms = now_ms;
                    s->native_chord_track = p->selected_track;
                    s->native_chord_step = step_idx;
                    if (p->advance > 0) {
                        int len = ml->length > 0 ? ml->length : 16;
                        int next_step = (step_idx + p->advance) % len;
                        tb_select(&s->engine, p->selected_track, next_step);
                        s->changed |= CHANGED_ALL;
                    }
                }
            }
            return;
        }
        s->range_active = 0;
        int note = tb_pattern_input_pitch(&s->engine.pattern, s->engine.pattern.selected_track, m[1]);
        if (s->engine.pattern.audition) {
            audition_off(s);
            if (s->audition_note < 0) {
                int ch = s->engine.pattern.track[s->engine.pattern.selected_track].channel;
                int velocity = tb_track_velocity(&s->engine.pattern.track[s->engine.pattern.selected_track], m[2]);
                uint64_t destination = s->engine.pattern.track[s->engine.pattern.selected_track].destination;
                if (send_destination(s, TB_TRACKS, destination, 0x90 | ch, note, (uint8_t)velocity)) {
                    s->audition_note = note;
                    s->audition_input_note = m[1];
                    s->audition_channel = ch;
                    s->audition_destination = destination;
                }
            }
        }
        /* Preserve the original key; playback and the grid derive the scaled
         * note, so selecting Chromatic can restore the source pattern. */
        tb_enter(&s->engine, m[1], m[2]);
        s->changed |= CHANGED_ALL;
    }
}

static int indexed_key(const char *key, const char *prefix, int max, int *on) {
    size_t n = strlen(prefix);
    if (strncmp(key, prefix, n)) return -1;
    char *end;
    long i = strtol(key + n, &end, 10);
    if (i < 1 || i > max) return -1;
    if (!*end) *on = 0;
    else if (!strcmp(end, "_on")) *on = 1;
    else return -1;
    return (int)i - 1;
}

static TbStep *selected(Adapter *s) {
    TbPattern *p = &s->engine.pattern;
    return &p->track[p->selected_track].step[p->selected_step];
}

static void select_cell(Adapter *s, int track, int row) {
    TbEngine *e = &s->engine; TbPattern *p = &e->pattern;
    int extend = keyboard_shift_active(s) && s->ui_mode == 0 &&
                 track == p->selected_track;
    if (extend) {
        if (!s->range_active || s->range_track != track || s->range_slot != e->active_slot) {
            s->range_active = 1; s->range_anchor = p->selected_step;
            s->range_track = track; s->range_slot = e->active_slot;
        }
    } else s->range_active = 0;
    tb_select(e, track, row);
    s->selection_age = 0; s->changed |= CHANGED_ALL;
}

static void set_param(void *inst, const char *key, const char *val) {
    Adapter *s = inst;
    if (!s || !key || !val) return;
    TbEngine *e = &s->engine; TbPattern *p = &e->pattern;
    TbTrack *tr = &p->track[p->selected_track]; TbStep *step = selected(s);
    int on, cell = indexed_key(key, "cell_", TB_TRACKS * TB_PAGE_ROWS, &on);
    int v = (int)lround(atof(val));
    if (set_rule_param(s, key, v)) return;
    if (cell >= 0 && !on) {
        select_cell(s, cell % TB_TRACKS, p->page * TB_PAGE_ROWS + cell / TB_TRACKS);
    } else if ((cell = indexed_key(key, "wide_", 4 * TB_PAGE_ROWS, &on)) >= 0 && !on) {
        select_cell(s, (p->selected_track / 4) * 4 + cell % 4, p->page * TB_PAGE_ROWS + cell / 4);
    } else if ((cell = indexed_key(key, "head_", TB_TRACKS, &on)) >= 0 && !on) {
        s->range_active = 0;
        int page = p->page;
        tb_select(e, cell, p->selected_step); p->page = (uint8_t)page; s->changed |= CHANGED_ALL;
    } else if ((cell = indexed_key(key, "widehead_", 4, &on)) >= 0 && !on) {
        s->range_active = 0;
        int page = p->page;
        tb_select(e, (p->selected_track / 4) * 4 + cell, p->selected_step);
        p->page = (uint8_t)page; s->changed |= CHANGED_ALL;
    } else if ((cell = indexed_key(key, "cycle_btn_", 4, &on)) >= 0 && !on && v) {
        tb_set_cycle(e, cell, !tb_cycle_on(step, cell)); s->changed |= CHANGED_ALL;
    } else if ((cell = indexed_key(key, "cycle_", 4, &on)) >= 0 && !on) {
        if (tb_cycle_on(step, cell) != (v != 0)) {
            tb_set_cycle(e, cell, v != 0); s->changed |= CHANGED_ALL;
        }
    } else if (!strcmp(key, "row_cursor") || !strcmp(key, "row_cursor_extend")) {
        /* A cell's native focus button can send an endpoint before or just
         * after its separate Tap. A wheel reaches an endpoint from an adjacent
         * row; reject a distant jump and the immediate touch-release echo. */
        if ((v == 0 || v == TB_STEPS - 1) &&
            (abs(v - p->selected_step) > 1 || s->selection_age < 4410)) return;
        v = limit(v, 0, TB_STEPS - 1);
        if (p->selected_step != v) {
            if (!strcmp(key, "row_cursor_extend")) {
                if (!s->range_active || s->range_track != p->selected_track || s->range_slot != e->active_slot) {
                    s->range_active = 1;
                    s->range_anchor = p->selected_step;
                    s->range_track = p->selected_track;
                    s->range_slot = e->active_slot;
                }
            } else s->range_active = 0;
            tb_select(e, p->selected_track, v); p->follow = 0;
            s->changed |= CHANGED_NO_CURSOR;
        }
    } else if (!strcmp(key, "ui_mode")) {
        v = limit(v, 0, 2);
        if (s->ui_mode != v) { s->ui_mode = v; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "track_page")) {
        v = limit(v, 0, 1);
        if (s->track_page != v) { s->track_page = v; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "popup_step") || !strcmp(key, "popup_track")) {
        int mode = !strcmp(key, "popup_step") ? 1 : 2;
        int target = v ? mode : s->ui_mode == mode ? 0 : s->ui_mode;
        if (s->ui_mode != target) { s->ui_mode = target; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "popup_close") && v) {
        if (s->ui_mode) { s->ui_mode = 0; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "launch_target")) {
        e->launch_target = (uint8_t)(limit(v, 1, TB_PATTERNS) - 1); s->changed |= CHANGED_ALL;
    } else if (!strcmp(key, "launch_mode")) {
        e->launch_mode = (uint8_t)limit(v, 0, 2); s->changed |= CHANGED_ALL;
    } else if (!strcmp(key, "launch_bars")) {
        e->launch_bars = (uint8_t)limit(v, 0, 3); s->changed |= CHANGED_ALL;
    } else if (!strcmp(key, "launch_seed")) {
        e->launch_seed = (uint8_t)limit(v, 1, 255); s->changed |= CHANGED_ALL;
    } else if (!strcmp(key, "launch_go") && v) {
        s->range_active = 0; audition_off(s); tb_launch_pattern(e, e->launch_target); s->changed |= CHANGED_ALL;
    } else if (!strcmp(key, "launch_cancel") && v) {
        tb_cancel_morph(e); s->changed |= CHANGED_ALL;
    } else if (!strcmp(key, "launch_shuffle") && v) {
        uint32_t x = (uint32_t)s->frames ^ ((uint32_t)e->launch_seed * 0x9e3779b9u);
        x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15;
        int seed = 1 + (int)(x % 255u);
        e->launch_seed = (uint8_t)(seed == e->launch_seed ? 1 + seed % 255 : seed);
        s->changed |= CHANGED_ALL;
    } else if (!strcmp(key, "eu_pulses")) {
        s->eu_pulses[p->selected_track] = limit(v, 0, TB_STEPS);
    } else if (!strcmp(key, "eu_rotate")) {
        s->eu_rotate[p->selected_track] = limit(v, 0, TB_STEPS - 1);
    } else if (!strcmp(key, "eu_note")) {
        s->eu_note[p->selected_track] = limit(v, 0, 127);
    } else if (!strcmp(key, "eu_velocity")) {
        s->eu_velocity[p->selected_track] = limit(v, 1, 127);
    } else if (!strcmp(key, "eu_generate") && v) {
        int t = p->selected_track;
        if (tb_euclidean_fill(e, t, s->eu_pulses[t], s->eu_rotate[t], s->eu_note[t], s->eu_velocity[t]))
            s->changed |= CHANGED_ALL;
    } else if (!strcmp(key, "roll_length")) {
        v = limit(v, 0, TB_STEPS);
        if (step->roll_length != v) {
            tb_set_roll(e, v, step->rate, step->roll_end_velocity); s->changed |= CHANGED_ALL;
        }
    } else if (!strcmp(key, "roll_end_velocity")) {
        v = limit(v, 1, 127);
        int current = step->roll_end_velocity ? step->roll_end_velocity :
                      step->velocity ? step->velocity : tr->default_velocity;
        if (v != current) {
            tb_set_roll(e, step->roll_length ? step->roll_length : 1, step->rate, v);
            s->changed |= CHANGED_ALL;
        }
    } else if (!strcmp(key, "advance_mode")) {
        if (p->advance) s->advance_saved = p->advance;
        int target = v ? s->advance_saved : 0;
        if (p->advance != target) { tb_set_advance(e, target); s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "advance_by")) {
        s->advance_saved = limit(v, 1, 16);
        if (p->advance && p->advance != s->advance_saved) {
            tb_set_advance(e, s->advance_saved); s->changed |= CHANGED_ALL;
        }
    } else if (!strcmp(key, "pitch")) {
        v = limit(v, 0, 127);
        if (s->mpc_snap.connected) {
            TbMpcLane *ml = native_selected_lane(s);
            if (!ml) return;
            TbMpcCell *mc = &ml->step[p->selected_step];
            int cur = mc->count > 0 ? mc->voice[0].note : 60;
            if (v == cur) return;
            v = tb_pattern_scale_pitch(p, p->selected_track, v, (v > cur) - (v < cur));
            if (mc->count > 0) {
                if (v == cur) return;
                int delta = v - cur;
                TbMpcCell next_cell = *mc;
                for (unsigned i = 0; i < next_cell.count; ++i) {
                    next_cell.voice[i].note = (int16_t)limit(next_cell.voice[i].note + delta, 0, 127);
                }
                native_commit_cell(s, ml, p->selected_step, &next_cell);
            } else if (v != 60) {
                TbMpcCell next_cell;
                memset(&next_cell, 0, sizeof next_cell);
                next_cell.count = 1;
                next_cell.voice[0] = native_make_voice(p->selected_step, v, 100, 100, 0, 100);
                native_commit_cell(s, ml, p->selected_step, &next_cell);
            }
            return;
        }
        /* The host sees the sounding note. Its automation echo must not
         * overwrite the preserved source pitch after a global key change. */
        int current = step->note >= 0 ? tb_pattern_step_pitch(p, p->selected_track, step) : 60;
        if (v == current) return;
        v = tb_pattern_scale_pitch(p, p->selected_track, v, (v > current) - (v < current));
        if ((step->note >= 0 || v != 60) && v != current) {
            tb_checkpoint(e); step->note = (int16_t)v;
            step->key_anchor = p->global_key ? (uint8_t)(p->global_root + 1) : 0;
            s->changed |= CHANGED_ALL;
        }
    } else if (!strcmp(key, "velocity")) {
        v = limit(v, 1, 127);
        if (s->mpc_snap.connected) {
            TbMpcLane *ml = native_selected_lane(s);
            if (!ml) return;
            TbMpcCell *mc = &ml->step[p->selected_step];
            if (mc->count > 0 && mc->voice[0].velocity != v) {
                TbMpcCell next_cell = *mc;
                for (unsigned i = 0; i < next_cell.count; ++i) next_cell.voice[i].velocity = (uint8_t)v;
                native_commit_cell(s, ml, p->selected_step, &next_cell);
            }
            return;
        }
        if ((step->velocity || v != tr->default_velocity) && step->velocity != v) {
            tb_checkpoint(e); step->velocity = (uint8_t)v;
        }
    } else if (!strcmp(key, "velocity_mode")) {
        v = limit(v, 0, 2);
        if (tr->velocity_mode != v) { tb_checkpoint(e); tr->velocity_mode = (uint8_t)v; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "velocity_scale")) {
        v = limit(v, 1, 200);
        if (tr->velocity_scale != v) { tb_checkpoint(e); tr->velocity_scale = (uint8_t)v; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "velocity_fixed")) {
        v = limit(v, 1, 127);
        if (tr->velocity_fixed != v) { tb_checkpoint(e); tr->velocity_fixed = (uint8_t)v; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "gate")) {
        v = limit(v, 1, 200);
        if (s->mpc_snap.connected) {
            TbMpcLane *ml = native_selected_lane(s);
            if (!ml) return;
            TbMpcCell *mc = &ml->step[p->selected_step];
            if (mc->count > 0 && mc->voice[0].gate != v) {
                TbMpcCell next_cell = *mc;
                for (unsigned i = 0; i < next_cell.count; ++i) next_cell.voice[i].gate = (uint8_t)v;
                native_commit_cell(s, ml, p->selected_step, &next_cell);
            }
            return;
        }
        if ((step->gate || v != tr->default_gate) && step->gate != v) {
            tb_checkpoint(e); step->gate = (uint8_t)v;
        }
    } else if (!strcmp(key, "bend")) {
        v = limit(v, -200, 200);
        if ((step->bend_set || v != 0) && (!step->bend_set || step->bend != v)) {
            tb_checkpoint(e); step->bend = (int16_t)v; step->bend_set = 1;
        }
    } else if (!strcmp(key, "timing")) {
        v = limit(v, -50, 50);
        if (s->mpc_snap.connected) {
            TbMpcLane *ml = native_selected_lane(s);
            if (!ml) return;
            TbMpcCell *mc = &ml->step[p->selected_step];
            if (mc->count > 0 && mc->voice[0].timing != v) {
                TbMpcCell next_cell = *mc;
                for (unsigned i = 0; i < next_cell.count; ++i) {
                    const TbMpcVoice *ov = &mc->voice[i];
                    next_cell.voice[i] = native_make_voice(p->selected_step, ov->note, ov->velocity,
                                                           ov->gate ? ov->gate : 100, v, ov->prob);
                }
                native_commit_cell(s, ml, p->selected_step, &next_cell);
            }
            return;
        }
        if ((step->timing_set || v != 0) && (!step->timing_set || step->timing != v)) {
            tb_checkpoint(e); step->timing = (int8_t)v; step->timing_set = 1;
        }
    } else if (!strcmp(key, "hits")) {
        v = limit(v, 0, 8);
        if (step->hits != v) { tb_checkpoint(e); step->hits = (uint8_t)v; }
    } else if (!strcmp(key, "rate")) {
        v = limit(v, 0, TB_RATES - 1);
        if (step->rate != v) { tb_checkpoint(e); step->rate = (uint8_t)v; }
    } else if (!strcmp(key, "period")) {
        v = limit(v, 0, 16);
        if (step->period != v) {
            tb_checkpoint(e); step->period = (uint8_t)v; step->cycles = 0;
            if (!v) step->offset = 0;
            else if (!step->offset || step->offset > v) step->offset = 1;
            s->changed |= CHANGED_ALL;
        }
    } else if (!strcmp(key, "offset")) {
        if (step->period) {
            v = limit(v, 1, step->period);
            if (step->offset != v) { tb_checkpoint(e); step->offset = (uint8_t)v; step->cycles = 0; s->changed |= CHANGED_ALL; }
        }
    } else if (!strcmp(key, "channel")) tb_set_channel(e, p->selected_track, v - 1);
    else if (!strcmp(key, "destination")) {
        unsigned count = atomic_load_explicit(&s->devices.count, memory_order_acquire);
        if (v >= 0 && v <= TB_DEVICE_LIMIT) {
            if ((unsigned)v > count) v = (int)count;
            uint64_t id = tb_devices_id(&s->devices, v);
            if (tr->destination != id) { tb_set_destination(e, p->selected_track, id); s->changed |= CHANGED_ALL; }
        }
    }
    else if (!strcmp(key, "mute")) tb_set_mute(e, p->selected_track, v != 0);
    else if (!strcmp(key, "length")) {
        v = limit(v, 1, TB_STEPS);
        if (s->mpc_snap.connected) {
            TbMpcLane *ml = native_selected_lane(s);
            if (ml && (int)ml->length != v) {
                ml->length = (uint8_t)v;
                ml->has_clip = 1;
                (void)tb_mpc_ext_queue_set_len(&s->mpc_ext, ml->mpc_col, s->mpc_snap.row,
                                               s->mpc_snap.epoch, (int64_t)v * 240);
                s->changed |= CHANGED_ALL;
            }
        } else {
            tb_set_length(e, p->selected_track, v);
        }
    }
    else if (!strcmp(key, "division")) tb_set_division(e, p->selected_track, v);
    else if (!strcmp(key, "advance")) {
        v = limit(v, 0, 16);
        if (v > 0) s->advance_saved = v;
        if (p->advance != v) { tb_set_advance(e, v); s->changed |= CHANGED_ALL; }
    }
    else if (!strcmp(key, "scale")) {
        v = limit(v, 0, TB_SCALES - 1);
        if ((p->global_key ? p->global_scale : tr->scale) != v) { tb_set_scale(e, p->selected_track, v); s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "root")) {
        v = limit(v, 0, 11);
        if ((p->global_key ? p->global_root : tr->root) != v) { tb_set_root(e, p->selected_track, v); s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "key_scope")) {
        if (p->global_key != (v != 0)) { tb_set_global_key(e, v); s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "input_scale")) {
        if (p->input_scale != (v != 0)) { tb_set_input_scale(e, v); s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "swing")) {
        v = limit(v, 50, 75);
        if (p->swing != v) { tb_set_swing(e, v); s->changed |= CHANGED_ALL; }
    }
    else if (!strcmp(key, "default_vel")) {
        v = limit(v, 1, 127);
        if (tr->default_velocity != v) { tb_checkpoint(e); tr->default_velocity = (uint8_t)v; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "default_gate")) {
        v = limit(v, 1, 200);
        if (tr->default_gate != v) { tb_checkpoint(e); tr->default_gate = (uint8_t)v; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "bend_range")) {
        v = limit(v, 1, 24);
        if (tr->bend_range != v) { tb_checkpoint(e); tr->bend_range = (uint8_t)v; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "page")) {
        v = limit(v, 0, TB_STEPS / TB_PAGE_ROWS - 1);
        if (p->page != v) { p->page = (uint8_t)v; p->follow = 0; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "follow")) p->follow = v != 0;
    else if (!strcmp(key, "view")) {
        v = limit(v, 0, 1);
        if (s->view_mode != v) { s->view_mode = v; s->changed |= CHANGED_ALL; }
    }
    else if (!strcmp(key, "group")) {
        v = limit(v, 0, 1);
        if (p->selected_track / 4 != v) {
            s->range_active = 0;
            int page = p->page;
            tb_select(e, v * 4 + p->selected_track % 4, p->selected_step);
            p->page = (uint8_t)page; s->changed |= CHANGED_ALL;
        }
    }
    else if (!strcmp(key, "track_select")) {
        v = limit(v, 1, TB_TRACKS) - 1;
        if (p->selected_track != v) {
            s->range_active = 0;
            int page = p->page;
            tb_select(e, v, p->selected_step); p->page = (uint8_t)page; s->changed |= CHANGED_ALL;
        }
    }
    else if (!strcmp(key, "pattern")) {
        v = limit(v, 1, TB_PATTERNS) - 1;
        if (e->active_slot != v) {
            s->range_active = 0; audition_off(s); tb_select_pattern(e, v);
            tb_mpc_ext_set_row(&s->mpc_ext, (unsigned)v);
            s->changed |= CHANGED_ALL;
        }
    }
    else if (!strcmp(key, "audition")) { p->audition = v != 0; if (!v) audition_off(s); }
    else if (!strcmp(key, "clear") && v) {
        if (s->mpc_snap.connected) {
            TbMpcLane *ml = native_selected_lane(s);
            if (ml && ml->step[p->selected_step].count > 0) {
                native_commit_cell(s, ml, p->selected_step, NULL);
            }
            return;
        }
        tb_clear(e); s->changed |= CHANGED_ALL;
    }
    else if (!strcmp(key, "off") && v) { tb_note_off_step(e); s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "defaults") && v) {
        if (step->velocity || step->gate || step->bend_set || step->timing_set || step->hits || step->rate || step->period || step->cycles || step->roll_length || step->roll_end_velocity) {
            tb_checkpoint(e); step->velocity = step->gate = step->bend_set = 0; step->bend = 0;
            step->timing_set = 0; step->timing = 0;
            step->hits = step->rate = step->period = step->offset = step->cycles = 0;
            step->roll_length = step->roll_end_velocity = 0; s->changed |= CHANGED_ALL;
        }
    } else if (!strcmp(key, "undo") && v) { s->range_active = 0; if (tb_undo(e)) s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "redo") && v) { s->range_active = 0; if (tb_redo(e)) s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "copy_step") && v) {
        if (s->range_active && s->range_track == p->selected_track && s->range_slot == e->active_slot)
            (void)tb_copy_range(e, p->selected_track, s->range_anchor, p->selected_step);
        else tb_copy_step(e);
        s->clipboard_notice = 1; s->clipboard_notice_frames = 88200;
    }
    else if (!strcmp(key, "paste_step") && v) {
        int pasted = tb_paste_range(e, p->selected_track, p->selected_step);
        s->clipboard_notice = pasted ? 2 : e->have_step ? 3 : 4;
        s->clipboard_notice_frames = 88200;
        if (pasted) { s->range_active = 0; s->changed |= CHANGED_ALL; }
    }
    else if (!strcmp(key, "copy_pattern") && v) {
        tb_copy_pattern(e); s->clipboard_notice = 5; s->clipboard_notice_frames = 88200;
    }
    else if (!strcmp(key, "paste_pattern") && v) {
        int pasted = tb_paste_pattern(e);
        s->clipboard_notice = pasted ? 6 : 7; s->clipboard_notice_frames = 88200;
        if (pasted) { s->range_active = 0; s->changed |= CHANGED_ALL; }
    }
    else if (!strcmp(key, "copy_track") && v) tb_copy_track(e);
    else if (!strcmp(key, "paste_track") && v) { tb_paste_track(e); s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "clear_track") && v) {
        if (s->mpc_snap.connected) {
            TbMpcLane *ml = native_selected_lane(s);
            if (ml) {
                int ti = (int)(ml - s->mpc_snap.lane);
                (void)tb_mpc_ext_queue_clear(&s->mpc_ext, ml->mpc_col, s->mpc_snap.row, s->mpc_snap.epoch);
                for (int i = 0; i < TB_MPC_EXT_MAX_STEPS; ++i) {
                    ml->step[i].count = 0;
                    for (int k = 0; k < TB_MPC_EXT_MAX_VOICES; ++k) ml->step[i].voice[k].note = -1;
                    if (ti >= 0 && ti < TB_MPC_EXT_MAX_COLS) s->native_base[ti].step[i] = ml->step[i];
                }
                s->native_rule_sig = 0;
                s->changed |= CHANGED_ALL;
                native_apply_rules(s);
            }
            return;
        }
        tb_clear_track(e); s->changed |= CHANGED_ALL;
    }
    else if (!strcmp(key, "step_down") && v) {
        if (s->mpc_snap.connected) {
            TbMpcLane *ml = native_selected_lane(s);
            if (ml && ml->step[p->selected_step].count > 0 && ml->step[p->selected_step].voice[0].note > 0) {
                TbMpcCell next_cell = ml->step[p->selected_step];
                int cur = next_cell.voice[0].note;
                int target = tb_pattern_scale_pitch(p, p->selected_track, cur - 1, -1);
                if (target != cur) {
                    int delta = target - cur;
                    for (unsigned i = 0; i < next_cell.count; ++i) {
                        next_cell.voice[i].note = (int16_t)limit(next_cell.voice[i].note + delta, 0, 127);
                    }
                    native_commit_cell(s, ml, p->selected_step, &next_cell);
                }
            }
            return;
        }
        tb_transpose(e, -1, 0); s->changed |= CHANGED_ALL;
    }
    else if (!strcmp(key, "step_up") && v) {
        if (s->mpc_snap.connected) {
            TbMpcLane *ml = native_selected_lane(s);
            if (ml && ml->step[p->selected_step].count > 0 && ml->step[p->selected_step].voice[0].note < 127) {
                TbMpcCell next_cell = ml->step[p->selected_step];
                int cur = next_cell.voice[0].note;
                int target = tb_pattern_scale_pitch(p, p->selected_track, cur + 1, 1);
                if (target != cur) {
                    int delta = target - cur;
                    for (unsigned i = 0; i < next_cell.count; ++i) {
                        next_cell.voice[i].note = (int16_t)limit(next_cell.voice[i].note + delta, 0, 127);
                    }
                    native_commit_cell(s, ml, p->selected_step, &next_cell);
                }
            }
            return;
        }
        tb_transpose(e, 1, 0); s->changed |= CHANGED_ALL;
    }
    else if (!strcmp(key, "track_down") && v) { tb_transpose(e, -1, 1); s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "track_up") && v) { tb_transpose(e, 1, 1); s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "nav_up") && v) { s->range_active = 0; tb_navigate(e, 0, -1); s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "nav_down") && v) { s->range_active = 0; tb_navigate(e, 0, 1); s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "nav_left") && v) { s->range_active = 0; tb_navigate(e, -1, 0); s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "nav_right") && v) { s->range_active = 0; tb_navigate(e, 1, 0); s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "state")) {
        uint32_t saved_id = 0;
        int wrapped = !strncmp(val, "TBP:", 4);
        if (wrapped && !parse_port_envelope(val, &saved_id)) return;
        if (tb_load(e, wrapped ? val + 16 : val)) {
            s->range_active = 0;
            audition_off(s);
            if (wrapped && !assign_port_identity(s, saved_id)) s->port_conflict = 1;
            s->changed |= CHANGED_ALL;
            refresh_rules(s);
        }
    }
}

static void note_name(int note, char *buf, int n) {
    /* MPC labels MIDI note 0 as C-2 and middle C (60) as C3. */
    static const char *names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (note == TB_REST) snprintf(buf, n, "---");
    else if (note == TB_NOTE_OFF) snprintf(buf, n, "OFF");
    else snprintf(buf, n, "%s%d", names[note % 12], note / 12 - 2);
}

static void format_chord(const TbMpcCell *mc, char *buf, size_t cap) {
    int pos = 0;
    buf[0] = '\0';
    for (unsigned i = 0; i < mc->count && pos < (int)cap - 1; ++i) {
        char vn[8];
        note_name(mc->voice[i].note, vn, sizeof vn);
        int w = snprintf(buf + pos, cap - (size_t)pos, "%s%s", i ? " " : "", vn);
        if (w <= 0) break;
        pos += w;
    }
}

static int grid_text(Adapter *s, int track, int row, int on, int wide, char *buf, int n) {
    TbPattern *p = &s->engine.pattern;
    if (on) {
        int lo = s->range_anchor < p->selected_step ? s->range_anchor : p->selected_step;
        int hi = s->range_anchor > p->selected_step ? s->range_anchor : p->selected_step;
        int selected = track == p->selected_track && (row == p->selected_step ||
            (s->range_active && s->range_track == track && s->range_slot == s->engine.active_slot && row >= lo && row <= hi));
        return snprintf(buf, n, "%d", selected);
    }
    if (s->mpc_snap.connected) {
        const TbMpcLane *ml = (track >= 0 && track < TB_MPC_EXT_MAX_COLS) ? &s->mpc_snap.lane[track] : NULL;
        if (!ml || !ml->valid) return snprintf(buf, n, "  ·  ...");
        const TbMpcCell *mc = &ml->step[row];
        const char *cursor = (row == s->mpc_play_row[track]) ? ">" : " ";
        if (row >= ml->length && mc->count == 0) return snprintf(buf, n, "%s ·  ...", cursor);
        if (mc->count > 1) {
            char chord[32];
            format_chord(mc, chord, sizeof chord);
            return snprintf(buf, n, "%s%s", cursor, chord);
        }
        char name[16], velocity[8];
        if (mc->count == 1) {
            note_name(mc->voice[0].note, name, sizeof name);
            if (mc->voice[0].velocity) snprintf(velocity, sizeof velocity, "%03d", mc->voice[0].velocity);
            else snprintf(velocity, sizeof velocity, "...");
        } else {
            note_name(TB_REST, name, sizeof name);
            snprintf(velocity, sizeof velocity, "...");
        }
        if (wide) {
            char gate[8], prob[8];
            if (mc->count > 0) {
                snprintf(gate, sizeof gate, "G%u", mc->voice[0].gate);
                snprintf(prob, sizeof prob, "P%u", mc->voice[0].prob);
            } else {
                snprintf(gate, sizeof gate, "G--");
                snprintf(prob, sizeof prob, "P--");
            }
            return snprintf(buf, n, "%s%-3s %s %s %s", cursor, name, velocity, gate, prob);
        }
        char flags[4];
        int used = 0;
        if (mc->count > 0 && mc->voice[0].timing_set && mc->voice[0].timing)
            flags[used++] = mc->voice[0].timing < 0 ? '-' : '+';
        if (mc->count > 0 && mc->voice[0].prob < 100) flags[used++] = 'P';
        flags[used] = '\0';
        return snprintf(buf, n, "%s%-3s %s%s%s", cursor, name, velocity, used ? "  " : "", flags);
    }
    TbStep *v = &p->track[track].step[row]; char name[16], velocity[8];
    note_name(tb_pattern_step_pitch(p, track, v), name, sizeof name);
    if (v->note >= 0 && v->velocity) snprintf(velocity, sizeof velocity, "%03d", v->velocity);
    else snprintf(velocity, sizeof velocity, "...");
    if (wide) {
        char gate[8], hits[8];
        if (v->gate) snprintf(gate, sizeof gate, "G%d", v->gate);
        else snprintf(gate, sizeof gate, "G--");
        if (v->hits) snprintf(hits, sizeof hits, "R%d", v->hits);
        else snprintf(hits, sizeof hits, "R-");
        return snprintf(buf, n, "%s%-3s %s %s %s", row == s->engine.play_row[track] ? ">" : " ", name, velocity, gate, hits);
    }
    const char *cursor = row == s->engine.play_row[track] ? ">" : " ";
    if (row >= p->track[track].length && v->note == TB_REST)
        return snprintf(buf, n, "  ·  ...");
    char flags[4];
    int used = 0;
    if (v->timing_set && v->timing) flags[used++] = v->timing < 0 ? '-' : '+';
    if (v->roll_length || v->hits > 1) flags[used++] = 'R';
    if (v->period) flags[used++] = 'C';
    flags[used] = '\0';
    return snprintf(buf, n, "%s%-3s %s%s%s", cursor, name, velocity, used ? "  " : "", flags);
}

static int header_text(Adapter *s, int track, int on, char *buf, int n) {
    TbPattern *p = &s->engine.pattern;
    if (on) return snprintf(buf, n, "%d", track == p->selected_track);
    if (s->mpc_snap.connected) {
        const TbMpcLane *ml = (track >= 0 && track < TB_MPC_EXT_MAX_COLS) ? &s->mpc_snap.lane[track] : NULL;
        if (!ml || !ml->valid) return snprintf(buf, n, "--");
        int source = 0, target = 0;
        for (int i = 0; i < TB_REL_RULES; ++i) {
            const TbRelRule *rule = &s->engine.relationships.active.rule[i];
            if (!rule->enabled || rule->behaviour == TB_REL_NONE) continue;
            source |= rule->source_track == track;
            target |= rule->target_track == track;
        }
        return snprintf(buf, n, "T%u:%02u%s%s%s%s", ml->mpc_col + 1u, ml->length,
                        ml->has_clip ? "" : "·", source || target ? " " : "",
                        source ? "S" : "", target ? "T" : "");
    }
    TbTrack *tr = &p->track[track];
    if (tr->muted) return snprintf(buf, n, "%d:%02d M", track + 1, tr->length);
    int source = 0, target = 0;
    for (int i = 0; i < TB_REL_RULES; ++i) {
        const TbRelRule *rule = &s->engine.relationships.active.rule[i];
        if (!rule->enabled || rule->behaviour == TB_REL_NONE) continue;
        source |= rule->source_track == track;
        target |= rule->target_track == track;
    }
    return snprintf(buf, n, "%d:%02d%s%s%s%s", track + 1, tr->length, tr->destination ? " H" : "",
                    source || target ? " " : "", source ? "S" : "", target ? "T" : "");
}

static int rule_summary(const TbRelRule *r, char *buf, int n) {
    int source = r->source_track+1, target = r->target_track+1;
    switch (r->behaviour) {
    case TB_REL_GROOVE:
        if (r->amount < 0) return snprintf(buf, n, "T%d avoids T%d by %d%%", target, source, -r->amount);
        if (r->amount > 0) return snprintf(buf, n, "T%d locks to T%d by %d%%", target, source, r->amount);
        return snprintf(buf, n, "T%d keeps its original timing", target);
    case TB_REL_BORROW: return snprintf(buf, n, "T%d borrows T%d's rhythm (%d%%)", target, source, abs(r->amount));
    case TB_REL_SWAP_PITCH: return snprintf(buf, n, "T%d borrows T%d's pitch (%d%%)", target, source, abs(r->amount));
    case TB_REL_SWAP_DESTINATION: return snprintf(buf, n, "Swap T%d and T%d routes (%d%%)", source, target, abs(r->amount));
    case TB_REL_CONTOUR: return snprintf(buf, n, "T%d %s T%d's contour", target,
                                        r->contour_mode == TB_REL_OPPOSE ? "opposes" : "follows", source);
    case TB_REL_INTERVAL: return snprintf(buf, n, "T%d follows T%d at %+d %s", target, source, r->interval,
                                         r->interval_unit == TB_REL_SEMITONES ? "semitones" : "degrees");
    default: return snprintf(buf, n, "Empty rule");
    }
}

static const char *rule_phrase_unit(int unit) {
    static const char *units[] = {"step", "beat", "bar", "src loop", "dst loop", "src note", "dst note"};
    return units[unit];
}

static int rule_schedule_text(const TbRelRule *r, char *buf, int n) {
    if (r->behaviour == TB_REL_NONE) return snprintf(buf, n, "Choose an action to set up this rule");
    const char *period = rule_phrase_unit(r->period_unit);
    const char *duration = rule_phrase_unit(r->duration_unit);
    if (!r->offset) return snprintf(buf, n, "Every %u %s%s for %u %s%s", r->every, period,
                                   r->every == 1 ? "" : "s", r->duration, duration, r->duration == 1 ? "" : "s");
    return snprintf(buf, n, "Every %u %s%s for %u %s%s after %u %s%s", r->every, period,
                    r->every == 1 ? "" : "s", r->duration, duration, r->duration == 1 ? "" : "s",
                    r->offset, rule_phrase_unit(r->offset_unit), r->offset == 1 ? "" : "s");
}

static int rule_pending_text(const TbRelRule *r, const TbRelRule *other, int desired, char *buf, int n) {
    const char *prefix = desired ? "Queued" : "Now";
    if (!r->enabled) return snprintf(buf,n,"%s: %s",prefix,desired ? "bypass rule" : "bypassed");
    char summary[48], other_summary[48];
    rule_summary(r,summary,sizeof summary);
    rule_summary(other,other_summary,sizeof other_summary);
    if (!other->enabled || strcmp(summary,other_summary)) return snprintf(buf,n,"%s: %s",prefix,summary);
    if (r->every != other->every || r->period_unit != other->period_unit)
        return snprintf(buf,n,"%s: every %u %s%s",prefix,r->every,rule_phrase_unit(r->period_unit),r->every==1 ? "" : "s");
    if (r->duration != other->duration || r->duration_unit != other->duration_unit)
        return snprintf(buf,n,"%s: duration %u %s%s",prefix,r->duration,rule_phrase_unit(r->duration_unit),r->duration==1 ? "" : "s");
    if (r->offset != other->offset || r->offset_unit != other->offset_unit)
        return snprintf(buf,n,"%s: offset %u %s%s",prefix,r->offset,rule_phrase_unit(r->offset_unit),r->offset==1 ? "" : "s");
    if (r->chance != other->chance) return snprintf(buf,n,"%s: chance %u%%",prefix,r->chance);
    if (r->reach != other->reach || r->reach_unit != other->reach_unit)
        return snprintf(buf,n,"%s: reach %u %s%s",prefix,r->reach,rule_phrase_unit(r->reach_unit),r->reach==1 ? "" : "s");
    if (r->direction != other->direction) return snprintf(buf,n,"%s: %s",prefix,rule_direction_name(r->direction));
    if (r->apply_boundary != other->apply_boundary) return snprintf(buf,n,"%s: %s",prefix,rule_boundary_name(r->apply_boundary));
    return snprintf(buf,n,"%s: %s settings",prefix,desired ? "updated" : "previous");
}

static int rule_param_text(Adapter *s, const char *key, char *buf, int n) {
    const TbRelRule *r=&s->engine.relationships.desired.rule[s->rule_slot];
    int queued = (s->engine.relationships.pending & (UINT32_C(1) << s->rule_slot)) != 0;
    if (!strncmp(key,"ruleline_",9)) {
        char *end; long row=strtol(key+9,&end,10);
        if (end==key+9 || row<1 || row>40 || (*end && strcmp(end,"_on"))) return 0;
        int slot=(s->rule_slot/8)*8+((int)row-1)/5, column=((int)row-1)%5;
        if (*end) return snprintf(buf,n,"%d",slot==s->rule_slot);
        const TbRelRule *line=&s->engine.relationships.desired.rule[slot];
        if (!column) return snprintf(buf,n,"%02d  %s",slot+1,line->behaviour==TB_REL_NONE ? "--" : line->enabled ? "ON" : "OFF");
        if (line->behaviour==TB_REL_NONE) { buf[0]=0; return 0; }
        if (column==1) return snprintf(buf,n,"T%d > T%d",line->source_track+1,line->target_track+1);
        if (column==2) {
            if (line->behaviour==TB_REL_INTERVAL) return snprintf(buf,n,"INTERVAL %+d",line->interval);
            if (line->behaviour==TB_REL_GROOVE) {
                if (!line->amount) return snprintf(buf,n,"ORIGINAL");
                return snprintf(buf,n,"%s %d%%",line->amount<0 ? "AVOID" : "LOCK",abs(line->amount));
            }
            if (line->behaviour==TB_REL_BORROW) return snprintf(buf,n,"BORROW RHY %d%%",abs(line->amount));
            return snprintf(buf,n,"%s",rule_action_name(line->behaviour));
        }
        if (column==3) return snprintf(buf,n,"EVERY %u %s",line->every,rule_unit_count(line->period_unit,line->every));
        return snprintf(buf,n,"FOR %u %s",line->duration,rule_unit_count(line->duration_unit,line->duration));
    }
    if (strncmp(key,"rule_",5)) return 0;
    if (!strcmp(key,"rule_summary")) {
        if (!queued) return rule_summary(r,buf,n);
        return rule_pending_text(r,&s->engine.relationships.active.rule[s->rule_slot],1,buf,n);
    }
    if (!strcmp(key,"rule_schedule")) {
        if (!queued) return rule_schedule_text(r,buf,n);
        return rule_pending_text(&s->engine.relationships.active.rule[s->rule_slot],r,0,buf,n);
    }
    if (!strcmp(key,"rule_lamp")) return snprintf(buf,n,"%d",s->rule_lamp);
    if (!strcmp(key,"rule_groove_view")) return snprintf(buf,n,"%d",s->rule_view ? 2 : r->behaviour==TB_REL_GROOVE);
    if (!strcmp(key,"rule_panel_status")) {
        if (queued) return snprintf(buf,n,"QUEUED / %s",rule_boundary_name(r->apply_boundary));
        int length = rule_param_text(s,"rule_status",buf,n);
        if (r->behaviour == TB_REL_NONE && !strcmp(buf,"BYPASSED")) return snprintf(buf,n,"EMPTY");
        if (!strcmp(buf,"ACTIVE")) {
            const char *state = !r->amount ? "AMOUNT IS ZERO" : !r->chance ? "CHANCE IS ZERO" :
                                s->rule_lamp_at && s->rule_lamp == RULE_LAMP_WINDOW ? "IN WINDOW" : "READY";
            return snprintf(buf,n,"%s",state);
        }
        return length;
    }
    if (!strcmp(key,"rule_page")) return snprintf(buf,n,"%d",s->rule_slot/8);
    if (!strcmp(key,"rule_page_display")) return snprintf(buf,n,"%d / 2",s->rule_slot/8+1);
    if (!strcmp(key,"rule_slot")) return snprintf(buf,n,"%d",s->rule_slot+1);
    if (!strcmp(key,"rule_view")) return snprintf(buf,n,"%d",s->rule_view);
    if (!strcmp(key,"rule_enabled")) return snprintf(buf,n,"%d",r->enabled);
    if (!strcmp(key,"rule_action")) return snprintf(buf,n,"%d",r->behaviour==TB_REL_NONE ? 0 : r->behaviour==TB_REL_INTERVAL ? 1 : r->behaviour==TB_REL_CONTOUR ? 2 : r->behaviour==TB_REL_SWAP_DESTINATION ? 3 : r->behaviour==TB_REL_SWAP_PITCH ? 4 : r->behaviour==TB_REL_GROOVE ? 5 : 6);
    if (!strcmp(key,"rule_action_display")) return snprintf(buf,n,"%s",rule_action_name(r->behaviour));
    if (!strcmp(key,"rule_source")) return snprintf(buf,n,"%d",r->source_track+1);
    if (!strcmp(key,"rule_target")) return snprintf(buf,n,"%d",r->target_track+1);
    if (!strcmp(key,"rule_amount")) return snprintf(buf,n,"%d",r->amount<0 ? -r->amount : r->amount);
    if (!strcmp(key,"rule_groove_amount")) return snprintf(buf,n,"%d",r->behaviour==TB_REL_GROOVE ? r->amount : 0);
    if (!strcmp(key,"rule_groove_amount_display")) {
        if (r->behaviour!=TB_REL_GROOVE || !r->amount) return snprintf(buf,n,"ORIGINAL");
        return snprintf(buf,n,"%s %d%%",r->amount<0 ? "AVOID" : "LOCK",r->amount<0 ? -r->amount : r->amount);
    }
    if (!strcmp(key,"rule_reach")) return snprintf(buf,n,"%u",r->reach);
    if (!strcmp(key,"rule_reach_unit")) return snprintf(buf,n,"%u",r->reach_unit);
    if (!strcmp(key,"rule_reach_unit_display")) return snprintf(buf,n,"%s",rule_unit_name(r->reach_unit));
    if (!strcmp(key,"rule_direction")) return snprintf(buf,n,"%u",r->direction);
    if (!strcmp(key,"rule_direction_display")) return snprintf(buf,n,"%s",rule_direction_name(r->direction));
    if (!strcmp(key,"rule_chance")) return snprintf(buf,n,"%d",r->chance);
    if (!strcmp(key,"rule_interval")) return snprintf(buf,n,"%d",r->interval);
    if (!strcmp(key,"rule_int_unit")) return snprintf(buf,n,"%d",r->interval_unit);
    if (!strcmp(key,"rule_int_unit_display")) return snprintf(buf,n,"%s",r->interval_unit==TB_REL_DEGREES ? "DEGREES" : "SEMITONES");
    if (!strcmp(key,"rule_pitch")) return snprintf(buf,n,"%d",r->pitch_mode);
    if (!strcmp(key,"rule_pitch_display")) return snprintf(buf,n,"%s",r->pitch_mode==TB_REL_SCALE ? "SCALE" : "CHROMATIC");
    if (!strcmp(key,"rule_contour")) return snprintf(buf,n,"%d",r->contour_mode);
    if (!strcmp(key,"rule_contour_display")) return snprintf(buf,n,"%s",r->contour_mode==TB_REL_FOLLOW ? "FOLLOW" : "OPPOSE");
    if (!strcmp(key,"rule_every")) return snprintf(buf,n,"%u",r->every);
    if (!strcmp(key,"rule_every_unit")) return snprintf(buf,n,"%u",r->period_unit);
    if (!strcmp(key,"rule_every_unit_display")) return snprintf(buf,n,"%s",rule_unit_name(r->period_unit));
    if (!strcmp(key,"rule_for")) return snprintf(buf,n,"%u",r->duration);
    if (!strcmp(key,"rule_for_unit")) return snprintf(buf,n,"%u",r->duration_unit);
    if (!strcmp(key,"rule_for_unit_display")) return snprintf(buf,n,"%s",rule_unit_name(r->duration_unit));
    if (!strcmp(key,"rule_offset")) return snprintf(buf,n,"%u",r->offset);
    if (!strcmp(key,"rule_offset_unit")) return snprintf(buf,n,"%u",r->offset_unit);
    if (!strcmp(key,"rule_offset_unit_display")) return snprintf(buf,n,"%s",rule_unit_name(r->offset_unit));
    if (!strcmp(key,"rule_clock")) return snprintf(buf,n,"%u",r->clock_track+1);
    if (!strcmp(key,"rule_apply")) return snprintf(buf,n,"%u",r->apply_boundary);
    if (!strcmp(key,"rule_apply_display")) return snprintf(buf,n,"%s",rule_boundary_name(r->apply_boundary));
    if (!strcmp(key,"rule_source_mode")) return snprintf(buf,n,"%u",r->source_mode);
    if (!strcmp(key,"rule_source_mode_display")) return snprintf(buf,n,"%s",r->source_mode==TB_REL_PLAYED ? "PLAYED" : "WRITTEN");
    if (!strcmp(key,"rule_seed")) return snprintf(buf,n,"%u",r->seed);
    if (!strcmp(key,"rule_vary")) return snprintf(buf,n,"%u",r->variation_mode);
    if (!strcmp(key,"rule_vary_display")) return snprintf(buf,n,"%s",r->variation_mode==TB_REL_HOLD ? "HOLD" : "EVOLVE");
    if (!strcmp(key,"rule_vary_every")) return snprintf(buf,n,"%u",r->variation_every);
    if (!strcmp(key,"rule_vary_unit")) return snprintf(buf,n,"%u",r->variation_unit);
    if (!strcmp(key,"rule_vary_unit_display")) return snprintf(buf,n,"%s",rule_unit_name(r->variation_unit));
    if (!strcmp(key,"rule_low")) return snprintf(buf,n,"%u",r->note_low);
    if (!strcmp(key,"rule_high")) return snprintf(buf,n,"%u",r->note_high);
    if (!strcmp(key,"rule_low_display") || !strcmp(key,"rule_high_display")) {
        note_name(!strcmp(key,"rule_low_display") ? r->note_low : r->note_high,buf,n); return (int)strlen(buf);
    }
    if (!strcmp(key,"rule_status")) {
        if (r->behaviour==TB_REL_GROOVE || r->behaviour==TB_REL_BORROW) {
            int support=tb_rel_timing_support(&s->engine,r);
            if (support==TB_TIMING_SELF) return snprintf(buf,n,"CHOOSE DIFFERENT TRACKS");
            if (support==TB_TIMING_COUNTED) return snprintf(buf,n,"USE A TIME UNIT");
            if (support==TB_TIMING_REACH_LIMIT) return snprintf(buf,n,"REACH ABOVE 8 TARGET STEPS");
            if (tb_rel_timing_active(&s->engine,r)) for (int i=0;i<s->rule_slot;++i) {
                const TbRelRule *prior=&s->engine.relationships.active.rule[i];
                if (prior->target_track==r->target_track && tb_rel_timing_active(&s->engine,prior))
                    return snprintf(buf,n,"TIMING SET BY RULE %02d",i+1);
            }
        }
        if (r->behaviour==TB_REL_SWAP_PITCH && r->match_mode!=0) return snprintf(buf,n,"MATCH NOT AVAILABLE");
        if (r->behaviour!=TB_REL_NONE && r->period_unit<TB_REL_SOURCE_EVENTS && r->offset_unit>=TB_REL_SOURCE_EVENTS && r->offset>TB_REL_FIRST_EVENTS)
            return snprintf(buf,n,"OFFSET ABOVE 64");
        if (r->behaviour!=TB_REL_NONE && s->engine.relationships.sources_lost && tb_rel_rule_needs_history(r))
            return snprintf(buf,n,"RESTART FOR HISTORY");
        if (r->behaviour!=TB_REL_NONE && r->duration_unit>=TB_REL_SOURCE_EVENTS && r->duration>TB_REL_EVENT_HISTORY) return snprintf(buf,n,"DURATION ABOVE 128");
        if (r->behaviour!=TB_REL_NONE && r->period_unit>=TB_REL_SOURCE_EVENTS && r->duration_unit!=r->period_unit && r->every>TB_REL_EVENT_HISTORY)
            return snprintf(buf,n,"PERIOD ABOVE 128");
        if (r->behaviour!=TB_REL_NONE && !rule_schedule_supported(r)) return snprintf(buf,n,"OFFSET UNIT UNSUPPORTED");
        if (queued) return snprintf(buf,n,"CHANGE QUEUED");
        if (r->enabled && (r->behaviour==TB_REL_SWAP_DESTINATION || r->behaviour==TB_REL_BORROW) && !r->amount)
            return snprintf(buf,n,"AMOUNT IS ZERO");
        if (r->enabled && s->engine.rel_clock.playing && !rule_source_ready(s,r)) return snprintf(buf,n,"WAITING FOR SOURCE");
        return snprintf(buf,n,"%s",r->enabled ? "ACTIVE" : "BYPASSED");
    }
    return 0;
}

static int get_param(void *inst, const char *key, char *buf, int n) {
    Adapter *s = inst;
    if (!s || !key || !buf || n < 2) return 0;
    (void)sync_mpc_ext(s);
    if (!strncmp(key,"rule_",5) || !strncmp(key,"ruleline_",9)) return rule_param_text(s,key,buf,n);
    TbPattern *p = &s->engine.pattern; TbTrack *tr = &p->track[p->selected_track]; TbStep *step = selected(s);
    int on, cell = indexed_key(key, "cell_", TB_TRACKS * TB_PAGE_ROWS, &on);
    if (cell >= 0) {
        int track = cell % TB_TRACKS, row = p->page * TB_PAGE_ROWS + cell / TB_TRACKS;
        return grid_text(s, track, row, on, 0, buf, n);
    }
    cell = indexed_key(key, "wide_", 4 * TB_PAGE_ROWS, &on);
    if (cell >= 0) return grid_text(s, (p->selected_track / 4) * 4 + cell % 4,
                                     p->page * TB_PAGE_ROWS + cell / 4, on, 1, buf, n);
    int header = indexed_key(key, "head_", TB_TRACKS, &on);
    if (header >= 0) return header_text(s, header, on, buf, n);
    header = indexed_key(key, "widehead_", 4, &on);
    if (header >= 0) return header_text(s, (p->selected_track / 4) * 4 + header, on, buf, n);
    int row = indexed_key(key, "row_", TB_PAGE_ROWS, &on);
    if (row >= 0 && !on) return snprintf(buf, n, "%02d", p->page * TB_PAGE_ROWS + row + 1);
    int cycle = indexed_key(key, "cycle_", 4, &on);
    if (cycle >= 0 && !on) return snprintf(buf, n, "%d", tb_cycle_on(step, cycle));
    int cycle_btn = indexed_key(key, "cycle_btn_", 4, &on);
    if (cycle_btn >= 0 && !on) return snprintf(buf, n, "0");
    if (s->mpc_snap.connected && p->selected_track < TB_MPC_EXT_MAX_COLS && s->mpc_snap.lane[p->selected_track].valid) {
        const TbMpcLane *ml = &s->mpc_snap.lane[p->selected_track];
        const TbMpcCell *mc = &ml->step[p->selected_step];
        const TbMpcVoice *v0 = mc->count > 0 ? &mc->voice[0] : NULL;
        if (!strcmp(key, "pitch")) return snprintf(buf, n, "%d", v0 ? v0->note : 60);
        if (!strcmp(key, "pitch_display")) {
            if (!v0) return snprintf(buf, n, "---");
            if (mc->count > 1) {
                char chord[32];
                format_chord(mc, chord, sizeof chord);
                return snprintf(buf, n, "%s", chord);
            }
            char nm[16];
            note_name(v0->note, nm, sizeof nm);
            return snprintf(buf, n, "%s", nm);
        }
        if (!strcmp(key, "velocity")) return snprintf(buf, n, "%d", v0 ? v0->velocity : 100);
        if (!strcmp(key, "velocity_display")) return v0 ? snprintf(buf, n, "%u", v0->velocity) : snprintf(buf, n, "---");
        if (!strcmp(key, "gate")) return snprintf(buf, n, "%d", v0 ? v0->gate : 100);
        if (!strcmp(key, "gate_display")) return v0 ? snprintf(buf, n, "%u%%", v0->gate) : snprintf(buf, n, "---");
        if (!strcmp(key, "timing")) return snprintf(buf, n, "%d", v0 ? v0->timing : 0);
        if (!strcmp(key, "timing_display")) {
            if (!v0) return snprintf(buf, n, "---");
            if (!v0->timing_set) return snprintf(buf, n, "0%%");
            return snprintf(buf, n, "%+d%% (%+dt)", v0->timing, v0->tick_off);
        }
        if (!strcmp(key, "length")) return snprintf(buf, n, "%u", ml->length);
        if (!strcmp(key, "destination_display")) {
            return snprintf(buf, n, "MPC T%u: %.18s", ml->mpc_col + 1u, ml->track_name);
        }
    }
    if (!strcmp(key, "pitch")) return snprintf(buf, n, "%d", step->note >= 0 ? tb_pattern_step_pitch(p, p->selected_track, step) : 60);
    if (!strcmp(key, "ui_mode")) return snprintf(buf, n, "%d", s->ui_mode);
    if (!strcmp(key, "track_page")) return snprintf(buf, n, "%d", s->track_page);
    if (!strcmp(key, "screen_mode")) return snprintf(buf, n, "%d", s->ui_mode == 2 ? 2 + s->track_page : s->ui_mode);
    if (!strcmp(key, "popup_step")) return snprintf(buf, n, "%d", s->ui_mode == 1);
    if (!strcmp(key, "popup_track")) return snprintf(buf, n, "%d", s->ui_mode == 2);
    if (!strcmp(key, "row_cursor")) return snprintf(buf, n, "%d", p->selected_step);
    if (!strcmp(key, "row_cursor_display")) return snprintf(buf, n, "%02d", p->selected_step + 1);
    if (!strcmp(key, "advance_mode")) return snprintf(buf, n, "%d", p->advance != 0);
    if (!strcmp(key, "advance_by")) return snprintf(buf, n, "%d", p->advance ? p->advance : s->advance_saved);
    if (!strcmp(key, "eu_pulses")) return snprintf(buf, n, "%d", s->eu_pulses[p->selected_track]);
    if (!strcmp(key, "eu_rotate")) return snprintf(buf, n, "%d", s->eu_rotate[p->selected_track]);
    if (!strcmp(key, "eu_note")) return snprintf(buf, n, "%d", s->eu_note[p->selected_track]);
    if (!strcmp(key, "eu_note_display")) { note_name(s->eu_note[p->selected_track], buf, n); return (int)strlen(buf); }
    if (!strcmp(key, "eu_velocity")) return snprintf(buf, n, "%d", s->eu_velocity[p->selected_track]);
    if (!strcmp(key, "roll_length")) return snprintf(buf, n, "%d", step->roll_length);
    if (!strcmp(key, "roll_length_display")) {
        if (step->roll_length) return snprintf(buf, n, "%d steps", step->roll_length);
        if (step->hits) return snprintf(buf, n, "LEGACY %d", step->hits);
        return snprintf(buf, n, "OFF");
    }
    if (!strcmp(key, "roll_end_velocity")) return snprintf(buf, n, "%d", step->roll_end_velocity ? step->roll_end_velocity : step->velocity ? step->velocity : tr->default_velocity);
    if (!strcmp(key, "roll_end_velocity_display")) return step->roll_end_velocity ? snprintf(buf, n, "%d", step->roll_end_velocity) : snprintf(buf, n, "START");
    if (!strcmp(key, "pitch_display")) { note_name(tb_pattern_step_pitch(p, p->selected_track, step), buf, n); return (int)strlen(buf); }
    if (!strcmp(key, "velocity")) return snprintf(buf, n, "%d", step->velocity ? step->velocity : tr->default_velocity);
    if (!strcmp(key, "velocity_display")) {
        int recorded = step->velocity ? step->velocity : tr->default_velocity;
        if (tr->velocity_mode)
            return snprintf(buf, n, step->velocity ? "%d > %d" : "DEF %d > %d", recorded, tb_track_velocity(tr, recorded));
        return step->velocity ? snprintf(buf, n, "%d", recorded) : snprintf(buf, n, "DEF %d", recorded);
    }
    if (!strcmp(key, "velocity_mode")) return snprintf(buf, n, "%d", tr->velocity_mode);
    if (!strcmp(key, "velocity_scale")) return snprintf(buf, n, "%d", tr->velocity_scale);
    if (!strcmp(key, "velocity_scale_display")) return snprintf(buf, n, "%d%%", tr->velocity_scale);
    if (!strcmp(key, "velocity_fixed")) return snprintf(buf, n, "%d", tr->velocity_fixed);
    if (!strcmp(key, "gate")) return snprintf(buf, n, "%d", step->gate ? step->gate : tr->default_gate);
    if (!strcmp(key, "gate_display")) return step->gate ? snprintf(buf, n, "%d%%", step->gate) : snprintf(buf, n, "DEF %d%%", tr->default_gate);
    if (!strcmp(key, "bend")) return snprintf(buf, n, "%d", step->bend);
    if (!strcmp(key, "bend_display")) return step->bend_set ? snprintf(buf, n, "%+.2f st", step->bend * tr->bend_range / 200.0) : snprintf(buf, n, "DEF 0.00");
    if (!strcmp(key, "timing")) return snprintf(buf, n, "%d", step->timing);
    if (!strcmp(key, "timing_display")) {
        if (!step->timing_set) return snprintf(buf, n, "DEF 0%%");
        if (!step->timing) return snprintf(buf, n, "0%%");
        return snprintf(buf, n, "%+d%%", step->timing);
    }
    if (!strcmp(key, "hits")) return snprintf(buf, n, "%d", step->hits);
    if (!strcmp(key, "hits_display")) return step->hits ? snprintf(buf, n, "%d", step->hits) : snprintf(buf, n, "DEF 1");
    if (!strcmp(key, "rate")) return snprintf(buf, n, "%d", step->rate);
    if (!strcmp(key, "rate_display")) return snprintf(buf, n, "%s", tb_rate_name(step->rate));
    if (!strcmp(key, "period")) return snprintf(buf, n, "%d", step->period);
    if (!strcmp(key, "period_display")) return step->period ? snprintf(buf, n, "%d cycles", step->period) : snprintf(buf, n, "ALL");
    if (!strcmp(key, "offset")) return snprintf(buf, n, "%d", step->offset);
    if (!strcmp(key, "offset_display")) {
        if (!step->period) return snprintf(buf, n, "---");
        if (step->cycles & 0x10) return snprintf(buf, n, "%c %c %c %c", tb_cycle_on(step, 0) ? '1' : '-',
            tb_cycle_on(step, 1) ? '2' : '-', tb_cycle_on(step, 2) ? '3' : '-', tb_cycle_on(step, 3) ? '4' : '-');
        return snprintf(buf, n, "%d of %d", step->offset, step->period);
    }
    if (!strcmp(key, "channel")) return snprintf(buf, n, "%d", tr->channel + 1);
    if (!strcmp(key, "destination")) {
        int index = tb_devices_index(&s->devices, tr->destination);
        return snprintf(buf, n, "%d", index < 0 ? TB_DEVICE_LIMIT + 1 : index);
    }
    if (!strcmp(key, "destination_display")) { tb_devices_name(&s->devices, tr->destination, buf, n); return (int)strlen(buf); }
    if (!strcmp(key, "mute")) return snprintf(buf, n, "%d", tr->muted);
    if (!strcmp(key, "length")) return snprintf(buf, n, "%d", tr->length);
    if (!strcmp(key, "division")) return snprintf(buf, n, "%d", tr->division);
    if (!strcmp(key, "division_display")) return snprintf(buf, n, "%s", tb_division_name(tr->division));
    if (!strcmp(key, "advance")) return snprintf(buf, n, "%d", p->advance);
    if (!strcmp(key, "advance_display")) return p->advance ? snprintf(buf, n, "+%d rows", p->advance) : snprintf(buf, n, "HOLD");
    if (!strcmp(key, "key_scope")) return snprintf(buf, n, "%d", p->global_key);
    if (!strcmp(key, "input_scale")) return snprintf(buf, n, "%d", p->input_scale);
    if (!strcmp(key, "scale")) return snprintf(buf, n, "%d", p->global_key ? p->global_scale : tr->scale);
    if (!strcmp(key, "scale_display")) return snprintf(buf, n, "%s", tb_scale_name(p->global_key ? p->global_scale : tr->scale));
    if (!strcmp(key, "root")) return snprintf(buf, n, "%d", p->global_key ? p->global_root : tr->root);
    if (!strcmp(key, "root_display")) return snprintf(buf, n, "%s", tb_root_name(p->global_key ? p->global_root : tr->root));
    if (!strcmp(key, "swing")) return snprintf(buf, n, "%d", p->swing);
    if (!strcmp(key, "swing_display")) return snprintf(buf, n, "%d%%", p->swing);
    if (!strcmp(key, "default_vel")) return snprintf(buf, n, "%d", tr->default_velocity);
    if (!strcmp(key, "default_gate")) return snprintf(buf, n, "%d", tr->default_gate);
    if (!strcmp(key, "bend_range")) return snprintf(buf, n, "%d", tr->bend_range);
    if (!strcmp(key, "page")) return snprintf(buf, n, "%d", p->page);
    if (!strcmp(key, "page_display")) return snprintf(buf, n, "%02d-%02d", p->page * TB_PAGE_ROWS + 1, (p->page + 1) * TB_PAGE_ROWS);
    if (!strcmp(key, "follow")) return snprintf(buf, n, "%d", p->follow);
    if (!strcmp(key, "view")) return snprintf(buf, n, "%d", s->view_mode);
    if (!strcmp(key, "group")) return snprintf(buf, n, "%d", p->selected_track / 4);
    if (!strcmp(key, "group_display")) return snprintf(buf, n, "%s", p->selected_track < 4 ? "TRACKS 1-4" : "TRACKS 5-8");
    if (!strcmp(key, "pattern")) return snprintf(buf, n, "%d", s->engine.active_slot + 1);
    if (!strcmp(key, "pattern_display")) return snprintf(buf, n, "%d / %d", s->engine.active_slot + 1, TB_PATTERNS);
    if (!strcmp(key, "launch_target")) return snprintf(buf, n, "%d", s->engine.launch_target + 1);
    if (!strcmp(key, "launch_mode")) return snprintf(buf, n, "%d", s->engine.launch_mode);
    if (!strcmp(key, "launch_bars")) return snprintf(buf, n, "%d", s->engine.launch_bars);
    if (!strcmp(key, "launch_seed")) return snprintf(buf, n, "%d", s->engine.launch_seed);
    if (!strcmp(key, "launch_status")) {
        TbEngine *e = &s->engine;
        if (!e->morph_state) return snprintf(buf, n, "READY  /  PATTERN %d", e->active_slot + 1);
        int num = s->time_sig_numerator, den = s->time_sig_denominator;
        const char *fallback = num < 1 || num > 32 || den < 1 || den > 32 || (den & (den - 1)) ? " 4/4*" : "";
        if (e->morph_state == 1 || e->sent_to + e->loop_offset < e->morph_start)
            return snprintf(buf, n, "P%d > P%d QUEUED%s", e->active_slot + 1, e->morph_target + 1, fallback);
        if (e->morph_mode == 1) return snprintf(buf, n, "P%d > P%d SWITCH%s", e->active_slot + 1, e->morph_target + 1, fallback);
        int percent = e->morph_end > e->morph_start ? (int)(100.0 * (e->sent_to + e->loop_offset - e->morph_start) / (e->morph_end - e->morph_start)) : 100;
        return snprintf(buf, n, "P%d > P%d %d%%%s", e->active_slot + 1, e->morph_target + 1, limit(percent, 0, 100), fallback);
    }
    if (!strcmp(key, "track_select")) return snprintf(buf, n, "%d", p->selected_track + 1);
    if (!strcmp(key, "audition")) return snprintf(buf, n, "%d", p->audition);
    if (!strcmp(key, "selected")) {
        if (s->range_active && s->range_track == p->selected_track && s->range_slot == s->engine.active_slot) {
            int lo = s->range_anchor < p->selected_step ? s->range_anchor : p->selected_step;
            int hi = s->range_anchor > p->selected_step ? s->range_anchor : p->selected_step;
            return snprintf(buf, n, "T%d  ROWS %02d-%02d", p->selected_track + 1, lo + 1, hi + 1);
        }
        return snprintf(buf, n, "T%d  ROW %02d", p->selected_track + 1, p->selected_step + 1);
    }
    if (!strcmp(key, "port_status")) {
        if (s->clipboard_notice_frames > 0) {
            if (s->clipboard_notice == 1) return snprintf(buf, n, "COPIED %d STEP%s", s->engine.copied_range_count, s->engine.copied_range_count == 1 ? "" : "S");
            if (s->clipboard_notice == 2) return snprintf(buf, n, "PASTED %d STEP%s", s->engine.copied_range_count, s->engine.copied_range_count == 1 ? "" : "S");
            if (s->clipboard_notice == 3) return snprintf(buf, n, "PASTE: OUT OF ROWS");
            if (s->clipboard_notice == 4) return snprintf(buf, n, "COPY A STEP FIRST");
            if (s->clipboard_notice == 5) return snprintf(buf, n, "PATTERN COPIED");
            if (s->clipboard_notice == 6) return snprintf(buf, n, "PATTERN PASTED");
            if (s->clipboard_notice == 7) return snprintf(buf, n, "COPY A PATTERN FIRST");
        }
        if (s->mpc_snap.connected) {
            const TbMpcLane *sel = (p->selected_track < TB_MPC_EXT_MAX_COLS && s->mpc_snap.lane[p->selected_track].valid)
                ? &s->mpc_snap.lane[p->selected_track] : NULL;
            char row_tag[12];
            if (s->mpc_snap.row == 0) snprintf(row_tag, sizeof row_tag, "MAIN");
            else snprintf(row_tag, sizeof row_tag, "R%u", s->mpc_snap.row);
            if (sel) {
                return snprintf(buf, n, "MPC T%u: %.12s [%s]", sel->mpc_col + 1u, sel->track_name, row_tag);
            }
            return snprintf(buf, n, "NATIVE [%s] / %u TRK", row_tag, s->mpc_snap.lane_count);
        }
        for (int i = 0; i < TB_TRACKS; ++i) if (s->port[i] < 0) return snprintf(buf, n, "MIDI PORT ERROR");
        char name[32]; tb_devices_name(&s->devices, tr->destination, name, sizeof name);
        if (s->port_conflict) return snprintf(buf, n, "TB %08x / ID CHANGED / CH %d", (unsigned)s->port_id, tr->channel + 1);
        if (tr->destination) return snprintf(buf, n, "MPC + %s / CH %d", name, tr->channel + 1);
        return snprintf(buf, n, "TB %08x / %.14s / CH %d", (unsigned)s->port_id, name, tr->channel + 1);
    }
    if (!strcmp(key, "state")) {
        if (n <= 16 || snprintf(buf, (size_t)n, "TBP:%08x:%02x:", (unsigned)s->port_id, port_id_check(s->port_id)) != 16) return 0;
        size_t saved = tb_save(&s->engine, buf + 16, (size_t)n - 16);
        return saved ? (int)(saved + 16) : 0;
    }
    if (!strcmp(key, "clear") || !strcmp(key, "off") || !strcmp(key, "defaults") ||
        !strcmp(key, "undo") || !strcmp(key, "redo") || !strcmp(key, "copy_step") ||
        !strcmp(key, "paste_step") || !strcmp(key, "copy_track") || !strcmp(key, "paste_track") ||
        !strcmp(key, "copy_pattern") || !strcmp(key, "paste_pattern") ||
        !strcmp(key, "clear_track") || !strcmp(key, "step_down") || !strcmp(key, "step_up") ||
        !strcmp(key, "track_down") || !strcmp(key, "track_up") || !strcmp(key, "nav_up") ||
        !strcmp(key, "nav_down") || !strcmp(key, "nav_left") || !strcmp(key, "nav_right") ||
        !strcmp(key, "popup_close") || !strcmp(key, "eu_generate") || !strcmp(key, "launch_go") ||
        !strcmp(key, "launch_cancel") || !strcmp(key, "launch_shuffle")) return snprintf(buf, n, "0");
    return 0;
}

/* Called by the small wrapper patch, under the same lock as song_pos(). */
void trackerboy_cycle(void *inst, int valid, double start, double end) {
    Adapter *s = inst;
    s->cycle_valid = valid;
    s->cycle_start = start;
    s->cycle_end = end;
}

void trackerboy_meter(void *inst, int bar_valid, double bar_start, int numerator, int denominator) {
    Adapter *s = inst;
    s->bar_valid = bar_valid; s->bar_start = bar_start;
    s->time_sig_numerator = numerator; s->time_sig_denominator = denominator;
}

static void song_pos(void *inst, double ppq, double bpm, int playing, int frames) {
    Adapter *s = inst;
    int native = sync_mpc_ext(s);
    s->mpc_playing = (playing && ppq >= 0) ? 1 : 0;
    s->mpc_ppq = ppq;
    if (native) {
        /* In native MPC bridge mode, MPC itself plays the clips; do not run the
         * legacy ALSA MIDI sequencer (which would double-fire or echo back). */
        if (s->engine.rel_clock.playing && !s->mpc_playing) tb_stop(&s->engine);
        TbPattern *p = &s->engine.pattern;
        int64_t step_abs = (playing && ppq >= 0) ? (int64_t)floor(ppq * 4.0 + 1e-6) : -1;
        for (int i = 0; i < TB_MPC_EXT_MAX_COLS; ++i) {
            const TbMpcLane *ml = &s->mpc_snap.lane[i];
            if (step_abs >= 0 && ml->valid) {
                int len = ml->length > 0 ? ml->length : 16;
                s->mpc_play_row[i] = (int)((step_abs % len + len) % len);
            } else {
                s->mpc_play_row[i] = -1;
            }
        }
        /* Keep relationship runtime clock, queued-boundary commits, and lamp live! */
        double bar_b = (s->time_sig_numerator > 0 && s->time_sig_denominator > 0)
            ? 4.0 * (double)s->time_sig_numerator / (double)s->time_sig_denominator : 4.0;
        int old_playing = s->engine.rel_clock.playing;
        uint32_t old_pending = s->engine.relationships.pending;
        s->engine.rel_clock.playing = s->mpc_playing;
        s->engine.rel_clock.position = ppq >= 0.0 ? ppq : 0.0;
        s->engine.rel_clock.beat_origin = 0.0;
        s->engine.rel_clock.beat_beats = 1.0;
        s->engine.rel_clock.bar_origin = s->bar_valid ? s->bar_start : 0.0;
        s->engine.rel_clock.bar_beats = bar_b;
        for (int i = 0; i < TB_TRACKS; ++i) {
            s->engine.rel_clock.step_origin[i] = 0.0;
            s->engine.rel_clock.step_beats[i] = 0.25;
        }
        if (s->mpc_playing) {
            tb_rel_runtime_commit(&s->engine.relationships, s->engine.rel_clock.position);
        } else if (old_playing) {
            tb_rel_runtime_commit(&s->engine.relationships, 1e18);
        }
        native_apply_rules(s);
        if (old_pending != s->engine.relationships.pending) {
            s->rule_lamp_at = 0;
            for (int i = 0; i < RULE_COUNT; ++i)
                if (!strcmp(RULE_KEYS[i], "rule_status")) s->rule_changed |= UINT64_C(1) << i;
        }
        if (s->frames >= s->rule_lamp_at || old_playing != s->engine.rel_clock.playing) {
            const TbRelRule *r = &s->engine.relationships.desired.rule[s->rule_slot];
            char status[48];
            rule_param_text(s, "rule_status", status, sizeof status);
            int queued = (s->engine.relationships.pending & (UINT32_C(1) << s->rule_slot)) != 0;
            int win_now = 0;
            uint32_t ep_now = 0;
            native_rule_window_epoch(s, &s->engine.relationships.active.rule[s->rule_slot], &win_now, &ep_now);
            int lamp = queued ? RULE_LAMP_QUEUED :
                       !r->enabled ? RULE_LAMP_OFF : strcmp(status, "ACTIVE") || !r->amount || !r->chance ? RULE_LAMP_NOTICE :
                       win_now ? RULE_LAMP_WINDOW : RULE_LAMP_READY;
            if (lamp != s->rule_lamp) {
                s->rule_lamp = lamp;
                s->rule_changed |= UINT64_C(1) << (RULE_COUNT - 1);
            }
            s->rule_lamp_at = s->frames + 2205;
        }
        if (p->follow && p->selected_track < TB_MPC_EXT_MAX_COLS) {
            int pr = s->mpc_play_row[p->selected_track];
            if (pr >= 0) {
                uint8_t page = (uint8_t)(pr / TB_PAGE_ROWS);
                if (page != p->page) {
                    p->page = page;
                    s->changed |= CHANGED_ALL;
                }
            }
        }
        s->frames += frames > 0 ? (uint64_t)frames : 0;
        if (s->audition_release_pending) audition_off(s);
        return;
    }
    for (int i = 0; i < TB_MPC_EXT_MAX_COLS; ++i) s->mpc_play_row[i] = -1;
    TbClock c = {.ppq=ppq, .bpm=bpm, .sample_rate=44100.0,
                 .cycle_start=s->cycle_start, .cycle_end=s->cycle_end,
                 .frames=frames, .playing=playing, .valid=ppq >= 0 && bpm > 0,
                 .cycle_valid=s->cycle_valid, .bar_start=s->bar_start, .bar_valid=s->bar_valid,
                 .time_sig_numerator=s->time_sig_numerator, .time_sig_denominator=s->time_sig_denominator};
    unsigned old_page = s->engine.pattern.page;
    unsigned old_slot = s->engine.active_slot, old_morph = s->engine.morph_state;
    uint32_t old_pending = s->engine.relationships.pending;
    int old_sources_lost = s->engine.relationships.sources_lost;
    int old_ready = rule_source_ready(s, &s->engine.relationships.desired.rule[s->rule_slot]);
    int old_playing = s->engine.rel_clock.playing;
    tb_process(&s->engine, &c);
    if (old_pending != s->engine.relationships.pending || old_sources_lost != s->engine.relationships.sources_lost ||
        old_ready != rule_source_ready(s, &s->engine.relationships.desired.rule[s->rule_slot])) {
        s->rule_lamp_at = 0;
        for (int i=0; i<RULE_COUNT; ++i) if (!strcmp(RULE_KEYS[i],"rule_status")) s->rule_changed |= UINT64_C(1)<<i;
    }
    if (s->frames >= s->rule_lamp_at || old_playing != s->engine.rel_clock.playing) {
        const TbRelRule *r = &s->engine.relationships.desired.rule[s->rule_slot];
        char status[48];
        rule_param_text(s,"rule_status",status,sizeof status);
        int queued = (s->engine.relationships.pending & (UINT32_C(1) << s->rule_slot)) != 0;
        int lamp = queued ? RULE_LAMP_QUEUED :
                   !r->enabled ? RULE_LAMP_OFF : strcmp(status,"ACTIVE") || !r->amount || !r->chance ? RULE_LAMP_NOTICE :
                   tb_relationship_in_window(&s->engine,s->rule_slot) ? RULE_LAMP_WINDOW : RULE_LAMP_READY;
        if (lamp != s->rule_lamp) {
            s->rule_lamp = lamp;
            s->rule_changed |= UINT64_C(1) << (RULE_COUNT - 1);
        }
        s->rule_lamp_at = s->frames + 2205; /* UI only: sample the schedule about every 50 ms. */
    }
    if (old_page != s->engine.pattern.page || old_slot != s->engine.active_slot || old_morph != s->engine.morph_state) s->changed |= CHANGED_ALL;
    int progress = -1;
    if (s->engine.morph_state == 2 && s->engine.morph_mode == 2 && s->engine.morph_end > s->engine.morph_start)
        progress = limit((int)(100.0 * (s->engine.sent_to + s->engine.loop_offset - s->engine.morph_start) /
                               (s->engine.morph_end - s->engine.morph_start)), -1, 100);
    if (progress != s->launch_progress) {
        s->launch_progress = progress;
        for (int i = 0; i < CHANGED_COUNT; ++i) if (!strcmp(CHANGED_KEYS[i], "launch_status")) s->changed |= UINT64_C(1) << i;
    }
    s->frames += frames > 0 ? (uint64_t)frames : 0;
    if (s->audition_release_pending) audition_off(s);
}

static void render(void *inst, int16_t *out, int frames) {
    Adapter *s = inst;
    if (s->selection_age < 44100) s->selection_age += frames;
    if (s->clipboard_notice_frames > 0) s->clipboard_notice_frames -= frames;
    memset(out, 0, (size_t)frames * 2 * sizeof *out);
}

int mpc_engine_changed(void *inst, char *key, int n) {
    Adapter *s = inst;
    for (int i = 0; i < CHANGED_COUNT; ++i) if (s->changed & (UINT64_C(1) << i)) {
        s->changed &= ~(UINT64_C(1) << i);
        snprintf(key, n, "%s", CHANGED_KEYS[i]);
        return 1;
    }
    for (int i = 0; i < RULE_COUNT; ++i) if (s->rule_changed & (UINT64_C(1) << i)) {
        s->rule_changed &= ~(UINT64_C(1) << i);
        snprintf(key, n, "%s", RULE_KEYS[i]);
        return 1;
    }
    return 0;
}

static const mpc_engine_t API = { create, destroy, midi, set_param, get_param, render, NULL, song_pos };
const mpc_engine_t *mpc_engine(void) { return &API; }
