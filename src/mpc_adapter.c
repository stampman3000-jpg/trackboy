/* MPC integration: VST parameter bridge plus one ALSA output per instance. The
 * musical model and scheduler in tracker.c know nothing about ALSA or VST. */
#include "tracker.h"
#include "midi_devices.h"
#include "mpc_ext_client.h"
#include "port_identity.h"
#include "remote_keys.h"
#include "native_keys.h"
#include "view_state.h"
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

typedef struct { uint64_t lo, hi; } TbStepMask;

static inline TbStepMask tb_mask_zero(void) { return (TbStepMask){ 0, 0 }; }
static inline TbStepMask tb_mask_all(void) { return (TbStepMask){ UINT64_MAX, UINT64_MAX }; }
static inline TbStepMask tb_mask_single(int st) {
    if (st < 0 || st >= TB_STEPS) return tb_mask_zero();
    return st < 64 ? (TbStepMask){ UINT64_C(1) << st, 0 } : (TbStepMask){ 0, UINT64_C(1) << (st - 64) };
}
static inline int tb_mask_any(TbStepMask m) { return (m.lo | m.hi) != 0; }
static inline int tb_mask_eq(TbStepMask a, TbStepMask b) { return a.lo == b.lo && a.hi == b.hi; }
static inline int mask_bit(TbStepMask m, int st) {
    if (st < 0 || st >= TB_STEPS) return 0;
    return st < 64 ? ((m.lo & (UINT64_C(1) << st)) != 0) : ((m.hi & (UINT64_C(1) << (st - 64))) != 0);
}
static inline void tb_mask_set(TbStepMask *m, int st) {
    if (st < 0 || st >= TB_STEPS) return;
    if (st < 64) m->lo |= UINT64_C(1) << st; else m->hi |= UINT64_C(1) << (st - 64);
}
static inline void tb_mask_xor(TbStepMask *m, int st) {
    if (st < 0 || st >= TB_STEPS) return;
    if (st < 64) m->lo ^= UINT64_C(1) << st; else m->hi ^= UINT64_C(1) << (st - 64);
}
static inline TbStepMask tb_mask_shr(TbStepMask m, int shift) {
    if (shift <= 0) return m;
    if (shift >= 128) return tb_mask_zero();
    if (shift == 64) return (TbStepMask){ m.hi, 0 };
    if (shift > 64) return (TbStepMask){ m.hi >> (shift - 64), 0 };
    return (TbStepMask){ (m.lo >> shift) | (m.hi << (64 - shift)), m.hi >> shift };
}
static inline TbStepMask tb_mask_shl(TbStepMask m, int shift) {
    if (shift <= 0) return m;
    if (shift >= 128) return tb_mask_zero();
    if (shift == 64) return (TbStepMask){ 0, m.lo };
    if (shift > 64) return (TbStepMask){ 0, m.lo << (shift - 64) };
    return (TbStepMask){ m.lo << shift, (m.hi << shift) | (m.lo >> (64 - shift)) };
}

typedef struct { uint8_t status, a, b; uint64_t at; int live; } Echo;
typedef struct {
    uint8_t   initialized;
    TbMpcLane lane[TB_MPC_EXT_MAX_COLS];
} NativePatternSlot;
typedef struct {
    TbEngine engine;
    TbDevices devices;
    TbMpcExt mpc_ext;
    TbNativeKeysClient native_keys;
    TbMpcExtSnap mpc_snap;
    TbMpcExtSnap scratch_snap;
    TbMpcLane scratch_lanes[TB_MPC_EXT_MAX_COLS];
    TbMpcRawNote scratch_raw[TB_MPC_EXT_MAX_NOTES];
    unsigned mpc_snap_gen;
    uint32_t mpc_last_epoch, mpc_last_row;
    int mpc_play_row[TB_MPC_EXT_MAX_COLS];
    int mpc_playing;
    double mpc_ppq;
    uint64_t native_chord_ms;
    int native_chord_track, native_chord_step;
    NativePatternSlot native_slots[TB_PATTERNS];
    NativePatternSlot native_copied_pattern;
    int native_have_pattern;
    TbMpcLane native_copied_track;
    int native_have_track;
    TbMpcCell native_copied_range[TB_STEPS];
    int native_copied_range_count;
    TbStepMask native_copied_mask, copied_mask;
    int native_have_step;
    int native_bank_valid;
    int native_bank_restored;
    uint32_t native_bank_epoch;
    char native_bank_project[48];
    uint32_t native_switch_cols;         /* columns written by the last switch, until edited or externally replaced */
    uint32_t native_switch_changed_cols; /* subset of native_switch_cols whose live clip visibly changed on switch */
    uint32_t native_switch_settled;      /* subset of native_switch_cols whose post-switch readback matched bank */
    uint32_t native_switch_reverted;     /* subset of native_switch_cols already seen reverted by MPC Undo */
    int      native_switch_edited;       /* 1 once any TrackBoy or novel external edit happened after the switch */
    NativePatternSlot native_switch_prev; /* live Row 0 lanes right before the last native_push_slot */
    int native_skip_capture;
    int native_saved_slot;
    int midi_mode;
    TbViewStore view_store;
    TbProjectView view;
    int view_loaded;
    uint32_t visible_cols[TB_MPC_EXT_MAX_COLS];
    uint32_t visible_count;
    int native_sel_col;
    int cursor_mpc_col;
    int col_scroll;
    const TbAdapterExtHooks *ext_ui_hooks;
    void *ext_ui;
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
    int pending_pattern;           /* -1 = none, 0..TB_PATTERNS-1 = queued pattern slot */
    int pending_have_bar;          /* 1 if armed using next-bar fallback (cycle locators invalid) */
    double pending_bar_start;
    double pending_bar_next;
    int wrap_have_last_ppq;
    double wrap_last_ppq;
    int wrap_loop_pending;
    uint64_t changed;
    int view_mode; /* 0 = eight columns, 1 = four columns */
    uint32_t port_id;
    int port_conflict;
    int ui_mode, track_page, selection_age, advance_saved;
    int keyboard_nav_pending;
    uint64_t keyboard_nav_at;
    uint64_t keyboard_shift_until_ms;
    uint64_t keyboard_toggle_until_ms;
    int range_active, range_anchor, range_track, range_slot;
    int range_is_span, select_mode;
    TbStepMask sel_mask;
    int clipboard_notice, clipboard_notice_frames;
    uint64_t created_ms;
    int bridge_missing;
    int eu_pulses[TB_TRACKS], eu_rotate[TB_TRACKS], eu_note[TB_TRACKS], eu_velocity[TB_TRACKS], eu_layer[TB_TRACKS];
    int eu_skips;
} Adapter;

static const char *CHANGED_KEYS[] = {
    "pitch", "velocity", "gate", "bend", "channel", "mute", "advance", "audition",
    "length", "division", "hits", "rate", "period", "offset", "default_vel", "default_gate",
    "bend_range", "page", "follow", "view", "group", "track_select",
    "cycle_1", "cycle_2", "cycle_3", "cycle_4", "timing", "pattern", "destination",
    "scale", "root", "swing", "ui_mode", "popup_step", "popup_track", "advance_mode", "advance_by",
    "eu_pulses", "eu_rotate", "eu_note", "eu_velocity", "roll_length", "roll_end_velocity", "key_scope", "input_scale",
    "velocity_mode", "velocity_scale", "velocity_fixed", "track_page", "screen_mode", "bridge_missing", "eu_layer", "select_mode", "bridge_mode", "row_cursor"
};
enum { CHANGED_COUNT = (int)(sizeof CHANGED_KEYS / sizeof CHANGED_KEYS[0]) };
#define CHANGED_ALL ((UINT64_C(1) << CHANGED_COUNT) - 1)
#define CHANGED_NO_CURSOR (CHANGED_ALL & ~(UINT64_C(1) << (CHANGED_COUNT - 1)))

static int limit(int n, int lo, int hi) { return n < lo ? lo : n > hi ? hi : n; }

static void note_name(int note, char *buf, int n) {
    /* MPC labels MIDI note 0 as C-2 and middle C (60) as C3. */
    static const char *names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    if (note == TB_REST) snprintf(buf, n, "---");
    else if (note == TB_NOTE_OFF) snprintf(buf, n, "OFF");
    else snprintf(buf, n, "%s%d", names[note % 12], note / 12 - 2);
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

static int keyboard_toggle_active(const Adapter *s) {
    uint64_t now = monotonic_ms();
    return now && s->keyboard_toggle_until_ms >= now;
}

static void adapter_clear_range(Adapter *s) {
    s->range_active = 0;
    s->range_is_span = 0;
    s->sel_mask = tb_mask_zero();
}

static void adapter_reset_selection(Adapter *s) {
    adapter_clear_range(s);
    s->select_mode = 0;
    s->changed |= CHANGED_ALL;
}

static void adapter_set_range_mask(Adapter *s, int a, int b) {
    if (a > b) { int t = a; a = b; b = t; }
    a = limit(a, 0, TB_STEPS - 1);
    b = limit(b, 0, TB_STEPS - 1);
    TbStepMask mask = tb_mask_zero();
    for (int i = a; i <= b; ++i) tb_mask_set(&mask, i);
    s->sel_mask = mask;
}

static TbStepMask adapter_selected_mask(const Adapter *s) {
    const TbPattern *p = &s->engine.pattern;
    if (s->range_active && s->range_track == p->selected_track &&
        s->range_slot == s->engine.active_slot)
        return s->sel_mask;
    return tb_mask_single(p->selected_step);
}

static void adapter_extend_range(Adapter *s, int row) {
    TbEngine *e = &s->engine;
    TbPattern *p = &e->pattern;
    if (!s->range_active || !s->range_is_span || s->range_track != p->selected_track ||
        s->range_slot != e->active_slot) {
        s->range_active = s->range_is_span = 1;
        s->range_anchor = p->selected_step;
        s->range_track = p->selected_track;
        s->range_slot = e->active_slot;
    }
    tb_select(e, p->selected_track, row);
    p->follow = 0;
    adapter_set_range_mask(s, s->range_anchor, p->selected_step);
}

static int mask_first(TbStepMask mask) {
    for (int i = 0; i < TB_STEPS; ++i) if (mask_bit(mask, i)) return i;
    return -1;
}

static int mask_last(TbStepMask mask) {
    for (int i = TB_STEPS - 1; i >= 0; --i) if (mask_bit(mask, i)) return i;
    return -1;
}

static int mask_count(TbStepMask mask) {
    int count = 0;
    uint64_t a = mask.lo, b = mask.hi;
    while (a) { a &= a - 1; ++count; }
    while (b) { b &= b - 1; ++count; }
    return count;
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
    (void)offset;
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

static void audition_off_cb(void *adapter) { audition_off((Adapter *)adapter); }
static void switch_native_pattern_cb(void *adapter, int slot);
static const TbMpcLane *get_native_slot_lane_cb(void *adapter, int slot, int track);

static TbAdapterCtx adapter_ctx(Adapter *s) {
    TbAdapterCtx ctx = {
        .engine = &s->engine,
        .mpc_ext = &s->mpc_ext,
        .mpc_snap = &s->mpc_snap,
        .mpc_playing = &s->mpc_playing,
        .mpc_ppq = &s->mpc_ppq,
        .frames = &s->frames,
        .bar_valid = &s->bar_valid,
        .bar_start = &s->bar_start,
        .time_sig_numerator = &s->time_sig_numerator,
        .time_sig_denominator = &s->time_sig_denominator,
        .changed = &s->changed,
        .changed_all = CHANGED_ALL,
        .range_active = &s->range_active,
        .adapter = s,
        .audition_off = audition_off_cb,
        .note_name = note_name,
        .switch_native_pattern = switch_native_pattern_cb,
        .get_native_slot_lane = get_native_slot_lane_cb,
    };
    return ctx;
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
    if (seq_open(&s->seq, "default", 1, 1) < 0 || !s->seq) { s->seq = NULL; return; }
    if (!assign_port_identity(s, s->port_id)) return;
    int port = seq_port(s->seq, "Output", (1u << 0) | (1u << 5), (1u << 1) | (1u << 20));
    if (port >= 0) for (int i = 0; i < PORTS; ++i) s->port[i] = port;
}

static const char *mpc_type_tag(const char *t) {
    if (!t || !*t) return "TRK";
    if (!strcmp(t, "drum")) return "DRM";
    if (!strcmp(t, "keygroup")) return "KEY";
    if (!strcmp(t, "plugin")) return "PLG";
    if (!strcmp(t, "midi")) return "MID";
    if (!strcmp(t, "cv")) return "CV";
    if (!strcmp(t, "clip")) return "CLP";
    return "TRK";
}

static void native_persist_view(Adapter *s) {
    if (!s->view_loaded || !s->view.key[0]) return;
    s->view.col_scroll = (uint8_t)limit(s->col_scroll, 0, TB_VIEW_MAX_TRACKS - 1);
    s->view.row_scroll = (uint8_t)limit(s->engine.pattern.page, 0, TB_STEPS / TB_PAGE_ROWS - 1);
    (void)tb_view_store_put(&s->view_store, &s->view);
}

static void native_rebuild_visible(Adapter *s) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < s->mpc_snap.lane_count && i < TB_MPC_EXT_MAX_COLS; ++i) {
        if (!s->mpc_snap.lane[i].valid) continue;
        if (tb_view_is_collapsed(&s->view, s->mpc_snap.lane[i].mpc_col)) continue;
        s->visible_cols[n++] = i;
    }
    if (n == 0 && s->mpc_snap.lane_count > 0) {
        /* Safety: never hide every track in the project. */
        for (uint32_t i = 0; i < s->mpc_snap.lane_count && i < TB_MPC_EXT_MAX_COLS; ++i) {
            if (s->mpc_snap.lane[i].valid) s->visible_cols[n++] = i;
        }
    }
    s->visible_count = n;
}

static void native_reconcile_cursor(Adapter *s) {
    int previous_col = s->cursor_mpc_col;
    int previous_screen_col = s->engine.pattern.selected_track;
    native_rebuild_visible(s);
    if (s->visible_count == 0) {
        if (previous_col >= 0) adapter_reset_selection(s);
        s->native_sel_col = 0;
        s->col_scroll = 0;
        s->cursor_mpc_col = -1;
        return;
    }
    int found = -1;
    if (s->cursor_mpc_col >= 0) {
        for (uint32_t v = 0; v < s->visible_count; ++v) {
            uint32_t li = s->visible_cols[v];
            if ((int)s->mpc_snap.lane[li].mpc_col == s->cursor_mpc_col) {
                found = (int)v;
                break;
            }
        }
    }
    if (found >= 0) {
        s->native_sel_col = found;
    } else {
        s->native_sel_col = limit(s->native_sel_col, 0, (int)s->visible_count - 1);
        s->cursor_mpc_col = (int)s->mpc_snap.lane[s->visible_cols[s->native_sel_col]].mpc_col;
    }
    if (previous_col >= 0 && previous_col != s->cursor_mpc_col) adapter_reset_selection(s);
    int max_page_scroll = (((int)s->visible_count - 1) / TB_TRACKS) * TB_TRACKS;
    s->col_scroll = (limit(s->col_scroll, 0, max_page_scroll) / TB_TRACKS) * TB_TRACKS;
    if (s->native_sel_col < s->col_scroll || s->native_sel_col >= s->col_scroll + TB_TRACKS) {
        s->col_scroll = (s->native_sel_col / TB_TRACKS) * TB_TRACKS;
        if (s->col_scroll > max_page_scroll) s->col_scroll = max_page_scroll;
    }
    s->engine.pattern.selected_track = (uint8_t)limit(s->native_sel_col - s->col_scroll, 0, TB_TRACKS - 1);
    if (previous_screen_col != s->engine.pattern.selected_track) adapter_reset_selection(s);
}

static int native_lane_idx_at_screen(const Adapter *s, int screen_col) {
    if (!s->mpc_snap.connected || screen_col < 0 || screen_col >= TB_TRACKS) return -1;
    int vis = s->col_scroll + screen_col;
    if (vis < 0 || (uint32_t)vis >= s->visible_count) return -1;
    uint32_t li = s->visible_cols[vis];
    if (li >= s->mpc_snap.lane_count || !s->mpc_snap.lane[li].valid) return -1;
    return (int)li;
}

static int native_selected_lane_idx(const Adapter *s) {
    if (!s->mpc_snap.connected || s->visible_count == 0) return -1;
    int sel = limit(s->native_sel_col, 0, (int)s->visible_count - 1);
    uint32_t li = s->visible_cols[sel];
    if (li >= s->mpc_snap.lane_count || !s->mpc_snap.lane[li].valid) return -1;
    return (int)li;
}

static void native_select_visible_col(Adapter *s, int vis_idx, int keep_page) {
    if (!s->mpc_snap.connected || s->visible_count == 0) return;
    vis_idx = limit(vis_idx, 0, (int)s->visible_count - 1);
    if (vis_idx != s->native_sel_col) adapter_reset_selection(s);
    int old_scroll = s->col_scroll;
    s->native_sel_col = vis_idx;
    s->cursor_mpc_col = (int)s->mpc_snap.lane[s->visible_cols[vis_idx]].mpc_col;
    int max_page_scroll = (((int)s->visible_count - 1) / TB_TRACKS) * TB_TRACKS;
    if (vis_idx < s->col_scroll || vis_idx >= s->col_scroll + TB_TRACKS) {
        s->col_scroll = (vis_idx / TB_TRACKS) * TB_TRACKS;
        if (s->col_scroll > max_page_scroll) s->col_scroll = max_page_scroll;
    }
    int page = s->engine.pattern.page;
    tb_select(&s->engine, limit(vis_idx - s->col_scroll, 0, TB_TRACKS - 1), s->engine.pattern.selected_step);
    if (keep_page) s->engine.pattern.page = (uint8_t)page;
    if (s->col_scroll != old_scroll) native_persist_view(s);
    s->changed |= CHANGED_ALL;
}

static void native_lane_clear_steps(TbMpcLane *ml) {
    for (int st = 0; st < TB_MPC_EXT_MAX_STEPS; ++st) {
        ml->step[st].count = 0;
        ml->step[st].overflow = 0;
        for (int v = 0; v < TB_MPC_EXT_MAX_VOICES; ++v) ml->step[st].voice[v].note = -1;
    }
    ml->note_count = 0;
    ml->overflow = 0;
}

static int native_get_clean_lane(Adapter *s, int track, TbMpcLane *out) {
    if (!s->mpc_snap.connected || track < 0 || track >= TB_MPC_EXT_MAX_COLS) return 0;
    if (s->ext_ui_hooks && s->ext_ui_hooks->get_clean_lane) {
        TbAdapterCtx ctx = adapter_ctx(s);
        if (s->ext_ui_hooks->get_clean_lane(s->ext_ui, &ctx, track, out)) return out->valid != 0;
    }
    *out = s->mpc_snap.lane[track];
    return out->valid != 0;
}

static int native_view_only_text(uint8_t view_only, char *buf, int n) {
    if (view_only & TB_MPC_VIEW_ONLY_NOTES)
        return snprintf(buf, n, "TOO MANY NOTES - VIEW ONLY");
    return snprintf(buf, n, "CLIP LONGER THAN %d - VIEW ONLY", TB_MPC_EXT_MAX_STEPS);
}

static int native_lane_editable(Adapter *s, const TbMpcLane *ml, int notify) {
    if (!ml || !ml->valid) return 0;
    if (!ml->view_only) return 1;
    if (notify) {
        s->clipboard_notice_frames = 0;
        s->changed |= CHANGED_ALL;
    }
    return 0;
}

static int native_slot_lane_idx(const NativePatternSlot *ns, uint32_t mpc_col) {
    if (ns->initialized) {
        for (int t = 0; t < TB_MPC_EXT_MAX_COLS; ++t) {
            if (ns->lane[t].valid && ns->lane[t].mpc_col == mpc_col) return t;
        }
    }
    return -1;
}

static uint32_t native_col_bit(uint32_t col) {
    return col < 32u ? UINT32_C(1) << col : 0;
}

static void native_capture_slot(Adapter *s, int slot) {
    if (!s->mpc_snap.connected || s->native_skip_capture || slot < 0 || slot >= TB_PATTERNS) return;
    NativePatternSlot *ns = &s->native_slots[slot];
    uint32_t count = s->mpc_snap.lane_count;
    uint32_t seen_cols = 0;
    for (uint32_t t = 0; t < count; ++t) {
        const TbMpcLane *live = &s->mpc_snap.lane[t];
        TbMpcLane *out = &s->scratch_lanes[t];
        uint32_t col = live->valid ? native_col_bit(live->mpc_col) : 0;
        seen_cols |= col;
        if (!(s->native_switch_cols & col) && native_lane_editable(s, live, 0)) {
            if (!native_get_clean_lane(s, (int)t, out)) *out = *live;
            if (!out->view_only) continue;
        }
        int saved = live->valid ? native_slot_lane_idx(ns, live->mpc_col) : -1;
        if (saved >= 0) *out = ns->lane[saved];
        else out->valid = 0;
    }
    uint32_t missing = s->native_switch_cols & ~seen_cols;
    for (int t = 0; missing && t < TB_MPC_EXT_MAX_COLS && count < TB_MPC_EXT_MAX_COLS; ++t) {
        const TbMpcLane *saved = &ns->lane[t];
        if (saved->valid && (missing & native_col_bit(saved->mpc_col))) s->scratch_lanes[count++] = *saved;
    }
    memcpy(ns->lane, s->scratch_lanes, count * sizeof ns->lane[0]);
    for (uint32_t t = count; t < TB_MPC_EXT_MAX_COLS; ++t) ns->lane[t].valid = 0;
    ns->initialized = 1;
    s->native_saved_slot = slot;
}

static void native_clear_switch_guard(Adapter *s) {
    s->native_switch_cols = 0;
    s->native_switch_changed_cols = 0;
    s->native_switch_settled = 0;
    s->native_switch_reverted = 0;
    s->native_switch_edited = 0;
    memset(&s->native_switch_prev, 0, sizeof s->native_switch_prev);
}

static void native_mark_edited(Adapter *s, int track) {
    if (track >= 0 && (uint32_t)track < s->mpc_snap.lane_count) {
        uint32_t bit = native_col_bit(s->mpc_snap.lane[track].mpc_col);
        s->native_switch_cols &= ~bit;
        s->native_switch_changed_cols &= ~bit;
        s->native_switch_settled &= ~bit;
        s->native_switch_reverted &= ~bit;
        s->native_switch_edited = 1;
    }
    s->native_bank_restored = 0;
    int slot = s->engine.active_slot;
    if (!s->native_skip_capture) {
        native_capture_slot(s, slot);
        return;
    }

    /* A restored or reverted clip can still differ from the bank on other tracks. */
    TbMpcLane *edited = &s->scratch_lanes[0];
    if (!native_get_clean_lane(s, track, edited) || edited->view_only) return;
    NativePatternSlot *ns = &s->native_slots[slot];
    int dest = native_slot_lane_idx(ns, edited->mpc_col);
    if (dest < 0) {
        for (dest = 0; dest < TB_MPC_EXT_MAX_COLS && ns->lane[dest].valid; ++dest) {}
    }
    if (dest >= TB_MPC_EXT_MAX_COLS) return;
    ns->lane[dest] = *edited;
    ns->initialized = 1;
    s->native_saved_slot = slot;
}

static uint8_t native_slot_default_len(const NativePatternSlot *ns, int preferred_col) {
    if (!ns || !ns->initialized) return 16;
    uint8_t lens[TB_MPC_EXT_MAX_COLS];
    uint8_t counts[TB_MPC_EXT_MAX_COLS];
    int unique = 0;
    uint8_t pref_len = 0;
    for (int t = 0; t < TB_MPC_EXT_MAX_COLS; ++t) {
        const TbMpcLane *l = &ns->lane[t];
        if (!l->valid || l->view_only || l->length < 1 || l->length > TB_MPC_EXT_MAX_STEPS) continue;
        if (preferred_col >= 0 && (int)l->mpc_col == preferred_col) pref_len = l->length;
        int found = -1;
        for (int k = 0; k < unique; ++k) {
            if (lens[k] == l->length) { found = k; break; }
        }
        if (found >= 0) counts[found]++;
        else { lens[unique] = l->length; counts[unique] = 1; unique++; }
    }
    if (unique == 0) return 16;
    uint8_t best_len = lens[0], best_cnt = counts[0];
    for (int k = 1; k < unique; ++k) {
        if (counts[k] > best_cnt || (counts[k] == best_cnt && pref_len && lens[k] == pref_len)) {
            best_len = lens[k];
            best_cnt = counts[k];
        }
    }
    return best_len;
}

static int native_lane_steps_equal(const TbMpcLane *la, const TbMpcLane *lb) {
    if (la->valid != lb->valid || la->mpc_col != lb->mpc_col ||
        la->view_only != lb->view_only) return 0;
    for (int st = 0; st < TB_MPC_EXT_MAX_STEPS; ++st) {
        const TbMpcCell *ca = &la->step[st], *cb = &lb->step[st];
        if (ca->count != cb->count || ca->overflow != cb->overflow) return 0;
        for (unsigned v = 0; v < ca->count; ++v) {
            const TbMpcVoice *va = &ca->voice[v], *vb = &cb->voice[v];
            if (va->note != vb->note || va->velocity != vb->velocity || va->gate != vb->gate ||
                va->prob != vb->prob || va->timing != vb->timing || va->timing_set != vb->timing_set)
                return 0;
        }
    }
    return 1;
}

static int native_lane_equal(const TbMpcLane *la, const TbMpcLane *lb) {
    return la->length == lb->length && native_lane_steps_equal(la, lb);
}

static int native_lane_is_empty(const TbMpcLane *l) {
    for (int st = 0; st < TB_MPC_EXT_MAX_STEPS; ++st) {
        if (l->step[st].count > 0 || l->step[st].overflow > 0) return 0;
    }
    return 1;
}

static const TbMpcLane *native_snap_lane(const TbMpcExtSnap *snap, uint32_t mpc_col) {
    for (uint32_t t = 0; t < snap->lane_count; ++t) {
        if (snap->lane[t].valid && snap->lane[t].mpc_col == mpc_col) return &snap->lane[t];
    }
    return NULL;
}

static int native_lane_matches_ref(const TbMpcLane *live, const TbMpcLane *bank_lane,
                                   const TbMpcLane *ref, int allow_empty) {
    if (!ref || !ref->valid || ref->view_only) return 0;
    if (!allow_empty && native_lane_is_empty(live) && native_lane_is_empty(ref)) return 0;
    if (native_lane_steps_equal(live, ref)) return 1;
    if (bank_lane && bank_lane->valid && !bank_lane->view_only &&
        native_lane_steps_equal(live, bank_lane) &&
        live->length == ref->length && ref->length != bank_lane->length) {
        return 1;
    }
    return 0;
}

/* Return 1 when a post-switch live Row 0 change matches the pre-switch clip
 * (or, once an undo sequence is already underway, an earlier bank slot). */
static int native_lane_is_switch_revert(const Adapter *s, const TbMpcLane *live,
                                        const TbMpcLane *bank_lane, uint32_t col_bit) {
    int prev_idx = native_slot_lane_idx(&s->native_switch_prev, live->mpc_col);
    if (prev_idx >= 0 &&
        native_lane_matches_ref(live, bank_lane, &s->native_switch_prev.lane[prev_idx], 1)) {
        return 1;
    }
    if (!s->native_switch_reverted) return 0;
    int allow_empty = (s->native_switch_reverted & col_bit) != 0;
    for (int sl = 0; sl < TB_PATTERNS; ++sl) {
        if (sl == s->engine.active_slot || !s->native_slots[sl].initialized) continue;
        int idx = native_slot_lane_idx(&s->native_slots[sl], live->mpc_col);
        if (idx >= 0 &&
            native_lane_matches_ref(live, bank_lane, &s->native_slots[sl].lane[idx], allow_empty)) {
            return 1;
        }
    }
    return 0;
}

/* native_push_slot() pushes tracks in ascending mpc_col order, so MPC's LIFO
 * Undo stack cannot revert mpc_col while a higher switch-changed column still
 * matches the active slot's bank. */
static int native_lifo_higher_col_intact(const Adapter *s, const TbMpcExtSnap *fresh,
                                         const NativePatternSlot *cur, uint32_t mpc_col) {
    for (uint32_t h = mpc_col + 1u; h < 32u; ++h) {
        if (!(s->native_switch_changed_cols & native_col_bit(h))) continue;
        const TbMpcLane *hl = native_snap_lane(fresh, h);
        if (!hl || !hl->valid || hl->view_only) continue;
        int bidx = native_slot_lane_idx(cur, h);
        if (bidx < 0 || cur->lane[bidx].view_only) continue;
        if (native_lane_equal(hl, &cur->lane[bidx])) return 1;
    }
    return 0;
}

/* Inspect post-switch columns against fresh Row 0 readback.
 * Novel external edits (and external writes reusing an earlier slot's clip
 * that cannot be a LIFO MPC Undo) clear the column's guard bit so
 * native_capture_slot() adopts them; rejected switches and LIFO MPC Undos
 * keep the guard bit and return 1 to notify the user. */
static int native_reconcile_switch_guard(Adapter *s, const TbMpcExtSnap *fresh) {
    if (!s->native_switch_cols) return 0;
    const NativePatternSlot *cur = &s->native_slots[s->engine.active_slot];
    int notify_revert = 0;
    uint32_t candidate_reverts = 0;
    for (uint32_t i = 0; i < s->mpc_snap.lane_count && i < TB_MPC_EXT_MAX_COLS; ++i) {
        const TbMpcLane *prev_live = &s->mpc_snap.lane[i];
        if (!prev_live->valid || !(s->native_switch_cols & native_col_bit(prev_live->mpc_col))) continue;
        if (!native_snap_lane(fresh, prev_live->mpc_col)) notify_revert = 1;
    }
    /* Pass 1: mark settled columns and immediately accept clearly novel edits. */
    for (uint32_t i = 0; i < fresh->lane_count && i < TB_MPC_EXT_MAX_COLS; ++i) {
        const TbMpcLane *live = &fresh->lane[i];
        if (!live->valid) continue;
        uint32_t bit = native_col_bit(live->mpc_col);
        if (!(s->native_switch_cols & bit)) continue;
        const TbMpcLane *prev_live = native_snap_lane(&s->mpc_snap, live->mpc_col);
        if (live->view_only || (prev_live && prev_live->view_only)) continue;
        int bank_idx = native_slot_lane_idx(cur, live->mpc_col);
        const TbMpcLane *bank_lane = bank_idx >= 0 ? &cur->lane[bank_idx] : NULL;
        if (bank_lane && !bank_lane->view_only && native_lane_equal(live, bank_lane)) {
            s->native_switch_settled |= bit;
            s->native_switch_reverted &= ~bit;
            continue;
        }
        if (prev_live && native_lane_equal(prev_live, live)) continue;
        if (native_lane_is_switch_revert(s, live, bank_lane, bit)) {
            candidate_reverts |= bit;
        } else {
            s->native_switch_cols &= ~bit;
            s->native_switch_changed_cols &= ~bit;
            s->native_switch_settled &= ~bit;
            s->native_switch_reverted &= ~bit;
            s->native_switch_edited = 1;
        }
    }
    /* Pass 2: verify candidate reverts against rejected-switch and Undo rules. */
    for (uint32_t i = 0; candidate_reverts && i < fresh->lane_count && i < TB_MPC_EXT_MAX_COLS; ++i) {
        const TbMpcLane *live = &fresh->lane[i];
        if (!live->valid) continue;
        uint32_t bit = native_col_bit(live->mpc_col);
        if (!(candidate_reverts & bit)) continue;
        int bank_idx = native_slot_lane_idx(cur, live->mpc_col);
        const TbMpcLane *bank_lane = bank_idx >= 0 ? &cur->lane[bank_idx] : NULL;
        int bank_empty = !bank_lane || !bank_lane->valid || native_lane_is_empty(bank_lane);
        int is_rejected = !(s->native_switch_settled & bit);
        int is_undo = !s->native_switch_edited &&
                      (s->native_switch_changed_cols & bit) &&
                      (!bank_empty || !native_lifo_higher_col_intact(s, fresh, cur, live->mpc_col));
        if (is_rejected || is_undo) {
            s->native_switch_reverted |= bit;
            notify_revert = 1;
        } else {
            s->native_switch_cols &= ~bit;
            s->native_switch_changed_cols &= ~bit;
            s->native_switch_settled &= ~bit;
            s->native_switch_reverted &= ~bit;
            s->native_switch_edited = 1;
        }
    }
    return notify_revert;
}

static void update_bridge_banner(Adapter *s) {
    int missing = 0;
    if (!s->midi_mode && !s->mpc_snap.connected && !tb_mpc_ext_active(&s->mpc_ext)) {
        uint64_t now = monotonic_ms();
        if (s->created_ms == 0 || now == 0 || now >= s->created_ms + 1500) {
            missing = 1;
        }
    }
    if (missing != s->bridge_missing) {
        s->bridge_missing = missing;
        s->changed |= CHANGED_ALL;
    }
}

static int sync_mpc_ext(Adapter *s) {
    tb_mpc_ext_set_row(&s->mpc_ext, 0u); /* Always mirror live MPC Row 0; P1..P8 bank swaps clips on Row 0 */
    if (s->midi_mode || !tb_mpc_ext_active(&s->mpc_ext)) {
        if (s->mpc_snap.connected) {
            native_persist_view(s);
            memset(&s->mpc_snap, 0, sizeof s->mpc_snap);
            s->view_loaded = 0;
            s->visible_count = 0;
            s->native_sel_col = 0;
            s->cursor_mpc_col = -1;
            s->col_scroll = 0;
            if (s->ext_ui_hooks && s->ext_ui_hooks->on_native_sync) {
                TbAdapterCtx ctx = adapter_ctx(s);
                s->ext_ui_hooks->on_native_sync(s->ext_ui, &ctx, 1);
            }
            s->changed |= CHANGED_ALL;
        }
        update_bridge_banner(s);
        return 0;
    }
    if (tb_mpc_ext_pending_writes(&s->mpc_ext) > 0 || !tb_mpc_ext_writes_synced(&s->mpc_ext)) {
        update_bridge_banner(s);
        return s->mpc_snap.connected != 0;
    }
    unsigned gen = tb_mpc_ext_generation(&s->mpc_ext);
    if (gen != s->mpc_snap_gen || !s->mpc_snap.connected) {
        TbMpcExtSnap *fresh = &s->scratch_snap;
        if (tb_mpc_ext_snapshot(&s->mpc_ext, fresh)) {
            int was_connected = s->mpc_snap.connected;
            int project_changed = (!s->native_bank_valid ||
                                   fresh->epoch != s->native_bank_epoch ||
                                   (fresh->epoch == 0 && strcmp(fresh->project_name, s->native_bank_project) != 0));
            int context_reset = (!was_connected ||
                                 fresh->epoch != s->mpc_last_epoch ||
                                 fresh->row != s->mpc_last_row);
            if (project_changed) {
                if (s->view_loaded) native_persist_view(s);
                native_clear_switch_guard(s);
                s->pending_pattern = -1;
                s->pending_have_bar = 0;
                if (s->native_bank_restored) {
                    /* setChunk can precede the bridge seeing the new project. */
                    if (s->native_bank_valid) s->native_bank_restored = 0;
                    s->native_bank_valid = 1;
                    s->native_bank_epoch = fresh->epoch;
                    snprintf(s->native_bank_project, sizeof s->native_bank_project, "%s", fresh->project_name);
                    s->native_skip_capture = 1;
                } else {
                    memset(s->native_slots, 0, sizeof s->native_slots);
                    s->native_bank_valid = 1;
                    s->native_bank_epoch = fresh->epoch;
                    snprintf(s->native_bank_project, sizeof s->native_bank_project, "%s", fresh->project_name);
                    s->native_skip_capture = 0;
                    s->native_saved_slot = -1;
                }
                s->cursor_mpc_col = -1;
                s->native_sel_col = 0;
                s->clipboard_notice_frames = 0;
            } else if (!was_connected && s->native_saved_slot >= 0 &&
                       s->engine.active_slot != s->native_saved_slot &&
                       s->native_slots[s->engine.active_slot].initialized) {
                s->native_skip_capture = 1;
            } else if (native_reconcile_switch_guard(s, fresh)) {
                s->clipboard_notice = 10;
                s->clipboard_notice_frames = 88200;
            }
            /* Give a new empty track the slot's default loop. A populated clip
             * already has an extent, which must survive the next pattern push. */
            if (!project_changed && !s->native_skip_capture && was_connected) {
                NativePatternSlot *cur_slot = &s->native_slots[s->engine.active_slot];
                if (cur_slot->initialized) {
                    uint8_t def_len = native_slot_default_len(cur_slot, s->cursor_mpc_col);
                    for (uint32_t i = 0; i < fresh->lane_count && i < TB_MPC_EXT_MAX_COLS; ++i) {
                        TbMpcLane *nl = &fresh->lane[i];
                        if (!native_lane_editable(s, nl, 0) || nl->note_count ||
                            native_slot_lane_idx(cur_slot, nl->mpc_col) >= 0) continue;
                        if (native_snap_lane(&s->mpc_snap, nl->mpc_col)) continue;
                        if (!tb_mpc_ext_queue_set_len(&s->mpc_ext, nl->mpc_col, 0u,
                                                       fresh->epoch, (int64_t)def_len * 240)) continue;
                        nl->length = def_len;
                        nl->follows_sequence = 0;
                    }
                }
            }
            if (project_changed || !s->view_loaded) {
                char key[TB_VIEW_KEY_CAP];
                tb_view_make_key(fresh->project_name, fresh->epoch, key, sizeof key);
                int restored = tb_view_store_get(&s->view_store, key, &s->view);
                s->col_scroll = (s->view.col_scroll / TB_TRACKS) * TB_TRACKS;
                s->native_sel_col = s->col_scroll;
                if (restored) {
                    s->engine.pattern.page = (uint8_t)limit(s->view.row_scroll, 0, TB_STEPS / TB_PAGE_ROWS - 1);
                }
                s->view_loaded = 1;
            }
            s->mpc_snap = *fresh;
            s->mpc_snap_gen = gen;
            s->mpc_last_epoch = fresh->epoch;
            s->mpc_last_row = fresh->row;
            native_reconcile_cursor(s);
            if (s->ext_ui_hooks && s->ext_ui_hooks->on_native_sync) {
                TbAdapterCtx ctx = adapter_ctx(s);
                s->ext_ui_hooks->on_native_sync(s->ext_ui, &ctx, context_reset);
            }
            native_capture_slot(s, s->engine.active_slot);
            s->changed |= CHANGED_ALL;
        }
    }
    update_bridge_banner(s);
    return s->mpc_snap.connected != 0;
}

static TbMpcLane *native_selected_lane(Adapter *s) {
    int li = native_selected_lane_idx(s);
    if (li < 0) return NULL;
    return &s->mpc_snap.lane[li];
}

static void native_step_range(int step, int64_t *t0, int64_t *t1) {
    int64_t lo = (int64_t)step * 240 - 120;
    if (lo < 0) lo = 0;
    *t0 = lo;
    *t1 = (int64_t)step * 240 + 120;
}

static int format_gate_pct(int pct, char *buf, int n) {
    if (pct <= 100) return snprintf(buf, n, "%d%%", pct);
    if (pct % 100 == 0) return snprintf(buf, n, "%d st", pct / 100);
    if (pct % 50 == 0) return snprintf(buf, n, "%d.5 st", pct / 100);
    return snprintf(buf, n, "%.1f st", pct / 100.0);
}

static void format_gate_cell(int pct, char *buf, size_t n) {
    if (pct <= 0) { snprintf(buf, n, "G--"); return; }
    pct = limit(pct, 1, TB_GATE_MAX_PCT);
    if (pct <= 100) snprintf(buf, n, "G%d", pct);
    else if (pct % 100 == 0) snprintf(buf, n, "G%ds", pct / 100);
    else if (pct % 50 == 0) snprintf(buf, n, "G%d.5", pct / 100);
    else snprintf(buf, n, "G%.1f", pct / 100.0);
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
    v.gate = (uint16_t)limit(gate, 1, TB_GATE_MAX_PCT);
    v.prob = (uint8_t)limit(prob, 0, 100);
    v.timing = (int8_t)limit(timing_pct, -50, 50);
    v.timing_set = (uint8_t)(off_ticks != 0 ? 1 : 0);
    v.tick_off = (int16_t)limit(off_ticks, -120, 119);
    return v;
}

static void native_voice_to_raw(int step, const TbMpcVoice *v, TbMpcRawNote *rn) {
    int64_t tick = (int64_t)step * 240 + (int64_t)v->tick_off;
    if (tick < 0) tick = 0;
    int64_t len = v->len_ticks ? (int64_t)v->len_ticks
        : (int64_t)lround((double)limit(v->gate ? v->gate : 100, 1, TB_GATE_MAX_PCT) * 240.0 / 100.0);
    if (len < 1) len = 1;
    rn->tick = tick;
    rn->length = len;
    rn->note = (uint8_t)limit(v->note, 0, 127);
    rn->vel = (uint8_t)limit(v->velocity ? v->velocity : 100, 1, 127);
    rn->prob = (uint8_t)limit(v->prob, 0, 100);
}

static int native_cell_insert_voice(TbMpcCell *mc, const TbMpcVoice *v) {
    for (unsigned i = 0; i < mc->count; ++i) {
        if (mc->voice[i].note == v->note) return 0;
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
    if (!native_lane_editable(s, ml, 1) || step < 0 || step >= TB_MPC_EXT_MAX_STEPS) return;
    TbMpcCell *mc = &ml->step[step];
    int64_t del_t0 = 0, del_t1 = 0;
    if (mc->count > 0 || mc->overflow > 0) native_step_range(step, &del_t0, &del_t1);
    uint8_t prev_ovf = mc->overflow;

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
    if (prev_ovf > mc->overflow) {
        uint32_t diff = (uint32_t)(prev_ovf - mc->overflow);
        ml->overflow = ml->overflow > diff ? ml->overflow - diff : 0;
        s->mpc_snap.total_overflow = s->mpc_snap.total_overflow > diff ? s->mpc_snap.total_overflow - diff : 0;
    }

    if (del_t1 > del_t0 || cnt > 0) {
        (void)tb_mpc_ext_queue_replace(&s->mpc_ext, ml->mpc_col, 0u,
                                       s->mpc_snap.epoch, -1, del_t0, del_t1,
                                       cnt, cnt ? adds : NULL);
        s->changed |= CHANGED_ALL;
        int ti = (int)(ml - s->mpc_snap.lane);
        if (ti >= 0 && ti < TB_MPC_EXT_MAX_COLS && s->ext_ui_hooks && s->ext_ui_hooks->on_native_edit) {
            TbAdapterCtx ctx = adapter_ctx(s);
            s->ext_ui_hooks->on_native_edit(s->ext_ui, &ctx, ti, step, 0);
        }
        native_mark_edited(s, ti);
    }
}

static void native_stack_voice(Adapter *s, TbMpcLane *ml, int step, const TbMpcVoice *v) {
    if (!native_lane_editable(s, ml, 1) || step < 0 || step >= TB_MPC_EXT_MAX_STEPS) return;
    TbMpcCell *mc = &ml->step[step];
    for (unsigned i = 0; i < mc->count; ++i) {
        if (mc->voice[i].note == v->note) return;
    }
    if (!native_cell_insert_voice(mc, v)) {
        /* 4-voice display cap reached: never drop the note on MPC, flag overflow visibly. */
        if (mc->overflow < 255) mc->overflow++;
        ml->overflow++;
        s->mpc_snap.total_overflow++;
    }
    ml->has_clip = 1;
    TbMpcRawNote rn;
    native_voice_to_raw(step, v, &rn);
    (void)tb_mpc_ext_queue_replace(&s->mpc_ext, ml->mpc_col, 0u,
                                   s->mpc_snap.epoch, -1, 0, 0, 1, &rn);
    s->changed |= CHANGED_ALL;
    int ti = (int)(ml - s->mpc_snap.lane);
    if (ti >= 0 && ti < TB_MPC_EXT_MAX_COLS && s->ext_ui_hooks && s->ext_ui_hooks->on_native_edit) {
        TbAdapterCtx ctx = adapter_ctx(s);
        s->ext_ui_hooks->on_native_edit(s->ext_ui, &ctx, ti, step, 0);
    }
    native_mark_edited(s, ti);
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

static void native_commit_lane_ex(Adapter *s, int ti, const TbMpcLane *next_lane, int sync_length,
                                  const TbMpcRawNote *extra, uint32_t extra_count, int distinct) {
    if (!s->mpc_snap.connected || ti < 0 || ti >= TB_MPC_EXT_MAX_COLS || !next_lane || !next_lane->valid) return;
    if (!native_lane_editable(s, &s->mpc_snap.lane[ti], 1)) return;
    uint8_t prev_len = s->mpc_snap.lane[ti].length;
    s->mpc_snap.lane[ti] = *next_lane;
    s->mpc_snap.lane[ti].has_clip = 1;
    if (sync_length && next_lane->length > 0 && (next_lane->length != prev_len || next_lane->follows_sequence)) {
        (void)tb_mpc_ext_queue_set_len(&s->mpc_ext, next_lane->mpc_col, 0u,
                                       s->mpc_snap.epoch, (int64_t)next_lane->length * 240);
        s->mpc_snap.lane[ti].follows_sequence = 0;
    }
    TbMpcRawNote *raw = s->scratch_raw;
    uint32_t cnt = native_lane_to_raw(&s->mpc_snap.lane[ti], raw, TB_MPC_EXT_MAX_NOTES);
    for (uint32_t i = 0; i < extra_count && cnt < TB_MPC_EXT_MAX_NOTES; ++i) raw[cnt++] = extra[i];
    int max_len = TB_MPC_EXT_MAX_STEPS;
    if (prev_len > max_len) max_len = prev_len;
    if (next_lane->length > max_len) max_len = next_lane->length;
    if (distinct)
        (void)tb_mpc_ext_queue_replace_region(&s->mpc_ext, next_lane->mpc_col, 0u, s->mpc_snap.epoch,
                                               0, (int64_t)max_len * 240, raw, cnt);
    else
        (void)tb_mpc_ext_queue_replace_clip(&s->mpc_ext, next_lane->mpc_col, 0u, s->mpc_snap.epoch,
                                            0, (int64_t)max_len * 240, raw, cnt);
    s->changed |= CHANGED_ALL;
    if (s->ext_ui_hooks && s->ext_ui_hooks->on_native_edit) {
        TbAdapterCtx ctx = adapter_ctx(s);
        s->ext_ui_hooks->on_native_edit(s->ext_ui, &ctx, ti, 0, 1);
    }
    native_mark_edited(s, ti);
}

static void native_commit_lane(Adapter *s, int ti, const TbMpcLane *next_lane, int sync_length) {
    native_commit_lane_ex(s, ti, next_lane, sync_length, NULL, 0, 0);
}

static int native_lane_lossless(const TbMpcLane *lane) {
    unsigned represented = 0;
    for (int st = 0; st < TB_STEPS; ++st) {
        const TbMpcCell *cell = &lane->step[st];
        if (cell->overflow) return 0;
        represented += cell->count;
        for (unsigned v = 0; v < cell->count; ++v)
            if (cell->voice[v].len_ticks == UINT16_MAX) return 0;
    }
    return represented == lane->note_count;
}

/* One bridge command replaces the enclosing interval, retaining the gaps. */
static int native_commit_selection(Adapter *s, int ti, const TbMpcLane *next, TbStepMask mask) {
    int first = mask_first(mask), last = mask_last(mask);
    if (first < 0 || ti < 0 || ti >= TB_MPC_EXT_MAX_COLS || !next->valid) return 0;
    const TbMpcLane *old = &s->mpc_snap.lane[ti];
    if (!native_lane_editable(s, old, 1)) return 0;
    for (int st = first; st <= last; ++st) {
        int selected = mask_bit(mask, st);
        if (old->note_count >= TB_MPC_EXT_MAX_NOTES ||
            (old->step[st].overflow && (!selected || next->step[st].overflow))) {
            s->clipboard_notice = 9; s->clipboard_notice_frames = 88200;
            return 0;
        }
        if (!selected) for (unsigned v = 0; v < old->step[st].count; ++v) {
            if (old->step[st].voice[v].len_ticks == UINT16_MAX) {
                s->clipboard_notice = 9; s->clipboard_notice_frames = 88200;
                return 0;
            }
        }
    }
    TbMpcRawNote *raw = s->scratch_raw;
    uint32_t count = 0;
    for (int st = first; st <= last; ++st) {
        const TbMpcCell *cell = &next->step[st];
        for (unsigned v = 0; v < cell->count && count < TB_MPC_EXT_MAX_NOTES; ++v)
            native_voice_to_raw(st, &cell->voice[v], &raw[count++]);
    }
    int64_t t0, t1, ignored;
    native_step_range(first, &t0, &ignored);
    native_step_range(last, &ignored, &t1);
    if (!tb_mpc_ext_queue_replace_region(&s->mpc_ext, next->mpc_col, 0u, s->mpc_snap.epoch,
                                          t0, t1, raw, count)) return 0;
    s->mpc_snap.lane[ti] = *next;
    s->mpc_snap.lane[ti].has_clip = 1;
    s->changed |= CHANGED_ALL;
    if (s->ext_ui_hooks && s->ext_ui_hooks->on_native_edit) {
        TbAdapterCtx ctx = adapter_ctx(s);
        s->ext_ui_hooks->on_native_edit(s->ext_ui, &ctx, ti, 0, 1);
    }
    native_mark_edited(s, ti);
    return 1;
}

/* ---- Native rolls -------------------------------------------------------
 * Rolls and legacy hit-count retriggers are baked into the clip as ordinary notes using the
 * exact same hit plan as the MIDI engine (tb_step_hits). Every voice of the selected cell rolls.
 * Roll parameters live in the engine TbStep; the clip itself is the source of truth. */
static int roll_active(const TbStep *r) { return r->roll_length || r->hits > 1; }

static int native_roll_gate_code(const Adapter *s) {
    const TbTrack *tr = &s->engine.pattern.track[s->engine.pattern.selected_track];
    return tr->default_gate ? tr->default_gate : 80;
}

static int native_roll_plan(const TbStep *r, const TbMpcVoice *v, int step, int gate_code, TbRollHit *out, int cap) {
    int base = v->velocity ? v->velocity : 100;
    int end_v = r->roll_length && r->roll_end_velocity ? r->roll_end_velocity : base;
    double at = ((double)step * 240.0 + v->tick_off) / 960.0;
    return tb_step_hits(r, base, end_v, gate_code, at, 0.25, (step + 1) * 0.25, out, cap);
}

static int native_cell_of_tick(int64_t tick) { return (int)((tick + 120) / 240); }

static int native_cell_remove_hit(TbMpcCell *mc, int note, int tick_off) {
    for (unsigned i = 0; i < mc->count; ++i) {
        if (mc->voice[i].note != note || mc->voice[i].tick_off != tick_off) continue;
        for (unsigned k = i; k + 1 < mc->count; ++k) mc->voice[k] = mc->voice[k + 1];
        mc->count--;
        mc->voice[mc->count].note = -1;
        return 1;
    }
    return 0;
}

static int native_cell_add_hit(TbMpcCell *mc, const TbMpcVoice *v) {
    for (unsigned i = 0; i < mc->count; ++i)
        if (mc->voice[i].note == v->note && mc->voice[i].tick_off == v->tick_off) return 1; /* already there */
    if (mc->count >= TB_MPC_EXT_MAX_VOICES) return 0;
    unsigned pos = mc->count;
    while (pos > 0 && mc->voice[pos - 1].note > v->note) { mc->voice[pos] = mc->voice[pos - 1]; pos--; }
    mc->voice[pos] = *v;
    mc->count++;
    return 1;
}

/* Rewrites step `st` in the caller-owned lane from `oldr` to `newr`. Does not commit.
 * Returns the overflow count, or -1 when the lane was left untouched. */
static int native_bake_roll(Adapter *s, TbMpcLane *next, int st, const TbStep *oldr, const TbStep *newr,
                            TbMpcRawNote *extra, uint32_t *extra_n, uint32_t extra_cap) {
    if (!roll_active(oldr) && !roll_active(newr)) return -1;
    if (!next || st < 0 || st >= TB_MPC_EXT_MAX_STEPS) return -1;
    TbMpcCell orig = next->step[st];
    if (orig.count == 0) return -1;
    int gate_code = native_roll_gate_code(s);
    int lane_ticks = (next->length ? next->length : 16) * 240;
    TbRollHit hits[160];
    for (unsigned vi = 0; vi < orig.count && roll_active(oldr); ++vi) {
        int n = native_roll_plan(oldr, &orig.voice[vi], st, gate_code, hits, 160);
        for (int i = 1; i < n; ++i) {
            int c = native_cell_of_tick(hits[i].tick);
            if (c >= 0 && c < TB_MPC_EXT_MAX_STEPS)
                (void)native_cell_remove_hit(&next->step[c], orig.voice[vi].note, (int)(hits[i].tick - (int64_t)c * 240));
        }
    }
    /* A later sounding step ends the roll, exactly as the MIDI engine does. */
    int64_t cancel = lane_ticks;
    for (int c = st + 1; c < (next->length ? next->length : 16) && c < TB_MPC_EXT_MAX_STEPS; ++c) {
        if (next->step[c].count == 0) continue;
        int64_t first = (int64_t)c * 240 + 119;
        for (unsigned k = 0; k < next->step[c].count; ++k) {
            int64_t t0 = (int64_t)c * 240 + next->step[c].voice[k].tick_off;
            if (t0 < first) first = t0;
        }
        cancel = first;
        break;
    }
    int skipped = 0;
    TbMpcCell *home = &next->step[st];
    for (unsigned vi = 0; vi < orig.count; ++vi) {
        TbMpcVoice base = orig.voice[vi];
        int n = native_roll_plan(newr, &base, st, gate_code, hits, 160);
        int idx = -1;
        for (unsigned k = 0; k < home->count; ++k)
            if (home->voice[k].note == base.note && home->voice[k].tick_off == base.tick_off) idx = (int)k;
        if (idx < 0) continue;
        if (roll_active(newr) && n > 0) {
            int64_t first_len = hits[0].len;
            if (cancel > hits[0].tick && hits[0].tick + first_len > cancel) first_len = cancel - hits[0].tick;
            home->voice[idx].len_ticks = (uint16_t)first_len;
            home->voice[idx].gate = (uint16_t)limit((int)lround(first_len / 2.4), 1, TB_GATE_MAX_PCT);
        } else {
            home->voice[idx].len_ticks = 0;
            home->voice[idx].gate = (uint16_t)tb_gate_code_to_pct(gate_code);
        }
        if (!roll_active(newr)) continue;
        for (int i = 1; i < n; ++i) {
            if (hits[i].tick >= cancel || hits[i].tick >= lane_ticks) break;
            TbMpcVoice nv = base;
            int c = native_cell_of_tick(hits[i].tick);
            int64_t len = hits[i].len;
            if (i + 1 < n && hits[i + 1].tick < cancel) { /* already capped to next hit */ }
            else if (hits[i].tick + len > cancel) len = cancel - hits[i].tick;
            if (len < 1) len = 1;
            nv.velocity = (uint8_t)hits[i].velocity;
            nv.tick_off = (int16_t)(hits[i].tick - (int64_t)c * 240);
            nv.timing = (int8_t)limit((int)lround(nv.tick_off * 100.0 / 240.0), -50, 50);
            nv.timing_set = nv.tick_off != 0;
            nv.len_ticks = (uint16_t)len;
            nv.gate = (uint16_t)limit((int)lround(len / 2.4), 1, TB_GATE_MAX_PCT);
            if (c < 0 || c >= TB_MPC_EXT_MAX_STEPS) continue;
            if (!native_cell_add_hit(&next->step[c], &nv)) {
                skipped++;
                if (extra && extra_n && *extra_n < extra_cap) {
                    extra[*extra_n].tick = hits[i].tick; extra[*extra_n].length = len;
                    extra[*extra_n].note = (uint8_t)nv.note; extra[*extra_n].vel = nv.velocity; extra[*extra_n].prob = nv.prob;
                    (*extra_n)++;
                }
            }
        }
    }
    return skipped;
}

static int native_bake_roll_commit(Adapter *s, const TbStep *oldr, const TbStep *newr) {
    int li = native_selected_lane_idx(s);
    TbMpcLane next;
    int st = s->engine.pattern.selected_step;
    TbMpcRawNote extra[64];
    uint32_t extra_n = 0;
    if (li < 0 || !native_lane_editable(s, &s->mpc_snap.lane[li], 1) ||
        !native_get_clean_lane(s, li, &next)) return 0;
    int skipped = native_bake_roll(s, &next, st, oldr, newr, extra, &extra_n, 64);
    if (skipped < 0) return 0;
    native_commit_lane_ex(s, li, &next, 0, extra, extra_n, 0);
    return skipped;
}

static void native_push_slot(Adapter *s, int slot) {
    if (!s->mpc_snap.connected || slot < 0 || slot >= TB_PATTERNS) return;
    const NativePatternSlot *dst = &s->native_slots[slot];
    uint8_t slot_def_len = native_slot_default_len(dst, s->cursor_mpc_col);
    TbMpcRawNote *raw = s->scratch_raw;
    uint32_t switched_cols = 0;
    uint32_t changed_cols = 0;
    /* Snapshot pre-switch live Row 0 lanes so post-switch MPC Undo or rejected
     * writes can be distinguished from novel external edits (e.g. write-notes). */
    memset(&s->native_switch_prev, 0, sizeof s->native_switch_prev);
    for (uint32_t t = 0; t < s->mpc_snap.lane_count && t < TB_MPC_EXT_MAX_COLS; ++t) {
        const TbMpcLane *live = &s->mpc_snap.lane[t];
        if (!native_lane_editable(s, live, 0)) continue;
        s->native_switch_prev.lane[t] = *live;
        s->native_switch_prev.initialized = 1;
    }
    for (uint32_t t = 0; t < s->mpc_snap.lane_count; ++t) {
        TbMpcLane *live = &s->mpc_snap.lane[t];
        if (!native_lane_editable(s, live, 0)) continue;
        TbMpcLane prev_copy = *live;
        uint8_t prev_len = live->length;
        int idx = native_slot_lane_idx(dst, live->mpc_col);
        if (idx >= 0) {
            const TbMpcLane *saved = &dst->lane[idx];
            memcpy(live->step, saved->step, sizeof live->step);
            live->length = saved->length;
            live->note_count = saved->note_count;
            live->overflow = saved->overflow;
        } else {
            if (dst->initialized) live->length = slot_def_len;
            native_lane_clear_steps(live);
        }
        if (!live->length) live->length = prev_len ? prev_len : 16;
        if (live->length != prev_len || live->follows_sequence || (idx < 0 && dst->initialized)) {
            (void)tb_mpc_ext_queue_set_len(&s->mpc_ext, live->mpc_col, 0u,
                                           s->mpc_snap.epoch, (int64_t)live->length * 240);
            live->follows_sequence = 0;
        }
        uint32_t cnt = native_lane_to_raw(live, raw, TB_MPC_EXT_MAX_NOTES);
        (void)tb_mpc_ext_queue_replace_clip(&s->mpc_ext, live->mpc_col, 0u,
                                            s->mpc_snap.epoch, 0, (int64_t)TB_MPC_EXT_MAX_STEPS * 240, raw, cnt);
        uint32_t col_bit = native_col_bit(live->mpc_col);
        switched_cols |= col_bit;
        if (!native_lane_equal(&prev_copy, live)) changed_cols |= col_bit;
    }
    s->native_switch_cols = 0;
    s->native_switch_changed_cols = 0;
    s->native_switch_settled = 0;
    s->native_switch_reverted = 0;
    s->native_switch_edited = 0;
    s->native_skip_capture = 0;
    s->native_bank_restored = 0;
    if (s->ext_ui_hooks && s->ext_ui_hooks->on_native_sync) {
        TbAdapterCtx ctx = adapter_ctx(s);
        s->ext_ui_hooks->on_native_sync(s->ext_ui, &ctx, 1);
    }
    native_capture_slot(s, slot);
    s->native_switch_cols = switched_cols;
    s->native_switch_changed_cols = changed_cols;
    s->changed |= CHANGED_ALL;
}

static int has_valid_cycle(const Adapter *s) {
    return s->cycle_valid && isfinite(s->cycle_start) && isfinite(s->cycle_end) &&
           s->cycle_end > s->cycle_start + 1e-6;
}

static int has_valid_bar(const Adapter *s) {
    return s->bar_valid && isfinite(s->bar_start) &&
           s->time_sig_numerator > 0 && s->time_sig_denominator > 0;
}

static double current_bar_len(const Adapter *s) {
    return (double)s->time_sig_numerator * 4.0 / (double)s->time_sig_denominator;
}

static void clear_pending_pattern(Adapter *s) {
    s->pending_pattern = -1;
    s->pending_have_bar = 0;
}

static void apply_pattern_switch(Adapter *s, int slot) {
    slot = limit(slot, 0, TB_PATTERNS - 1);
    clear_pending_pattern(s);
    if (s->engine.active_slot == slot) {
        s->changed |= CHANGED_ALL;
        return;
    }
    int old_slot = s->engine.active_slot;
    native_capture_slot(s, old_slot);
    adapter_reset_selection(s);
    audition_off(s);
    tb_select_pattern(&s->engine, slot);
    if (s->mpc_snap.connected) native_push_slot(s, slot);
    s->changed |= CHANGED_ALL;
}

static void switch_native_pattern_cb(void *adapter, int slot) {
    Adapter *s = adapter;
    slot = limit(slot, 0, TB_PATTERNS - 1);
    if (s->mpc_playing) {
        if (slot == s->engine.active_slot) {
            if (s->pending_pattern >= 0) {
                clear_pending_pattern(s);
                s->changed |= CHANGED_ALL;
            }
            return;
        }
        if (has_valid_cycle(s)) {
            if (s->pending_pattern != slot || s->pending_have_bar) {
                s->pending_pattern = slot;
                s->pending_have_bar = 0;
                s->changed |= CHANGED_ALL;
            }
            return;
        }
        if (has_valid_bar(s)) {
            double blen = current_bar_len(s);
            double next_bar = s->bar_start + blen;
            while (next_bar <= s->mpc_ppq + 1e-6) next_bar += blen;
            s->pending_pattern = slot;
            s->pending_have_bar = 1;
            s->pending_bar_start = s->bar_start;
            s->pending_bar_next = next_bar;
            s->changed |= CHANGED_ALL;
            return;
        }
        /* Neither cycle locators nor bar/meter valid: immediate fallback. */
    }
    apply_pattern_switch(s, slot);
}

/* ---- Sparse native pattern bank persistence (|NB1:<base64>) ------------- */
static const char NB_B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static uint32_t nb_crc32(const uint8_t *p, size_t n) {
    static const uint32_t tbl[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
    };
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        c = (c >> 4) ^ tbl[c & 15u];
        c = (c >> 4) ^ tbl[c & 15u];
    }
    return ~c;
}

static int nb_un64(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

typedef struct {
    int active_slot;
    int restore_active;
    uint8_t slot_used;
    uint8_t swing;
    uint8_t global_key;
    uint8_t global_key_initialized;
    uint8_t input_scale;
    uint8_t global_scale;
    uint8_t global_root;
    uint8_t global_origin;
    uint8_t scale[TB_PATTERNS][TB_TRACKS];
    uint8_t root[TB_PATTERNS][TB_TRACKS];
} NbCompactMeta;

static int has_extra_native_slots(const Adapter *s) {
    for (int i = 1; i < TB_PATTERNS; ++i) {
        if (s->native_slots[i].initialized) return 1;
    }
    return s->engine.active_slot > 0 && s->native_slots[0].initialized;
}

static int midi_engine_patterns_blank(const TbEngine *e) {
    uint8_t extra4[4] = {0, 0, 1, 1};
    if (e->ext_hooks && e->ext_hooks->save_extra && e->ext_hooks->save_extra(e, extra4) != 0)
        return 0;
    for (int i = 0; i < TB_PATTERNS; ++i) {
        const TbPattern *p = (i == e->active_slot) ? &e->pattern : &e->slots[i];
        for (int t = 0; t < TB_TRACKS; ++t) {
            const TbTrack *tr = &p->track[t];
            if (tr->destination || tr->velocity_mode || tr->velocity_scale != 100 || tr->velocity_fixed != 100)
                return 0;
            if (i != e->active_slot &&
                (tr->channel != (uint8_t)t || tr->muted || tr->length != 16 || tr->division != 3 ||
                 tr->default_velocity != 100 || tr->default_gate != 80 || tr->bend_range != 2))
                return 0;
            for (int st = 0; st < TB_STEPS; ++st) {
                const TbStep *ss = &tr->step[st];
                if (ss->note != TB_REST || ss->roll_length || ss->roll_end_velocity || ss->key_anchor ||
                    ss->velocity || ss->gate || ss->bend_set || ss->timing_set ||
                    ss->hits || ss->rate || ss->period || ss->offset || ss->cycles)
                    return 0;
            }
        }
    }
    return 1;
}

/* Encodes initialized native slots sparsely into out as "|NB1:<base64>".
 * Returns written length (excluding NUL), or 0 if it would not fit in cap. */
static size_t native_bank_encode(const Adapter *s, int compact_meta, char *out, size_t cap) {
    if (!out || cap < 16) return 0;
    size_t max_b64 = cap - 6; /* "|NB1:" + NUL */
    size_t raw_cap = (max_b64 / 4) * 3;
    if (raw_cap < 16) return 0;
    uint8_t *raw = malloc(raw_cap);
    if (!raw) return 0;

    uint8_t slot_mask = 0;
    for (int i = 0; i < TB_PATTERNS; ++i) {
        if (s->native_slots[i].initialized) slot_mask |= (uint8_t)(1u << i);
    }

    size_t k = 0;
    raw[k++] = 'N';
    raw[k++] = 'B';
    raw[k++] = 1;
    raw[k++] = (uint8_t)((s->engine.active_slot & 7) | (compact_meta ? 0x80u : 0u));
    raw[k++] = slot_mask;

    if (compact_meta) {
        const TbEngine *e = &s->engine;
        if (k + 4 + TB_PATTERNS * TB_TRACKS > raw_cap - 4) { free(raw); return 0; }
        raw[k++] = e->slot_used;
        raw[k++] = e->pattern.swing;
        raw[k++] = (uint8_t)((e->pattern.global_key & 1u) |
                             ((e->pattern.global_key_initialized & 1u) << 1) |
                             ((e->pattern.input_scale & 1u) << 2) |
                             ((e->pattern.global_scale & 7u) << 3));
        raw[k++] = (uint8_t)((e->pattern.global_root & 0x0fu) |
                             ((e->pattern.global_origin & 0x0fu) << 4));
        for (int sl = 0; sl < TB_PATTERNS; ++sl) {
            const TbPattern *pp = (sl == e->active_slot) ? &e->pattern : &e->slots[sl];
            for (int t = 0; t < TB_TRACKS; ++t) {
                raw[k++] = (uint8_t)((pp->track[t].scale & 0x0fu) |
                                     ((pp->track[t].root & 0x0fu) << 4));
            }
        }
    }

    int overflow = 0;
    for (int sl = 0; sl < TB_PATTERNS && !overflow; ++sl) {
        if (!(slot_mask & (1u << sl))) continue;
        const TbMpcLane *lanes = s->native_slots[sl].lane;
        uint8_t lane_cnt = 0;
        for (int t = 0; t < TB_MPC_EXT_MAX_COLS; ++t) {
            if (lanes[t].valid && !lanes[t].view_only && lanes[t].mpc_col <= 255u) lane_cnt++;
        }
        if (k + 1 > raw_cap - 4) { overflow = 1; break; }
        raw[k++] = lane_cnt;
        for (int t = 0; t < TB_MPC_EXT_MAX_COLS && !overflow; ++t) {
            const TbMpcLane *ml = &lanes[t];
            if (!ml->valid || ml->view_only || ml->mpc_col > 255u) continue;
            uint16_t ncnt = 0;
            for (int st = 0; st < TB_MPC_EXT_MAX_STEPS; ++st) ncnt = (uint16_t)(ncnt + ml->step[st].count);
            if (k + 4 > raw_cap - 4) { overflow = 1; break; }
            raw[k++] = (uint8_t)ml->mpc_col;
            raw[k++] = ml->length ? ml->length : 16;
            raw[k++] = (uint8_t)(ncnt & 0xffu);
            raw[k++] = (uint8_t)((ncnt >> 8) & 0xffu);
            for (int st = 0; st < TB_MPC_EXT_MAX_STEPS && !overflow; ++st) {
                const TbMpcCell *mc = &ml->step[st];
                for (unsigned vi = 0; vi < mc->count; ++vi) {
                    const TbMpcVoice *v = &mc->voice[vi];
                    int vel = limit(v->velocity ? v->velocity : 100, 1, 127);
                    int note = limit(v->note, 0, 127);
                    int prob = limit(v->prob, 0, 100);
                    int tick_off = limit(v->tick_off, -120, 119);
                    uint16_t len_t = v->len_ticks ? v->len_ticks
                        : (uint16_t)limit((int)lround((double)limit(v->gate ? v->gate : 100, 1, TB_GATE_MAX_PCT) * 2.4), 1, 65535);
                    if (len_t == 240 && prob == 100 && tick_off == 0) {
                        if (k + 3 > raw_cap - 4) { overflow = 1; break; }
                        raw[k++] = (uint8_t)(st & 0x7f);
                        raw[k++] = (uint8_t)note;
                        raw[k++] = (uint8_t)vel;
                    } else {
                        int has_prob = (prob != 100);
                        int has_off = (tick_off != 0);
                        size_t need = 5u + (size_t)has_prob + (size_t)has_off;
                        if (k + need > raw_cap - 4) { overflow = 1; break; }
                        raw[k++] = (uint8_t)(0x80u | (unsigned)(st & 0x7f));
                        raw[k++] = (uint8_t)((has_off ? 0x80u : 0u) | (unsigned)note);
                        raw[k++] = (uint8_t)((has_prob ? 0x80u : 0u) | (unsigned)vel);
                        raw[k++] = (uint8_t)(len_t & 0xffu);
                        raw[k++] = (uint8_t)((len_t >> 8) & 0xffu);
                        if (has_prob) raw[k++] = (uint8_t)prob;
                        if (has_off) raw[k++] = (uint8_t)(int8_t)tick_off;
                    }
                }
            }
        }
    }
    if (overflow || k + 4 > raw_cap) { free(raw); return 0; }
    uint32_t crc = nb_crc32(raw, k);
    for (int i = 0; i < 4; ++i) raw[k++] = (uint8_t)(crc >> (i * 8));

    size_t b64_len = ((k + 2) / 3) * 4;
    if (5 + b64_len + 1 > cap) { free(raw); return 0; }
    memcpy(out, "|NB1:", 5);
    size_t n = 5;
    for (size_t i = 0; i < k; i += 3) {
        uint32_t v = (uint32_t)raw[i] << 16;
        if (i + 1 < k) v |= (uint32_t)raw[i + 1] << 8;
        if (i + 2 < k) v |= raw[i + 2];
        out[n++] = NB_B64[(v >> 18) & 63];
        out[n++] = NB_B64[(v >> 12) & 63];
        out[n++] = (i + 1 < k) ? NB_B64[(v >> 6) & 63] : '=';
        out[n++] = (i + 2 < k) ? NB_B64[v & 63] : '=';
    }
    out[n] = '\0';
    free(raw);
    return n;
}

static int native_bank_decode(const char *b64, size_t b64_len, NativePatternSlot out_slots[TB_PATTERNS],
                              NbCompactMeta *meta) {
    if (!b64 || b64_len < 12 || (b64_len % 4) != 0 || !meta) return 0;
    size_t raw_cap = (b64_len / 4) * 3;
    uint8_t *raw = malloc(raw_cap);
    if (!raw) return 0;
    size_t raw_len = 0;
    for (size_t i = 0; i < b64_len; i += 4) {
        int a = nb_un64(b64[i]), b = nb_un64(b64[i + 1]);
        int c = (b64[i + 2] == '=') ? -2 : nb_un64(b64[i + 2]);
        int d = (b64[i + 3] == '=') ? -2 : nb_un64(b64[i + 3]);
        if (a < 0 || b < 0 || c == -1 || d == -1 || (c == -2 && d != -2)) { free(raw); return 0; }
        uint32_t v = ((uint32_t)a << 18) | ((uint32_t)b << 12) |
                     ((uint32_t)(c < 0 ? 0 : c) << 6) | (uint32_t)(d < 0 ? 0 : d);
        raw[raw_len++] = (uint8_t)(v >> 16);
        if (c >= 0) raw[raw_len++] = (uint8_t)(v >> 8);
        if (d >= 0) raw[raw_len++] = (uint8_t)v;
        if ((c == -2 || d == -2) && i + 4 != b64_len) { free(raw); return 0; }
    }
    if (raw_len < 9 || raw[0] != 'N' || raw[1] != 'B' || raw[2] != 1) { free(raw); return 0; }
    uint32_t want_crc = (uint32_t)raw[raw_len - 4] | ((uint32_t)raw[raw_len - 3] << 8) |
                        ((uint32_t)raw[raw_len - 2] << 16) | ((uint32_t)raw[raw_len - 1] << 24);
    if (nb_crc32(raw, raw_len - 4) != want_crc) { free(raw); return 0; }

    size_t end = raw_len - 4;
    size_t p = 3;
    uint8_t hdr_act = raw[p++];
    uint8_t slot_mask = raw[p++];
    memset(meta, 0, sizeof *meta);
    meta->active_slot = hdr_act & 7;
    meta->restore_active = (hdr_act & 0x80u) != 0;
    if (meta->restore_active) {
        if (p + 4 + TB_PATTERNS * TB_TRACKS > end) { free(raw); return 0; }
        meta->slot_used = raw[p++];
        meta->swing = raw[p++];
        uint8_t gf = raw[p++];
        uint8_t gr = raw[p++];
        meta->global_key = gf & 1u;
        meta->global_key_initialized = (gf >> 1) & 1u;
        meta->input_scale = (gf >> 2) & 1u;
        meta->global_scale = (gf >> 3) & 7u;
        meta->global_root = gr & 0x0fu;
        meta->global_origin = (gr >> 4) & 0x0fu;
        if (meta->swing < 50 || meta->swing > 75 || meta->global_scale >= TB_SCALES ||
            meta->global_root >= 12 || meta->global_origin >= 12) { free(raw); return 0; }
        for (int sl = 0; sl < TB_PATTERNS; ++sl) {
            for (int t = 0; t < TB_TRACKS; ++t) {
                uint8_t sr = raw[p++];
                meta->scale[sl][t] = sr & 0x0fu;
                meta->root[sl][t] = (sr >> 4) & 0x0fu;
                if (meta->scale[sl][t] >= TB_SCALES || meta->root[sl][t] >= 12) { free(raw); return 0; }
            }
        }
    }

    memset(out_slots, 0, sizeof(NativePatternSlot) * TB_PATTERNS);
    for (int sl = 0; sl < TB_PATTERNS; ++sl) {
        if (!(slot_mask & (1u << sl))) continue;
        if (p >= end) { free(raw); return 0; }
        uint8_t lcnt = raw[p++];
        if (lcnt > TB_MPC_EXT_MAX_COLS) { free(raw); return 0; }
        NativePatternSlot *ns = &out_slots[sl];
        ns->initialized = 1;
        for (uint8_t li = 0; li < lcnt; ++li) {
            if (p + 4 > end) { free(raw); return 0; }
            uint8_t col = raw[p++];
            uint8_t len = raw[p++];
            uint16_t ncnt = (uint16_t)(raw[p] | ((uint16_t)raw[p + 1] << 8));
            p += 2;
            TbMpcLane *ml = &ns->lane[li];
            memset(ml, 0, sizeof *ml);
            native_lane_clear_steps(ml);
            ml->valid = 1;
            ml->mpc_col = col;
            ml->has_clip = (uint8_t)(ncnt > 0 ? 1 : 0);
            ml->length = (len >= 1 && len <= TB_MPC_EXT_MAX_STEPS) ? len : 16;
            ml->note_count = ncnt;
            for (uint16_t ni = 0; ni < ncnt; ++ni) {
                if (p + 3 > end) { free(raw); return 0; }
                uint8_t b0 = raw[p++], b1 = raw[p++], b2 = raw[p++];
                int st = b0 & 0x7f;
                int note = b1 & 0x7f;
                int vel = b2 & 0x7f;
                uint16_t len_t = 240;
                int prob = 100;
                int tick_off = 0;
                if (b0 & 0x80u) {
                    int has_off = (b1 & 0x80u) != 0;
                    int has_prob = (b2 & 0x80u) != 0;
                    size_t need = 2u + (size_t)has_prob + (size_t)has_off;
                    if (p + need > end) { free(raw); return 0; }
                    len_t = (uint16_t)(raw[p] | ((uint16_t)raw[p + 1] << 8));
                    p += 2;
                    if (has_prob) prob = raw[p++];
                    if (has_off) tick_off = (int)(int8_t)raw[p++];
                }
                if (st < 0 || st >= TB_MPC_EXT_MAX_STEPS) continue;
                TbMpcVoice v;
                memset(&v, 0, sizeof v);
                v.note = (int16_t)limit(note, 0, 127);
                v.velocity = (uint8_t)limit(vel ? vel : 1, 1, 127);
                v.prob = (uint8_t)limit(prob, 0, 100);
                v.tick_off = (int16_t)limit(tick_off, -120, 119);
                v.timing = (int8_t)limit((int)lround((double)v.tick_off * 100.0 / 240.0), -50, 50);
                v.timing_set = (uint8_t)(v.tick_off != 0 ? 1 : 0);
                v.len_ticks = len_t ? len_t : 240;
                v.gate = (uint16_t)limit((int)lround((double)v.len_ticks * 100.0 / 240.0), 1, TB_GATE_MAX_PCT);
                (void)native_cell_insert_voice(&ml->step[st], &v);
            }
        }
    }
    free(raw);
    return p == end;
}

static const TbMpcLane *get_native_slot_lane_cb(void *adapter, int slot, int track) {
    Adapter *s = adapter;
    if (!s || slot < 0 || slot >= TB_PATTERNS || track < 0 || track >= TB_MPC_EXT_MAX_COLS) return NULL;
    if (slot == s->engine.active_slot) native_capture_slot(s, slot);
    if (!s->native_slots[slot].initialized) return NULL;
    return &s->native_slots[slot].lane[track];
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

static void *create(const char *dir) {
    (void)dir;
    Adapter *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->audition_note = s->audition_input_note = -1;
    s->native_chord_track = s->native_chord_step = -1;
    s->native_saved_slot = -1;
    s->pending_pattern = -1;
    s->cursor_mpc_col = -1;
    s->created_ms = monotonic_ms();
    for (int i = 0; i < TB_MPC_EXT_MAX_COLS; ++i) s->mpc_play_row[i] = -1;
    tb_view_store_init(&s->view_store, NULL);
    s->port_id = random_port_identity();
    s->selection_age = 44100; s->advance_saved = 1;
    for (int i = 0; i < TB_TRACKS; ++i) {
        s->eu_pulses[i] = 4; s->eu_note[i] = 60; s->eu_velocity[i] = 100;
    }
    tb_init(&s->engine, send_midi, s);
    open_ports(s);
    tb_devices_init(&s->devices);
    tb_mpc_ext_init(&s->mpc_ext);
    tb_native_keys_attach(&s->native_keys);
    s->ext_ui_hooks = tb_adapter_ext_hooks_get();
    if (s->ext_ui_hooks && s->ext_ui_hooks->create) {
        TbAdapterCtx ctx = adapter_ctx(s);
        s->ext_ui = s->ext_ui_hooks->create(&ctx);
    }
    return s;
}

static void destroy(void *inst) {
    Adapter *s = inst;
    if (!s) return;
    tb_native_keys_detach(&s->native_keys);
    if (s->view_loaded) native_persist_view(s);
    tb_stop(&s->engine);
    audition_off(s);
    if (s->ext_ui_hooks && s->ext_ui_hooks->destroy) s->ext_ui_hooks->destroy(s->ext_ui);
    tb_destroy(&s->engine);
    tb_mpc_ext_close(&s->mpc_ext);
    tb_devices_close(&s->devices);
    if (s->seq && seq_close) (void)seq_close(s->seq);
    free(s);
}

static void set_param(void *inst, const char *key, const char *val);

/* Shared keyboard action handler used by both the Mac helper (MIDI CC 119)
 * and the native USB/Bluetooth keyboard reader. Preserves all v1.0.1 shortcuts,
 * view-only guards, saved pattern banks, and NATIVE/MIDI mode behavior. */
static void apply_remote_command(Adapter *s, int command) {
    if (command == TB_REMOTE_SHIFT_DOWN) {
        uint64_t now = monotonic_ms();
        s->keyboard_shift_until_ms = now ? now + 1000 : 0;
    } else if (command == TB_REMOTE_SHIFT_UP) {
        s->keyboard_shift_until_ms = 0;
    } else if (command == TB_REMOTE_TOGGLE_DOWN) {
        uint64_t now = monotonic_ms();
        s->keyboard_toggle_until_ms = now ? now + 1000 : 0;
    } else if (command == TB_REMOTE_TOGGLE_UP) {
        s->keyboard_toggle_until_ms = 0;
    } else if (command == TB_REMOTE_CLOSE_POPUP) {
        set_param(s, "popup_close", "1");
    } else if (command == TB_REMOTE_PLAY_TOGGLE) {
        (void)tb_mpc_ext_queue_play_toggle(&s->mpc_ext);
    } else if (s->ui_mode != 2 && (command == TB_REMOTE_TRANSPOSE_UP || command == TB_REMOTE_TRANSPOSE_DOWN)) {
        TbPattern *p = &s->engine.pattern;
        TbMpcLane *ml = native_selected_lane(s);
        if (ml) {
            const TbMpcCell *mc = &ml->step[p->selected_step];
            if (mc->count > 0) {
                int cur = mc->voice[0].note;
                int next = limit(cur + (command == TB_REMOTE_TRANSPOSE_UP ? 1 : -1), 0, 127);
                if (next != cur) {
                    char value[8]; snprintf(value, sizeof value, "%d", next);
                    set_param(s, "pitch", value);
                }
            }
        } else {
            TbStep *step = &p->track[p->selected_track].step[p->selected_step];
            if (step->note >= 0) {
                int current = tb_pattern_step_pitch(p, p->selected_track, step);
                int next = limit(current + (command == TB_REMOTE_TRANSPOSE_UP ? 1 : -1), 0, 127);
                if (next != current) {
                    char value[8]; snprintf(value, sizeof value, "%d", next);
                    set_param(s, "pitch", value);
                }
            }
        }
    } else if (s->ui_mode == 2) {
        return;
    } else if (command == TB_REMOTE_OPEN_STEP) {
        set_param(s, "popup_step", "1");
    } else if (command == TB_REMOTE_SELECT_ALL) {
        s->range_active = 1; s->range_is_span = 0;
        s->range_track = s->engine.pattern.selected_track;
        s->range_slot = s->engine.active_slot;
        s->range_anchor = s->engine.pattern.selected_step;
        s->sel_mask = tb_mask_all(); s->changed |= CHANGED_ALL;
    } else if (command == TB_REMOTE_CUT) {
        set_param(s, "cut_step", "1");
    } else if (command == TB_REMOTE_UNDO || command == TB_REMOTE_REDO) {
        set_param(s, command == TB_REMOTE_UNDO ? "undo" : "redo", "1");
    } else if (command >= TB_REMOTE_CLEAR && command <= TB_REMOTE_PASTE) {
        const char *key = command == TB_REMOTE_CLEAR ? "clear" : command == TB_REMOTE_COPY ? "copy_step" : "paste_step";
        set_param(s, key, "1");
    } else if (command >= TB_REMOTE_LEFT && command <= TB_REMOTE_DOWN) {
        int track_delta = (command == TB_REMOTE_RIGHT) - (command == TB_REMOTE_LEFT);
        int row_delta = (command == TB_REMOTE_DOWN) - (command == TB_REMOTE_UP);
        if (row_delta && keyboard_shift_active(s)) {
            int row = limit(s->engine.pattern.selected_step + row_delta, 0, TB_STEPS - 1);
            if (row != s->engine.pattern.selected_step) adapter_extend_range(s, row);
            s->selection_age = 0; s->changed |= CHANGED_ALL;
            return;
        }
        int previous_track = s->engine.pattern.selected_track;
        if (s->mpc_snap.connected && track_delta != 0) {
            native_select_visible_col(s, s->native_sel_col + track_delta, 1);
            if (row_delta != 0) tb_navigate(&s->engine, 0, row_delta);
        } else {
            tb_navigate(&s->engine, track_delta, row_delta);
        }
        if (!s->mpc_snap.connected && previous_track != s->engine.pattern.selected_track)
            adapter_reset_selection(s);
        else adapter_clear_range(s);
        s->selection_age = 0;
        s->changed |= CHANGED_ALL;
    }
}

static void midi(void *inst, const uint8_t *m, int n) {
    Adapter *s = inst;
    if (!s || !m || n < 3) return;
    if (m[0] == TB_REMOTE_STATUS && m[1] == TB_REMOTE_CC) {
        int command = m[2];
        if (command == TB_REMOTE_PREFIX) {
            s->keyboard_nav_pending = 1;
            s->keyboard_nav_at = s->frames;
        } else if (s->keyboard_nav_pending && s->frames - s->keyboard_nav_at <= 8820) {
            s->keyboard_nav_pending = 0;
            apply_remote_command(s, command);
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
            adapter_clear_range(s);
            int li = native_selected_lane_idx(s);
            TbMpcLane *ml = li >= 0 ? &s->mpc_snap.lane[li] : NULL;
            if (ml) {
                if (!native_lane_editable(s, ml, 1)) return;
                TbPattern *p = &s->engine.pattern;
                int note = !strcmp(ml->track_type, "drum")
                    ? tb_mpc_drum_wrap(m[1])
                    : tb_pattern_input_pitch(p, p->selected_track, m[1]);
                uint64_t now_ms = monotonic_ms();
                int is_chord = (now_ms > 0 && s->native_chord_ms > 0 &&
                                now_ms >= s->native_chord_ms &&
                                (now_ms - s->native_chord_ms) <= 80 &&
                                s->native_chord_track == li &&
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
                    s->native_chord_track = li;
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
        adapter_clear_range(s);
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
    int track_changed = s->mpc_snap.connected ? s->col_scroll + track != s->native_sel_col : track != p->selected_track;
    if (s->mpc_snap.connected) {
        int li = native_lane_idx_at_screen(s, track);
        if (li < 0) return; /* ignore taps on empty slots beyond project tracks */
        s->native_sel_col = s->col_scroll + track;
        s->cursor_mpc_col = (int)s->mpc_snap.lane[li].mpc_col;
    }
    if (track_changed) adapter_reset_selection(s);
    int same_track = !track_changed;
    int extend = keyboard_shift_active(s) && s->ui_mode == 0 && same_track;
    int toggle = !extend && !track_changed && s->ui_mode == 0 && (s->select_mode || keyboard_toggle_active(s));
    if (extend) {
        adapter_extend_range(s, row);
    } else if (toggle) {
        TbStepMask mask = same_track ? adapter_selected_mask(s) : tb_mask_zero();
        tb_mask_xor(&mask, row);
        s->range_active = 1; s->range_is_span = 0;
        s->range_track = track; s->range_slot = e->active_slot; s->sel_mask = mask;
        if (tb_mask_any(mask) && !mask_bit(mask, row)) row = mask_first(mask);
        tb_select(e, track, row);
        s->range_anchor = p->selected_step;
    } else {
        adapter_clear_range(s);
        tb_select(e, track, row);
    }
    s->selection_age = 0; s->changed |= CHANGED_ALL;
}

static int span_on(const Adapter *s, TbStepMask *mask) {
    *mask = adapter_selected_mask(s);
    return !tb_mask_eq(*mask, tb_mask_single(s->engine.pattern.selected_step));
}

static int roll_edit_step(TbStep *ss, int which, int v, int default_velocity) {
    int length = ss->roll_length, rate = ss->rate, end = ss->roll_end_velocity;
    if (which == 1) {
        rate = limit(v, 0, TB_RATES - 1);
        if (ss->rate == rate) return 0;
        ss->rate = (uint8_t)rate;
        return 1;
    }
    if (which == 2) {
        v = limit(v, 1, 127);
        int current = end ? end : ss->velocity ? ss->velocity : default_velocity;
        if (v == current) return 0;
        length = length ? length : 1;
        end = v;
        rate = length ? rate : 0;
    } else {
        length = limit(v, 0, TB_ROLL_MAX_STEPS);
        rate = length ? ss->rate : 0;
        end = length ? ss->roll_end_velocity : 0;
    }
    if (ss->roll_length == length && ss->rate == rate && ss->roll_end_velocity == end && !ss->hits) return 0;
    ss->roll_length = (uint8_t)length;
    ss->rate = (uint8_t)rate;
    ss->roll_end_velocity = (uint8_t)end;
    ss->hits = 0;
    return 1;
}

static int apply_span_roll(Adapter *s, int which, int v) {
    TbStepMask mask;
    if (!span_on(s, &mask)) return 0;
    TbEngine *e = &s->engine;
    TbTrack *tr = &e->pattern.track[e->pattern.selected_track];
    int native = s->mpc_snap.connected != 0;
    int li = -1;
    TbMpcLane next;
    if (native) {
        li = native_selected_lane_idx(s);
        if (li < 0 || !native_lane_editable(s, &s->mpc_snap.lane[li], 1) ||
            !native_get_clean_lane(s, li, &next)) return 1;
        if (!native_lane_lossless(&next)) {
            s->clipboard_notice = 9; s->clipboard_notice_frames = 88200;
            return 1;
        }
    }
    int any = 0;
    for (int st = 0; st < TB_STEPS; ++st) {
        if (!mask_bit(mask, st)) continue;
        if (native && next.step[st].count == 0) continue;
        TbStep tmp = tr->step[st];
        if (roll_edit_step(&tmp, which, v, tr->default_velocity)) any = 1;
    }
    if (!any) return 1;
    {
        const TbStep *cursor = &tr->step[e->pattern.selected_step];
        if (which == 1) {
            if (cursor->rate == limit(v, 0, TB_RATES - 1)) return 1;
        } else if (which == 2) {
            int shown = cursor->roll_end_velocity ? cursor->roll_end_velocity :
                cursor->velocity ? cursor->velocity : tr->default_velocity;
            if (limit(v, 1, 127) == shown) return 1;
        } else if (cursor->roll_length == limit(v, 0, TB_ROLL_MAX_STEPS)) return 1;
    }
    tb_checkpoint(e);
    TbMpcRawNote extra[64];
    uint32_t extra_n = 0;
    int baked = 0;
    for (int st = TB_STEPS - 1; st >= 0; --st) {
        if (!mask_bit(mask, st)) continue;
        if (native && next.step[st].count == 0) continue;
        TbStep before = tr->step[st];
        if (!roll_edit_step(&tr->step[st], which, v, tr->default_velocity)) continue;
        if (!native) continue;
        int skipped = native_bake_roll(s, &next, st, &before, &tr->step[st], extra, &extra_n, 64);
        if (skipped >= 0) baked = 1;
    }
    if (baked) native_commit_lane_ex(s, li, &next, 0, extra, extra_n, 1);
    s->changed |= CHANGED_ALL;
    return 1;
}

static int apply_span_pitch(Adapter *s, int v) {
    TbStepMask mask;
    if (!span_on(s, &mask)) return 0;
    TbEngine *e = &s->engine;
    TbPattern *p = &e->pattern;
    TbTrack *tr = &p->track[p->selected_track];
    v = limit(v, 0, 127);
    /* A cursor move makes the readout change; the host may write that value back.
     * That echo matches the step already under the cursor, so it must not stamp the range. */
    if (s->mpc_snap.connected) {
        int li = native_selected_lane_idx(s);
        TbMpcLane next;
        if (li < 0 || !native_get_clean_lane(s, li, &next)) return 1;
        TbMpcCell *cur_cell = &next.step[p->selected_step];
        int cur = cur_cell->count > 0 ? cur_cell->voice[0].note : 60;
        if (v == cur) return 1;
        v = tb_pattern_scale_pitch(p, p->selected_track, v, (v > cur) - (v < cur));
        if (v == cur) return 1;
        int delta = v - cur, changed = 0;
        for (int st = 0; st < TB_STEPS; ++st) {
            if (!mask_bit(mask, st)) continue;
            TbMpcCell *mc = &next.step[st];
            if (mc->count == 0) continue;
            for (unsigned i = 0; i < mc->count; ++i) {
                int np = limit(mc->voice[i].note + delta, 0, 127);
                if (np == mc->voice[i].note) continue;
                mc->voice[i].note = (int16_t)np;
                changed = 1;
            }
        }
        if (changed) (void)native_commit_selection(s, li, &next, mask);
        return 1;
    }
    TbStep *step = &tr->step[p->selected_step];
    int current = step->note >= 0 ? tb_pattern_step_pitch(p, p->selected_track, step) : 60;
    if (v == current) return 1;
    v = tb_pattern_scale_pitch(p, p->selected_track, v, (v > current) - (v < current));
    int delta = v - current;
    if (!delta) return 1;
    int marked = 0;
    for (int st = 0; st < TB_STEPS; ++st) {
        if (!mask_bit(mask, st)) continue;
        TbStep *ss = &tr->step[st];
        if (ss->note < 0) continue;
        int pitched = tb_pattern_step_pitch(p, p->selected_track, ss);
        int target = limit(pitched + delta, 0, 127);
        if (target == pitched) continue;
        if (!marked) { tb_checkpoint(e); marked = 1; }
        ss->note = (int16_t)target;
        ss->key_anchor = p->global_key ? (uint8_t)(p->global_root + 1) : 0;
    }
    if (marked) s->changed |= CHANGED_ALL;
    return 1;
}

static int apply_span_velocity(Adapter *s, int v) {
    TbStepMask mask;
    if (!span_on(s, &mask)) return 0;
    TbEngine *e = &s->engine;
    TbTrack *tr = &e->pattern.track[e->pattern.selected_track];
    v = limit(v, 1, 127);
    if (s->mpc_snap.connected) {
        int li = native_selected_lane_idx(s);
        TbMpcLane next;
        if (li < 0 || !native_get_clean_lane(s, li, &next)) return 1;
        {
            const TbMpcCell *cur = &next.step[e->pattern.selected_step];
            int shown = cur->count > 0 ? cur->voice[0].velocity : 100;
            if (v == shown) return 1;
        }
        int changed = 0;
        for (int st = 0; st < TB_STEPS; ++st) {
            if (!mask_bit(mask, st)) continue;
            TbMpcCell *mc = &next.step[st];
            if (mc->count == 0) continue;
            for (unsigned i = 0; i < mc->count; ++i) {
                if (mc->voice[i].velocity == (uint8_t)v) continue;
                mc->voice[i].velocity = (uint8_t)v;
                changed = 1;
            }
        }
        if (changed) (void)native_commit_selection(s, li, &next, mask);
        return 1;
    }
    {
        const TbStep *cursor = &tr->step[e->pattern.selected_step];
        int shown = cursor->velocity ? cursor->velocity : tr->default_velocity;
        if (v == shown) return 1;
    }
    int marked = 0;
    for (int st = 0; st < TB_STEPS; ++st) {
        if (!mask_bit(mask, st)) continue;
        TbStep *ss = &tr->step[st];
        if (!((ss->velocity || v != tr->default_velocity) && ss->velocity != v)) continue;
        if (!marked) { tb_checkpoint(e); marked = 1; }
        ss->velocity = (uint8_t)v;
    }
    if (marked) s->changed |= CHANGED_ALL;
    return 1;
}

static int apply_span_gate(Adapter *s, int v) {
    TbStepMask mask;
    if (!span_on(s, &mask)) return 0;
    TbEngine *e = &s->engine;
    TbTrack *tr = &e->pattern.track[e->pattern.selected_track];
    v = limit(v, 1, TB_GATE_MAX_CODE);
    if (s->mpc_snap.connected) {
        int li = native_selected_lane_idx(s);
        TbMpcLane next;
        if (li < 0 || !native_get_clean_lane(s, li, &next)) return 1;
        {
            const TbMpcCell *cur = &next.step[e->pattern.selected_step];
            int shown = cur->count > 0 ? tb_gate_pct_to_code(cur->voice[0].gate) : 100;
            if (v == shown) return 1;
        }
        int pct = tb_gate_code_to_pct(v), changed = 0;
        for (int st = 0; st < TB_STEPS; ++st) {
            if (!mask_bit(mask, st)) continue;
            TbMpcCell *mc = &next.step[st];
            if (mc->count == 0) continue;
            for (unsigned i = 0; i < mc->count; ++i) {
                if (mc->voice[i].gate == (uint16_t)pct && mc->voice[i].len_ticks == 0) continue;
                mc->voice[i].gate = (uint16_t)pct;
                mc->voice[i].len_ticks = 0;
                changed = 1;
            }
        }
        if (changed) (void)native_commit_selection(s, li, &next, mask);
        return 1;
    }
    {
        const TbStep *cursor = &tr->step[e->pattern.selected_step];
        int shown = cursor->gate ? cursor->gate : tr->default_gate;
        if (v == shown) return 1;
    }
    int marked = 0;
    for (int st = 0; st < TB_STEPS; ++st) {
        if (!mask_bit(mask, st)) continue;
        TbStep *ss = &tr->step[st];
        if (!((ss->gate || v != tr->default_gate) && ss->gate != v)) continue;
        if (!marked) { tb_checkpoint(e); marked = 1; }
        ss->gate = (uint8_t)v;
    }
    if (marked) s->changed |= CHANGED_ALL;
    return 1;
}

static int apply_span_timing(Adapter *s, int v) {
    TbStepMask mask;
    if (!span_on(s, &mask)) return 0;
    TbEngine *e = &s->engine;
    TbTrack *tr = &e->pattern.track[e->pattern.selected_track];
    v = limit(v, -50, 50);
    if (s->mpc_snap.connected) {
        int li = native_selected_lane_idx(s);
        TbMpcLane next;
        if (li < 0 || !native_get_clean_lane(s, li, &next)) return 1;
        {
            const TbMpcCell *cur = &next.step[e->pattern.selected_step];
            int shown = cur->count > 0 ? cur->voice[0].timing : 0;
            if (v == shown) return 1;
        }
        int changed = 0;
        for (int st = 0; st < TB_STEPS; ++st) {
            if (!mask_bit(mask, st)) continue;
            TbMpcCell *mc = &next.step[st];
            if (mc->count == 0 || mc->voice[0].timing == v) continue;
            TbMpcCell rebuilt = *mc;
            for (unsigned i = 0; i < mc->count; ++i) {
                const TbMpcVoice *ov = &mc->voice[i];
                rebuilt.voice[i] = native_make_voice(st, ov->note, ov->velocity, ov->gate ? ov->gate : 100, v, ov->prob);
            }
            *mc = rebuilt;
            changed = 1;
        }
        if (changed) (void)native_commit_selection(s, li, &next, mask);
        return 1;
    }
    {
        const TbStep *cursor = &tr->step[e->pattern.selected_step];
        int shown = cursor->timing_set ? cursor->timing : 0;
        if (v == shown) return 1;
    }
    int marked = 0;
    for (int st = 0; st < TB_STEPS; ++st) {
        if (!mask_bit(mask, st)) continue;
        TbStep *ss = &tr->step[st];
        if (!((ss->timing_set || v != 0) && (!ss->timing_set || ss->timing != v))) continue;
        if (!marked) { tb_checkpoint(e); marked = 1; }
        ss->timing = (int8_t)v;
        ss->timing_set = 1;
    }
    if (marked) s->changed |= CHANGED_ALL;
    return 1;
}

static int apply_span_period(Adapter *s, int v) {
    if (s->mpc_snap.connected) return 1;
    TbStepMask mask;
    if (!span_on(s, &mask)) return 0;
    TbEngine *e = &s->engine;
    TbTrack *tr = &e->pattern.track[e->pattern.selected_track];
    v = limit(v, 0, 16);
    if (tr->step[e->pattern.selected_step].period == v) return 1;
    int marked = 0;
    for (int st = 0; st < TB_STEPS; ++st) {
        if (!mask_bit(mask, st)) continue;
        TbStep *ss = &tr->step[st];
        int offset = v ? 1 : 0;
        if (ss->period == v && ss->cycles == 0 && ss->offset == offset) continue;
        if (!marked) { tb_checkpoint(e); marked = 1; }
        ss->period = (uint8_t)v;
        ss->cycles = 0;
        ss->offset = (uint8_t)offset;
    }
    if (marked) s->changed |= CHANGED_ALL;
    return 1;
}

static int adapter_copy_selected(Adapter *s) {
    TbPattern *p = &s->engine.pattern;
    TbStepMask mask = adapter_selected_mask(s);
    int first = mask_first(mask), last = mask_last(mask);
    if (first < 0) return 0;
    int count = last - first + 1;
    if (s->mpc_snap.connected) {
        int li = native_selected_lane_idx(s);
        TbMpcLane clean;
        if (li < 0 || !native_get_clean_lane(s, li, &clean)) return 0;
        for (int st = first; st <= last; ++st) {
            if (mask_bit(mask, st) && clean.step[st].overflow) {
                s->clipboard_notice = 9; s->clipboard_notice_frames = 88200;
                return 0;
            }
        }
        for (int i = 0; i < count; ++i) s->native_copied_range[i] = clean.step[first + i];
        s->native_copied_range_count = count;
        s->native_copied_mask = tb_mask_shr(mask, first);
        s->native_have_step = 1;
    } else {
        if (!tb_copy_range(&s->engine, p->selected_track, first, last)) return 0;
        s->copied_mask = tb_mask_shr(mask, first);
    }
    s->clipboard_notice = 1; s->clipboard_notice_frames = 88200;
    return 1;
}

static void adapter_clear_selected(Adapter *s) {
    TbEngine *e = &s->engine;
    TbPattern *p = &e->pattern;
    TbStepMask mask = adapter_selected_mask(s);
    if (!tb_mask_any(mask)) return;
    if (s->mpc_snap.connected) {
        int li = native_selected_lane_idx(s), changed = 0;
        TbMpcLane next;
        if (li < 0 || !native_get_clean_lane(s, li, &next)) return;
        for (int st = 0; st < TB_STEPS; ++st) {
            if (!mask_bit(mask, st) || (!next.step[st].count && !next.step[st].overflow)) continue;
            memset(&next.step[st], 0, sizeof next.step[st]);
            for (int v = 0; v < TB_MPC_EXT_MAX_VOICES; ++v) next.step[st].voice[v].note = -1;
            changed = 1;
        }
        if (changed) (void)native_commit_selection(s, li, &next, mask);
        return;
    }
    TbStep empty;
    memset(&empty, 0, sizeof empty); empty.note = TB_REST;
    int changed = 0;
    for (int st = 0; st < TB_STEPS; ++st) {
        TbStep *step = &p->track[p->selected_track].step[st];
        if (!mask_bit(mask, st) || !memcmp(step, &empty, sizeof empty)) continue;
        if (!changed) tb_checkpoint(e);
        *step = empty; changed = 1;
    }
    if (changed) s->changed |= CHANGED_ALL;
}

static void set_param(void *inst, const char *key, const char *val) {
    Adapter *s = inst;
    if (!s || !key || !val) return;
    TbEngine *e = &s->engine; TbPattern *p = &e->pattern;
    TbTrack *tr = &p->track[p->selected_track]; TbStep *step = selected(s);
    int on, cell = indexed_key(key, "cell_", TB_TRACKS * TB_PAGE_ROWS, &on);
    int v = (int)lround(atof(val));
    if (s->ext_ui_hooks && s->ext_ui_hooks->set_param) {
        TbAdapterCtx ctx = adapter_ctx(s);
        if (s->ext_ui_hooks->set_param(s->ext_ui, &ctx, key, v)) return;
    }
    if (cell >= 0 && !on) {
        select_cell(s, cell % TB_TRACKS, p->page * TB_PAGE_ROWS + cell / TB_TRACKS);
    } else if ((cell = indexed_key(key, "wide_", 4 * TB_PAGE_ROWS, &on)) >= 0 && !on) {
        select_cell(s, (p->selected_track / 4) * 4 + cell % 4, p->page * TB_PAGE_ROWS + cell / 4);
    } else if ((cell = indexed_key(key, "head_", TB_TRACKS, &on)) >= 0 && !on) {
        if (s->mpc_snap.connected) {
            int li = native_lane_idx_at_screen(s, cell);
            if (li < 0) return;
            adapter_clear_range(s);
            native_select_visible_col(s, s->col_scroll + cell, 1);
            return;
        }
        if (cell != p->selected_track) adapter_reset_selection(s);
        adapter_clear_range(s);
        int page = p->page;
        tb_select(e, cell, p->selected_step); p->page = (uint8_t)page; s->changed |= CHANGED_ALL;
    } else if ((cell = indexed_key(key, "widehead_", 4, &on)) >= 0 && !on) {
        int scr = (p->selected_track / 4) * 4 + cell;
        if (s->mpc_snap.connected) {
            int li = native_lane_idx_at_screen(s, scr);
            if (li < 0) return;
            adapter_clear_range(s);
            native_select_visible_col(s, s->col_scroll + scr, 1);
            return;
        }
        if (scr != p->selected_track) adapter_reset_selection(s);
        adapter_clear_range(s);
        int page = p->page;
        tb_select(e, scr, p->selected_step);
        p->page = (uint8_t)page; s->changed |= CHANGED_ALL;
    } else if ((cell = indexed_key(key, "cycle_btn_", 4, &on)) >= 0 && !on && v) {
        if (s->mpc_snap.connected) return;
        tb_set_cycle(e, cell, !tb_cycle_on(step, cell)); s->changed |= CHANGED_ALL;
    } else if ((cell = indexed_key(key, "cycle_", 4, &on)) >= 0 && !on) {
        if (s->mpc_snap.connected) return;
        if (tb_cycle_on(step, cell) != (v != 0)) {
            tb_set_cycle(e, cell, v != 0); s->changed |= CHANGED_ALL;
        }
    } else if (!strcmp(key, "row_cursor") || !strcmp(key, "row_cursor_extend")) {
        if ((v == 0 || v == TB_STEPS - 1) &&
            (abs(v - p->selected_step) > 1 || s->selection_age < 4410)) return;
        v = limit(v, 0, TB_STEPS - 1);
        if (p->selected_step != v) {
            int extend = !strcmp(key, "row_cursor_extend");
            if (extend) adapter_extend_range(s, v);
            else { adapter_clear_range(s); tb_select(e, p->selected_track, v); p->follow = 0; }
            s->changed |= CHANGED_NO_CURSOR;
        }
    } else if (!strcmp(key, "ui_mode")) {
        v = limit(v, 0, 2);
        if (s->ui_mode != v) { s->ui_mode = v; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "select_mode")) {
        if (v != 0) {
            s->select_mode = !s->select_mode;
            if (!s->select_mode) adapter_clear_range(s);
            s->changed |= CHANGED_ALL;
        } else if (s->select_mode) {
            /* Release of a momentary host button while latched ON: re-sync host UI. */
            s->changed |= CHANGED_ALL;
        }
    } else if (!strcmp(key, "bridge_mode")) {
        int next_mode = v != 0;
        if (s->midi_mode != next_mode) {
            clear_pending_pattern(s);
            if (next_mode) {
                if (s->mpc_snap.connected && !s->native_skip_capture)
                    native_capture_slot(s, e->active_slot);
                s->native_saved_slot = e->active_slot;
                s->midi_mode = 1;
            } else {
                tb_stop(e);
                audition_off(s);
                s->midi_mode = 0;
            }
            (void)sync_mpc_ext(s);
            s->changed |= CHANGED_ALL;
        }
    } else if (!strcmp(key, "track_page")) {
        v = limit(v, 0, 1);
        if (s->track_page != v) { s->track_page = v; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "popup_step") || !strcmp(key, "popup_track")) {
        int mode = !strcmp(key, "popup_step") ? 1 : 2;
        int target = v ? mode : s->ui_mode == mode ? 0 : s->ui_mode;
        if (s->ui_mode != target) { s->ui_mode = target; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "popup_close") && v) {
        if (s->ui_mode) { s->ui_mode = 0; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "eu_pulses")) {
        s->eu_pulses[p->selected_track] = limit(v, 0, TB_STEPS);
    } else if (!strcmp(key, "eu_rotate")) {
        s->eu_rotate[p->selected_track] = limit(v, 0, TB_STEPS - 1);
    } else if (!strcmp(key, "eu_note")) {
        s->eu_note[p->selected_track] = limit(v, 0, 127);
    } else if (!strcmp(key, "eu_velocity")) {
        s->eu_velocity[p->selected_track] = limit(v, 1, 127);
    } else if (!strcmp(key, "eu_layer")) {
        s->eu_layer[p->selected_track] = v != 0;
    } else if (!strcmp(key, "eu_generate") && v) {
        int t = p->selected_track;
        if (s->mpc_snap.connected) {
            int li = native_selected_lane_idx(s);
            TbMpcLane next;
            if (li >= 0 && native_lane_editable(s, &s->mpc_snap.lane[li], 1) &&
                native_get_clean_lane(s, li, &next)) {
                int len = next.length > 0 && next.length <= TB_MPC_EXT_MAX_STEPS ? next.length : 16;
                int note = tb_pattern_input_pitch(p, t, s->eu_note[t]);
                int vel = limit(s->eu_velocity[t], 1, 127);
                int gate = tb_gate_code_to_pct(tr->default_gate ? tr->default_gate : 80);
                unsigned added = 0;
                unsigned skipped = tb_mpc_euclid_fill(&next, len, s->eu_pulses[t], s->eu_rotate[t],
                                                      note, vel, gate, s->eu_layer[t], &added);
                s->eu_skips = (int)skipped;
                if (!s->eu_layer[t] || added > 0) native_commit_lane(s, li, &next, 0);
                if (skipped > 0) {
                    s->clipboard_notice = 8;
                    s->clipboard_notice_frames = 88200;
                    s->changed |= CHANGED_ALL;
                }
            }
            return;
        }
        if (s->eu_layer[t]) {
            int skipped = 0;
            int wrote = tb_euclidean_layer(e, t, s->eu_pulses[t], s->eu_rotate[t],
                                           s->eu_note[t], s->eu_velocity[t], &skipped);
            s->eu_skips = skipped;
            if (skipped > 0) { s->clipboard_notice = 8; s->clipboard_notice_frames = 88200; }
            if (wrote || skipped > 0) s->changed |= CHANGED_ALL;
        } else {
            s->eu_skips = 0;
            if (tb_euclidean_fill(e, t, s->eu_pulses[t], s->eu_rotate[t], s->eu_note[t], s->eu_velocity[t]))
                s->changed |= CHANGED_ALL;
        }
    } else if (!strcmp(key, "roll_length")) {
        v = limit(v, 0, TB_ROLL_MAX_STEPS);
        if (apply_span_roll(s, 0, v)) return;
        if (s->mpc_snap.connected && !native_lane_editable(s, native_selected_lane(s), 1)) return;
        if (step->roll_length != v) {
            TbStep before = *step;
            tb_set_roll(e, v, step->rate, step->roll_end_velocity); s->changed |= CHANGED_ALL;
            if (s->mpc_snap.connected) (void)native_bake_roll_commit(s, &before, step);
        }
    } else if (!strcmp(key, "roll_end_velocity")) {
        v = limit(v, 1, 127);
        if (apply_span_roll(s, 2, v)) return;
        if (s->mpc_snap.connected && !native_lane_editable(s, native_selected_lane(s), 1)) return;
        int current = step->roll_end_velocity ? step->roll_end_velocity :
                      step->velocity ? step->velocity : tr->default_velocity;
        if (v != current) {
            TbStep before = *step;
            tb_set_roll(e, step->roll_length ? step->roll_length : 1, step->rate, v);
            s->changed |= CHANGED_ALL;
            if (s->mpc_snap.connected) (void)native_bake_roll_commit(s, &before, step);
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
        if (apply_span_pitch(s, v)) return;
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
        if (apply_span_velocity(s, v)) return;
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
        v = limit(v, 1, TB_GATE_MAX_CODE);
        if (apply_span_gate(s, v)) return;
        if (s->mpc_snap.connected) {
            TbMpcLane *ml = native_selected_lane(s);
            if (!ml) return;
            TbMpcCell *mc = &ml->step[p->selected_step];
            int pct = tb_gate_code_to_pct(v);
            if (mc->count > 0 && mc->voice[0].gate != (uint16_t)pct) {
                TbMpcCell next_cell = *mc;
                for (unsigned i = 0; i < next_cell.count; ++i) { next_cell.voice[i].gate = (uint16_t)pct; next_cell.voice[i].len_ticks = 0; }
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
        if (apply_span_timing(s, v)) return;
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
        if (s->mpc_snap.connected && !native_lane_editable(s, native_selected_lane(s), 1)) return;
        if (step->hits != v) {
            TbStep before = *step;
            tb_checkpoint(e); step->hits = (uint8_t)v;
            if (s->mpc_snap.connected) (void)native_bake_roll_commit(s, &before, step);
        }
    } else if (!strcmp(key, "rate")) {
        v = limit(v, 0, TB_RATES - 1);
        if (apply_span_roll(s, 1, v)) return;
        if (s->mpc_snap.connected && !native_lane_editable(s, native_selected_lane(s), 1)) return;
        if (step->rate != v) {
            TbStep before = *step;
            tb_checkpoint(e); step->rate = (uint8_t)v;
            if (s->mpc_snap.connected) (void)native_bake_roll_commit(s, &before, step);
        }
    } else if (!strcmp(key, "period")) {
        if (s->mpc_snap.connected) return;
        v = limit(v, 0, 16);
        if (apply_span_period(s, v)) return;
        if (step->period != v) {
            tb_checkpoint(e); step->period = (uint8_t)v; step->cycles = 0;
            if (!v) step->offset = 0;
            else if (!step->offset || step->offset > v) step->offset = 1;
            s->changed |= CHANGED_ALL;
        }
    } else if (!strcmp(key, "offset")) {
        if (s->mpc_snap.connected) return;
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
            if (!native_lane_editable(s, ml, 1)) return;
            if ((int)ml->length != v || ml->follows_sequence) {
                ml->length = (uint8_t)v;
                ml->has_clip = 1;
                (void)tb_mpc_ext_queue_set_len(&s->mpc_ext, ml->mpc_col, 0u,
                                               s->mpc_snap.epoch, (int64_t)v * 240);
                ml->follows_sequence = 0;
                int ti = (int)(ml - s->mpc_snap.lane);
                if (ti >= 0 && ti < TB_MPC_EXT_MAX_COLS && s->ext_ui_hooks && s->ext_ui_hooks->on_native_edit) {
                    TbAdapterCtx ctx = adapter_ctx(s);
                    s->ext_ui_hooks->on_native_edit(s->ext_ui, &ctx, ti, 0, 1);
                }
                native_mark_edited(s, ti);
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
        v = limit(v, 1, TB_GATE_MAX_CODE);
        if (tr->default_gate != v) { tb_checkpoint(e); tr->default_gate = (uint8_t)v; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "bend_range")) {
        v = limit(v, 1, 24);
        if (tr->bend_range != v) { tb_checkpoint(e); tr->bend_range = (uint8_t)v; s->changed |= CHANGED_ALL; }
    } else if (!strcmp(key, "page")) {
        v = limit(v, 0, TB_STEPS / TB_PAGE_ROWS - 1);
        if (p->page != v) {
            p->page = (uint8_t)v; p->follow = 0; s->changed |= CHANGED_ALL;
            if (s->mpc_snap.connected) native_persist_view(s);
        }
    } else if (!strcmp(key, "follow")) p->follow = v != 0;
    else if (!strcmp(key, "view")) {
        v = limit(v, 0, 1);
        if (s->view_mode != v) {
            s->view_mode = v; s->changed |= CHANGED_ALL;
            if (s->mpc_snap.connected && s->cursor_mpc_col >= 0) {
                tb_view_set_col_width(&s->view, (uint32_t)s->cursor_mpc_col, v);
                native_persist_view(s);
            }
        }
    }
    else if (!strcmp(key, "group")) {
        if (s->mpc_snap.connected) {
            if (s->visible_count > 0) {
                int max_page = ((int)s->visible_count - 1) / TB_TRACKS;
                int target_page = limit(v, 0, max_page);
                int target_col = target_page * TB_TRACKS + (s->native_sel_col % TB_TRACKS);
                if (target_col >= (int)s->visible_count) target_col = (int)s->visible_count - 1;
                if (target_col != s->native_sel_col) {
                    adapter_clear_range(s);
                    native_select_visible_col(s, target_col, 1);
                }
            } else {
                s->changed |= CHANGED_ALL;
            }
            return;
        }
        v = limit(v, 0, 1);
        if (p->selected_track / 4 != v) {
            adapter_reset_selection(s);
            int page = p->page;
            tb_select(e, v * 4 + p->selected_track % 4, p->selected_step);
            p->page = (uint8_t)page; s->changed |= CHANGED_ALL;
        }
    }
    else if (!strcmp(key, "track_select")) {
        if (s->mpc_snap.connected) {
            if (s->visible_count > 0) {
                int target = s->col_scroll + limit(v, 1, TB_TRACKS) - 1;
                if (target >= (int)s->visible_count) target = (int)s->visible_count - 1;
                if (target != s->native_sel_col) {
                    adapter_clear_range(s);
                    native_select_visible_col(s, target, 1);
                }
            }
            return;
        }
        v = limit(v, 1, TB_TRACKS) - 1;
        if (p->selected_track != v) {
            adapter_reset_selection(s);
            int page = p->page;
            tb_select(e, v, p->selected_step); p->page = (uint8_t)page; s->changed |= CHANGED_ALL;
        }
    }
    else if (!strcmp(key, "pattern")) {
        v = limit(v, 1, TB_PATTERNS) - 1;
        switch_native_pattern_cb(s, v);
    }
    else if (!strcmp(key, "audition")) { p->audition = v != 0; if (!v) audition_off(s); }
    else if (!strcmp(key, "clear") && v) {
        adapter_clear_selected(s);
    }
    else if (!strcmp(key, "off") && v) { tb_note_off_step(e); s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "defaults") && v) {
        if (step->velocity || step->gate || step->bend_set || step->timing_set || step->hits || step->rate || step->period || step->cycles || step->roll_length || step->roll_end_velocity) {
            tb_checkpoint(e); step->velocity = step->gate = step->bend_set = 0; step->bend = 0;
            step->timing_set = 0; step->timing = 0;
            step->hits = step->rate = step->period = step->offset = step->cycles = 0;
            step->roll_length = step->roll_end_velocity = 0; s->changed |= CHANGED_ALL;
        }
    } else if ((!strcmp(key, "undo") || !strcmp(key, "redo")) && v) {
        if (s->mpc_snap.connected) {
            s->clipboard_notice = 11;
            s->clipboard_notice_frames = 88200;
            s->changed |= CHANGED_ALL;
            return;
        }
        int track = p->selected_track;
        adapter_clear_range(s);
        int changed = !strcmp(key, "undo") ? tb_undo(e) : tb_redo(e);
        if (changed && track != p->selected_track) adapter_reset_selection(s);
        if (changed) s->changed |= CHANGED_ALL;
    }
    else if (!strcmp(key, "copy_step") && v) { (void)adapter_copy_selected(s); }
    else if (!strcmp(key, "cut_step") && v) {
        if (adapter_copy_selected(s)) adapter_clear_selected(s);
    }
    else if (!strcmp(key, "paste_step") && v) {
        if (s->mpc_snap.connected) {
            int li = native_selected_lane_idx(s);
            if (li >= 0 && !native_lane_editable(s, &s->mpc_snap.lane[li], 1)) return;
            s->clipboard_notice = 0;
            int pasted = 0;
            TbMpcLane next;
            if (li >= 0 && s->native_have_step && s->native_copied_range_count > 0 &&
                native_get_clean_lane(s, li, &next)) {
                if (p->selected_step + s->native_copied_range_count <= TB_STEPS) {
                    for (int i = 0; i < s->native_copied_range_count; ++i)
                        if (mask_bit(s->native_copied_mask, i)) next.step[p->selected_step + i] = s->native_copied_range[i];
                    pasted = native_commit_selection(s, li, &next, tb_mask_shl(s->native_copied_mask, p->selected_step));
                }
            }
            if (s->clipboard_notice != 9 || pasted) s->clipboard_notice = pasted ? 2 : s->native_have_step ? 3 : 4;
            s->clipboard_notice_frames = 88200;
            if (pasted) { adapter_clear_range(s); s->changed |= CHANGED_ALL; }
            return;
        }
        int pasted = e->have_step && e->copied_range_count > 0 &&
                     p->selected_step <= TB_STEPS - e->copied_range_count;
        int changed = 0;
        if (pasted) for (int i = 0; i < e->copied_range_count; ++i) {
            TbStep *target = &p->track[p->selected_track].step[p->selected_step + i];
            if (!mask_bit(s->copied_mask, i) || !memcmp(target, &e->copied_range[i], sizeof *target)) continue;
            if (!changed) tb_checkpoint(e);
            *target = e->copied_range[i]; changed = 1;
        }
        s->clipboard_notice = pasted ? 2 : e->have_step ? 3 : 4;
        s->clipboard_notice_frames = 88200;
        if (pasted) { adapter_clear_range(s); s->changed |= CHANGED_ALL; }
    }
    else if (!strcmp(key, "copy_pattern") && v) {
        if (s->mpc_snap.connected) {
            native_capture_slot(s, e->active_slot);
            s->native_copied_pattern = s->native_slots[e->active_slot];
            s->native_have_pattern = 1;
            s->clipboard_notice = 5; s->clipboard_notice_frames = 88200;
            return;
        }
        tb_copy_pattern(e); s->clipboard_notice = 5; s->clipboard_notice_frames = 88200;
    }
    else if (!strcmp(key, "paste_pattern") && v) {
        if (s->mpc_snap.connected) {
            int pasted = 0;
            if (s->native_have_pattern && s->native_copied_pattern.initialized) {
                s->native_slots[e->active_slot] = s->native_copied_pattern;
                native_push_slot(s, e->active_slot);
                pasted = 1;
            }
            s->clipboard_notice = pasted ? 6 : 7; s->clipboard_notice_frames = 88200;
            if (pasted) { adapter_clear_range(s); s->changed |= CHANGED_ALL; }
            return;
        }
        int pasted = tb_paste_pattern(e);
        s->clipboard_notice = pasted ? 6 : 7; s->clipboard_notice_frames = 88200;
        if (pasted) { adapter_clear_range(s); s->changed |= CHANGED_ALL; }
    }
    else if (!strcmp(key, "copy_track") && v) {
        if (s->mpc_snap.connected) {
            int li = native_selected_lane_idx(s);
            if (li >= 0 && native_get_clean_lane(s, li, &s->native_copied_track)) {
                s->native_have_track = 1;
            }
            return;
        }
        tb_copy_track(e);
    }
    else if (!strcmp(key, "paste_track") && v) {
        if (s->mpc_snap.connected) {
            int li = native_selected_lane_idx(s);
            TbMpcLane next;
            if (li >= 0 && native_lane_editable(s, &s->mpc_snap.lane[li], 1) &&
                s->native_have_track && native_get_clean_lane(s, li, &next)) {
                memcpy(next.step, s->native_copied_track.step, sizeof next.step);
                if (s->native_copied_track.length > 0) next.length = s->native_copied_track.length;
                native_commit_lane(s, li, &next, 1);
            }
            return;
        }
        tb_paste_track(e); s->changed |= CHANGED_ALL;
    }
    else if (!strcmp(key, "clear_track") && v) {
        if (s->mpc_snap.connected) {
            TbMpcLane *ml = native_selected_lane(s);
            if (!native_lane_editable(s, ml, 1)) return;
            if (ml) {
                int ti = (int)(ml - s->mpc_snap.lane);
                (void)tb_mpc_ext_queue_clear(&s->mpc_ext, ml->mpc_col, 0u, s->mpc_snap.epoch);
                native_lane_clear_steps(ml);
                s->changed |= CHANGED_ALL;
                if (ti >= 0 && ti < TB_MPC_EXT_MAX_COLS && s->ext_ui_hooks && s->ext_ui_hooks->on_native_edit) {
                    TbAdapterCtx ctx = adapter_ctx(s);
                    s->ext_ui_hooks->on_native_edit(s->ext_ui, &ctx, ti, 0, 1);
                }
                native_mark_edited(s, ti);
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
    else if ((!strcmp(key, "track_down") || !strcmp(key, "track_up")) && v) {
        int delta = !strcmp(key, "track_up") ? 1 : -1;
        if (s->mpc_snap.connected) {
            int li = native_selected_lane_idx(s);
            TbMpcLane next;
            if (li >= 0 && native_get_clean_lane(s, li, &next)) {
                int moved = 0;
                for (int st = 0; st < TB_MPC_EXT_MAX_STEPS; ++st) {
                    TbMpcCell *mc = &next.step[st];
                    if (mc->count == 0) continue;
                    TbMpcCell rebuilt;
                    memset(&rebuilt, 0, sizeof rebuilt);
                    rebuilt.overflow = mc->overflow;
                    for (int k = 0; k < TB_MPC_EXT_MAX_VOICES; ++k) rebuilt.voice[k].note = -1;
                    for (unsigned i = 0; i < mc->count; ++i) {
                        TbMpcVoice nv = mc->voice[i];
                        int np = limit(nv.note + delta, 0, 127);
                        if (np != nv.note) moved = 1;
                        nv.note = (int16_t)np;
                        (void)native_cell_insert_voice(&rebuilt, &nv);
                    }
                    *mc = rebuilt;
                }
                if (moved) native_commit_lane(s, li, &next, 0);
            }
            return;
        }
        tb_transpose(e, delta, 1); s->changed |= CHANGED_ALL;
    }
    else if (!strcmp(key, "nav_up") && v) { adapter_clear_range(s); tb_navigate(e, 0, -1); s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "nav_down") && v) { adapter_clear_range(s); tb_navigate(e, 0, 1); s->changed |= CHANGED_ALL; }
    else if (!strcmp(key, "nav_left") && v) {
        adapter_clear_range(s);
        if (s->mpc_snap.connected) native_select_visible_col(s, s->native_sel_col - 1, 1);
        else { if (p->selected_track > 0) adapter_reset_selection(s); tb_navigate(e, -1, 0); s->changed |= CHANGED_ALL; }
    }
    else if (!strcmp(key, "nav_right") && v) {
        adapter_clear_range(s);
        if (s->mpc_snap.connected) native_select_visible_col(s, s->native_sel_col + 1, 1);
        else { if (p->selected_track < TB_TRACKS - 1) adapter_reset_selection(s); tb_navigate(e, 1, 0); s->changed |= CHANGED_ALL; }
    }
    else if (!strcmp(key, "state")) {
        int loaded_midi_mode = 0;
        const char *src = val;
        char *stripped = NULL;
        static const char suffix[] = "|MODE=MIDI";
        size_t vlen = strlen(val), slen = sizeof suffix - 1;
        if (vlen >= slen && !memcmp(val + vlen - slen, suffix, slen)) {
            loaded_midi_mode = 1;
            vlen -= slen;
        }
        int have_nb = 0;
        NativePatternSlot *nb_slots = NULL;
        NbCompactMeta nb_meta;
        memset(&nb_meta, 0, sizeof nb_meta);
        /* Scan for optional "|NB1:<base64>" section before the base TB payload ends. */
        const char *nb_tag = NULL;
        for (size_t i = 0; i + 5 <= vlen; ++i) {
            if (!memcmp(val + i, "|NB1:", 5)) { nb_tag = val + i; break; }
        }
        size_t base_len = vlen;
        if (nb_tag) {
            const char *b64 = nb_tag + 5;
            size_t b64_len = (size_t)((val + vlen) - b64);
            nb_slots = calloc(TB_PATTERNS, sizeof *nb_slots);
            if (!nb_slots || !native_bank_decode(b64, b64_len, nb_slots, &nb_meta)) {
                free(nb_slots);
                return;
            }
            have_nb = 1;
            base_len = (size_t)(nb_tag - val);
        }
        if (base_len != strlen(val)) {
            stripped = malloc(base_len + 1);
            if (!stripped) { free(nb_slots); return; }
            memcpy(stripped, val, base_len);
            stripped[base_len] = '\0';
            src = stripped;
        }
        uint32_t saved_id = 0;
        int wrapped = !strncmp(src, "TBP:", 4);
        if (wrapped && !parse_port_envelope(src, &saved_id)) { free(stripped); free(nb_slots); return; }
        if (tb_load(e, wrapped ? src + 16 : src)) {
            clear_pending_pattern(s);
            s->wrap_have_last_ppq = 0;
            s->wrap_loop_pending = 0;
            s->midi_mode = loaded_midi_mode;
            if (!s->midi_mode) tb_stop(e);
            if (have_nb && nb_meta.restore_active) {
                e->pattern.swing = nb_meta.swing;
                e->pattern.global_key = nb_meta.global_key;
                e->pattern.global_key_initialized = nb_meta.global_key_initialized;
                e->pattern.input_scale = nb_meta.input_scale;
                e->pattern.global_scale = nb_meta.global_scale;
                e->pattern.global_root = nb_meta.global_root;
                e->pattern.global_origin = nb_meta.global_origin;
                for (int sl = 0; sl < TB_PATTERNS; ++sl) {
                    TbPattern *pp = (sl == e->active_slot) ? &e->pattern : &e->slots[sl];
                    for (int t = 0; t < TB_TRACKS; ++t) {
                        pp->track[t].scale = nb_meta.scale[sl][t];
                        pp->track[t].root = nb_meta.root[sl][t];
                    }
                }
                e->slot_used = (uint8_t)(nb_meta.slot_used | (1u << nb_meta.active_slot));
                if (nb_meta.active_slot != e->active_slot) {
                    e->slots[e->active_slot] = e->pattern;
                    e->active_slot = (uint8_t)nb_meta.active_slot;
                    e->pattern = e->slots[e->active_slot];
                    e->pattern.swing = nb_meta.swing;
                    e->pattern.global_key = nb_meta.global_key;
                    e->pattern.global_key_initialized = nb_meta.global_key_initialized;
                    e->pattern.input_scale = nb_meta.input_scale;
                    e->pattern.global_scale = nb_meta.global_scale;
                    e->pattern.global_root = nb_meta.global_root;
                    e->pattern.global_origin = nb_meta.global_origin;
                    for (int t = 0; t < TB_TRACKS; ++t) {
                        e->pattern.track[t].scale = nb_meta.scale[e->active_slot][t];
                        e->pattern.track[t].root = nb_meta.root[e->active_slot][t];
                    }
                }
            }
            adapter_reset_selection(s);
            audition_off(s);
            if (wrapped && !assign_port_identity(s, saved_id)) s->port_conflict = 1;
            if (have_nb) {
                memcpy(s->native_slots, nb_slots, sizeof s->native_slots);
                s->native_bank_restored = 1;
                s->native_skip_capture = 1;
                s->native_saved_slot = e->active_slot;
                native_clear_switch_guard(s);
                if (s->mpc_snap.connected) {
                    s->native_bank_valid = 1;
                    s->native_bank_epoch = s->mpc_snap.epoch;
                    snprintf(s->native_bank_project, sizeof s->native_bank_project, "%s", s->mpc_snap.project_name);
                } else {
                    s->native_bank_valid = 0;
                }
            } else {
                memset(s->native_slots, 0, sizeof s->native_slots);
                s->native_bank_restored = 0;
                s->native_skip_capture = 0;
                native_clear_switch_guard(s);
                s->native_saved_slot = -1;
                if (s->mpc_snap.connected) native_capture_slot(s, e->active_slot);
            }
            (void)sync_mpc_ext(s);
            s->changed |= CHANGED_ALL;
            if (s->ext_ui_hooks && s->ext_ui_hooks->on_load_state) {
                TbAdapterCtx ctx = adapter_ctx(s);
                s->ext_ui_hooks->on_load_state(s->ext_ui, &ctx);
            }
        }
        free(stripped);
        free(nb_slots);
    }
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
    if (s->mpc_snap.connected) {
        int li = native_lane_idx_at_screen(s, track);
        if (on) {
            if (li < 0) return snprintf(buf, n, "0");
            int selected = (s->col_scroll + track) == s->native_sel_col &&
                mask_bit(adapter_selected_mask(s), row);
            return snprintf(buf, n, "%d", selected);
        }
        if (li < 0) { if (n > 0) buf[0] = '\0'; return 0; }
        const TbMpcLane *ml = &s->mpc_snap.lane[li];
        const TbMpcCell *mc = &ml->step[row];
        const char *cursor = (row == s->mpc_play_row[li]) ? ">" : " ";
        if (row >= ml->length && mc->count == 0) return snprintf(buf, n, "%s ·  ...", cursor);
        if (mc->count > 1) {
            char chord[32];
            format_chord(mc, chord, sizeof chord);
            if (mc->overflow > 0) return snprintf(buf, n, "%s%s +%u!", cursor, chord, (unsigned)mc->overflow);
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
            char gate[16], prob[8];
            if (mc->count > 0) {
                format_gate_cell(mc->voice[0].gate, gate, sizeof gate);
                snprintf(prob, sizeof prob, "P%u", mc->voice[0].prob);
            } else {
                snprintf(gate, sizeof gate, "G--");
                snprintf(prob, sizeof prob, "P--");
            }
            if (mc->overflow > 0) return snprintf(buf, n, "%s%-3s %s %s +%u!", cursor, name, velocity, gate, (unsigned)mc->overflow);
            return snprintf(buf, n, "%s%-3s %s %s %s", cursor, name, velocity, gate, prob);
        }
        char flags[6];
        int used = 0;
        if (mc->count > 0 && mc->voice[0].timing_set && mc->voice[0].timing)
            flags[used++] = mc->voice[0].timing < 0 ? '-' : '+';
        if (mc->count > 0 && mc->voice[0].prob < 100) flags[used++] = 'P';
        if (mc->overflow > 0) flags[used++] = '!';
        flags[used] = '\0';
        return snprintf(buf, n, "%s%-3s %s%s%s", cursor, name, velocity, used ? "  " : "", flags);
    }
    if (on) {
        int selected = track == p->selected_track &&
            mask_bit(adapter_selected_mask(s), row);
        return snprintf(buf, n, "%d", selected);
    }
    TbStep *v = &p->track[track].step[row]; char name[16], velocity[8];
    note_name(tb_pattern_step_pitch(p, track, v), name, sizeof name);
    if (v->note >= 0 && v->velocity) snprintf(velocity, sizeof velocity, "%03d", v->velocity);
    else snprintf(velocity, sizeof velocity, "...");
    if (wide) {
        char gate[16], hits[8];
        if (v->gate) format_gate_cell(tb_gate_code_to_pct(v->gate), gate, sizeof gate);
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
    if (s->mpc_snap.connected) {
        int li = native_lane_idx_at_screen(s, track);
        if (on) return snprintf(buf, n, "%d", li >= 0 && (s->col_scroll + track) == s->native_sel_col);
        if (li < 0) { if (n > 0) buf[0] = '\0'; return 0; }
        const TbMpcLane *ml = &s->mpc_snap.lane[li];
        int source = 0, target = 0;
        if (s->ext_ui_hooks && s->ext_ui_hooks->header_badges) {
            TbAdapterCtx ctx = adapter_ctx(s);
            s->ext_ui_hooks->header_badges(s->ext_ui, &ctx, li, &source, &target);
        }
        const char *tag = mpc_type_tag(ml->track_type);
        if (ml->overflow > 0) {
            return snprintf(buf, n, "%.7s %s !", ml->track_name, tag);
        }
        return snprintf(buf, n, "%.8s %s%s%s%s", ml->track_name, tag,
                        source || target ? " " : "",
                        source ? "S" : "", target ? "T" : "");
    }
    if (on) return snprintf(buf, n, "%d", track == p->selected_track);
    int source = 0, target = 0;
    if (s->ext_ui_hooks && s->ext_ui_hooks->header_badges) {
        TbAdapterCtx ctx = adapter_ctx(s);
        s->ext_ui_hooks->header_badges(s->ext_ui, &ctx, track, &source, &target);
    }
    TbTrack *tr = &p->track[track];
    if (tr->muted) return snprintf(buf, n, "%d:%02d M", track + 1, tr->length);
    return snprintf(buf, n, "%d:%02d%s%s%s%s", track + 1, tr->length, tr->destination ? " H" : "",
                    source || target ? " " : "", source ? "S" : "", target ? "T" : "");
}

static int get_param(void *inst, const char *key, char *buf, int n) {
    Adapter *s = inst;
    if (!s || !key || !buf || n < 2) return 0;
    /* Saving uses the bank last accepted by sync_mpc_ext and local edits. */
    if (strcmp(key, "state")) (void)sync_mpc_ext(s);
    if (s->ext_ui_hooks && s->ext_ui_hooks->get_param) {
        TbAdapterCtx ctx = adapter_ctx(s);
        int r = s->ext_ui_hooks->get_param(s->ext_ui, &ctx, key, buf, n);
        if (r >= 0) return r;
    }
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
    if (s->mpc_snap.connected) {
        int sel_li = native_selected_lane_idx(s);
        const TbMpcLane *ml = sel_li >= 0 ? &s->mpc_snap.lane[sel_li] : NULL;
        if (ml) {
            const TbMpcCell *mc = &ml->step[p->selected_step];
            const TbMpcVoice *v0 = mc->count > 0 ? &mc->voice[0] : NULL;
            if (!strcmp(key, "pitch")) return snprintf(buf, n, "%d", v0 ? v0->note : 60);
            if (!strcmp(key, "pitch_display")) {
                if (!v0) return snprintf(buf, n, "---");
                if (mc->count > 1) {
                    char chord[32];
                    format_chord(mc, chord, sizeof chord);
                    if (mc->overflow > 0) return snprintf(buf, n, "%s +%u!", chord, (unsigned)mc->overflow);
                    return snprintf(buf, n, "%s", chord);
                }
                char nm[16];
                note_name(v0->note, nm, sizeof nm);
                return snprintf(buf, n, "%s", nm);
            }
            if (!strcmp(key, "velocity")) return snprintf(buf, n, "%d", v0 ? v0->velocity : 100);
            if (!strcmp(key, "velocity_display")) return v0 ? snprintf(buf, n, "%u", v0->velocity) : snprintf(buf, n, "---");
            if (!strcmp(key, "gate")) return snprintf(buf, n, "%d", v0 ? tb_gate_pct_to_code(v0->gate) : 100);
            if (!strcmp(key, "gate_display")) return v0 ? format_gate_pct(v0->gate, buf, n) : snprintf(buf, n, "---");
            if (!strcmp(key, "timing")) return snprintf(buf, n, "%d", v0 ? v0->timing : 0);
            if (!strcmp(key, "timing_display")) {
                if (!v0) return snprintf(buf, n, "---");
                if (!v0->timing_set) return snprintf(buf, n, "0%%");
                return snprintf(buf, n, "%+d%% (%+dt)", v0->timing, v0->tick_off);
            }
            if (!strcmp(key, "length")) return snprintf(buf, n, "%u", ml->length);
            if (!strcmp(key, "destination_display")) {
                return snprintf(buf, n, "%.14s [%s]", ml->track_name, mpc_type_tag(ml->track_type));
            }
        }
    }
    if (!strcmp(key, "pitch")) return snprintf(buf, n, "%d", step->note >= 0 ? tb_pattern_step_pitch(p, p->selected_track, step) : 60);
    if (!strcmp(key, "ui_mode")) return snprintf(buf, n, "%d", s->ui_mode);
    if (!strcmp(key, "select_mode")) return snprintf(buf, n, "%d", s->select_mode);
    if (!strcmp(key, "bridge_mode")) return snprintf(buf, n, "%d", s->midi_mode);
    if (!strcmp(key, "track_page")) return snprintf(buf, n, "%d", s->track_page);
    if (!strcmp(key, "screen_mode")) return snprintf(buf, n, "%d", s->ui_mode == 2 ? 2 + s->track_page : s->ui_mode);
    if (!strcmp(key, "bridge_missing")) {
        update_bridge_banner(s);
        return snprintf(buf, n, "%d", s->bridge_missing);
    }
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
    if (!strcmp(key, "eu_layer")) return snprintf(buf, n, "%d", s->eu_layer[p->selected_track]);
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
    if (!strcmp(key, "gate_display")) {
        char gbuf[16];
        int code = step->gate ? step->gate : tr->default_gate;
        format_gate_pct(tb_gate_code_to_pct(code), gbuf, sizeof gbuf);
        return step->gate ? snprintf(buf, n, "%s", gbuf) : snprintf(buf, n, "DEF %s", gbuf);
    }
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
    if (!strcmp(key, "period_display")) {
        if (s->mpc_snap.connected) return snprintf(buf, n, "MIDI ONLY");
        return step->period ? snprintf(buf, n, "%d cycles", step->period) : snprintf(buf, n, "ALL");
    }
    if (!strcmp(key, "offset")) return snprintf(buf, n, "%d", step->offset);
    if (!strcmp(key, "offset_display")) {
        if (s->mpc_snap.connected) return snprintf(buf, n, "MIDI ONLY");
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
    if (!strcmp(key, "default_gate_display")) return format_gate_pct(tb_gate_code_to_pct(tr->default_gate), buf, n);
    if (!strcmp(key, "bend_range")) return snprintf(buf, n, "%d", tr->bend_range);
    if (!strcmp(key, "page")) return snprintf(buf, n, "%d", p->page);
    if (!strcmp(key, "page_display")) return snprintf(buf, n, "%02d-%02d", p->page * TB_PAGE_ROWS + 1, (p->page + 1) * TB_PAGE_ROWS);
    if (!strcmp(key, "follow")) return snprintf(buf, n, "%d", p->follow);
    if (!strcmp(key, "view")) return snprintf(buf, n, "%d", s->view_mode);
    if (!strcmp(key, "group")) {
        if (s->mpc_snap.connected)
            return snprintf(buf, n, "%d", s->col_scroll / TB_TRACKS);
        return snprintf(buf, n, "%d", p->selected_track / 4);
    }
    if (!strcmp(key, "group_display")) {
        if (s->mpc_snap.connected) {
            if (s->visible_count == 0) return snprintf(buf, n, "---");
            int end_col = s->col_scroll + TB_TRACKS;
            if (end_col > (int)s->visible_count) end_col = (int)s->visible_count;
            return snprintf(buf, n, "%d-%d", s->col_scroll + 1, end_col);
        }
        return snprintf(buf, n, "%s", p->selected_track < 4 ? "1-4" : "5-8");
    }
    if (!strcmp(key, "pattern"))
        return snprintf(buf, n, "%d", (s->pending_pattern >= 0 ? s->pending_pattern : s->engine.active_slot) + 1);
    if (!strcmp(key, "pattern_display")) {
        if (s->pending_pattern >= 0)
            return snprintf(buf, n, "%d > %d", s->engine.active_slot + 1, s->pending_pattern + 1);
        return snprintf(buf, n, "%d / %d", s->engine.active_slot + 1, TB_PATTERNS);
    }
    if (!strcmp(key, "track_select")) return snprintf(buf, n, "%d", p->selected_track + 1);
    if (!strcmp(key, "audition")) return snprintf(buf, n, "%d", p->audition);
    if (!strcmp(key, "selected")) {
        if (s->mpc_snap.connected) {
            int sel_li = native_selected_lane_idx(s);
            const TbMpcLane *sel = sel_li >= 0 ? &s->mpc_snap.lane[sel_li] : NULL;
            if (sel) {
                if (s->range_active && s->range_track == p->selected_track && s->range_slot == s->engine.active_slot) {
                    if (!s->range_is_span) return snprintf(buf, n, "%.8s  %d STEPS", sel->track_name, mask_count(s->sel_mask));
                    int lo = s->range_anchor < p->selected_step ? s->range_anchor : p->selected_step;
                    int hi = s->range_anchor > p->selected_step ? s->range_anchor : p->selected_step;
                    return snprintf(buf, n, "%.8s  ROWS %02d-%02d", sel->track_name, lo + 1, hi + 1);
                }
                return snprintf(buf, n, "%.8s  ROW %02d", sel->track_name, p->selected_step + 1);
            }
        }
        if (s->range_active && s->range_track == p->selected_track && s->range_slot == s->engine.active_slot) {
            if (!s->range_is_span) return snprintf(buf, n, "T%d  %d STEPS", p->selected_track + 1, mask_count(s->sel_mask));
            int lo = s->range_anchor < p->selected_step ? s->range_anchor : p->selected_step;
            int hi = s->range_anchor > p->selected_step ? s->range_anchor : p->selected_step;
            return snprintf(buf, n, "T%d  ROWS %02d-%02d", p->selected_track + 1, lo + 1, hi + 1);
        }
        return snprintf(buf, n, "T%d  ROW %02d", p->selected_track + 1, p->selected_step + 1);
    }
    if (!strcmp(key, "port_status")) {
        if (s->clipboard_notice_frames > 0) {
            int step_cnt = mask_count(s->mpc_snap.connected ? s->native_copied_mask : s->copied_mask);
            if (s->clipboard_notice == 1) return snprintf(buf, n, "COPIED %d STEP%s", step_cnt, step_cnt == 1 ? "" : "S");
            if (s->clipboard_notice == 2) return snprintf(buf, n, "PASTED %d STEP%s", step_cnt, step_cnt == 1 ? "" : "S");
            if (s->clipboard_notice == 3) return snprintf(buf, n, "PASTE: OUT OF ROWS");
            if (s->clipboard_notice == 4) return snprintf(buf, n, "COPY A STEP FIRST");
            if (s->clipboard_notice == 5) return snprintf(buf, n, "PATTERN COPIED");
            if (s->clipboard_notice == 6) return snprintf(buf, n, "PATTERN PASTED");
            if (s->clipboard_notice == 7) return snprintf(buf, n, "COPY A PATTERN FIRST");
            if (s->clipboard_notice == 8) return snprintf(buf, n, "EUCLID: %d FULL SKIPPED", s->eu_skips);
            if (s->clipboard_notice == 9) return snprintf(buf, n, "NATIVE EDIT UNSAFE - CHECK CLIP");
            if (s->clipboard_notice == 10) return snprintf(buf, n, "MPC UNDO/EXT - SLOT KEPT");
            if (s->clipboard_notice == 11) return snprintf(buf, n, "USE MPC UNDO IN NATIVE MODE");
        }
        if (s->mpc_snap.connected) {
            int sel_li = native_selected_lane_idx(s);
            const TbMpcLane *sel = sel_li >= 0 ? &s->mpc_snap.lane[sel_li] : NULL;
            uint32_t ovf = (sel && sel->overflow > 0) ? sel->overflow : s->mpc_snap.total_overflow;
            char ptag[16];
            if (s->pending_pattern >= 0)
                snprintf(ptag, sizeof ptag, "[P%d>P%d]", s->engine.active_slot + 1, s->pending_pattern + 1);
            else
                snprintf(ptag, sizeof ptag, "[P%d]", s->engine.active_slot + 1);
            if (sel) {
                if (sel->view_only) return native_view_only_text(sel->view_only, buf, n);
                const char *tag = mpc_type_tag(sel->track_type);
                if (ovf > 0) {
                    return snprintf(buf, n, "%.10s [%s] %s OVF +%u!",
                                    sel->track_name, tag, ptag, ovf);
                }
                if (s->visible_count > TB_TRACKS) {
                    int end_col = s->col_scroll + TB_TRACKS;
                    if (end_col > (int)s->visible_count) end_col = (int)s->visible_count;
                    return snprintf(buf, n, "%.10s [%s] %s %d-%d/%u",
                                    sel->track_name, tag, ptag,
                                    s->col_scroll + 1, end_col, s->visible_count);
                }
                return snprintf(buf, n, "%.12s [%s] %s",
                                sel->track_name, tag, ptag);
            }
            return snprintf(buf, n, "MPC %s / %u TRK", ptag, s->mpc_snap.lane_count);
        }
        for (int i = 0; i < TB_TRACKS; ++i) if (s->port[i] < 0) return snprintf(buf, n, "MIDI PORT ERROR");
        char name[32]; tb_devices_name(&s->devices, tr->destination, name, sizeof name);
        if (s->port_conflict) return snprintf(buf, n, "TB %08x / ID CHANGED / CH %d", (unsigned)s->port_id, tr->channel + 1);
        if (s->pending_pattern >= 0) {
            if (tr->destination)
                return snprintf(buf, n, "MIDI [P%d>P%d]: %s / CH %d",
                                s->engine.active_slot + 1, s->pending_pattern + 1, name, tr->channel + 1);
            return snprintf(buf, n, "MIDI MODE [P%d>P%d]",
                            s->engine.active_slot + 1, s->pending_pattern + 1);
        }
        if (s->midi_mode) {
            if (tr->destination) return snprintf(buf, n, "MIDI MODE: %s / CH %d", name, tr->channel + 1);
            return snprintf(buf, n, "MIDI MODE");
        }
        if (tr->destination) return snprintf(buf, n, "NO BRIDGE - MIDI: %s / CH %d", name, tr->channel + 1);
        return snprintf(buf, n, "bridge not found - MIDI mode");
    }
    if (!strcmp(key, "state")) {
        if (n <= 16 || snprintf(buf, (size_t)n, "TBP:%08x:%02x:", (unsigned)s->port_id, port_id_check(s->port_id)) != 16) return 0;
        static const char midi_suffix[] = "|MODE=MIDI";
        size_t midi_need = s->midi_mode ? (sizeof midi_suffix - 1) : 0;
        int want_nb = has_extra_native_slots(s);
        int compact_meta = want_nb && midi_engine_patterns_blank(&s->engine);
        size_t saved = 0;
        if (compact_meta) {
            TbEngine *tmp = malloc(sizeof *tmp);
            if (!tmp) return 0;
            *tmp = s->engine;
            tmp->active_slot = 0;
            tmp->slot_used = 1;
            tmp->pattern.swing = 50;
            tmp->pattern.global_key = 0;
            tmp->pattern.global_key_initialized = 0;
            tmp->pattern.global_scale = 0;
            tmp->pattern.global_root = 0;
            tmp->pattern.global_origin = 0;
            tmp->pattern.input_scale = 0;
            for (int t = 0; t < TB_TRACKS; ++t) {
                tmp->pattern.track[t].scale = 0;
                tmp->pattern.track[t].root = 0;
            }
            for (int sl = 0; sl < TB_PATTERNS; ++sl) {
                for (int t = 0; t < TB_TRACKS; ++t) {
                    tmp->slots[sl].track[t].scale = 0;
                    tmp->slots[sl].track[t].root = 0;
                }
            }
            saved = tb_save(tmp, buf + 16, (size_t)n - 16);
            free(tmp);
        } else {
            saved = tb_save(&s->engine, buf + 16, (size_t)n - 16);
        }
        if (!saved) return 0;
        size_t total = saved + 16;
        if (want_nb) {
            size_t avail = (size_t)n > total + midi_need ? (size_t)n - total - midi_need : 0;
            size_t nb_len = native_bank_encode(s, compact_meta, buf + total, avail);
            if (!nb_len) return 0;
            total += nb_len;
        }
        if (s->midi_mode) {
            if (total + sizeof midi_suffix > (size_t)n) return 0;
            memcpy(buf + total, midi_suffix, sizeof midi_suffix);
            total += sizeof midi_suffix - 1;
        }
        return (int)total;
    }
    if (!strcmp(key, "clear") || !strcmp(key, "off") || !strcmp(key, "defaults") ||
        !strcmp(key, "undo") || !strcmp(key, "redo") || !strcmp(key, "copy_step") ||
        !strcmp(key, "paste_step") || !strcmp(key, "copy_track") || !strcmp(key, "paste_track") ||
        !strcmp(key, "copy_pattern") || !strcmp(key, "paste_pattern") ||
        !strcmp(key, "clear_track") || !strcmp(key, "step_down") || !strcmp(key, "step_up") ||
        !strcmp(key, "track_down") || !strcmp(key, "track_up") || !strcmp(key, "nav_up") ||
        !strcmp(key, "nav_down") || !strcmp(key, "nav_left") || !strcmp(key, "nav_right") ||
        !strcmp(key, "popup_close") || !strcmp(key, "eu_generate")) return snprintf(buf, n, "0");
    return 0;
}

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

/* Called ONLY from host effGetParamDisplay (not internal housekeeping polls).
 * Lock-free atomic heartbeat used by the native keyboard focus gate. */
void trackerboy_host_display_poll(void *inst) {
    Adapter *s = inst;
    if (!s) return;
    tb_native_keys_mark_display_poll(&s->native_keys, monotonic_ms());
}

static void native_key_on_command(void *ctx, int remote_cmd) {
    apply_remote_command((Adapter *)ctx, remote_cmd);
}

static void native_key_on_note(void *ctx, int note_on, uint8_t note, uint8_t vel) {
    uint8_t msg[3] = { (uint8_t)(note_on ? 0x90 : 0x80), note, note_on ? vel : 0 };
    midi(ctx, msg, 3);
}

static void drain_native_keys(Adapter *s) {
    static const TbNativeKeySink sink = { native_key_on_command, native_key_on_note };
    uint64_t now = monotonic_ms();
    TbMpcFocus focus;
    const TbMpcFocus *fp = tb_mpc_ext_focus(&s->mpc_ext, &focus) ? &focus : NULL;
    tb_native_keys_drain(&s->native_keys, now, fp, &sink, s);
    /* Keep Shift and Toggle (Ctrl/Cmd) latched while physically held. */
    if (s->native_keys.mapper.shift_sent && now) {
        s->keyboard_shift_until_ms = now + 1000;
    }
    if (s->native_keys.mapper.toggle_sent && now) {
        s->keyboard_toggle_until_ms = now + 1000;
    }
}

static void song_pos(void *inst, double ppq, double bpm, int playing, int frames) {
    Adapter *s = inst;
    int native = sync_mpc_ext(s);
    drain_native_keys(s);
    int is_playing = (playing && ppq >= 0 && bpm > 0 && frames > 0 && isfinite(ppq) && isfinite(bpm)) ? 1 : 0;
    s->mpc_playing = (playing && ppq >= 0) ? 1 : 0;
    s->mpc_ppq = ppq;
    if (!is_playing) {
        s->wrap_have_last_ppq = 0;
        s->wrap_loop_pending = 0;
        if (s->pending_pattern >= 0) apply_pattern_switch(s, s->pending_pattern);
    } else {
        double per_block = frames * bpm / (60.0 * 44100.0);
        double end = ppq + per_block;
        double near = fmax(0.02, 2.0 * per_block);
        int cycle_ok = has_valid_cycle(s);
        int wrapped = 0;

        if (s->wrap_loop_pending) {
            if (!(cycle_ok && ppq >= s->cycle_end - near && ppq < s->cycle_end)) {
                s->wrap_loop_pending = 0;
            }
        }
        if (!s->wrap_loop_pending && cycle_ok) {
            int straddle = (ppq >= s->cycle_start && ppq < s->cycle_end && end >= s->cycle_end);
            int observed = s->wrap_have_last_ppq &&
                           s->wrap_last_ppq >= s->cycle_end - near &&
                           ppq >= s->cycle_start && ppq < s->cycle_start + near &&
                           ppq < s->wrap_last_ppq;
            if (straddle || observed) {
                wrapped = 1;
                if (straddle) s->wrap_loop_pending = 1;
            }
        }
        s->wrap_last_ppq = ppq;
        s->wrap_have_last_ppq = 1;

        if (s->pending_pattern >= 0) {
            int fire = 0;
            if (cycle_ok) {
                s->pending_have_bar = 0;
                if (wrapped) fire = 1;
            } else if (has_valid_bar(s)) {
                if (!s->pending_have_bar) {
                    double blen = current_bar_len(s);
                    double next_bar = s->bar_start + blen;
                    while (next_bar <= ppq + 1e-6) next_bar += blen;
                    s->pending_have_bar = 1;
                    s->pending_bar_start = s->bar_start;
                    s->pending_bar_next = next_bar;
                }
                if (end >= s->pending_bar_next - 1e-6 ||
                    fabs(s->bar_start - s->pending_bar_start) > 1e-6) {
                    fire = 1;
                }
            } else {
                fire = 1;
            }
            if (fire) apply_pattern_switch(s, s->pending_pattern);
        }
    }
    if (native) {
        if (s->engine.running) tb_stop(&s->engine);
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
        if (s->ext_ui_hooks && s->ext_ui_hooks->on_song_pos) {
            TbAdapterCtx ctx = adapter_ctx(s);
            s->ext_ui_hooks->on_song_pos(s->ext_ui, &ctx, ppq, bpm, playing, frames, 1);
        }
        int sel_li = native_selected_lane_idx(s);
        if (p->follow && sel_li >= 0) {
            int pr = s->mpc_play_row[sel_li];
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
    unsigned old_slot = s->engine.active_slot;
    tb_process(&s->engine, &c);
    if (old_slot != s->engine.active_slot) adapter_reset_selection(s);
    if (old_page != s->engine.pattern.page || old_slot != s->engine.active_slot) s->changed |= CHANGED_ALL;
    if (s->ext_ui_hooks && s->ext_ui_hooks->on_song_pos) {
        TbAdapterCtx ctx = adapter_ctx(s);
        s->ext_ui_hooks->on_song_pos(s->ext_ui, &ctx, ppq, bpm, playing, frames, 0);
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
    if (s->ext_ui_hooks && s->ext_ui_hooks->next_changed) {
        return s->ext_ui_hooks->next_changed(s->ext_ui, key, n);
    }
    return 0;
}

static const mpc_engine_t API = { create, destroy, midi, set_param, get_param, render, NULL, song_pos };

const mpc_engine_t *mpc_engine(void) { return &API; }
