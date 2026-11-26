#include "tracker.h"
#include "relationship_math.h"

#include <math.h>
#include <string.h>

#define EPSILON 1e-10
_Static_assert(TB_REL_TRACKS == TB_TRACKS, "relationship track count mismatch");

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static const double DIV_BEATS[TB_DIVISIONS] = {1.0, 0.5, 1.0/3.0, 0.25, 1.0/6.0, 0.125, 1.0/12.0};
static const char *DIV_NAMES[TB_DIVISIONS] = {"1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/32T"};
static const double RATE_BEATS[TB_RATES] = {0.125, 0.25, 0.125, 0.0625, 0.03125, 1.0/6.0, 1.0/12.0};
static const char *RATE_NAMES[TB_RATES] = {"DEF 1/32", "1/16", "1/32", "1/64", "1/128", "1/16T", "1/32T"};
/* Bits are semitones above the chosen root. Rytm is the separate E-1..D#0
 * trigger range in MPC note names (MIDI 16..27), and MPC Drums is Drum Program
 * Bank A Pads A01..A16 (MIDI 36..51, C1..D#2), both irrespective of root. */
static const char *SCALE_NAMES[TB_SCALES] = {
    "CHROMATIC", "MAJOR", "NAT MINOR", "DORIAN", "PENT MAJOR", "PENT MINOR", "RYTM", "MPC DRUMS"
};
static const unsigned SCALE_BITS[TB_SCALES] = {0xfff, 0xab5, 0x5ad, 0x6ad, 0x295, 0x4a9, 0xfff, 0xfff};
static const char *ROOT_NAMES[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
double tb_division_beats(int d) { return DIV_BEATS[clamp(d, 0, TB_DIVISIONS - 1)]; }
const char *tb_division_name(int d) { return DIV_NAMES[clamp(d, 0, TB_DIVISIONS - 1)]; }
double tb_rate_beats(int r) { return RATE_BEATS[clamp(r, 0, TB_RATES - 1)]; }
const char *tb_rate_name(int r) { return RATE_NAMES[clamp(r, 0, TB_RATES - 1)]; }
const char *tb_scale_name(int scale) { return SCALE_NAMES[clamp(scale, 0, TB_SCALES - 1)]; }
const char *tb_root_name(int root) { return ROOT_NAMES[clamp(root, 0, 11)]; }

static int scale_pitch(int scale, int root, int note, int direction) {
    note = clamp(note, 0, 127);
    scale = clamp(scale, 0, TB_SCALES - 1);
    if (scale == TB_SCALE_RYTM) return clamp(note, 16, 27);
    if (scale == TB_SCALE_MPC_DRUMS) return clamp(note, 36, 51);
    unsigned mask = SCALE_BITS[scale];
    root = clamp(root, 0, 11);
    if (mask & (1u << ((note - root + 120) % 12))) return note;
    int step = direction < 0 ? -1 : 1;
    for (int n = note + step; n >= 0 && n <= 127; n += step)
        if (mask & (1u << ((n - root + 120) % 12))) return n;
    for (int n = note - step; n >= 0 && n <= 127; n -= step)
        if (mask & (1u << ((n - root + 120) % 12))) return n;
    return note;
}

int tb_scale_pitch(const TbTrack *tr, int note, int direction) {
    return scale_pitch(tr->scale, tr->root, note, direction);
}

int tb_pattern_scale_pitch(const TbPattern *p, int track, int note, int direction) {
    const TbTrack *tr = &p->track[clamp(track, 0, TB_TRACKS - 1)];
    return scale_pitch(p->global_key ? p->global_scale : tr->scale,
                       p->global_key ? p->global_root : tr->root, note, direction);
}

int tb_rytm_wrap(int note) {
    int offset=(note%12-4)%12;
    return 16+(offset<0 ? offset+12 : offset);
}

int tb_mpc_drum_wrap(int note) {
    int offset = (note - 36) % 16;
    return 36 + (offset < 0 ? offset + 16 : offset);
}

int tb_pattern_input_pitch(const TbPattern *p, int track, int note) {
    note = clamp(note, 0, 127);
    if (!p->input_scale) return note;
    const TbTrack *tr = &p->track[clamp(track, 0, TB_TRACKS - 1)];
    int scale = p->global_key ? p->global_scale : tr->scale;
    if (scale == TB_SCALE_RYTM) return tb_rytm_wrap(note);
    if (scale == TB_SCALE_MPC_DRUMS) return tb_mpc_drum_wrap(note);
    return tb_pattern_scale_pitch(p, track, note, -1);
}

int tb_pattern_step_pitch(const TbPattern *p, int track, const TbStep *step) {
    int note = step->note;
    if (note < 0 || !p->input_scale) return note;
    const TbTrack *tr = &p->track[clamp(track, 0, TB_TRACKS - 1)];
    int scale = p->global_key ? p->global_scale : tr->scale;
    int root = p->global_key ? p->global_root : tr->root;
    if (scale == 0) return note; /* Chromatic always restores the source note. */
    if (scale == TB_SCALE_RYTM || scale == TB_SCALE_MPC_DRUMS) return tb_pattern_input_pitch(p, track, note);
    if (p->global_key && p->global_key_initialized) {
        int anchor = step->key_anchor ? step->key_anchor - 1 : p->global_origin;
        int shift = (root - anchor + 12) % 12;
        if (shift > 6) shift -= 12; /* keep the result in the nearest octave */
        note = clamp(note + shift, 0, 127);
    }
    return scale_pitch(scale, root, note, -1);
}

static int emit(TbEngine *e, int port, int status, int a, int b, int frame) {
    return e->send && e->send(e->send_context, port, (uint8_t)status,
                              (uint8_t)a, (uint8_t)b, frame);
}

/* Unsuccessful offs and bend resets stay pending. Never replace a held note
 * until its off succeeds; the nonblocking device adapter retries next block. */
static int release(TbEngine *e, int t, int frame) {
    TbVoice *v = &e->voice[t];
    if (v->note >= 0) {
        if (!emit(e, t, 0x80 | v->channel, v->note, 0, frame)) return 0;
        v->note = -1;
    }
    if (v->bent) {
        if (!emit(e, t, 0xe0 | v->channel, 0, 64, frame)) return 0;
        v->bent = 0;
    }
    return 1;
}

static void release_all(TbEngine *e, int frame) {
    for (int t = 0; t < TB_TRACKS; ++t) (void)release(e, t, frame);
}

static void cancel_groups(TbEngine *e) {
    for (int t = 0; t < TB_TRACKS; ++t) e->group[t].active = 0;
}

static void reset_groove(TbEngine *e) {
    if (!e->groove) return;
    for (int t = 0; t < TB_TRACKS; ++t) {
        TbGrooveTrack *track = &e->groove->track[t];
        track->end = 0;
        track->has_timed = 0;
        track->count = track->delayed_count = 0;
    }
    tb_rel_ledger_reset(&e->groove->committed);
    e->groove->in_use = 0;
}

static void fresh_step(TbStep *s) {
    memset(s, 0, sizeof *s);
    s->note = TB_REST;
}

int tb_track_velocity(const TbTrack *track, int velocity) {
    velocity = clamp(velocity, 1, 127);
    if (!track) return velocity;
    if (track->velocity_mode == 1) velocity = (velocity * track->velocity_scale + 50) / 100;
    else if (track->velocity_mode == 2) velocity = track->velocity_fixed;
    return clamp(velocity, 1, 127);
}

static void history_push(TbPattern *items, unsigned *head, unsigned *count, const TbPattern *value) {
    items[*head] = *value;
    *head = (*head + 1) % TB_HISTORY;
    if (*count < TB_HISTORY) ++*count;
}

void tb_checkpoint(TbEngine *e) {
    history_push(e->undo, &e->undo_head, &e->undo_count, &e->pattern);
    e->redo_head = e->redo_count = 0;
}

int tb_undo(TbEngine *e) {
    if (!e->undo_count) return 0;
    history_push(e->redo, &e->redo_head, &e->redo_count, &e->pattern);
    e->undo_head = (e->undo_head + TB_HISTORY - 1) % TB_HISTORY;
    --e->undo_count;
    release_all(e, 0); cancel_groups(e);
    e->pattern = e->undo[e->undo_head];
    return 1;
}

int tb_redo(TbEngine *e) {
    if (!e->redo_count) return 0;
    history_push(e->undo, &e->undo_head, &e->undo_count, &e->pattern);
    e->redo_head = (e->redo_head + TB_HISTORY - 1) % TB_HISTORY;
    --e->redo_count;
    release_all(e, 0); cancel_groups(e);
    e->pattern = e->redo[e->redo_head];
    return 1;
}

void tb_pattern_init(TbPattern *pattern) {
    memset(pattern, 0, sizeof *pattern);
    pattern->swing = 50;
    for (int t = 0; t < TB_TRACKS; ++t) {
        TbTrack *tr = &pattern->track[t];
        tr->channel = (uint8_t)t; tr->length = 16; tr->division = 3;
        tr->default_velocity = 100; tr->default_gate = 80; tr->bend_range = 2;
        tr->velocity_scale = 100; tr->velocity_fixed = 100;
        for (int s = 0; s < TB_STEPS; ++s) fresh_step(&tr->step[s]);
    }
}

void tb_init(TbEngine *e, TbSend send, void *context) {
    memset(e, 0, sizeof *e);
    e->send = send; e->send_context = context;
    tb_rel_runtime_init(&e->relationships, NULL);
    tb_pattern_init(&e->pattern);
    e->rel_beat_length = 1; e->rel_bar_length = 4;
    for (int t = 0; t < TB_TRACKS; ++t) { e->voice[t].note = -1; e->play_row[t] = -1; }
    for (int i = 0; i < TB_PATTERNS; ++i) e->slots[i] = e->pattern;
    e->slot_used = 1;
    e->launch_seed = 1;
    e->launch_target = 1;
}

void tb_select(TbEngine *e, int track, int row) {
    e->pattern.selected_track = (uint8_t)clamp(track, 0, TB_TRACKS - 1);
    e->pattern.selected_step = (uint8_t)clamp(row, 0, TB_STEPS - 1);
    e->pattern.page = (uint8_t)(e->pattern.selected_step / TB_PAGE_ROWS);
}

void tb_enter(TbEngine *e, int note, int velocity) {
    TbPattern *p = &e->pattern;
    TbTrack *tr = &p->track[p->selected_track];
    tb_checkpoint(e);
    TbStep *s = &tr->step[p->selected_step];
    s->note = (int16_t)clamp(note, 0, 127);
    s->velocity = (uint8_t)clamp(velocity, 1, 127);
    s->key_anchor = p->global_key ? (uint8_t)(p->global_root + 1) : 0;
    if (p->advance) {
        p->selected_step = (uint8_t)((p->selected_step + p->advance) % tr->length);
        p->page = (uint8_t)(p->selected_step / TB_PAGE_ROWS);
    }
}

void tb_clear(TbEngine *e) {
    TbPattern *p = &e->pattern;
    TbStep *s = &p->track[p->selected_track].step[p->selected_step];
    TbStep empty; fresh_step(&empty);
    if (!memcmp(s, &empty, sizeof empty)) return;
    tb_checkpoint(e); *s = empty;
}

void tb_note_off_step(TbEngine *e) {
    TbPattern *p = &e->pattern;
    TbStep *s = &p->track[p->selected_track].step[p->selected_step];
    if (s->note == TB_NOTE_OFF) return;
    tb_checkpoint(e); fresh_step(s); s->note = TB_NOTE_OFF;
}

void tb_set_mute(TbEngine *e, int track, int muted) {
    track = clamp(track, 0, TB_TRACKS - 1); muted = muted != 0;
    if (e->pattern.track[track].muted == muted) return;
    tb_checkpoint(e); e->pattern.track[track].muted = (uint8_t)muted;
    if (muted) { e->group[track].active = 0; (void)release(e, track, 0); }
}

void tb_set_channel(TbEngine *e, int track, int channel) {
    track = clamp(track, 0, TB_TRACKS - 1); channel = clamp(channel, 0, 15);
    if (e->pattern.track[track].channel == channel) return;
    tb_checkpoint(e); e->group[track].active = 0; (void)release(e, track, 0);
    e->pattern.track[track].channel = (uint8_t)channel;
}

void tb_set_destination(TbEngine *e, int track, uint64_t destination) {
    track = clamp(track, 0, TB_TRACKS - 1);
    if (e->pattern.track[track].destination == destination) return;
    tb_checkpoint(e); e->group[track].active = 0; (void)release(e, track, 0);
    e->pattern.track[track].destination = destination;
}

void tb_set_length(TbEngine *e, int track, int length) {
    track = clamp(track, 0, TB_TRACKS - 1); length = clamp(length, 1, TB_STEPS);
    if (e->pattern.track[track].length == length) return;
    tb_checkpoint(e); e->group[track].active = 0; (void)release(e, track, 0);
    e->pattern.track[track].length = (uint8_t)length;
}

void tb_set_division(TbEngine *e, int track, int division) {
    track = clamp(track, 0, TB_TRACKS - 1); division = clamp(division, 0, TB_DIVISIONS - 1);
    if (e->pattern.track[track].division == division) return;
    tb_checkpoint(e); e->group[track].active = 0; (void)release(e, track, 0);
    e->pattern.track[track].division = (uint8_t)division;
}

void tb_set_advance(TbEngine *e, int advance) {
    advance = clamp(advance, 0, 16);
    if (e->pattern.advance == advance) return;
    tb_checkpoint(e); e->pattern.advance = (uint8_t)advance;
}

void tb_set_scale(TbEngine *e, int track, int scale) {
    track = clamp(track, 0, TB_TRACKS - 1); scale = clamp(scale, 0, TB_SCALES - 1);
    uint8_t *value = e->pattern.global_key ? &e->pattern.global_scale : &e->pattern.track[track].scale;
    if (*value == scale) return;
    tb_checkpoint(e); *value = (uint8_t)scale;
}

void tb_set_root(TbEngine *e, int track, int root) {
    track = clamp(track, 0, TB_TRACKS - 1); root = clamp(root, 0, 11);
    uint8_t *value = e->pattern.global_key ? &e->pattern.global_root : &e->pattern.track[track].root;
    if (*value == root) return;
    tb_checkpoint(e); *value = (uint8_t)root;
}

void tb_set_global_key(TbEngine *e, int enabled) {
    TbPattern *p = &e->pattern; enabled = enabled != 0;
    if (p->global_key == enabled) return;
    tb_checkpoint(e);
    if (enabled && !p->global_key_initialized) {
        const TbTrack *tr = &p->track[p->selected_track];
        p->global_scale = tr->scale; p->global_root = tr->root;
        p->global_origin = tr->root;
        p->global_key_initialized = 1;
        p->input_scale = 1; /* a shared key should affect the pattern by default */
    }
    p->global_key = (uint8_t)enabled;
}

void tb_set_input_scale(TbEngine *e, int enabled) {
    enabled = enabled != 0;
    if (e->pattern.input_scale == enabled) return;
    tb_checkpoint(e); e->pattern.input_scale = (uint8_t)enabled;
}

void tb_set_swing(TbEngine *e, int swing) {
    swing = clamp(swing, 50, 75);
    if (e->pattern.swing == swing) return;
    tb_checkpoint(e); e->pattern.swing = (uint8_t)swing;
}

static int select_pattern(TbEngine *e, int slot, int preserve_clock, int frame) {
    slot = clamp(slot, 0, TB_PATTERNS - 1);
    if (slot == e->active_slot) return 1;
    uint8_t advance = e->pattern.advance, follow = e->pattern.follow, audition = e->pattern.audition,
            swing = e->pattern.swing, global_key = e->pattern.global_key,
            global_scale = e->pattern.global_scale, global_root = e->pattern.global_root,
            global_key_initialized = e->pattern.global_key_initialized, global_origin = e->pattern.global_origin,
            input_scale = e->pattern.input_scale;
    if (preserve_clock) {
        int released = 1;
        cancel_groups(e);
        for (int t = 0; t < TB_TRACKS; ++t) if (!release(e, t, frame)) released = 0;
        if (!released) return 0; /* retain original routing until every note is off */
    }
    else tb_stop(e);
    reset_groove(e);
    e->slots[e->active_slot] = e->pattern;
    e->pattern = e->slots[slot];
    e->pattern.advance = advance; e->pattern.follow = follow; e->pattern.audition = audition; e->pattern.swing = swing;
    e->pattern.global_key = global_key; e->pattern.global_scale = global_scale; e->pattern.global_root = global_root;
    e->pattern.global_key_initialized = global_key_initialized;
    e->pattern.global_origin = global_origin;
    e->pattern.input_scale = input_scale;
    e->active_slot = (uint8_t)slot; e->slot_used |= (uint8_t)(1u << slot);
    e->undo_head = e->undo_count = e->redo_head = e->redo_count = 0;
    return 1;
}

void tb_cancel_morph(TbEngine *e) {
    if (!e) return;
    if (e->morph_state == 2) cancel_groups(e);
    e->morph_state = 0;
}

void tb_select_pattern(TbEngine *e, int slot) {
    if (!e) return;
    tb_cancel_morph(e);
    select_pattern(e, slot, 0, 0);
}

void tb_launch_pattern(TbEngine *e, int slot) {
    if (!e) return;
    slot = clamp(slot, 0, TB_PATTERNS - 1);
    tb_cancel_morph(e);
    if (slot == e->active_slot) return;
    if (e->launch_mode == 0 || (e->launch_mode == 1 && !e->running)) {
        select_pattern(e, slot, 0, 0);
        return;
    }
    e->morph_target = (uint8_t)slot;
    e->morph_mode = e->launch_mode;
    e->morph_bars = e->launch_bars;
    e->morph_seed = e->launch_seed;
    e->morph_at_start = !e->running;
    e->morph_state = 1; /* wait for next usable transport snapshot */
}

int tb_cycle_on(const TbStep *s, int cycle) {
    if (!s || cycle < 0 || cycle >= 4) return 0;
    if (!s->period) return 1;
    int within = cycle % s->period;
    if (s->cycles & 0x10) return within < 4 && ((s->cycles >> within) & 1);
    return within + 1 == s->offset;
}

void tb_set_cycle(TbEngine *e, int cycle, int enabled) {
    if (cycle < 0 || cycle >= 4) return;
    TbPattern *p = &e->pattern;
    TbStep *s = &p->track[p->selected_track].step[p->selected_step];
    enabled = enabled != 0;
    if (tb_cycle_on(s, cycle) == enabled) return;
    unsigned mask = 0;
    for (int i = 0; i < 4; ++i) if (tb_cycle_on(s, i)) mask |= 1u << i;
    if (enabled) mask |= 1u << cycle; else mask &= ~(1u << cycle);
    tb_checkpoint(e);
    s->period = 4; s->offset = 1; s->cycles = (uint8_t)(0x10 | mask);
}

void tb_set_roll(TbEngine *e, int length, int rate, int end_velocity) {
    TbPattern *p = &e->pattern;
    TbStep *s = &p->track[p->selected_track].step[p->selected_step];
    length = clamp(length, 0, TB_STEPS);
    rate = length ? clamp(rate, 0, TB_RATES - 1) : 0;
    end_velocity = length ? clamp(end_velocity, 0, 127) : 0;
    if (s->roll_length == length && s->rate == rate &&
        s->roll_end_velocity == end_velocity && !s->hits) return;
    tb_checkpoint(e);
    s->roll_length = (uint8_t)length; s->rate = (uint8_t)rate;
    s->roll_end_velocity = (uint8_t)end_velocity; s->hits = 0;
}

int tb_euclidean_fill(TbEngine *e, int track, int pulses, int rotate, int note, int velocity) {
    track = clamp(track, 0, TB_TRACKS - 1);
    TbTrack *tr = &e->pattern.track[track];
    int length = clamp(tr->length, 1, TB_STEPS);
    pulses = clamp(pulses, 0, length); rotate %= length; if (rotate < 0) rotate += length;
    note = clamp(note, 0, 127); velocity = clamp(velocity, 1, 127);
    int changed = 0;
    for (int i = 0; i < length; ++i) {
        int pos = (i - rotate + length) % length;
        int on = pulses && ((pos * pulses) % length < pulses);
        TbStep *s = &tr->step[i];
        int target = on ? note : TB_REST, v = on ? velocity : 0;
        int anchor = on && e->pattern.global_key ? e->pattern.global_root + 1 : 0;
        if (s->note != target || s->velocity != v || s->key_anchor != anchor) { changed = 1; break; }
    }
    if (!changed) return 0;
    tb_checkpoint(e);
    e->group[track].active = 0; (void)release(e, track, 0);
    for (int i = 0; i < length; ++i) {
        int pos = (i - rotate + length) % length;
        int on = pulses && ((pos * pulses) % length < pulses);
        TbStep *s = &tr->step[i];
        s->note = (int16_t)(on ? note : TB_REST);
        s->velocity = (uint8_t)(on ? velocity : 0);
        s->key_anchor = (uint8_t)(on && e->pattern.global_key ? e->pattern.global_root + 1 : 0);
    }
    return 1;
}

void tb_navigate(TbEngine *e, int track_delta, int row_delta) {
    TbPattern *p = &e->pattern;
    int track = clamp(p->selected_track + track_delta, 0, TB_TRACKS - 1);
    int row = clamp(p->selected_step + row_delta, 0, TB_STEPS - 1);
    tb_select(e, track, row); p->follow = 0;
}

void tb_copy_step(TbEngine *e) {
    TbPattern *p = &e->pattern;
    (void)tb_copy_range(e, p->selected_track, p->selected_step, p->selected_step);
}
void tb_paste_step(TbEngine *e) {
    if (!e->have_step) return;
    TbPattern *p = &e->pattern;
    (void)tb_paste_range(e, p->selected_track, p->selected_step);
}
int tb_copy_range(TbEngine *e, int track, int first, int last) {
    if (!e || track < 0 || track >= TB_TRACKS || first < 0 || last < 0 || first >= TB_STEPS || last >= TB_STEPS) return 0;
    if (first > last) { int swap = first; first = last; last = swap; }
    int count = last - first + 1;
    memcpy(e->copied_range, &e->pattern.track[track].step[first], (size_t)count * sizeof(TbStep));
    e->copied_range_count = count; e->copied_step = e->copied_range[0]; e->have_step = 1;
    return count;
}
int tb_paste_range(TbEngine *e, int track, int first) {
    if (!e || !e->have_step || track < 0 || track >= TB_TRACKS || first < 0 ||
        e->copied_range_count < 1 || e->copied_range_count > TB_STEPS || first > TB_STEPS - e->copied_range_count) return 0;
    size_t bytes = (size_t)e->copied_range_count * sizeof(TbStep);
    TbStep *target = &e->pattern.track[track].step[first];
    if (memcmp(target, e->copied_range, bytes)) { tb_checkpoint(e); memcpy(target, e->copied_range, bytes); }
    return 1;
}
void tb_copy_track(TbEngine *e) { e->copied_track = e->pattern.track[e->pattern.selected_track]; e->have_track = 1; }
void tb_paste_track(TbEngine *e) {
    if (!e->have_track) return;
    int t = e->pattern.selected_track; TbTrack *tr = &e->pattern.track[t];
    tb_checkpoint(e); e->group[t].active = 0; (void)release(e, t, 0);
    memcpy(tr->step, e->copied_track.step, sizeof tr->step);
    tr->length = e->copied_track.length; tr->division = e->copied_track.division;
}
void tb_copy_pattern(TbEngine *e) {
    if (!e) return;
    e->copied_pattern = e->pattern;
    e->have_pattern = 1;
}

int tb_paste_pattern(TbEngine *e) {
    if (!e || !e->have_pattern) return 0;
    TbPattern next = e->copied_pattern;
    /* Pattern slots share these session controls. Keep the destination's
     * cursor, so a paste never moves the user's selection unexpectedly. */
    next.selected_track = e->pattern.selected_track;
    next.selected_step = e->pattern.selected_step;
    next.page = e->pattern.page;
    next.advance = e->pattern.advance;
    next.follow = e->pattern.follow;
    next.audition = e->pattern.audition;
    next.swing = e->pattern.swing;
    next.global_key = e->pattern.global_key;
    next.global_scale = e->pattern.global_scale;
    next.global_root = e->pattern.global_root;
    next.global_key_initialized = e->pattern.global_key_initialized;
    next.global_origin = e->pattern.global_origin;
    next.input_scale = e->pattern.input_scale;
    if (!memcmp(&next, &e->pattern, sizeof next)) return 1;
    tb_checkpoint(e);
    tb_stop(e);
    e->pattern = next;
    return 1;
}
void tb_clear_track(TbEngine *e) {
    int t = e->pattern.selected_track; tb_checkpoint(e);
    e->group[t].active = 0; (void)release(e, t, 0);
    for (int i = 0; i < TB_STEPS; ++i) fresh_step(&e->pattern.track[t].step[i]);
}
void tb_transpose(TbEngine *e, int semitones, int whole_track) {
    TbPattern *p = &e->pattern; TbTrack *tr = &p->track[p->selected_track];
    int start = whole_track ? 0 : p->selected_step, end = whole_track ? TB_STEPS : start + 1;
    int change = 0;
    for (int i = start; i < end; ++i) if (tr->step[i].note >= 0 &&
        clamp(tr->step[i].note + semitones, 0, 127) != tr->step[i].note) change = 1;
    if (!change) return;
    tb_checkpoint(e);
    for (int i = start; i < end; ++i) if (tr->step[i].note >= 0)
        tr->step[i].note = (int16_t)clamp(tr->step[i].note + semitones, 0, 127);
}

static int offset_for(double at, double start, double base, double spb, int frames) {
    return clamp((int)floor((base + at - start) * spb + 0.5), 0, frames - 1);
}

static double swung_grid(long long k, double dur, int swing) {
    return (k + ((k & 1) ? (swing - 50) / 50.0 : 0.0)) * dur;
}

/* Each row gets a stable threshold. The fraction of target rows therefore
 * grows over the transition, but neither saved pattern is modified. */
static double morph_threshold(const TbEngine *e, int t, int row) {
    uint32_t x = (uint32_t)e->morph_seed + 0x9e3779b9u * (uint32_t)(1 + t * TB_STEPS + row);
    x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
    return ((double)x + 0.5) / 4294967296.0;
}

static const TbStep *play_step(const TbEngine *e, int t, int row, double nominal, double duration,
                               const TbTrack **velocity_track) {
    const TbTrack *source_track = &e->pattern.track[t];
    const TbStep *source = &source_track->step[row];
    if (velocity_track) *velocity_track = source_track;
    /* A target row may be half a step early. Never introduce it before the
     * transition actually begins, even with negative microtiming. */
    double earliest = nominal - duration * 0.5;
    if (e->morph_state != 2 || e->morph_mode != 2 || earliest <= e->morph_start ||
        e->morph_end <= e->morph_start) return source;
    double amount = (earliest - e->morph_start) / (e->morph_end - e->morph_start);
    if (amount <= morph_threshold(e,t,row)) return source;
    const TbTrack *target = &e->slots[e->morph_target].track[t];
    if (velocity_track) *velocity_track = target;
    static const TbStep rest = { .note = TB_REST };
    return row < target->length ? &target->step[row] : &rest;
}

static int step_condition(const TbStep *s, long long cycle) {
    if (!s->period) return 1;
    int phase = (int)(cycle % s->period);
    if (s->cycles & 0x10) return phase < 4 && (s->cycles & (1u << phase));
    return phase + 1 == s->offset;
}

static size_t collect_relationship_attacks(const TbEngine *e, int t, double start, double end,
                                            int source_mode, TbRelNote *notes, TbRelAttack *attacks,
                                            size_t capacity) {
    if (!e || t < 0 || t >= TB_TRACKS || !isfinite(start) || !isfinite(end) ||
        end < start || (source_mode != TB_REL_PLAYED && source_mode != TB_REL_WRITTEN && !attacks)) return SIZE_MAX;
    if (end == start) return 0;
    /* A future pattern is not committed until its note-offs succeed. */
    if (e->morph_state == 2 && end > e->morph_end + EPSILON) return SIZE_MAX;
    const TbTrack *tr = &e->pattern.track[t];
    if (!tr->length || tr->length > TB_STEPS) return SIZE_MAX;
    if (!attacks && source_mode == TB_REL_PLAYED && tr->muted) return 0;
    double dur = tb_division_beats(tr->division);
    double first = ceil(start / dur - EPSILON);
    double last = ceil(end / dur - EPSILON);
    if (!isfinite(first) || !isfinite(last) || first > 9e15 || last > 9e15 || last - first > 4096) return SIZE_MAX;
    if (first < 0) first = 0;
    if (last < first) return 0;
    size_t count = 0;
    for (long long k = (long long)first; k < (long long)last; ++k) {
        int row = (int)(k % tr->length); long long cycle = k / tr->length;
        const TbStep *s = play_step(e, t, row, swung_grid(k, dur, e->pattern.swing), dur, NULL);
        if (s->note < 0) continue;
        int played = !tr->muted && step_condition(s, cycle);
        if (!attacks && source_mode == TB_REL_PLAYED && !played) continue;
        if (count >= capacity || (!notes && !attacks)) return SIZE_MAX;
        TbRelNote note = {.beat=k*dur, .cycle=cycle, .track=(uint8_t)t, .row=(uint8_t)row,
                          .step=*s, .sounding_note=(int16_t)tb_pattern_step_pitch(&e->pattern, t, s),
                          .channel=tr->channel, .destination=tr->destination};
        if (attacks) attacks[count] = (TbRelAttack){.note=note, .played=(uint8_t)played};
        else notes[count] = note;
        ++count;
    }
    return count;
}

size_t tb_rel_collect(const TbEngine *e, int t, double start, double end,
                      int source_mode, TbRelNote *out, size_t capacity) {
    return collect_relationship_attacks(e, t, start, end, source_mode, out, NULL, capacity);
}

size_t tb_rel_collect_attacks(const TbEngine *e, int t, double start, double end,
                              TbRelAttack *out, size_t capacity) {
    if (!out && capacity) return SIZE_MAX;
    /* A dummy output distinguishes this mode even when capacity is zero. */
    TbRelAttack dummy;
    return collect_relationship_attacks(e, t, start, end, -1, NULL, out ? out : &dummy, capacity);
}

static double step_time(const TbEngine *e, int t, long long k, double dur, int swing) {
    const TbTrack *tr = &e->pattern.track[t];
    double nominal = swung_grid(k, dur, swing);
    const TbStep *step = play_step(e, t, (int)(k % tr->length), nominal, dur, NULL);
    double at = nominal + step->timing * dur / 100.0;
    return !k && at < 0 ? 0 : at;
}

size_t tb_rel_collect_boundaries(const TbEngine *e, int t, double start, double end,
                                 TbRelAttack *out, size_t capacity) {
    if (!e || t<0 || t>=TB_TRACKS || !isfinite(start) || !isfinite(end) || start<0 || end<start)
        return SIZE_MAX;
    const TbTrack *tr=&e->pattern.track[t];
    if (!tr->length || tr->length>TB_STEPS || (e->morph_state==2 && end>e->morph_end+EPSILON)) return SIZE_MAX;
    double dur=tb_division_beats(tr->division);
    double first=ceil(start/dur-EPSILON), last=ceil(end/dur-EPSILON);
    if (!isfinite(first) || !isfinite(last) || first>9e15 || last>9e15 || last-first>4096) return SIZE_MAX;
    if (end==start) return 0;
    size_t count=(size_t)(last-first);
    if (count>capacity || (count && !out)) return SIZE_MAX;
    /* A nominal step just before a morph end can sound after it because of
     * swing or late microtiming. Its pattern has not been committed yet. */
    if (e->morph_state==2) for (long long k=(long long)first;k<(long long)last;++k)
        if (step_time(e,t,k,dur,e->pattern.swing)>=e->morph_end-EPSILON) return SIZE_MAX;
    size_t used=0;
    for (long long k=(long long)first;k<(long long)last;++k) {
        double at=step_time(e,t,k,dur,e->pattern.swing);
        int row=(int)(k%tr->length); long long cycle=k/tr->length;
        const TbStep *s=play_step(e,t,row,swung_grid(k,dur,e->pattern.swing),dur,NULL);
        TbRelNote note={.beat=at,.cycle=cycle,.track=(uint8_t)t,.row=(uint8_t)row,.step=*s,
                        .sounding_note=(int16_t)tb_pattern_step_pitch(&e->pattern,t,s),
                        .channel=tr->channel,.destination=tr->destination};
        out[used++]=(TbRelAttack){.note=note,.played=(uint8_t)(!tr->muted && step_condition(s,cycle))};
    }
    return used;
}

/* Retain pre-rule source notes even while every relationship is bypassed,
 * so enabling a rule mid-phrase can follow the most recent attack. */
static void relationship_source_boundary(TbEngine *e, int t, long long k, double dur) {
    const TbTrack *tr = &e->pattern.track[t];
    int row = (int)(k % tr->length); long long cycle = k / tr->length;
    const TbStep *s = play_step(e, t, row, swung_grid(k, dur, e->pattern.swing), dur, NULL);
    if (s->note >= 0)
        tb_rel_runtime_source(&e->relationships, t, !tr->muted && step_condition(s, cycle),
                              tb_pattern_step_pitch(&e->pattern, t, s), k * dur);
}

static void boundary(TbEngine *e, int t, long long k, double at, double dur, int frame) {
    TbTrack *tr = &e->pattern.track[t];
    int row = (int)(k % tr->length); if (row < 0) row += tr->length;
    long long cycle = k / tr->length;
    const TbTrack *velocity_track;
    const TbStep *s = play_step(e, t, row, swung_grid(k, dur, e->pattern.swing), dur, &velocity_track);
    TbGroup *g = &e->group[t];
    if (tr->muted || s->note == TB_REST) {
        if (tr->muted || !g->spans_rests) g->active = 0;
        return;
    }
    if (!step_condition(s, cycle)) {
        if (!g->spans_rests) g->active = 0;
        return;
    }
    g->active = 0;
    if (s->note == TB_NOTE_OFF) { (void)release(e, t, frame); return; }
    /* Legacy hit-count retriggers end at the next nominal step. A duration-
     * based roll spans rests; a later sounding step may cancel either form. */
    g->active = 1; g->start = at; g->next = 0;
    g->note = tb_pattern_step_pitch(&e->pattern, t, s);
    g->rel_beat = k * dur; g->rel_row = (uint8_t)row;
    g->route_channel = tr->channel; g->route_destination = tr->destination;
    /* A target step must keep its own pattern's velocity treatment, otherwise
     * a loud source override can make it louder than either saved pattern. */
    int base_velocity = s->velocity ? s->velocity : velocity_track->default_velocity;
    g->velocity = tb_track_velocity(velocity_track, base_velocity);
    g->gate = s->gate ? s->gate : tr->default_gate; g->bend = s->bend;
    g->spans_rests = s->roll_length != 0;
    if (g->spans_rests) {
        g->end = at + s->roll_length * dur;
        g->spacing = tb_rate_beats(s->rate);
        g->count = (int)ceil((g->end - g->start) / g->spacing - EPSILON);
        if (g->count < 1) g->count = 1;
        g->end_velocity = tb_track_velocity(velocity_track, s->roll_end_velocity ? s->roll_end_velocity : base_velocity);
    } else {
        g->end = fmax(swung_grid(k + 1, dur, e->pattern.swing), at + dur * 0.000001);
        g->count = s->hits ? s->hits : 1;
        g->spacing = g->count > 1 ? tb_rate_beats(s->rate) : dur;
        g->end_velocity = g->velocity;
    }
}

/* Initial interval-rule integration. The ordered dispatcher supplies the
 * last eligible source attack and handles simultaneous source boundaries
 * before target hits. Other rule types remain bypassed until implemented. */
static uint64_t relationship_event_count(const TbEngine *e, const TbRelRule *r, int unit,
                                         double nominal, double now) {
    if (unit != TB_REL_SOURCE_EVENTS && unit != TB_REL_TARGET_EVENTS) return 0;
    int t = unit == TB_REL_SOURCE_EVENTS ? r->source_track : r->target_track;
    int played = unit == TB_REL_TARGET_EVENTS || r->source_mode == TB_REL_PLAYED;
    uint64_t count = played ? e->relationships.played_attacks[t] : e->relationships.written_attacks[t];
    const TbRelSource *history = played ? e->relationships.played_source[t] : e->relationships.written_source[t];
    /* Sounded microtiming can put the next grid attack before this target. */
    for (int i = 0; i < 2; ++i) if (history[i].valid && history[i].beat > nominal + EPSILON && count) --count;
    const TbTrack *tr = &e->pattern.track[t];
    if (played && tr->muted) return count;
    double dur = tb_division_beats(tr->division);
    long long first = (long long)floor(now / dur) - 2;
    long long last = (long long)floor(nominal / dur + EPSILON);
    if (first < 0) first = 0;
    for (long long k = first; k <= last && k - first <= 32; ++k) {
        double beat = k * dur, sounded = step_time(e, t, k, dur, e->pattern.swing);
        if (sounded < now - EPSILON || (e->morph_state == 2 && sounded >= e->morph_end - EPSILON)) continue;
        int already = 0;
        for (int i = 0; i < 2; ++i) if (history[i].valid && fabs(history[i].beat - beat) <= EPSILON) already = 1;
        if (already) continue;
        int row = (int)(k % tr->length); long long cycle = k / tr->length;
        const TbStep *step = play_step(e, t, row, swung_grid(k, dur, e->pattern.swing), dur, NULL);
        if (step->note >= 0 && (!played || step_condition(step, cycle)) && count != UINT64_MAX) ++count;
    }
    return count;
}

static double relationship_time_unit(const TbRelTimeUnits *u, int unit) {
    switch (unit) {
    case TB_REL_STEPS: return u->step;
    case TB_REL_BEATS: return u->beat;
    case TB_REL_BARS: return u->bar;
    case TB_REL_SOURCE_LOOPS: return u->source_loop;
    case TB_REL_TARGET_LOOPS: return u->target_loop;
    default: return 0;
    }
}

/* Count up to the requested duration since a time-based trigger. Histories
 * contain initial attacks only; include a few known future attacks when an
 * early target sounds before a source on the same straight grid. */
static int relationship_event_duration(const TbEngine *e, const TbRelRule *r, int unit,
                                       double start, double beat, double now) {
    int t=unit==TB_REL_SOURCE_EVENTS ? r->source_track : r->target_track;
    int played=unit==TB_REL_TARGET_EVENTS || r->source_mode==TB_REL_PLAYED;
    const TbRelEventHistory *history=played ? &e->relationships.played_history[t] : &e->relationships.written_history[t];
    unsigned count=0; double latest=-HUGE_VAL, oldest=HUGE_VAL;
    for (int i=0; i<history->size; ++i) {
        int slot=(history->head+TB_REL_EVENT_HISTORY-1-i)%TB_REL_EVENT_HISTORY;
        double time=history->beat[slot];
        if (time<oldest) oldest=time;
        if (time>=start-EPSILON && time<=beat+EPSILON) {
            ++count; if (time>latest) latest=time;
            if (count>r->duration) return 0;
        }
    }
    const TbTrack *tr=&e->pattern.track[t];
    if (!played || !tr->muted) {
        double dur=tb_division_beats(tr->division);
        long long first=(long long)floor(now/dur)-2, last=(long long)floor(beat/dur+EPSILON);
        if (first<0) first=0;
        for (long long k=first; k<=last && k-first<=32; ++k) {
            double time=k*dur, sounded=step_time(e,t,k,dur,e->pattern.swing);
            if (time<start-EPSILON || sounded<now-EPSILON ||
                (e->morph_state==2 && sounded>=e->morph_end-EPSILON)) continue;
            int seen=0;
            for (int i=0; i<history->size; ++i) {
                int slot=(history->head+TB_REL_EVENT_HISTORY-1-i)%TB_REL_EVENT_HISTORY;
                if (fabs(history->beat[slot]-time)<=EPSILON) { seen=1; break; }
            }
            if (seen) continue;
            int row=(int)(k%tr->length); long long cycle=k/tr->length;
            const TbStep *s=play_step(e,t,row,swung_grid(k,dur,e->pattern.swing),dur,NULL);
            if (s->note<0 || (played && !step_condition(s,cycle))) continue;
            ++count; if (time>latest) latest=time;
            if (count>r->duration) return 0;
        }
    }
    if (history->size==TB_REL_EVENT_HISTORY && oldest>=start-EPSILON && count<r->duration) return -1;
    return count<r->duration || (count==r->duration && fabs(latest-beat)<=EPSILON);
}

static int relationship_event_trigger(const TbEngine *e, const TbRelRule *r, int unit,
                                       double beat, double now, double *trigger) {
    int t=unit==TB_REL_SOURCE_EVENTS ? r->source_track : r->target_track;
    int played=unit==TB_REL_TARGET_EVENTS || r->source_mode==TB_REL_PLAYED;
    const TbRelEventHistory *history=played ? &e->relationships.played_history[t] : &e->relationships.written_history[t];
    double latest=-HUGE_VAL;
    for (int i=0; i<history->size; ++i) {
        int slot=(history->head+TB_REL_EVENT_HISTORY-1-i)%TB_REL_EVENT_HISTORY;
        double time=history->beat[slot]; uint64_t ordinal=history->ordinal[slot];
        if (time<=beat+EPSILON && ordinal>r->offset && (ordinal-1-r->offset)%r->every==0 && time>latest) latest=time;
    }
    const TbTrack *tr=&e->pattern.track[t];
    if (!played || !tr->muted) {
        double dur=tb_division_beats(tr->division);
        long long first=(long long)floor(now/dur)-2, last=(long long)floor(beat/dur+EPSILON);
        if (first<0) first=0;
        for (long long k=first; k<=last && k-first<=32; ++k) {
            double time=k*dur, sounded=step_time(e,t,k,dur,e->pattern.swing);
            if (sounded<now-EPSILON || (e->morph_state==2 && sounded>=e->morph_end-EPSILON)) continue;
            int seen=0;
            for (int i=0; i<history->size; ++i) {
                int slot=(history->head+TB_REL_EVENT_HISTORY-1-i)%TB_REL_EVENT_HISTORY;
                if (fabs(history->beat[slot]-time)<=EPSILON) { seen=1; break; }
            }
            if (seen) continue;
            int row=(int)(k%tr->length); long long cycle=k/tr->length;
            const TbStep *s=play_step(e,t,row,swung_grid(k,dur,e->pattern.swing),dur,NULL);
            if (s->note<0 || (played && !step_condition(s,cycle))) continue;
            uint64_t ordinal=relationship_event_count(e,r,unit,time,now);
            if (ordinal>r->offset && (ordinal-1-r->offset)%r->every==0 && time>latest) latest=time;
        }
    }
    if (!isfinite(latest)) return history->size==TB_REL_EVENT_HISTORY && r->every>TB_REL_EVENT_HISTORY ? -1 : 0;
    *trigger=latest;
    return 1;
}

/* Resolve an offset such as "after the fourth source note". The first 64
 * event times are retained for the whole performance, so the anchor remains
 * available even after the rolling recent-history buffer wraps. */
static int relationship_note_anchor(const TbEngine *e, const TbRelRule *r, int unit,
                                    double beat, double now, double *anchor) {
    int t=unit==TB_REL_SOURCE_EVENTS ? r->source_track : r->target_track;
    int played=unit==TB_REL_TARGET_EVENTS || r->source_mode==TB_REL_PLAYED;
    const TbRelEventHistory *history=played ? &e->relationships.played_history[t] : &e->relationships.written_history[t];
    unsigned wanted=r->offset;
    if (!wanted) return 0;
    if (wanted<=TB_REL_FIRST_EVENTS && history->first_valid[wanted-1]) {
        double time=history->first_beat[wanted-1];
        if (time>beat+EPSILON) return 0;
        *anchor=time; return 1;
    }
    for (int i=0; i<history->size; ++i) {
        int slot=(history->head+TB_REL_EVENT_HISTORY-1-i)%TB_REL_EVENT_HISTORY;
        if (history->ordinal[slot]==wanted) {
            if (history->beat[slot]>beat+EPSILON) return 0;
            *anchor=history->beat[slot]; return 1;
        }
    }
    if (relationship_event_count(e,r,unit,beat,now)<wanted) return 0;
    const TbTrack *tr=&e->pattern.track[t];
    if (!played || !tr->muted) {
        double dur=tb_division_beats(tr->division);
        long long first=(long long)floor(now/dur)-2, last=(long long)floor(beat/dur+EPSILON);
        if (first<0) first=0;
        for (long long k=first; k<=last && k-first<=32; ++k) {
            double time=k*dur, sounded=step_time(e,t,k,dur,e->pattern.swing);
            if (sounded<now-EPSILON || (e->morph_state==2 && sounded>=e->morph_end-EPSILON)) continue;
            int row=(int)(k%tr->length); long long cycle=k/tr->length;
            const TbStep *s=play_step(e,t,row,swung_grid(k,dur,e->pattern.swing),dur,NULL);
            if (s->note<0 || (played && !step_condition(s,cycle))) continue;
            if (relationship_event_count(e,r,unit,time,now)==wanted) { *anchor=time; return 1; }
        }
    }
    return -1; /* older anchor not retained; do not guess */
}

static int relationship_schedule(const TbEngine *e, const TbRelRule *r,
                                 const TbRelTimeUnits *units, double beat, double now) {
    if (e->relationships.sources_lost && tb_rel_rule_needs_history(r)) return -1;
    if (r->period_unit<TB_REL_SOURCE_EVENTS) {
        double period=relationship_time_unit(units,r->period_unit)*r->every;
        double first=units->origin;
        if (r->offset && r->offset_unit>=TB_REL_SOURCE_EVENTS) {
            int status=relationship_note_anchor(e,r,r->offset_unit,beat,now,&first);
            if (status!=1) return status;
        } else if (r->offset) first+=relationship_time_unit(units,r->offset_unit)*r->offset;
        if (!isfinite(period) || period<=0 || !isfinite(first)) return -1;
        if (beat<first-EPSILON) return 0;
        if (r->duration_unit<TB_REL_SOURCE_EVENTS) {
            double duration=relationship_time_unit(units,r->duration_unit)*r->duration;
            return tb_rel_beat_window(beat,first,period,duration);
        }
        double cycle=floor((beat-first+EPSILON)/period);
        double start=first+cycle*period;
        return relationship_event_duration(e,r,r->duration_unit,start,beat,now);
    }
    if (r->period_unit < TB_REL_SOURCE_EVENTS || (r->offset && r->offset_unit != r->period_unit)) return -1;
    if (r->duration_unit!=r->period_unit) {
        double trigger;
        int status=relationship_event_trigger(e,r,r->period_unit,beat,now,&trigger);
        if (status!=1) return status;
        if (r->duration_unit>=TB_REL_SOURCE_EVENTS)
            return relationship_event_duration(e,r,r->duration_unit,trigger,beat,now);
        double duration=relationship_time_unit(units,r->duration_unit)*r->duration;
        if (!isfinite(duration) || duration<=0) return -1;
        return beat>=trigger-EPSILON && beat<trigger+duration-EPSILON;
    }
    uint64_t count = relationship_event_count(e, r, r->period_unit, beat, now);
    if (!count || count > INT64_MAX) return 0;
    return tb_rel_window((int64_t)(count - 1), r->offset, r->every, r->duration);
}

static TbRelTimeUnits relationship_units(const TbEngine *e, const TbRelRule *r) {
    const TbTrack *source = &e->pattern.track[r->source_track], *target = &e->pattern.track[r->target_track];
    double origin = -e->rel_performance_offset, size = r->period_unit == TB_REL_BARS ? e->rel_bar_length :
                              r->period_unit == TB_REL_BEATS ? e->rel_beat_length : 0;
    if (size > 0) {
        origin = fmod(e->rel_clock.bar_origin + e->rel_performance_offset, size);
        if (origin < 0) origin += size;
        origin -= e->rel_performance_offset;
    }
    return (TbRelTimeUnits){.origin=origin, .step=tb_division_beats(e->pattern.track[r->clock_track].division),
        .beat=e->rel_beat_length, .bar=e->rel_bar_length,
        .source_loop=tb_division_beats(source->division) * source->length,
        .target_loop=tb_division_beats(target->division) * target->length};
}

int tb_relationship_in_window(const TbEngine *e, int slot) {
    if (slot < 0 || slot >= TB_REL_RULES) return 0;
    const TbRelRule *rule = &e->relationships.active.rule[slot];
    if (!e->running || !e->rel_clock.playing || e->suspended || !rule->enabled ||
        !rule->amount || !rule->chance || rule->behaviour == TB_REL_NONE) return 0;
    if ((rule->behaviour == TB_REL_GROOVE || rule->behaviour == TB_REL_BORROW) &&
        !tb_rel_timing_active(e, rule)) return 0;
    TbRelTimeUnits units = relationship_units(e, rule);
    double beat = e->rel_clock.position;
    return relationship_schedule(e, rule, &units, beat, beat) == 1;
}

static double relationship_variation_origin(const TbEngine *e, const TbRelRule *r, double unit) {
    double origin = 0;
    if ((r->variation_unit == TB_REL_BEATS || r->variation_unit == TB_REL_BARS) && unit > 0) {
        origin = fmod(e->rel_clock.bar_origin + e->rel_performance_offset, unit);
        if (origin < 0) origin += unit;
    }
    return origin - e->rel_performance_offset;
}

static int relationship_epoch(const TbEngine *e, const TbRelRule *r, const TbRelTimeUnits *units,
                              double beat, double at, uint32_t *epoch) {
    *epoch=0;
    if (r->variation_mode != TB_REL_EVOLVE) return 1;
    if (r->variation_unit >= TB_REL_SOURCE_EVENTS) {
        uint64_t count = relationship_event_count(e, r, r->variation_unit, beat, at);
        if (!count) return 0;
        *epoch=(uint32_t)((count-1)/r->variation_every);
        return 1;
    }
    double unit = r->variation_unit == TB_REL_STEPS ? units->step :
                  r->variation_unit == TB_REL_BEATS ? units->beat :
                  r->variation_unit == TB_REL_BARS ? units->bar :
                  r->variation_unit == TB_REL_SOURCE_LOOPS ? units->source_loop :
                  r->variation_unit == TB_REL_TARGET_LOOPS ? units->target_loop : 0;
    if (unit <= 0) return 0;
    double position = fmax(0, beat - relationship_variation_origin(e, r, unit));
    *epoch=(uint32_t)fmod(floor(position/(unit*r->variation_every)),4294967296.0);
    return 1;
}

/* The source is matched to the target's straight-grid time. An early target
 * can precede the source's sounded attack, so inspect the small known future
 * window as well as the source attacks that have already been dispatched. */
static void relationship_source_insert(TbRelSource pair[2], TbRelSource note) {
    if ((pair[0].valid && fabs(note.beat - pair[0].beat) <= EPSILON) ||
        (pair[1].valid && fabs(note.beat - pair[1].beat) <= EPSILON)) return;
    if (!pair[0].valid || note.beat > pair[0].beat) { pair[1] = pair[0]; pair[0] = note; }
    else if (!pair[1].valid || note.beat > pair[1].beat) pair[1] = note;
}

static int relationship_source_pair(const TbEngine *e, const TbRelRule *r, double nominal, double now,
                                    TbRelNote out[2]) {
    int t = r->source_track;
    const TbRelSource *history = r->source_mode == TB_REL_PLAYED ? e->relationships.played_source[t] :
                                                                    e->relationships.written_source[t];
    TbRelSource pair[2] = {{0}};
    for (int i = 0; i < 2; ++i) if (history[i].valid && history[i].beat <= nominal + EPSILON)
        relationship_source_insert(pair, history[i]);
    const TbTrack *tr = &e->pattern.track[t];
    double dur = tb_division_beats(tr->division);
    long long first = (long long)floor(now / dur) - 2;
    long long last = (long long)floor(nominal / dur + EPSILON);
    if (first < 0) first = 0;
    for (long long k = first; k <= last && k - first <= 32; ++k) {
        double beat = k * dur, sounded = step_time(e, t, k, dur, e->pattern.swing);
        if ((r->source_mode == TB_REL_PLAYED && tr->muted) || sounded < now - EPSILON ||
            (e->morph_state == 2 && sounded >= e->morph_end - EPSILON)) continue;
        int row = (int)(k % tr->length); long long cycle = k / tr->length;
        const TbStep *step = play_step(e, t, row, swung_grid(k, dur, e->pattern.swing), dur, NULL);
        if (step->note < 0 || (r->source_mode == TB_REL_PLAYED && !step_condition(step, cycle))) continue;
        TbRelSource note = {.beat=beat,.pitch=(int16_t)tb_pattern_step_pitch(&e->pattern, t, step),.valid=1};
        relationship_source_insert(pair, note);
    }
    int count = 0;
    for (int i = 0; i < 2; ++i) if (pair[i].valid)
        out[count++] = (TbRelNote){.beat=pair[i].beat,.track=(uint8_t)t,
                                  .step={.note=pair[i].pitch},.sounding_note=pair[i].pitch};
    return count;
}

/* Find the nearest eligible written-grid source, searching adjacent cycles.
 * Every individual condition repeats within 16 cycles, so a bounded search
 * can prove that a track has no eligible source note. Ties choose earlier. */
static int relationship_step_possible(const TbStep *s, int played) {
    return s->note>=0 && (!played || !s->period || !(s->cycles&0x10) || (s->cycles&0x0f));
}

static int relationship_track_has_attack(const TbTrack *tr, int played, int row_limit) {
    int end=tr->length < row_limit ? tr->length : row_limit;
    for (int row=0; row<end; ++row) if (relationship_step_possible(&tr->step[row],played)) return 1;
    return 0;
}

static int relationship_nearest_source(const TbEngine *e, const TbRelRule *r, double beat, TbRelNote *out) {
    int t=r->source_track; const TbTrack *tr=&e->pattern.track[t];
    if (r->source_mode==TB_REL_PLAYED && tr->muted) return 0;
    int played=r->source_mode==TB_REL_PLAYED;
    int possible=relationship_track_has_attack(tr,played,tr->length);
    if (!possible && e->morph_state==2 && e->morph_mode==2)
        possible=relationship_track_has_attack(&e->slots[e->morph_target].track[t],played,tr->length);
    if (!possible) return 0;
    double dur=tb_division_beats(tr->division), best=HUGE_VAL;
    int found=0;
    for (int row=0; row<tr->length; ++row) {
        int base_possible=relationship_step_possible(&tr->step[row],played), next_possible=base_possible;
        if (e->morph_state==2 && e->morph_mode==2) {
            const TbTrack *next=&e->slots[e->morph_target].track[t];
            next_possible=row<next->length && relationship_step_possible(&next->step[row],played);
        }
        if (!base_possible && !next_possible) continue;
        long long left=(long long)floor((beat/dur-row)/tr->length), right=left+1;
        int checked_left=0, checked_right=0, row_found=0;
        while ((left>=0 && checked_left<16) || checked_right<16) {
            double dl=left>=0 && checked_left<16 ? fabs(beat-(left*tr->length+row)*dur) : HUGE_VAL;
            double dr=checked_right<16 ? fabs((right*tr->length+row)*dur-beat) : HUGE_VAL;
            long long cycle;
            if (dl<=dr+EPSILON) { cycle=left--; ++checked_left; }
            else { cycle=right++; ++checked_right; }
            long long k=cycle*tr->length+row;
            double position=k*dur, distance=fabs(position-beat);
            if (distance>best+EPSILON) break;
            if (e->morph_state==2 && step_time(e,t,k,dur,e->pattern.swing)>=e->morph_end-EPSILON) continue;
            const TbStep *s=play_step(e,t,row,swung_grid(k,dur,e->pattern.swing),dur,NULL);
            if (s->note<0 || (played && !step_condition(s,cycle))) continue;
            row_found=1;
            if (!found || distance<best-EPSILON || (fabs(distance-best)<=EPSILON && position<out->beat)) {
                int pitch=tb_pattern_step_pitch(&e->pattern,t,s);
                *out=(TbRelNote){.beat=position,.cycle=cycle,.track=(uint8_t)t,.row=(uint8_t)row,.step=*s,.sounding_note=(int16_t)pitch};
                best=distance; found=1;
            }
            break; /* later cycles of this row cannot be closer */
        }
        if (!row_found && base_possible!=next_possible && e->morph_end>e->morph_start) {
            double change=e->morph_start + morph_threshold(e,t,row)*(e->morph_end-e->morph_start) + dur*.5;
            long long center=(long long)floor((change/dur-row)/tr->length);
            for (int delta=-16; delta<=16; ++delta) {
                long long cycle=center+delta;
                if (cycle<0) continue;
                long long k=cycle*tr->length+row;
                double position=k*dur, distance=fabs(position-beat);
                if (distance>best+EPSILON || step_time(e,t,k,dur,e->pattern.swing)>=e->morph_end-EPSILON) continue;
                const TbStep *s=play_step(e,t,row,swung_grid(k,dur,e->pattern.swing),dur,NULL);
                if (s->note<0 || (played && !step_condition(s,cycle))) continue;
                if (!found || distance<best-EPSILON || (fabs(distance-best)<=EPSILON && position<out->beat)) {
                    int pitch=tb_pattern_step_pitch(&e->pattern,t,s);
                    *out=(TbRelNote){.beat=position,.cycle=cycle,.track=(uint8_t)t,.row=(uint8_t)row,.step=*s,.sounding_note=(int16_t)pitch};
                    best=distance; found=1;
                }
            }
        }
    }
    return found;
}

static void relationship_pitch(TbEngine *e, int track, TbGroup *g, double at) {
    for (int i = 0; i < TB_REL_RULES; ++i) {
        const TbRelRule *r = &e->relationships.active.rule[i];
        if (!r->enabled || (r->behaviour != TB_REL_INTERVAL && r->behaviour != TB_REL_CONTOUR &&
            r->behaviour != TB_REL_SWAP_PITCH) || r->target_track != track || !r->amount || !r->chance) continue;
        TbRelTimeUnits units = relationship_units(e, r);
        if (relationship_schedule(e, r, &units, g->rel_beat, at) != 1) continue;
        uint32_t epoch;
        if (!relationship_epoch(e, r, &units, g->rel_beat, at, &epoch)) continue;
        unsigned amount=(unsigned)(r->amount<0 ? -r->amount : r->amount);
        if (!tb_rel_selected(r->seed,epoch,(uint8_t)track,g->rel_row,amount) ||
            !tb_rel_selected(r->seed ^ UINT32_C(0xa5a56c3d),epoch,(uint8_t)track,g->rel_row,r->chance)) continue;
        TbRelNote source[2];
        int source_count = r->behaviour == TB_REL_SWAP_PITCH ?
            (r->match_mode == TB_REL_MATCH_NEAREST ? relationship_nearest_source(e,r,g->rel_beat,source) : 0) :
            relationship_source_pair(e, r, g->rel_beat, at, source);
        if (!source_count) continue;
        TbRelNote target = {.beat=g->rel_beat,.track=(uint8_t)track,.row=g->rel_row,
                            .step={.note=(int16_t)g->note},.sounding_note=(int16_t)g->note};
        TbRelNote result;
        if (tb_rel_apply_pitch(r, &e->pattern, source, source_count, &target, 1, NULL, &result, 1, epoch) == 1 && result.pitch_override)
            g->note = result.sounding_note;
    }
}

static void relationship_route(TbEngine *e, int track, TbGroup *g, double at) {
    int route_track = track;
    for (int i = 0; i < TB_REL_RULES; ++i) {
        const TbRelRule *r = &e->relationships.active.rule[i];
        if (!r->enabled || r->behaviour != TB_REL_SWAP_DESTINATION || r->source_track == r->target_track ||
            (route_track != r->source_track && route_track != r->target_track)) continue;
        TbRelTimeUnits units = relationship_units(e, r);
        uint32_t epoch;
        unsigned amount = (unsigned)(r->amount < 0 ? -r->amount : r->amount);
        if (relationship_schedule(e, r, &units, g->rel_beat, at) != 1 ||
            !relationship_epoch(e, r, &units, g->rel_beat, at, &epoch) ||
            !tb_rel_selected(r->seed, epoch, (uint8_t)track, g->rel_row, amount) ||
            !tb_rel_selected(r->seed ^ UINT32_C(0xa5a56c3d), epoch, (uint8_t)track, g->rel_row, r->chance)) continue;
        route_track = route_track == r->source_track ? r->target_track : r->source_track;
    }
    g->route_channel = e->pattern.track[route_track].channel;
    g->route_destination = e->pattern.track[route_track].destination;
}

static void hit(TbEngine *e, int t, double at, int frame) {
    TbGroup *g = &e->group[t]; TbVoice *v = &e->voice[t];
    int index = g->next++;
    if (!release(e, t, frame)) return;
    if (!index && e->rel_processing) { relationship_pitch(e, t, g, at); relationship_route(e, t, g, at); }
    v->track_channel = e->pattern.track[t].channel;
    v->track_destination = e->pattern.track[t].destination;
    v->channel = g->route_channel;
    v->destination = g->route_destination;
    if (g->bend) {
        int bend = clamp(8192 + (g->bend * 8192) / 200, 0, 16383);
        if (!emit(e, t, 0xe0 | v->channel, bend & 127, bend >> 7, frame)) return;
        v->bent = 1;
    }
    int velocity = g->velocity;
    if (g->count > 1)
        velocity = (int)lround(g->velocity + (g->end_velocity - g->velocity) * (double)index / (g->count - 1));
    if (emit(e, t, 0x90 | v->channel, g->note, clamp(velocity, 1, 127), frame)) {
        v->note = g->note;
        v->end = at + g->spacing * g->gate / 100.0;
    } else (void)release(e, t, frame);
}

int tb_rel_reference_span(TbEngine *e, int t, const TbRelTimelineEvent *events,
                          size_t count, double start, double end, double spb, int frames) {
    if (!e || t<0 || t>=TB_TRACKS || (!events && count) || !isfinite(start) || !isfinite(end) ||
        !isfinite(spb) || start<0 || end<start || spb<=0 || frames<=0) return 0;
    const TbTrack *tr=&e->pattern.track[t];
    if (!tr->length || tr->length>TB_STEPS) return 0;
    for (size_t i=0;i<count;++i) {
        const TbRelTimelineEvent *item=&events[i];
        if (!isfinite(item->note.beat) || item->note.beat<0 || item->note.track!=t ||
            item->note.row>=tr->length || item->note.cycle<0 ||
            item->note.cycle>(INT64_MAX-item->note.row)/tr->length || item->kind>TB_REL_TIMELINE_MOVED ||
            (i && item->note.beat<events[i-1].note.beat)) return 0;
    }
    double dur=tb_division_beats(tr->division);
    TbVoice *v=&e->voice[t]; TbGroup *g=&e->group[t];
    size_t index=0; int blocked=0;
    while (index<count && events[index].note.beat<start-EPSILON) ++index;
    for (;;) {
        double event=index<count ? events[index].note.beat : HUGE_VAL;
        double off=!blocked && v->note>=0 ? fmax(v->end,start) : HUGE_VAL;
        double next_hit=HUGE_VAL;
        while (!blocked && g->active) {
            next_hit=g->start+g->next*g->spacing;
            if (g->next>=g->count || next_hit>=g->end-EPSILON) { g->active=0; next_hit=HUGE_VAL; }
            else if (next_hit<start-EPSILON) { ++g->next; continue; }
            break;
        }
        double next=fmin(event,fmin(off,next_hit));
        if (next>=end-EPSILON) break;
        int frame=offset_for(next,start,0,spb,frames);
        if (off<=event+EPSILON && off<=next_hit+EPSILON) {
            if (!release(e,t,frame)) blocked=1;
        } else if (event<=next_hit+EPSILON) {
            const TbRelTimelineEvent *item=&events[index++];
            long long k=item->note.cycle*tr->length+item->note.row;
            if (item->kind==TB_REL_TIMELINE_SOURCE) relationship_source_boundary(e,t,k,dur);
            else if (!blocked) {
                boundary(e,t,k,event,dur,frame);
                if (item->kind==TB_REL_TIMELINE_MOVED && g->active && !g->spans_rests) {
                    /* Keep the original roll window relative to the attack,
                     * even when it moves beyond its old next-grid boundary. */
                    double old_at=step_time(e,t,k,dur,e->pattern.swing);
                    double width=swung_grid(k+1,dur,e->pattern.swing)-old_at;
                    g->end=event+fmax(width,dur*0.000001);
                }
            }
        } else hit(e,t,next_hit,frame);
    }
    return 1;
}

typedef struct {
    long long k, skipped, chosen;
    double dur, boundary, off, hit;
    int blocked, moved_index, moved_late;
} TbTrackCursor;

/* Shared outputs: order note-off, step, then retrigger chronologically across all tracks. */
static void span(TbEngine *e, double start, double end, double base, double spb, int frames) {
    if (end <= start) return;
    TbTrackCursor cursor[TB_TRACKS];
    for (int t = 0; t < TB_TRACKS; ++t) {
        double dur = tb_division_beats(e->pattern.track[t].division);
        long long k = (long long)floor(start / dur) - 2;
        cursor[t] = (TbTrackCursor){.k = k < 0 ? 0 : k, .skipped = -1, .dur = dur};
    }
    for (;;) {
        double best = end;
        int track = -1, kind = -1;
        for (int t = 0; t < TB_TRACKS; ++t) {
            TbTrackCursor *c = &cursor[t];
            TbVoice *v = &e->voice[t]; TbGroup *g = &e->group[t];
            /* A step can be early by half a step or late by a full step after
             * swing and microtiming. Adjacent steps may therefore cross; choose
             * their actual time order rather than dropping the earlier event. */
            for (;;) {
                if (c->k == c->skipped) { ++c->k; c->skipped = -1; }
                c->boundary = step_time(e, t, c->k, c->dur, e->pattern.swing);
                if (c->boundary >= start - EPSILON) break;
                ++c->k;
            }
            c->chosen = c->k;
            if (c->skipped != c->k + 1) {
                double following = step_time(e, t, c->k + 1, c->dur, e->pattern.swing);
                if (following >= start - EPSILON && following < c->boundary - EPSILON) {
                    c->boundary = following; c->chosen = c->k + 1;
                }
            }
            c->off = !c->blocked && v->note >= 0 ? fmax(v->end, start) : HUGE_VAL;
            c->hit = HUGE_VAL;
            while (!c->blocked && g->active) {
                c->hit = g->start + g->next * g->spacing;
                if (g->next >= g->count || c->hit >= g->end - EPSILON) {
                    g->active = 0; c->hit = HUGE_VAL;
                } else if (c->hit < start - EPSILON) {
                    ++g->next; continue;
                }
                break;
            }
            double candidates[] = {c->off, c->boundary, c->hit};
            for (int type = 0; type < 3; ++type) {
                double time = candidates[type];
                if (time < best - EPSILON || (fabs(time - best) <= EPSILON && (kind < 0 || type < kind))) {
                    best = time; track = t; kind = type;
                }
            }
        }
        if (track < 0 || best >= end - EPSILON) break;
        TbTrackCursor *c = &cursor[track];
        int frame = offset_for(best, start, base, spb, frames);
        if (kind == 0) {
            if (!release(e, track, frame)) c->blocked = 1;
        } else if (kind == 1) {
            relationship_source_boundary(e, track, c->chosen, c->dur);
            if (!c->blocked) boundary(e, track, c->chosen, c->boundary, c->dur, frame);
            if (c->chosen == c->k) ++c->k; else c->skipped = c->chosen;
        } else {
            hit(e, track, c->hit, frame);
        }
    }
}

static double groove_reach(const TbRelRule *r, const TbRelTimeUnits *units, double step) {
    return floor(r->reach * (r->reach_unit == TB_REL_STEPS ? step :
                             relationship_time_unit(units, r->reach_unit)) / step + EPSILON);
}

int tb_rel_timing_support(const TbEngine *e, const TbRelRule *r) {
    if (r->source_track == r->target_track) return TB_TIMING_SELF;
    if (r->period_unit >= TB_REL_SOURCE_EVENTS || r->duration_unit >= TB_REL_SOURCE_EVENTS ||
        (r->offset && r->offset_unit >= TB_REL_SOURCE_EVENTS) ||
        (r->variation_mode == TB_REL_EVOLVE && r->variation_unit >= TB_REL_SOURCE_EVENTS))
        return TB_TIMING_COUNTED;
    if (r->behaviour != TB_REL_GROOVE) return TB_TIMING_READY;
    TbRelTimeUnits units = relationship_units(e, r);
    double step = tb_division_beats(e->pattern.track[r->target_track].division);
    return groove_reach(r, &units, step) > TB_GROOVE_REACH ? TB_TIMING_REACH_LIMIT : TB_TIMING_READY;
}

int tb_rel_timing_active(const TbEngine *e, const TbRelRule *r) {
    return r->enabled && r->amount && r->chance &&
        (r->behaviour == TB_REL_BORROW || (r->behaviour == TB_REL_GROOVE && r->reach)) &&
        tb_rel_timing_support(e, r) == TB_TIMING_READY;
}

static void groove_plan(TbEngine *e, int t, const TbRelRule *rule, double start, double end) {
    TbGrooveWorkspace *work = e->groove;
    TbGrooveTrack *cache = &work->track[t];
    const TbTrack *target = &e->pattern.track[t];
    if (cache->target.length != target->length || cache->target.division != target->division) {
        /* Grid identities change with track length or division. */
        cache->delayed_count = 0;
        cache->has_timed = 0;
        memset(work->committed.valid[t], 0, sizeof work->committed.valid[t]);
    }
    if (!rule || target->muted) {
        cache->count = 0;
        cache->end = 0;
        cache->target.length = target->length;
        cache->target.division = target->division;
        return;
    }
    work->in_use = 1;
    cache->has_timed = 1;
    const TbTrack *source = &e->pattern.track[rule->source_track];
    TbRelTimeUnits units = relationship_units(e, rule);
    double origin = relationship_variation_origin(e, rule, relationship_time_unit(&units, rule->variation_unit));
    double step = tb_division_beats(target->division);
    double guard = groove_reach(rule, &units, step) + 2;
    double first = fmax(0, (floor(start / step) - guard) * step);
    double last = (ceil(end / step) + guard) * step;
    if (cache->end && first >= cache->start - EPSILON && last <= cache->end + EPSILON &&
        tb_rel_rule_equal(&cache->rule, rule) && cache->variation_origin == origin &&
        cache->units.origin == units.origin && cache->units.step == units.step &&
        cache->units.beat == units.beat && cache->units.bar == units.bar &&
        cache->swing == e->pattern.swing && cache->morph_state == e->morph_state &&
        cache->morph_start == e->morph_start && cache->morph_end == e->morph_end &&
        cache->morph_mode == e->morph_mode && cache->morph_target == e->morph_target &&
        cache->morph_seed == e->morph_seed &&
        !memcmp(&cache->source, source, sizeof *source) && !memcmp(&cache->target, target, sizeof *target)) return;
    cache->count = 0;
    cache->start = first;
    cache->end = last + 8 * step;
    cache->source = *source;
    cache->target = *target;
    cache->rule = *rule;
    cache->units = units;
    cache->variation_origin = origin;
    cache->swing = e->pattern.swing;
    cache->morph_state = e->morph_state;
    cache->morph_start = e->morph_start;
    cache->morph_end = e->morph_end;
    cache->morph_mode = e->morph_mode;
    cache->morph_target = e->morph_target;
    cache->morph_seed = e->morph_seed;
    double plan_end = cache->end;
    if (e->morph_state == 2) {
        double reach = (guard - 2) * step;
        double limit = e->morph_end - fmax(2 * reach + step,
                                            3 * reach + tb_division_beats(source->division));
        plan_end = fmin(plan_end, limit);
    }
    if (plan_end <= first) return;
    size_t count = 0;
    if (tb_rel_groove_window(e, rule, &units, origin, first, plan_end, &work->scratch, work->plan,
                            TB_REL_WINDOW_TARGET_MAX, &count) != TB_REL_WINDOW_OK) return;
    for (size_t i = 0; i < count; ++i) {
        TbRelNote *original = &work->scratch.target[i];
        original->beat = tb_rel_sound_time(original, step, cache->swing);
        work->plan[i].beat = tb_rel_sound_time(&work->plan[i], step, cache->swing);
    }
    /* Protect original attack positions after swing and microtiming as well
     * as on the straight grid. Resolve competition in grid identity order. */
    for (size_t i = 0; i < count; ++i) {
        double original = work->scratch.target[i].beat, due = work->plan[i].beat;
        work->scratch.schedule[i] = (uint8_t)(isfinite(original) && isfinite(due) && fabs(original - due) > EPSILON);
        if (!work->scratch.schedule[i]) continue;
        for (size_t j = 0; j < count; ++j) {
            double other = work->scratch.target[j].beat;
            if (j != i && (fabs(other - original) <= EPSILON || fabs(other - due) <= EPSILON)) {
                work->scratch.schedule[i] = 0;
                break;
            }
        }
    }
    for (size_t i = 0; i < count; ++i) if (work->scratch.schedule[i]) {
        for (size_t j = 0; j < i; ++j) if (work->scratch.schedule[j] &&
            fabs(work->plan[i].beat - work->plan[j].beat) <= EPSILON) {
            work->scratch.schedule[i] = 0;
            break;
        }
        if (!work->scratch.schedule[i]) continue;
        const TbRelNote *note = &work->plan[i];
        int64_t k = note->cycle * target->length + note->row;
        if (k * step >= first - EPSILON && k * step < plan_end - EPSILON && cache->count < TB_GROOVE_CACHE) {
            double original = work->scratch.target[i].beat;
            double width = fmax(swung_grid(k + 1, step, cache->swing) - original, step * 0.000001);
            cache->move[cache->count++] = (TbGrooveMove){k, original, note->beat, width};
        }
    }
}

static void groove_moved_boundary(TbEngine *e, int t, TbGrooveMove move, double at, double dur, int frame) {
    const TbTrack *track = &e->pattern.track[t];
    const TbStep *step = play_step(e, t, (int)(move.step % track->length),
                                  swung_grid(move.step, dur, e->pattern.swing), dur, NULL);
    /* Deleting a delayed attack or replacing it with a note-off cancels the
     * attack. Any new explicit note-off keeps its own grid boundary. */
    if (track->muted || step->note < 0 || !step_condition(step, move.step / track->length)) return;
    TbGroup *group = &e->group[t];
    /* A live edit can put a newly written note on a committed move. Send
     * both attacks in order, using normal monophonic note-off handling. */
    if (group->active && !group->next && fabs(group->start - at) <= EPSILON)
        hit(e, t, at, frame);
    boundary(e, t, move.step, at, dur, frame);
    if (group->active && !group->spans_rests) group->end = at + move.legacy_width;
}

typedef struct {
    const TbRelRule *rule;
    double sounded, nominal;
    int pending;
} TbBorrowCursor;

static int borrow_selected(const TbEngine *e, const TbRelRule *r, int track, int row,
                           double nominal, double sounded) {
    TbRelTimeUnits units = relationship_units(e, r);
    uint32_t epoch;
    unsigned amount = (unsigned)(r->amount < 0 ? -r->amount : r->amount);
    return relationship_schedule(e, r, &units, nominal, sounded) == 1 &&
        relationship_epoch(e, r, &units, nominal, sounded, &epoch) &&
        tb_rel_selected(r->seed, epoch, (uint8_t)track, (uint8_t)row, amount) &&
        tb_rel_selected(r->seed ^ UINT32_C(0xa5a56c3d), epoch, (uint8_t)track, (uint8_t)row, r->chance);
}

static int borrow_source_available(const TbEngine *e, const TbRelRule *r, double nominal) {
    const TbTrack *source = &e->pattern.track[r->source_track];
    int played = r->source_mode == TB_REL_PLAYED;
    if (played && source->muted) return 0;
    if (e->morph_state != 2 || e->morph_mode != 2) return relationship_track_has_attack(source, played, source->length);
    TbRelNote nearest;
    return relationship_nearest_source(e, r, nominal, &nearest);
}

static void borrow_attack(TbEngine *e, int target, const TbBorrowCursor *borrow, double dur, int frame) {
    TbGroup *group = &e->group[target];
    /* A retained original or an already-committed move wins a same-time
     * collision when the amount is below 100% or a rule has just changed. */
    if (group->active && !group->next && fabs(group->start - borrow->sounded) <= EPSILON) return;
    const TbTrack *track = &e->pattern.track[target];
    if (track->muted) return;
    TbRelRule lookup = *borrow->rule;
    lookup.source_track = (uint8_t)target;
    lookup.source_mode = TB_REL_PLAYED;
    TbRelNote note;
    if (!relationship_nearest_source(e, &lookup, borrow->nominal, &note)) return;
    long long k = note.cycle * track->length + note.row;
    double original = step_time(e, target, k, dur, e->pattern.swing);
    double width = fmax(swung_grid(k + 1, dur, e->pattern.swing) - original, dur * 0.000001);
    boundary(e, target, k, borrow->sounded, dur, frame);
    if (!group->active) return;
    group->rel_beat = borrow->nominal;
    /* Original target rests stay on the grid, but cannot shorten the window
     * of a borrowed roll. A subsequent attack or explicit off can cut it. */
    if (!group->spans_rests) {
        group->end = borrow->sounded + width;
        group->spans_rests = 1;
    }
}

/* Rules need a shared order across tracks. Preserve the old scheduler for
 * projects with no rules, and merge each track's next event when rules are
 * enabled. At the same time, releases precede all steps, then all hits. */
static void relationship_ordered_span(TbEngine *e, double start, double end,
                                      double base, double spb, int frames) {
    if (end <= start) return;
    TbTrackCursor cursor[TB_TRACKS] = {{0}};
    TbBorrowCursor borrow[TB_TRACKS] = {{0}};
    int borrowing = 0;
    const TbRelRule *timing_rule[TB_TRACKS] = {0};
    for (int i = 0; i < TB_REL_RULES; ++i) {
        const TbRelRule *rule = &e->relationships.active.rule[i];
        if (!timing_rule[rule->target_track] && (e->groove || rule->behaviour == TB_REL_BORROW) &&
            tb_rel_timing_active(e, rule)) timing_rule[rule->target_track] = rule;
    }
    for (int t = 0; t < TB_TRACKS; ++t) {
        const TbRelRule *rule = timing_rule[t];
        if (rule && rule->behaviour == TB_REL_BORROW) { borrow[t].rule = rule; borrowing = 1; }
        if (e->groove && ((rule && !borrow[t].rule) || e->groove->track[t].has_timed))
            groove_plan(e, t, borrow[t].rule ? NULL : rule, start, end);
        cursor[t].dur = tb_division_beats(e->pattern.track[t].division);
        cursor[t].k = (long long)floor(start / cursor[t].dur) - 2;
        if (cursor[t].k < 0) cursor[t].k = 0;
        cursor[t].skipped = -1;
    }
    for (;;) {
        double best = HUGE_VAL; int track = -1, kind = -1;
        for (int t = 0; t < TB_TRACKS; ++t) {
            TbTrackCursor *c = &cursor[t]; TbVoice *v = &e->voice[t]; TbGroup *g = &e->group[t];
            for (;;) {
                if (c->k == c->skipped) { ++c->k; c->skipped = -1; }
                c->boundary = step_time(e, t, c->k, c->dur, e->pattern.swing);
                if (c->boundary >= start - EPSILON) break;
                ++c->k;
            }
            c->chosen = c->k;
            if (c->skipped != c->k + 1) {
                double following = step_time(e, t, c->k + 1, c->dur, e->pattern.swing);
                if (following >= start - EPSILON && following < c->boundary - EPSILON) {
                    c->boundary = following; c->chosen = c->k + 1;
                }
            }
            c->off = !c->blocked && v->note >= 0 ? fmax(v->end, start) : HUGE_VAL;
            double moved = HUGE_VAL;
            c->moved_index = -1;
            if (e->groove && !c->blocked) {
                const TbGrooveTrack *groove = &e->groove->track[t];
                for (size_t i = 0; i < groove->delayed_count; ++i) {
                    double due = fmax(start, groove->delayed[i].due);
                    if (due < moved) {
                        moved = due;
                        c->moved_index = (int)i;
                        c->moved_late = 1;
                    }
                }
                for (size_t i = 0; i < groove->count; ++i) {
                    const TbGrooveMove *move = &groove->move[i];
                    if (move->due < start - EPSILON || move->due >= moved - EPSILON ||
                        move->due >= move->original - EPSILON ||
                        tb_rel_ledger_seen(&e->groove->committed, t, move->step)) continue;
                    moved = move->due;
                    c->moved_index = (int)i;
                    c->moved_late = 0;
                }
            }
            c->hit = HUGE_VAL;
            while (!c->blocked && g->active) {
                c->hit = g->start + g->next * g->spacing;
                if (g->next >= g->count || c->hit >= g->end - EPSILON) {
                    g->active = 0; c->hit = HUGE_VAL;
                } else if (c->hit < start - EPSILON) { ++g->next; continue; }
                break;
            }
            double candidates[] = {c->off, c->boundary, moved,
                                   borrow[t].pending ? borrow[t].sounded : HUGE_VAL, c->hit};
            for (int type = 0; type < 5; ++type) {
                double time = candidates[type];
                if (time < best - EPSILON || (fabs(time - best) <= EPSILON && (kind < 0 || type < kind))) {
                    best = time; track = t; kind = type;
                }
            }
        }
        if (track < 0 || best >= end - EPSILON) break;
        TbTrackCursor *c = &cursor[track];
        int frame = offset_for(best, start, base, spb, frames);
        if (kind == 0) {
            if (!release(e, track, frame)) c->blocked = 1;
        } else if (kind == 1) {
            relationship_source_boundary(e, track, c->chosen, c->dur);
            int suppress = 0;
            if (borrowing) {
                const TbTrack *tr = &e->pattern.track[track];
                int row = (int)(c->chosen % tr->length);
                double nominal = c->chosen * c->dur;
                const TbStep *step = play_step(e, track, row, swung_grid(c->chosen, c->dur, e->pattern.swing), c->dur, NULL);
                if (step->note >= 0) {
                    int played = !tr->muted && step_condition(step, c->chosen / tr->length);
                    const TbRelRule *own = borrow[track].rule;
                    if (played && own && borrow_selected(e, own, track, row, nominal, best) &&
                        borrow_source_available(e, own, nominal)) suppress = 1;
                    /* Borrow from the original grid, so generated output
                     * cannot feed back into other rhythm rules. */
                    for (int t = 0; t < TB_TRACKS; ++t) {
                        const TbRelRule *rule = borrow[t].rule;
                        if (!rule || rule->source_track != track || (!played && rule->source_mode == TB_REL_PLAYED) ||
                            !borrow_selected(e, rule, track, row, nominal, best)) continue;
                        borrow[t].nominal = nominal;
                        borrow[t].sounded = best;
                        borrow[t].pending = 1;
                    }
                }
            }
            if (e->groove && e->groove->track[track].has_timed) {
                const TbTrack *tr = &e->pattern.track[track];
                const TbStep *step = play_step(e, track, (int)(c->chosen % tr->length),
                                              swung_grid(c->chosen, c->dur, e->pattern.swing), c->dur, NULL);
                if (step->note >= 0 && !tr->muted && step_condition(step, c->chosen / tr->length)) {
                    TbGrooveTrack *groove = &e->groove->track[track];
                    suppress |= tb_rel_ledger_seen(&e->groove->committed, track, c->chosen);
                    for (size_t i = 0; !suppress && i < groove->count; ++i) {
                        TbGrooveMove move = groove->move[i];
                        if (move.step != c->chosen || move.due <= best + EPSILON ||
                            groove->delayed_count == TB_GROOVE_CACHE) continue;
                        groove->delayed[groove->delayed_count++] = move;
                        suppress = 1;
                    }
                    tb_rel_ledger_mark(&e->groove->committed, track, c->chosen);
                }
            }
            if (!suppress && !c->blocked) boundary(e, track, c->chosen, c->boundary, c->dur, frame);
            if (c->chosen == c->k) ++c->k; else c->skipped = c->chosen;
        } else if (kind == 2) {
            TbGrooveTrack *groove = &e->groove->track[track];
            TbGrooveMove move;
            if (c->moved_late) {
                move = groove->delayed[c->moved_index];
                groove->delayed[c->moved_index] = groove->delayed[--groove->delayed_count];
            } else {
                move = groove->move[c->moved_index];
                tb_rel_ledger_mark(&e->groove->committed, track, move.step);
            }
            if (!c->blocked) groove_moved_boundary(e, track, move, best, c->dur, frame);
        } else if (kind == 3) {
            borrow[track].pending = 0;
            if (!c->blocked) borrow_attack(e, track, &borrow[track], c->dur, frame);
        } else hit(e, track, c->hit, frame);
    }
}

static int relationships_enabled(const TbEngine *e) {
    for (int i = 0; i < TB_REL_RULES; ++i) if (e->relationships.active.rule[i].enabled) return 1;
    return 0;
}

static void playback_span(TbEngine *e, double start, double end, double base, double spb, int frames) {
    e->rel_processing = relationships_enabled(e);
    if (e->rel_processing || (e->groove && e->groove->in_use)) relationship_ordered_span(e, start, end, base, spb, frames);
    else span(e, start, end, base, spb, frames);
}

/* Split the block at the launch/morph end so notes before and after a bar
 * transition use the right pattern. Failed note-offs remain pending. */
static void transition_span(TbEngine *e, double start, double end, double base, double spb, int frames) {
    if (e->morph_state != 2 || e->morph_end >= end - EPSILON) {
        playback_span(e, start, end, base, spb, frames);
        return;
    }
    double split = fmax(start, e->morph_end);
    if (split > start + EPSILON) playback_span(e, start, split, base, spb, frames);
    int frame = offset_for(split, start, base, spb, frames);
    if (!select_pattern(e, e->morph_target, 1, frame)) return;
    e->morph_state = 0;
    playback_span(e, split, end, base + split - start, spb, frames);
}

/* Quantized edits take effect at their exact logical beat, including when a
 * host audio block straddles the boundary. The no-edit path stays unchanged. */
static void relationship_span(TbEngine *e, double start, double end, double base, double spb, int frames) {
    if (!e->relationships.pending) {
        transition_span(e, start, end, base, spb, frames);
        return;
    }
    while (start < end - EPSILON) {
        tb_rel_runtime_commit(&e->relationships, start);
        double next = tb_rel_runtime_next(&e->relationships);
        if (next >= end - EPSILON) {
            transition_span(e, start, end, base, spb, frames);
            break;
        }
        if (next <= start + EPSILON) {
            /* commit uses the same tolerance, so this should not persist */
            tb_rel_runtime_commit(&e->relationships, next);
            continue;
        }
        transition_span(e, start, next, base, spb, frames);
        base += next - start;
        start = next;
    }
}

static TbRelClock relationship_clock(const TbEngine *e, const TbClock *c) {
    TbRelClock clock = {0};
    int num = c->time_sig_numerator, den = c->time_sig_denominator;
    int meter_valid = num >= 1 && num <= 32 && den >= 1 && den <= 32 && !(den & (den - 1));
    if (!meter_valid) { num = 4; den = 4; }
    clock.position = c->ppq + e->loop_offset;
    clock.beat_beats = 4.0 / den;
    clock.bar_beats = num * clock.beat_beats;
    double bar = meter_valid && c->bar_valid && isfinite(c->bar_start) && c->bar_start <= c->ppq + EPSILON &&
                 c->bar_start + clock.bar_beats > c->ppq - EPSILON ? c->bar_start :
                 floor(c->ppq / clock.bar_beats) * clock.bar_beats;
    clock.bar_origin = clock.beat_origin = bar + e->loop_offset;
    clock.playing = 1;
    for (int t = 0; t < TB_TRACKS; ++t) clock.step_beats[t] = tb_division_beats(e->pattern.track[t].division);
    return clock;
}

int tb_relationship_edit(TbEngine *e, int rule, const TbRelRule *value) {
    if (!e) return 0;
    TbRelClock clock = e->rel_clock;
    clock.playing = e->rel_clock.playing && !e->suspended;
    if (clock.playing && e->high_water_valid) clock.position = e->sent_to + e->loop_offset;
    return tb_rel_runtime_edit(&e->relationships, rule, value, &clock);
}

void tb_stop(TbEngine *e) {
    tb_cancel_morph(e);
    release_all(e, 0); cancel_groups(e);
    reset_groove(e);
    /* A pattern change also calls tb_stop. Preserve its source history on
     * the new host-relative timeline rather than resetting its note count. */
    tb_rel_runtime_shift_sources(&e->relationships, e->loop_offset);
    for (int i = 0; i < TB_REL_RULES; ++i)
        if (e->relationships.pending & (UINT32_C(1) << i)) e->relationships.apply_at[i] -= e->loop_offset;
    if (e->rel_clock.playing) {
        e->rel_performance_offset += e->loop_offset;
        e->rel_clock.position -= e->loop_offset;
        e->rel_clock.bar_origin -= e->loop_offset;
        e->rel_clock.beat_origin -= e->loop_offset;
    } else e->rel_performance_offset = 0;
    e->running = e->high_water_valid = e->loop_pending = e->have_last_ppq = 0; e->loop_offset = 0;
    for (int t = 0; t < TB_TRACKS; ++t) e->play_row[t] = -1;
}

void tb_process(TbEngine *e, const TbClock *c) {
    if (!c || !c->playing) {
        int waiting = c && !e->running && e->morph_state == 1;
        TbRelClock stopped = {0}; (void)tb_rel_runtime_rebase(&e->relationships, &stopped);
        tb_rel_runtime_reset_counts(&e->relationships); tb_rel_runtime_reset_sources(&e->relationships);
        e->relationships.sources_lost = 0;
        e->rel_clock.playing = 0;
        e->suspended = 0; tb_stop(e);
        if (waiting) e->morph_state = 1; /* armed while stopped */
        return;
    }
    if (!c->valid || c->frames <= 0 || !isfinite(c->sample_rate) || !isfinite(c->bpm) || !isfinite(c->ppq) ||
        c->sample_rate <= 0 || c->bpm <= 0 || c->ppq < 0) {
        tb_rel_runtime_reset_sources(&e->relationships); e->relationships.sources_lost=1;
        e->rel_clock.playing=0; tb_stop(e); return;
    }
    if (e->suspended) { release_all(e, 0); return; }
    double per_block = c->frames * c->bpm / (60.0 * c->sample_rate);
    double spb = 60.0 * c->sample_rate / c->bpm;
    double end = c->ppq + per_block;
    for (int t = 0; t < TB_TRACKS; ++t) {
        if (e->pattern.track[t].muted || ((e->voice[t].note >= 0 || e->voice[t].bent) &&
            (e->voice[t].track_channel != e->pattern.track[t].channel ||
             e->voice[t].track_destination != e->pattern.track[t].destination))) (void)release(e, t, 0);
    }
    int was_running = e->running;
    int predicted_wrap = e->loop_pending;
    if (predicted_wrap) {
        if (c->cycle_valid) {
            double near = fmax(0.01, 2.0 * per_block);
            if (c->ppq >= c->cycle_end - near && c->ppq < c->cycle_end) {
                e->last_ppq = c->ppq; e->have_last_ppq = 1; return;
            }
        }
        e->loop_pending = 0;
    }
    double near = fmax(0.01, 2.0 * per_block);
    int unanticipated_wrap = !predicted_wrap && e->have_last_ppq && c->cycle_valid &&
        c->cycle_end > c->cycle_start && e->last_ppq >= c->cycle_end - near &&
        c->ppq >= c->cycle_start && c->ppq < c->cycle_start + near && c->ppq < e->last_ppq;
    e->last_ppq = c->ppq; e->have_last_ppq = 1;
    double seek_gap = fmax(0.125, 4.0 * per_block);
    if (!e->running || !e->high_water_valid) {
        e->sent_to = c->ppq; e->loop_offset = 0;
        e->running = e->high_water_valid = 1;
    } else if (unanticipated_wrap || fabs(c->ppq - e->sent_to) > seek_gap) {
        int wrapped = unanticipated_wrap || (c->cycle_valid && c->cycle_end > c->cycle_start &&
                      e->sent_to >= c->cycle_end - 0.02 &&
                      c->ppq >= c->cycle_start && c->ppq < c->cycle_start + 0.02);
        if (wrapped) e->loop_offset += c->cycle_end - c->cycle_start;
        else {
            release_all(e, 0); cancel_groups(e); e->loop_offset = 0; tb_cancel_morph(e); reset_groove(e);
            e->rel_performance_offset = 0;
            tb_rel_runtime_reset_sources(&e->relationships);
            e->relationships.sources_lost = 1;
            TbRelClock clock = relationship_clock(e, c);
            (void)tb_rel_runtime_rebase(&e->relationships, &clock);
        }
        e->sent_to = wrapped ? fmax(c->cycle_start, c->ppq - 0.002) : c->ppq;
    }
    if (e->morph_state == 1) {
        int num = c->time_sig_numerator, den = c->time_sig_denominator;
        int meter_valid = num >= 1 && num <= 32 && den >= 1 && den <= 32 && !(den & (den - 1));
        if (!meter_valid) { num = 4; den = 4; }
        double beats = (double)num * 4.0 / den;
        double bar = meter_valid && c->bar_valid && isfinite(c->bar_start) && c->bar_start <= c->ppq + EPSILON &&
                     c->bar_start + beats > c->ppq - EPSILON ? c->bar_start : floor(c->ppq / beats) * beats;
        double start = bar + beats;
        if (e->morph_at_start && !was_running && fabs(c->ppq - bar) < 0.002) start = bar;
        static const int bars[] = {1, 2, 4, 8};
        e->morph_start = start + e->loop_offset;
        e->morph_end = e->morph_start + (e->morph_mode == 2 ? beats * bars[clamp(e->morph_bars, 0, 3)] : 0);
        e->morph_state = 2;
    }
    TbRelClock rule_clock = relationship_clock(e, c);
    if (e->relationships.pending && e->relationships.sources_lost && !was_running)
        (void)tb_rel_runtime_rebase(&e->relationships, &rule_clock);
    if (e->relationships.pending && e->rel_clock.playing) {
        int changed = fabs(e->rel_clock.beat_beats - rule_clock.beat_beats) > EPSILON ||
                      fabs(e->rel_clock.bar_beats - rule_clock.bar_beats) > EPSILON;
        for (int t = 0; t < TB_TRACKS; ++t)
            changed |= fabs(e->rel_clock.step_beats[t] - rule_clock.step_beats[t]) > EPSILON;
        if (changed) (void)tb_rel_runtime_rebase(&e->relationships, &rule_clock);
    }
    e->rel_clock = rule_clock;
    e->rel_beat_length = rule_clock.beat_beats; e->rel_bar_length = rule_clock.bar_beats;
    for (int t = 0; t < TB_TRACKS; ++t) {
        TbTrack *tr = &e->pattern.track[t];
        long long k = (long long)floor((c->ppq + e->loop_offset) / tb_division_beats(tr->division));
        e->play_row[t] = (int)(k % tr->length);
    }
    if (e->pattern.follow) e->pattern.page = (uint8_t)(e->play_row[e->pattern.selected_track] / TB_PAGE_ROWS);
    if (c->cycle_valid && c->cycle_end > c->cycle_start && c->ppq >= c->cycle_start &&
        c->ppq < c->cycle_end && end > c->cycle_end && e->sent_to <= c->cycle_end) {
        double before_wrap = c->cycle_end - c->ppq;
        relationship_span(e, e->sent_to + e->loop_offset, c->cycle_end + e->loop_offset,
             e->sent_to - c->ppq, spb, c->frames);
        /* The logical timeline remains continuous over a reported loop, so
         * early notes and their note-offs/retriggers can cross the wrap. */
        e->loop_offset += c->cycle_end - c->cycle_start;
        double after = c->cycle_start + end - c->cycle_end;
        relationship_span(e, c->cycle_start + e->loop_offset, after + e->loop_offset, before_wrap, spb, c->frames);
        e->sent_to = after; e->loop_pending = 1;
    } else if (end > e->sent_to) {
        relationship_span(e, e->sent_to + e->loop_offset, end + e->loop_offset, e->sent_to - c->ppq, spb, c->frames);
        e->sent_to = end;
    }
}
