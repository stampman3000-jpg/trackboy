#ifndef TRACKERBOY_TRACKER_H
#define TRACKERBOY_TRACKER_H

#include <stddef.h>
#include <stdint.h>
#include "tb_ext.h"

#define TB_TRACKS 8
#define TB_PATTERNS 8
#define TB_STATE_CAP 163840
#define TB_STEPS 128
#define TB_ROLL_MAX_STEPS 64
#define TB_PAGE_ROWS 16
#define TB_HISTORY 16
#define TB_REST (-1)
#define TB_NOTE_OFF (-2)
#define TB_DIVISIONS 7
#define TB_RATES 7
#define TB_SCALE_RYTM 6
#define TB_SCALE_MPC_DRUMS 7
#define TB_MPC_DRUM_BASE 36 /* Bank A Pad A01 MIDI note (36 = C1; 16 pads 36..51) */
#define TB_SCALES 8
#define TB_GATE_MAX_CODE 162  /* 1..100 = 1..100%, 101..162 = 1.5..32.0 steps (0.5-step clicks) */
#define TB_GATE_MAX_PCT  3200 /* 32 steps (7680 ticks at 960 PPQ) */

static inline int tb_gate_code_to_pct(int code) {
    if (code <= 0) return 0;
    if (code <= 100) return code;
    if (code > TB_GATE_MAX_CODE) code = TB_GATE_MAX_CODE;
    return 100 + (code - 100) * 50;
}

static inline int tb_gate_pct_to_code(int pct) {
    if (pct <= 1) return 1;
    if (pct <= 100) return pct;
    if (pct >= TB_GATE_MAX_PCT) return TB_GATE_MAX_CODE;
    int code = 100 + (pct - 100 + 25) / 50;
    return code > TB_GATE_MAX_CODE ? TB_GATE_MAX_CODE : code;
}

struct TbStep {
    int16_t note;       /* MIDI note, TB_REST or TB_NOTE_OFF */
    int16_t bend;       /* -200..200: fraction of the track's configured bend range */
    int8_t timing;      /* -50..50 percent of a step, negative = early */
    uint8_t velocity;   /* 0 = track default, otherwise 1..127 */
    uint8_t gate;       /* 0 = track default, otherwise 1..TB_GATE_MAX_CODE */
    uint8_t bend_set;   /* distinguishes unset from an explicitly centred bend */
    uint8_t timing_set; /* distinguishes unset from explicitly centred timing */
    uint8_t hits;       /* 0 = unset/normal, otherwise total hits, including the first */
    uint8_t rate;       /* 0 = unset/default, otherwise an index in tb_rate_beats() */
    uint8_t period;     /* 0 = unset/always; otherwise 1..16 track wraps */
    uint8_t offset;     /* 1..period when set, 0 when period is unset */
    uint8_t cycles;     /* bit 4 = custom four-cycle mask, bits 0..3 = cycles 1..4 */
    uint8_t roll_length; /* 0 = legacy hit-count retrigger, otherwise duration in track steps */
    uint8_t roll_end_velocity; /* 0 = same as step velocity, otherwise final roll velocity */
    uint8_t key_anchor; /* 0 = global origin, otherwise root at note entry + 1 */
};

struct TbTrack {
    TbStep step[TB_STEPS];
    uint64_t destination; /* 0 = MPC track port, otherwise stable hardware identity */
    uint8_t channel, muted, length, division;
    uint8_t default_velocity, default_gate, bend_range, scale, root;
    uint8_t velocity_mode, velocity_scale, velocity_fixed;
};

typedef struct {
    TbTrack track[TB_TRACKS];
    uint8_t selected_track, selected_step, page, follow, audition, advance, swing;
    uint8_t global_key, global_scale, global_root, global_key_initialized, global_origin, input_scale;
} TbPattern;

/* Offsets are preserved for integrations that can schedule them. The MPC
 * direct ALSA adapter sends at block start, in callback order. */
typedef int (*TbSend)(void *context, int port, uint8_t status, uint8_t a,
                      uint8_t b, int sample_offset);

struct TbClock {
    double ppq, bpm, sample_rate;
    double cycle_start, cycle_end;
    int frames, playing, valid, cycle_valid;
    double bar_start;
    int bar_valid, time_sig_numerator, time_sig_denominator;
};

typedef struct {
    int note, channel, bent;
    uint64_t destination;
    int track_channel;
    uint64_t track_destination;
    double end;
} TbVoice;

struct TbGroup {
    double start, end, spacing;
    int active, note, velocity, end_velocity, bend, gate, count, next, spans_rests;
    double step_beat;
    uint8_t step_row;
    uint8_t route_channel;
    uint64_t route_destination;
};

struct TbEngine {
    TbPattern pattern;
    TbPattern slots[TB_PATTERNS];
    uint8_t active_slot, slot_used;
    TbVoice voice[TB_TRACKS];
    TbGroup group[TB_TRACKS];
    TbPattern undo[TB_HISTORY], redo[TB_HISTORY];
    TbStep copied_step;
    TbStep copied_range[TB_STEPS];
    TbTrack copied_track;
    TbPattern copied_pattern;
    TbSend send;
    void *send_context;
    double sent_to, loop_offset, last_ppq;
    int running, high_water_valid, loop_pending, suspended, have_last_ppq;
    int play_row[TB_TRACKS];
    unsigned undo_head, undo_count, redo_head, redo_count;
    int have_step, have_track, have_pattern, copied_range_count;
    const TbExtHooks *ext_hooks;
    void *ext;
};

typedef struct { int64_t tick, len; int velocity; } TbRollHit; /* 960 PPQ ticks */

double tb_division_beats(int division);
const char *tb_division_name(int division);
double tb_rate_beats(int rate);
const char *tb_rate_name(int rate);
const char *tb_scale_name(int scale);
const char *tb_root_name(int root);
int tb_scale_pitch(const TbTrack *track, int note, int direction);
int tb_pattern_scale_pitch(const TbPattern *pattern, int track, int note, int direction);
int tb_pattern_input_pitch(const TbPattern *pattern, int track, int note);
int tb_rytm_wrap(int note);
int tb_mpc_drum_wrap(int note);
int tb_pattern_step_pitch(const TbPattern *pattern, int track, const TbStep *step);
int tb_track_velocity(const TbTrack *track, int velocity);

void tb_init(TbEngine *engine, TbSend send, void *context);
void tb_destroy(TbEngine *engine);
void tb_pattern_init(TbPattern *pattern);
void tb_select(TbEngine *engine, int track, int row);
void tb_enter(TbEngine *engine, int note, int velocity);
void tb_clear(TbEngine *engine);
void tb_note_off_step(TbEngine *engine);
void tb_set_mute(TbEngine *engine, int track, int muted);
void tb_set_channel(TbEngine *engine, int track, int channel);
void tb_set_destination(TbEngine *engine, int track, uint64_t destination);
void tb_set_length(TbEngine *engine, int track, int length);
void tb_set_division(TbEngine *engine, int track, int division);
void tb_set_advance(TbEngine *engine, int advance);
void tb_set_scale(TbEngine *engine, int track, int scale);
void tb_set_root(TbEngine *engine, int track, int root);
void tb_set_global_key(TbEngine *engine, int enabled);
void tb_set_input_scale(TbEngine *engine, int enabled);
void tb_set_swing(TbEngine *engine, int swing);
void tb_select_pattern(TbEngine *engine, int slot);
int tb_cycle_on(const TbStep *step, int cycle);
void tb_set_cycle(TbEngine *engine, int cycle, int enabled);
void tb_set_roll(TbEngine *engine, int length, int rate, int end_velocity);
int tb_euclidean_fill(TbEngine *engine, int track, int pulses, int rotate, int note, int velocity);
int tb_euclidean_layer(TbEngine *engine, int track, int pulses, int rotate, int note, int velocity, int *skipped);
void tb_navigate(TbEngine *engine, int track_delta, int row_delta);
void tb_checkpoint(TbEngine *engine);
int tb_undo(TbEngine *engine);
int tb_redo(TbEngine *engine);
void tb_copy_step(TbEngine *engine);
void tb_paste_step(TbEngine *engine);
int tb_copy_range(TbEngine *engine, int track, int first, int last);
int tb_paste_range(TbEngine *engine, int track, int first);
void tb_copy_track(TbEngine *engine);
void tb_paste_track(TbEngine *engine);
void tb_copy_pattern(TbEngine *engine);
int tb_paste_pattern(TbEngine *engine);
void tb_clear_track(TbEngine *engine);
void tb_transpose(TbEngine *engine, int semitones, int whole_track);
size_t tb_save(const TbEngine *engine, char *out, size_t capacity);
int tb_load(TbEngine *engine, const char *text);
void tb_process(TbEngine *engine, const TbClock *clock);
void tb_stop(TbEngine *engine);
void tb_plan_hits(TbGroup *group, const TbStep *step, double at, double dur, double next_grid,
                  int velocity, int roll_end_velocity);
int tb_group_velocity(const TbGroup *group, int index);
/* Roll / legacy hits of one step as integer 960 PPQ ticks, identical to what tb_process() emits
 * (index 0 is the step's own attack). Used by the native clip writer. */
int tb_step_hits(const TbStep *step, int velocity, int end_velocity, int gate_code, double at,
                 double dur, double next_grid, TbRollHit *out, int cap);

#endif
