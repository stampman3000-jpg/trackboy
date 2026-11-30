#include "tracker.h"

#include <math.h>
#include <string.h>

#define EPSILON 1e-10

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
    if (scale == TB_SCALE_MPC_DRUMS) return clamp(note, TB_MPC_DRUM_BASE, TB_MPC_DRUM_BASE + 15);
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
    int offset = (note % 12 - 4) % 12;
    return 16 + (offset < 0 ? offset + 12 : offset);
}

int tb_mpc_drum_wrap(int note) {
    int offset = (note - TB_MPC_DRUM_BASE) % 16;
    return TB_MPC_DRUM_BASE + (offset < 0 ? offset + 16 : offset);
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
int tb_core_release(TbEngine *e, int t, int frame) {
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
    for (int t = 0; t < TB_TRACKS; ++t) (void)tb_core_release(e, t, frame);
}

static void cancel_groups(TbEngine *e) {
    for (int t = 0; t < TB_TRACKS; ++t) e->group[t].active = 0;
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
    e->ext_hooks = tb_ext_hooks_get();
    tb_pattern_init(&e->pattern);
    for (int t = 0; t < TB_TRACKS; ++t) { e->voice[t].note = -1; e->play_row[t] = -1; }
    for (int i = 0; i < TB_PATTERNS; ++i) e->slots[i] = e->pattern;
    e->slot_used = 1;
    if (e->ext_hooks && e->ext_hooks->init) e->ext_hooks->init(e);
}

void tb_destroy(TbEngine *e) {
    if (!e) return;
    if (e->ext_hooks && e->ext_hooks->destroy) e->ext_hooks->destroy(e);
    e->ext = NULL;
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
    if (muted) { e->group[track].active = 0; (void)tb_core_release(e, track, 0); }
}

void tb_set_channel(TbEngine *e, int track, int channel) {
    track = clamp(track, 0, TB_TRACKS - 1); channel = clamp(channel, 0, 15);
    if (e->pattern.track[track].channel == channel) return;
    tb_checkpoint(e); e->group[track].active = 0; (void)tb_core_release(e, track, 0);
    e->pattern.track[track].channel = (uint8_t)channel;
}

void tb_set_destination(TbEngine *e, int track, uint64_t destination) {
    track = clamp(track, 0, TB_TRACKS - 1);
    if (e->pattern.track[track].destination == destination) return;
    tb_checkpoint(e); e->group[track].active = 0; (void)tb_core_release(e, track, 0);
    e->pattern.track[track].destination = destination;
}

void tb_set_length(TbEngine *e, int track, int length) {
    track = clamp(track, 0, TB_TRACKS - 1); length = clamp(length, 1, TB_STEPS);
    if (e->pattern.track[track].length == length) return;
    tb_checkpoint(e); e->group[track].active = 0; (void)tb_core_release(e, track, 0);
    e->pattern.track[track].length = (uint8_t)length;
}

void tb_set_division(TbEngine *e, int track, int division) {
    track = clamp(track, 0, TB_TRACKS - 1); division = clamp(division, 0, TB_DIVISIONS - 1);
    if (e->pattern.track[track].division == division) return;
    tb_checkpoint(e); e->group[track].active = 0; (void)tb_core_release(e, track, 0);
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

int tb_core_select_pattern_ex(TbEngine *e, int slot, int preserve_clock, int frame) {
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
        for (int t = 0; t < TB_TRACKS; ++t) if (!tb_core_release(e, t, frame)) released = 0;
        if (!released) return 0; /* retain original routing until every note is off */
    } else {
        tb_stop(e);
    }
    if (e->ext_hooks && e->ext_hooks->on_select_pattern)
        e->ext_hooks->on_select_pattern(e, slot, preserve_clock, frame);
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

void tb_select_pattern(TbEngine *e, int slot) {
    if (!e) return;
    (void)tb_core_select_pattern_ex(e, slot, 0, 0);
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
    length = clamp(length, 0, TB_ROLL_MAX_STEPS);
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
    e->group[track].active = 0; (void)tb_core_release(e, track, 0);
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

/* Layered Euclid for the MIDI engine: each step holds one note, so a "free voice" is a rest.
 * Pulse steps that are empty get the note; pulse steps already holding another note are skipped
 * and counted; steps off the pulse pattern are never touched. Returns steps written. */
int tb_euclidean_layer(TbEngine *e, int track, int pulses, int rotate, int note, int velocity, int *skipped) {
    track = clamp(track, 0, TB_TRACKS - 1);
    TbTrack *tr = &e->pattern.track[track];
    int length = clamp(tr->length, 1, TB_STEPS);
    pulses = clamp(pulses, 0, length); rotate %= length; if (rotate < 0) rotate += length;
    note = clamp(note, 0, 127); velocity = clamp(velocity, 1, 127);
    int written = 0, skips = 0, checkpointed = 0;
    for (int i = 0; i < length; ++i) {
        int pos = (i - rotate + length) % length;
        if (!(pulses && ((pos * pulses) % length < pulses))) continue;
        TbStep *s = &tr->step[i];
        if (s->note == note) continue;
        if (s->note != TB_REST) { ++skips; continue; }
        if (!checkpointed) { tb_checkpoint(e); checkpointed = 1; }
        s->note = (int16_t)note; s->velocity = (uint8_t)velocity;
        s->key_anchor = (uint8_t)(e->pattern.global_key ? e->pattern.global_root + 1 : 0);
        ++written;
    }
    if (skipped) *skipped = skips;
    return written;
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
    tb_checkpoint(e); e->group[t].active = 0; (void)tb_core_release(e, t, 0);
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
    e->group[t].active = 0; (void)tb_core_release(e, t, 0);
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

int tb_core_offset_for(double at, double start, double base, double spb, int frames) {
    return clamp((int)floor((base + at - start) * spb + 0.5), 0, frames - 1);
}

double tb_core_swung_grid(long long k, double dur, int swing) {
    return (k + ((k & 1) ? (swing - 50) / 50.0 : 0.0)) * dur;
}

static const TbStep *resolve_play_step(const TbEngine *e, int t, int row, double nominal, double duration,
                                       const TbTrack **velocity_track) {
    if (e->ext_hooks && e->ext_hooks->play_step)
        return e->ext_hooks->play_step(e, t, row, nominal, duration, velocity_track);
    const TbTrack *source_track = &e->pattern.track[t];
    if (velocity_track) *velocity_track = source_track;
    return &source_track->step[row];
}

int tb_core_step_condition(const TbStep *s, long long cycle) {
    if (!s->period) return 1;
    int phase = (int)(cycle % s->period);
    if (s->cycles & 0x10) return phase < 4 && (s->cycles & (1u << phase));
    return phase + 1 == s->offset;
}

double tb_core_step_time(const TbEngine *e, int t, long long k, double dur, int swing) {
    const TbTrack *tr = &e->pattern.track[t];
    double nominal = tb_core_swung_grid(k, dur, swing);
    const TbStep *step = resolve_play_step(e, t, (int)(k % tr->length), nominal, dur, NULL);
    double at = nominal + step->timing * dur / 100.0;
    return !k && at < 0 ? 0 : at;
}

/* Shared hit planning: the MIDI engine and the native clip writer both derive
 * roll / legacy-retrigger hits from here so they can never drift apart. */
void tb_plan_hits(TbGroup *g, const TbStep *s, double at, double dur, double next_grid,
                  int velocity, int roll_end_velocity) {
    g->spans_rests = s->roll_length != 0;
    g->start = at;
    if (g->spans_rests) {
        g->end = at + s->roll_length * dur;
        g->spacing = tb_rate_beats(s->rate);
        g->count = (int)ceil((g->end - g->start) / g->spacing - EPSILON);
        if (g->count < 1) g->count = 1;
        g->end_velocity = roll_end_velocity;
    } else {
        g->end = fmax(next_grid, at + dur * 0.000001);
        g->count = s->hits ? s->hits : 1;
        g->spacing = g->count > 1 ? tb_rate_beats(s->rate) : dur;
        g->end_velocity = velocity;
    }
}

int tb_group_velocity(const TbGroup *g, int index) {
    int velocity = g->velocity;
    if (g->count > 1)
        velocity = (int)lround(g->velocity + (g->end_velocity - g->velocity) * (double)index / (g->count - 1));
    return clamp(velocity, 1, 127);
}

int tb_step_hits(const TbStep *s, int velocity, int end_velocity, int gate_code, double at,
                 double dur, double next_grid, TbRollHit *out, int cap) {
    TbGroup g; memset(&g, 0, sizeof g);
    g.velocity = velocity; g.gate = gate_code;
    tb_plan_hits(&g, s, at, dur, next_grid, velocity, end_velocity);
    int n = 0;
    for (int i = 0; i < g.count && n < cap; ++i) {
        double hit = g.start + i * g.spacing;
        if (hit >= g.end - EPSILON) break;
        out[n].tick = (int64_t)lround(hit * 960.0);
        double len = g.spacing * tb_gate_code_to_pct(g.gate) / 100.0 * 960.0;
        out[n].len = (int64_t)lround(len) < 1 ? 1 : (int64_t)lround(len);
        out[n].velocity = tb_group_velocity(&g, i);
        ++n;
    }
    /* The MIDI engine is monophonic per track: the next hit cuts the previous one. */
    for (int i = 0; i + 1 < n; ++i)
        if (out[i + 1].tick > out[i].tick && out[i].len > out[i + 1].tick - out[i].tick)
            out[i].len = out[i + 1].tick - out[i].tick;
    return n;
}

void tb_core_boundary(TbEngine *e, int t, long long k, double at, double dur, int frame) {
    TbTrack *tr = &e->pattern.track[t];
    int row = (int)(k % tr->length); if (row < 0) row += tr->length;
    long long cycle = k / tr->length;
    const TbTrack *velocity_track;
    const TbStep *s = resolve_play_step(e, t, row, tb_core_swung_grid(k, dur, e->pattern.swing), dur, &velocity_track);
    TbGroup *g = &e->group[t];
    if (tr->muted || s->note == TB_REST) {
        if (tr->muted || !g->spans_rests) g->active = 0;
        return;
    }
    if (!tb_core_step_condition(s, cycle)) {
        if (!g->spans_rests) g->active = 0;
        return;
    }
    g->active = 0;
    if (s->note == TB_NOTE_OFF) { (void)tb_core_release(e, t, frame); return; }
    g->active = 1; g->start = at; g->next = 0;
    g->note = tb_pattern_step_pitch(&e->pattern, t, s);
    g->step_beat = k * dur; g->step_row = (uint8_t)row;
    g->route_channel = tr->channel; g->route_destination = tr->destination;
    int base_velocity = s->velocity ? s->velocity : velocity_track->default_velocity;
    g->velocity = tb_track_velocity(velocity_track, base_velocity);
    g->gate = s->gate ? s->gate : tr->default_gate; g->bend = s->bend;
    tb_plan_hits(g, s, at, dur, tb_core_swung_grid(k + 1, dur, e->pattern.swing), g->velocity,
                 tb_track_velocity(velocity_track, s->roll_end_velocity ? s->roll_end_velocity : base_velocity));
}

void tb_core_hit(TbEngine *e, int t, double at, int frame) {
    TbGroup *g = &e->group[t]; TbVoice *v = &e->voice[t];
    int index = g->next++;
    if (!tb_core_release(e, t, frame)) return;
    if (!index && e->ext_hooks && e->ext_hooks->on_hit) e->ext_hooks->on_hit(e, t, g, at);
    v->track_channel = e->pattern.track[t].channel;
    v->track_destination = e->pattern.track[t].destination;
    v->channel = g->route_channel;
    v->destination = g->route_destination;
    if (g->bend) {
        int bend = clamp(8192 + (g->bend * 8192) / 200, 0, 16383);
        if (!emit(e, t, 0xe0 | v->channel, bend & 127, bend >> 7, frame)) return;
        v->bent = 1;
    }
    int velocity = tb_group_velocity(g, index);
    if (emit(e, t, 0x90 | v->channel, g->note, velocity, frame)) {
        v->note = g->note;
        v->end = at + g->spacing * tb_gate_code_to_pct(g->gate) / 100.0;
    } else (void)tb_core_release(e, t, frame);
}

typedef struct {
    long long k, skipped, chosen;
    double dur, boundary, off, hit;
    int blocked;
} TbCoreCursor;

/* Shared outputs: order note-off, step, then retrigger chronologically across all tracks. */
void tb_core_span(TbEngine *e, double start, double end, double base, double spb, int frames) {
    if (end <= start) return;
    TbCoreCursor cursor[TB_TRACKS];
    for (int t = 0; t < TB_TRACKS; ++t) {
        double dur = tb_division_beats(e->pattern.track[t].division);
        long long k = (long long)floor(start / dur) - 2;
        cursor[t] = (TbCoreCursor){.k = k < 0 ? 0 : k, .skipped = -1, .dur = dur};
    }
    for (;;) {
        double best = end;
        int track = -1, kind = -1;
        for (int t = 0; t < TB_TRACKS; ++t) {
            TbCoreCursor *c = &cursor[t];
            TbVoice *v = &e->voice[t]; TbGroup *g = &e->group[t];
            for (;;) {
                if (c->k == c->skipped) { ++c->k; c->skipped = -1; }
                c->boundary = tb_core_step_time(e, t, c->k, c->dur, e->pattern.swing);
                if (c->boundary >= start - EPSILON) break;
                ++c->k;
            }
            c->chosen = c->k;
            if (c->skipped != c->k + 1) {
                double following = tb_core_step_time(e, t, c->k + 1, c->dur, e->pattern.swing);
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
        TbCoreCursor *c = &cursor[track];
        int frame = tb_core_offset_for(best, start, base, spb, frames);
        if (kind == 0) {
            if (!tb_core_release(e, track, frame)) c->blocked = 1;
        } else if (kind == 1) {
            if (e->ext_hooks && e->ext_hooks->on_source_boundary)
                e->ext_hooks->on_source_boundary(e, track, c->chosen, c->dur);
            if (!c->blocked) tb_core_boundary(e, track, c->chosen, c->boundary, c->dur, frame);
            if (c->chosen == c->k) ++c->k; else c->skipped = c->chosen;
        } else {
            tb_core_hit(e, track, c->hit, frame);
        }
    }
}

static void dispatch_span(TbEngine *e, double start, double end, double base, double spb, int frames) {
    if (e->ext_hooks && e->ext_hooks->process_span &&
        e->ext_hooks->process_span(e, start, end, base, spb, frames)) return;
    tb_core_span(e, start, end, base, spb, frames);
}

void tb_stop(TbEngine *e) {
    if (e->ext_hooks && e->ext_hooks->on_stop) e->ext_hooks->on_stop(e);
    release_all(e, 0); cancel_groups(e);
    e->running = e->high_water_valid = e->loop_pending = e->have_last_ppq = 0; e->loop_offset = 0;
    for (int t = 0; t < TB_TRACKS; ++t) e->play_row[t] = -1;
}

void tb_process(TbEngine *e, const TbClock *c) {
    if (!c || !c->playing) {
        if (e->ext_hooks && e->ext_hooks->on_process_stopped) e->ext_hooks->on_process_stopped(e, c);
        else { e->suspended = 0; tb_stop(e); }
        return;
    }
    if (!c->valid || c->frames <= 0 || !isfinite(c->sample_rate) || !isfinite(c->bpm) || !isfinite(c->ppq) ||
        c->sample_rate <= 0 || c->bpm <= 0 || c->ppq < 0) {
        if (e->ext_hooks && e->ext_hooks->on_process_invalid) e->ext_hooks->on_process_invalid(e);
        tb_stop(e); return;
    }
    if (e->suspended) { release_all(e, 0); return; }
    double per_block = c->frames * c->bpm / (60.0 * c->sample_rate);
    double spb = 60.0 * c->sample_rate / c->bpm;
    double end = c->ppq + per_block;
    for (int t = 0; t < TB_TRACKS; ++t) {
        if (e->pattern.track[t].muted || ((e->voice[t].note >= 0 || e->voice[t].bent) &&
            (e->voice[t].track_channel != e->pattern.track[t].channel ||
             e->voice[t].track_destination != e->pattern.track[t].destination))) (void)tb_core_release(e, t, 0);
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
            release_all(e, 0); cancel_groups(e); e->loop_offset = 0;
            if (e->ext_hooks && e->ext_hooks->on_process_seek) e->ext_hooks->on_process_seek(e, c);
        }
        e->sent_to = wrapped ? fmax(c->cycle_start, c->ppq - 0.002) : c->ppq;
    }
    if (e->ext_hooks && e->ext_hooks->on_process_block) e->ext_hooks->on_process_block(e, c, was_running);
    for (int t = 0; t < TB_TRACKS; ++t) {
        TbTrack *tr = &e->pattern.track[t];
        long long k = (long long)floor((c->ppq + e->loop_offset) / tb_division_beats(tr->division));
        e->play_row[t] = (int)(k % tr->length);
    }
    if (e->pattern.follow) e->pattern.page = (uint8_t)(e->play_row[e->pattern.selected_track] / TB_PAGE_ROWS);
    if (c->cycle_valid && c->cycle_end > c->cycle_start && c->ppq >= c->cycle_start &&
        c->ppq < c->cycle_end && end > c->cycle_end && e->sent_to <= c->cycle_end) {
        double before_wrap = c->cycle_end - c->ppq;
        dispatch_span(e, e->sent_to + e->loop_offset, c->cycle_end + e->loop_offset,
                      e->sent_to - c->ppq, spb, c->frames);
        e->loop_offset += c->cycle_end - c->cycle_start;
        double after = c->cycle_start + end - c->cycle_end;
        dispatch_span(e, c->cycle_start + e->loop_offset, after + e->loop_offset, before_wrap, spb, c->frames);
        e->sent_to = after; e->loop_pending = 1;
    } else if (end > e->sent_to) {
        dispatch_span(e, e->sent_to + e->loop_offset, end + e->loop_offset, e->sent_to - c->ppq, spb, c->frames);
        e->sent_to = end;
    }
}
