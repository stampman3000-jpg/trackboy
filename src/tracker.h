#ifndef TRACKERBOY_TRACKER_H
#define TRACKERBOY_TRACKER_H

#include <stddef.h>
#include <stdint.h>
#include "relationship_runtime.h"

#define TB_TRACKS 8
#define TB_PATTERNS 8
#define TB_STATE_CAP 65536
#define TB_STEPS 64
#define TB_PAGE_ROWS 16
#define TB_HISTORY 16
#define TB_REST (-1)
#define TB_NOTE_OFF (-2)
#define TB_DIVISIONS 7
#define TB_RATES 7
#define TB_SCALE_RYTM 6
#define TB_SCALE_MPC_DRUMS 7
#define TB_SCALES 8

typedef struct {
    int16_t note;       /* MIDI note, TB_REST or TB_NOTE_OFF */
    int16_t bend;       /* -200..200: fraction of the track's configured bend range */
    int8_t timing;      /* -50..50 percent of a step, negative = early */
    uint8_t velocity;   /* 0 = track default, otherwise 1..127 */
    uint8_t gate;       /* 0 = track default, otherwise 1..200 percent */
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
} TbStep;

typedef struct {
    TbStep step[TB_STEPS];
    uint64_t destination; /* 0 = MPC track port, otherwise stable hardware identity */
    uint8_t channel, muted, length, division;
    uint8_t default_velocity, default_gate, bend_range, scale, root;
    uint8_t velocity_mode, velocity_scale, velocity_fixed;
} TbTrack;

typedef struct {
    TbTrack track[TB_TRACKS];
    uint8_t selected_track, selected_step, page, follow, audition, advance, swing;
    uint8_t global_key, global_scale, global_root, global_key_initialized, global_origin, input_scale;
} TbPattern;

/* Offsets are preserved for integrations that can schedule them. The MPC
 * direct ALSA adapter sends at block start, in callback order. */
typedef int (*TbSend)(void *context, int port, uint8_t status, uint8_t a,
                      uint8_t b, int sample_offset);

typedef struct {
    double ppq, bpm, sample_rate;
    double cycle_start, cycle_end;
    int frames, playing, valid, cycle_valid;
    double bar_start;
    int bar_valid, time_sig_numerator, time_sig_denominator;
} TbClock;

typedef struct {
    int note, channel, bent;
    uint64_t destination;
    int track_channel;
    uint64_t track_destination;
    double end;
} TbVoice;

typedef struct {
    double start, end, spacing;
    int active, note, velocity, end_velocity, bend, gate, count, next, spans_rests;
    double rel_beat;
    uint8_t rel_row;
    uint8_t route_channel;
    uint64_t route_destination;
} TbGroup;

struct TbGrooveWorkspace;

typedef struct {
    TbPattern pattern;
    TbPattern slots[TB_PATTERNS];
    TbRelRuntime relationships; /* global performance rules; independent of patterns */
    TbRelClock rel_clock;
    struct TbGrooveWorkspace *groove;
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
    double rel_beat_length, rel_bar_length, rel_performance_offset;
    int running, high_water_valid, loop_pending, suspended, have_last_ppq, rel_processing;
    int play_row[TB_TRACKS];
    unsigned undo_head, undo_count, redo_head, redo_count;
    int have_step, have_track, have_pattern, copied_range_count;
    /* Persistent launch settings, plus a non-persistent transition in flight. */
    uint8_t launch_mode, launch_bars, launch_seed, launch_target;
    uint8_t morph_state, morph_mode, morph_bars, morph_seed, morph_target, morph_at_start;
    double morph_start, morph_end;
} TbEngine;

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
void tb_launch_pattern(TbEngine *engine, int slot);
void tb_cancel_morph(TbEngine *engine);
int tb_cycle_on(const TbStep *step, int cycle);
void tb_set_cycle(TbEngine *engine, int cycle, int enabled);
void tb_set_roll(TbEngine *engine, int length, int rate, int end_velocity);
int tb_euclidean_fill(TbEngine *engine, int track, int pulses, int rotate, int note, int velocity);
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
int tb_relationship_edit(TbEngine *engine, int rule, const TbRelRule *value);
/* UI snapshot of the running rule's time/count window, independent of attacks. */
int tb_relationship_in_window(const TbEngine *engine, int slot);
void tb_stop(TbEngine *engine);

#endif
