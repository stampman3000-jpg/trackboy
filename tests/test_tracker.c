#include "tracker.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

typedef struct { int port, status, a, b, offset; } Event;
typedef struct { Event event[4096]; int count, fail_off; } Log;

static int capture(void *ctx, int port, uint8_t status, uint8_t a, uint8_t b, int offset) {
    Log *l = ctx;
    if ((status & 0xf0) == 0x80 && l->fail_off) return 0;
    CHECK(l->count < (int)(sizeof l->event / sizeof l->event[0]));
    l->event[l->count++] = (Event){port, status, a, b, offset};
    return 1;
}

static TbClock clock_at(double ppq, int playing) {
    TbClock c = {.ppq=ppq, .bpm=120, .sample_rate=44100, .frames=128, .playing=playing, .valid=1};
    return c;
}

static void at(TbEngine *e, double pos) { TbClock c = clock_at(pos, 1); tb_process(e, &c); }
static void play_clock_to(TbEngine *e, TbClock *c, double until) {
    double block = c->frames * c->bpm / (60.0 * c->sample_rate);
    if (e->running && e->high_water_valid && e->sent_to < until) {
        double pos = e->sent_to;
        while (pos + block < until - 1e-9) {
            c->ppq = pos;
            tb_process(e, c);
            pos += block;
        }
    }
    c->ppq = until;
    tb_process(e, c);
}
static void play_to(TbEngine *e, double until) {
    TbClock c = clock_at(until, 1);
    play_clock_to(e, &c, until);
}
static void note(TbEngine *e, int track, int row, int pitch, int gate, int bend) {
    TbStep *s = &e->pattern.track[track].step[row];
    s->note = (int16_t)pitch; s->velocity = 100; s->gate = (uint8_t)gate; s->bend = (int16_t)bend;
}

static void start_and_offsets(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    note(&e, 0, 1, 64, 80, 0);
    at(&e, 0.249);
    CHECK(l.count == 1 && l.event[0].status == 0x90 && l.event[0].a == 64);
    CHECK(l.event[0].offset >= 21 && l.event[0].offset <= 23);
    at(&e, 0.2489); /* re-covered by host jitter: never replay */
    CHECK(l.count == 1);
    tb_stop(&e);
    CHECK(l.count == 2 && l.event[1].status == 0x80 && l.event[1].a == 64);
}

static void lowest_midi_note(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    tb_enter(&e, 0, 100); at(&e, 0);
    CHECK(l.count == 1 && l.event[0].status == 0x90 && l.event[0].a == 0);
    tb_stop(&e);
    CHECK(l.count == 2 && l.event[1].status == 0x80 && l.event[1].a == 0);
}

static void entry_is_not_playback_rate(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    tb_set_advance(&e, 4);
    tb_enter(&e, 60, 90);
    CHECK(e.pattern.selected_step == 4);
    tb_enter(&e, 67, 95);
    CHECK(e.pattern.selected_step == 8);
    at(&e, 0.0);
    CHECK(l.count == 1 && l.event[0].a == 60);
    play_to(&e, 0.25);
    CHECK(l.count == 2 && (l.event[1].status & 0xf0) == 0x80);
    play_to(&e, 0.50);
    CHECK(l.count == 2);
    play_to(&e, 1.0);
    CHECK(l.count == 3 && l.event[2].a == 67);
}

static void global_entry_advance(void) {
    Log l = {0}; TbEngine e, restored; tb_init(&e, capture, &l); tb_init(&restored, capture, &l);
    tb_set_advance(&e, 3);
    tb_enter(&e, 60, 90);
    CHECK(e.pattern.advance == 3 && e.pattern.selected_step == 3);
    e.pattern.track[1].length = 4;
    tb_select(&e, 1, 3); tb_enter(&e, 62, 90);
    CHECK(e.pattern.advance == 3 && e.pattern.selected_step == 2); /* same setting, different track length */
    tb_copy_track(&e); tb_select(&e, 2, 0); tb_paste_track(&e);
    CHECK(e.pattern.advance == 3);
    tb_set_advance(&e, 0); CHECK(e.pattern.advance == 0);
    CHECK(tb_undo(&e) && e.pattern.advance == 3);
    char state[8192]; CHECK(tb_save(&e, state, sizeof state)); CHECK(tb_load(&restored, state));
    CHECK(restored.pattern.advance == 3);
    tb_select(&restored, 7, 0); tb_enter(&restored, 65, 90);
    CHECK(restored.pattern.selected_step == 3);
}

static void eight_pattern_bank(void) {
    Log l = {0}; TbEngine e, restored; tb_init(&e, capture, &l); tb_init(&restored, capture, &l);
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        tb_select_pattern(&e, slot);
        tb_select(&e, slot, 0); tb_enter(&e, 48 + slot, 80 + slot);
        TbStep *s = &e.pattern.track[slot].step[0];
        s->timing = (int8_t)(slot * 5 - 20); s->timing_set = 1;
        s->period = 4; s->offset = 1; s->cycles = (uint8_t)(0x10 | (1u << (slot % 4)));
        e.pattern.track[slot].length = (uint8_t)(16 + slot);
        e.pattern.track[slot].destination = UINT64_C(0x1234567800000000) + (unsigned)slot;
    }
    tb_set_advance(&e, 3);
    char state[TB_STATE_CAP], corrupt[TB_STATE_CAP], small[8192];
    size_t len = tb_save(&e, state, sizeof state);
    CHECK(len > 60000 && len < sizeof state && !strncmp(state, "TB5:", 4));
    CHECK(!tb_save(&e, small, sizeof small));
    CHECK(tb_load(&restored, state) && restored.active_slot == 7 && restored.pattern.advance == 3);
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        tb_select_pattern(&restored, slot);
        TbStep *s = &restored.pattern.track[slot].step[0];
        CHECK(s->note == 48 + slot && s->velocity == 80 + slot && s->timing == slot * 5 - 20);
        CHECK(s->cycles == (0x10 | (1u << (slot % 4))) && restored.pattern.track[slot].length == 16 + slot);
        CHECK(restored.pattern.track[slot].destination == UINT64_C(0x1234567800000000) + (unsigned)slot);
        CHECK(restored.pattern.advance == 3);
    }
    TbPattern before = restored.pattern; int selected = restored.active_slot;
    memcpy(corrupt, state, len + 1); corrupt[20000] = corrupt[20000] == 'A' ? 'B' : 'A';
    CHECK(!tb_load(&restored, corrupt) && restored.active_slot == selected && !memcmp(&restored.pattern, &before, sizeof before));
    state[len - 1] = 0;
    CHECK(!tb_load(&restored, state) && restored.active_slot == selected && !memcmp(&restored.pattern, &before, sizeof before));
}

static void pattern_switch_releases_notes(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    note(&e, 0, 0, 60, 200, 0); at(&e, 0);
    CHECK(l.count == 1 && l.event[0].status == 0x90);
    tb_select_pattern(&e, 1);
    CHECK(l.count == 2 && l.event[1].status == 0x80 && e.voice[0].note == -1);
    tb_select_pattern(&e, 0); CHECK(e.pattern.track[0].step[0].note == 60);
}

static void full_eight_pattern_roundtrip(void) {
    Log l = {0}; TbEngine *e = malloc(sizeof *e), *restored = malloc(sizeof *restored);
    char *state = malloc(TB_STATE_CAP); CHECK(e && restored && state);
    tb_init(e, capture, &l); tb_init(restored, capture, &l);
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        tb_select_pattern(e, slot);
        for (int t = 0; t < TB_TRACKS; ++t) {
            TbTrack *tr = &e->pattern.track[t];
            tr->length = (uint8_t)(16 + (slot + t) % 49); tr->division = (uint8_t)((slot + t) % TB_DIVISIONS);
            tr->destination = UINT64_C(0x1234000000000000) + (unsigned)(slot * 8 + t);
            for (int i = 0; i < TB_STEPS; ++i) {
                TbStep *s = &tr->step[i];
                s->note = (int16_t)((slot * 41 + t * 7 + i) % 128);
                s->velocity = (uint8_t)(1 + (slot + t + i) % 127); s->gate = (uint8_t)(1 + (slot * 17 + i) % TB_GATE_MAX_CODE);
                s->timing = (int8_t)((slot * 13 + t + i) % 101 - 50); s->timing_set = 1;
                s->hits = (uint8_t)(1 + i % 8); s->rate = (uint8_t)(i % TB_RATES);
                s->period = 4; s->offset = 1; s->cycles = (uint8_t)(0x10 | ((slot + t + i) & 15));
            }
        }
    }
    tb_set_advance(e, 5);
    size_t len = tb_save(e, state, TB_STATE_CAP);
    CHECK(len > 60000 && len < TB_STATE_CAP && tb_load(restored, state));
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        TbPattern expected = slot == e->active_slot ? e->pattern : e->slots[slot];
        expected.advance = e->pattern.advance; expected.follow = e->pattern.follow; expected.audition = e->pattern.audition;
        tb_select_pattern(restored, slot);
        CHECK(!memcmp(&restored->pattern, &expected, sizeof expected));
    }
    free(state); free(restored); free(e);
}

static void previous_per_track_advance(void) {
    FILE *f = fopen("tests/fixtures/trackerboy-v3-per-track-advance.txt", "r"); CHECK(f);
    char old[8192]; CHECK(fgets(old, sizeof old, f)); fclose(f);
    old[strcspn(old, "\r\n")] = 0;
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l); CHECK(tb_load(&e, old));
    CHECK(e.pattern.selected_track == 1 && e.pattern.track[1].step[0].note == 64);
    CHECK(e.pattern.advance == 5); /* selected track's setting becomes global */
    tb_select(&e, 0, 0); tb_enter(&e, 60, 100); CHECK(e.pattern.selected_step == 5);
    tb_select(&e, 2, 0); tb_enter(&e, 62, 100); CHECK(e.pattern.selected_step == 5);
}

static void overlaps_bend_and_cleanup(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    note(&e, 0, 0, 60, 200, 100);
    note(&e, 0, 1, 60, 80, 0);
    at(&e, 0.0);
    CHECK(l.count == 2 && l.event[0].status == 0xe0 && l.event[1].status == 0x90);
    play_to(&e, 0.25);
    CHECK(l.count == 5);
    CHECK(l.event[2].status == 0x80 && l.event[2].a == 60);
    CHECK(l.event[3].status == 0xe0 && l.event[3].a == 0 && l.event[3].b == 64);
    CHECK(l.event[4].status == 0x90 && l.event[4].a == 60);
    tb_set_mute(&e, 0, 1);
    CHECK(l.count == 6 && l.event[5].status == 0x80);
    play_to(&e, 0.5);
    CHECK(l.count == 6);
    tb_set_mute(&e, 0, 0);
    at(&e, 4.0);
    CHECK(l.count == 8 && l.event[7].status == 0x90);
    tb_set_channel(&e, 0, 3);
    CHECK(l.count == 10 && l.event[8].status == 0x80 && l.event[9].status == 0xe0);
}

static void explicit_off_and_failed_send(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    note(&e, 0, 0, 60, 200, 0);
    note(&e, 0, 1, TB_NOTE_OFF, 80, 0);
    at(&e, 0);
    l.fail_off = 1;
    play_to(&e, 0.25);
    CHECK(e.voice[0].note == 60 && l.count == 1);
    l.fail_off = 0;
    TbClock stopped = clock_at(0.25, 0);
    tb_process(&e, &stopped);
    CHECK(e.voice[0].note == -1 && l.count == 2 && l.event[1].status == 0x80);

    tb_init(&e, capture, &l);
    l.count = 0;
    note(&e, 0, 0, 60, 200, 0);
    at(&e, 0);
    l.fail_off = 1;
    tb_set_mute(&e, 0, 1);
    at(&e, 0.01);
    CHECK(e.voice[0].note == 60 && l.count == 1);
    l.fail_off = 0;
    at(&e, 0.02);
    CHECK(e.voice[0].note == -1 && l.count == 2 && l.event[1].status == 0x80);
}

static void loop_and_locate(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    note(&e, 0, 0, 60, 80, 0);
    TbClock c = clock_at(3.999, 1);
    c.cycle_valid = 1; c.cycle_start = 0; c.cycle_end = 4;
    tb_process(&e, &c);
    CHECK(l.count == 1 && l.event[0].a == 60);
    CHECK(l.event[0].offset >= 21 && l.event[0].offset <= 23);
    c.ppq = 0.0048; tb_process(&e, &c);
    CHECK(l.count == 1); /* the split already emitted the loop-start note */
    c.ppq = 2.0; c.cycle_valid = 0; tb_process(&e, &c);
    CHECK(l.count == 2 && l.event[1].status == 0x80);
}

static void mid_song_and_track_ports(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    note(&e, 2, 14, 72, 80, 0);
    note(&e, 7, 14, 48, 80, 0);
    at(&e, 3.3);
    CHECK(l.count == 0);
    play_to(&e, 3.5);
    CHECK(l.count == 2 && l.event[0].port == 2 && l.event[1].port == 7);
    CHECK(l.event[0].status == 0x92 && l.event[1].status == 0x97);
    tb_stop(&e);
    CHECK(l.count == 4);
}

static void repeated_jittered_loops(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    for (int row = 0; row < TB_STEPS; ++row) note(&e, 0, row, 60 + row, 80, 0);
    const double block = 128.0 * 120.0 / (60.0 * 44100.0);
    const double jitter[] = {0.0, -0.0009, 0.0002, -0.0003, 0.0001};
    for (int i = 0; i * block < 200.0; ++i) {
        double pos = fmod(i * block, 4.0);
        pos += jitter[i % 5];
        if (pos < 0) pos = 0;
        if (pos >= 4) pos = 3.999999;
        TbClock c = clock_at(pos, 1);
        c.cycle_valid = 1; c.cycle_start = 0; c.cycle_end = 4;
        tb_process(&e, &c);
    }
    int ons = 0, expected = 60;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
        CHECK(l.event[i].a == expected);
        expected = 60 + (l.event[i].a - 60 + 1) % 16;
        ++ons;
    }
    if (ons < 800 || ons > 801) fprintf(stderr, "jittered loop note-ons: %d\n", ons);
    CHECK(ons >= 800 && ons <= 801);
    tb_stop(&e);
}

static void independent_tracks(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    e.pattern.track[0].length = 3;
    e.pattern.track[1].length = 5; e.pattern.track[1].division = 1; /* eighth notes */
    for (int i = 0; i < 3; ++i) note(&e, 0, i, 60 + i, 80, 0);
    for (int i = 0; i < 5; ++i) note(&e, 1, i, 72 + i, 80, 0);
    const double block = 128.0 * 120.0 / (60.0 * 44100.0);
    for (int i = 0; i * block < 2.0; ++i) at(&e, i * block);
    int n0 = 0, n1 = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
        if (l.event[i].port == 0) { CHECK(l.event[i].a == 60 + n0 % 3); ++n0; }
        if (l.event[i].port == 1) { CHECK(l.event[i].a == 72 + n1 % 5); ++n1; }
    }
    CHECK(n0 == 9 && n1 == 5); /* look-ahead includes the boundary at beat 2 */
}

typedef struct {
    struct { int status, note, velocity; double at; } event[1024];
    int count;
    double block_start, beats_per_frame;
} TimingLog;

static int capture_timing(void *ctx, int port, uint8_t status, uint8_t note_value, uint8_t velocity, int offset) {
    TimingLog *l = ctx; (void)port;
    CHECK(l->count < (int)(sizeof l->event / sizeof l->event[0]));
    l->event[l->count].status = status;
    l->event[l->count].note = note_value;
    l->event[l->count].velocity = velocity;
    l->event[l->count].at = l->block_start + offset * l->beats_per_frame;
    ++l->count;
    return 1;
}

static void timing_blocks(TbEngine *e, TimingLog *l, double until, int loop) {
    const double block = 128.0 * 120.0 / (60.0 * 44100.0);
    l->beats_per_frame = 120.0 / (60.0 * 44100.0);
    for (int i = 0; i * block < until; ++i) {
        l->block_start = i * block;
        TbClock c = clock_at(loop ? fmod(l->block_start, 1.0) : l->block_start, 1);
        if (loop) { c.cycle_valid = 1; c.cycle_start = 0; c.cycle_end = 1; }
        tb_process(e, &c);
    }
}

static void microtiming_positions(void) {
    TimingLog l = {0}; TbEngine e; tb_init(&e, capture_timing, &l);
    e.pattern.track[0].length = 4;
    for (int i = 0; i < 4; ++i) note(&e, 0, i, 60 + i, 80, 0);
    const int offsets[] = {-20, -20, 20, -10};
    const double expected[] = {0, 0.20, 0.55, 0.725};
    for (int i = 0; i < 4; ++i) {
        e.pattern.track[0].step[i].timing = (int8_t)offsets[i];
        e.pattern.track[0].step[i].timing_set = 1;
    }
    timing_blocks(&e, &l, 0.9, 0);
    int ons = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
        CHECK(ons < 4 && l.event[i].note == 60 + ons);
        CHECK(fabs(l.event[i].at - expected[ons]) < 0.0001);
        ++ons;
    }
    CHECK(ons == 4); /* row zero's early offset clamps to the start of playback */
}

static void microtiming_tempo_changes(void) {
    TimingLog l = {0}; TbEngine e; tb_init(&e, capture_timing, &l);
    e.pattern.track[0].length = 4;
    note(&e, 0, 1, 60, 80, 0); note(&e, 0, 3, 61, 80, 0);
    e.pattern.track[0].step[1].timing = -20; e.pattern.track[0].step[1].timing_set = 1;
    e.pattern.track[0].step[3].timing = 10; e.pattern.track[0].step[3].timing_set = 1;
    double position = 0;
    while (position < 0.9) {
        double bpm = position < 0.4 ? 120 : 80;
        TbClock c = clock_at(position, 1); c.bpm = bpm;
        l.block_start = position; l.beats_per_frame = bpm / (60.0 * 44100.0);
        tb_process(&e, &c);
        position += 128 * l.beats_per_frame;
    }
    const double expected[] = {0.2, 0.775};
    int ons = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
        CHECK(ons < 2 && fabs(l.event[i].at - expected[ons]) < 0.0001); ++ons;
    }
    CHECK(ons == 2);
}

static void coincident_microtiming(void) {
    TimingLog l = {0}; TbEngine e; tb_init(&e, capture_timing, &l);
    e.pattern.track[0].length = 4;
    note(&e, 0, 1, 60, 80, 0); note(&e, 0, 2, 62, 80, 0);
    e.pattern.track[0].step[1].timing = 50; e.pattern.track[0].step[1].timing_set = 1;
    e.pattern.track[0].step[2].timing = -50; e.pattern.track[0].step[2].timing_set = 1;
    timing_blocks(&e, &l, 0.6, 0);
    int ons = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
        CHECK(l.event[i].note == 62 && fabs(l.event[i].at - 0.375) < 0.0001); ++ons;
    }
    CHECK(ons == 1); /* on a monophonic track the later row wins an exact collision */
}

static void microtiming_retriggers_and_conditions(void) {
    TimingLog l = {0}; TbEngine e; tb_init(&e, capture_timing, &l);
    e.pattern.track[0].length = 4;
    note(&e, 0, 1, 60, 50, 0);
    TbStep *s = &e.pattern.track[0].step[1];
    s->timing = 40; s->timing_set = 1; s->hits = 4; s->rate = 3;
    timing_blocks(&e, &l, 0.6, 0);
    const double hits[] = {0.35, 0.4125, 0.475};
    int ons = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
        CHECK(ons < 3 && fabs(l.event[i].at - hits[ons]) < 0.0001); ++ons;
    }
    CHECK(ons == 3); /* the fourth hit would cross the next nominal row */

    memset(&l, 0, sizeof l); tb_init(&e, capture_timing, &l);
    e.pattern.track[0].length = 1; note(&e, 0, 0, 61, 80, 0);
    s = &e.pattern.track[0].step[0];
    s->timing = -20; s->timing_set = 1; s->period = 4; s->offset = 1; s->cycles = 0x17;
    timing_blocks(&e, &l, 1.05, 0);
    const double conditioned[] = {0, 0.20, 0.45, 0.95};
    ons = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
        CHECK(ons < 4 && fabs(l.event[i].at - conditioned[ons]) < 0.0001); ++ons;
    }
    CHECK(ons == 4); /* cycles 1, 2 and 3, then 1 again */
}

static void microtiming_across_host_loop(void) {
    TimingLog l = {0}; TbEngine e; tb_init(&e, capture_timing, &l);
    e.pattern.track[0].length = 4; note(&e, 0, 0, 60, 80, 0);
    e.pattern.track[0].step[0].timing = -20;
    e.pattern.track[0].step[0].timing_set = 1;
    timing_blocks(&e, &l, 1.3, 1);
    const double on_times[] = {0, 0.95}, off_times[] = {0.20, 1.15};
    int ons = 0, offs = 0;
    for (int i = 0; i < l.count; ++i) {
        if ((l.event[i].status & 0xf0) == 0x90) {
            CHECK(ons < 2 && fabs(l.event[i].at - on_times[ons]) < 0.0001); ++ons;
        } else if ((l.event[i].status & 0xf0) == 0x80) {
            CHECK(offs < 2 && fabs(l.event[i].at - off_times[offs]) < 0.0001); ++offs;
        }
    }
    CHECK(ons == 2 && offs == 2); /* the early note sustains across the loop */
}

static void microtiming_unanticipated_wrap(void) {
    TimingLog l = {0}; TbEngine e; tb_init(&e, capture_timing, &l);
    e.pattern.track[0].length = 4; note(&e, 0, 0, 60, 80, 0);
    e.pattern.track[0].step[0].timing = -20;
    e.pattern.track[0].step[0].timing_set = 1;
    l.beats_per_frame = 120.0 / (60.0 * 44100.0);
    TbClock c = clock_at(0.949, 1); c.cycle_valid = 1; c.cycle_start = 0; c.cycle_end = 1;
    l.block_start = 0.949; tb_process(&e, &c);
    CHECK(l.count == 1 && (l.event[0].status & 0xf0) == 0x90);
    c.ppq = 0.99; l.block_start = 0.99; tb_process(&e, &c);
    c.ppq = 0.002; l.block_start = 1.002; tb_process(&e, &c);
    CHECK(l.count == 1); /* a host wrap without a straddling block does not cut the early note */
    play_clock_to(&e, &c, 0.144);
    c.ppq = 0.149; l.block_start = 1.149; tb_process(&e, &c);
    CHECK(l.count == 2 && (l.event[1].status & 0xf0) == 0x80);
    CHECK(fabs(l.event[1].at - 1.15) < 0.0001);
}

static void microtiming_retriggers_across_loop(void) {
    TimingLog l = {0}; TbEngine e; tb_init(&e, capture_timing, &l);
    e.pattern.track[0].length = 4; note(&e, 0, 0, 60, 50, 0);
    TbStep *s = &e.pattern.track[0].step[0];
    s->timing = -20; s->timing_set = 1; s->hits = 4; s->rate = 3;
    timing_blocks(&e, &l, 1.2, 1);
    const double expected[] = {0, 0.0625, 0.125, 0.1875, 0.95, 1.0125, 1.075, 1.1375};
    int ons = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
        CHECK(ons < 8 && fabs(l.event[i].at - expected[ons]) < 0.0001); ++ons;
    }
    CHECK(ons == 8);
}

static void microtiming_jittered_loops(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    const int offsets[] = {-40, -20, 0, 20, 40};
    for (int row = 0; row < 16; ++row) {
        note(&e, 0, row, 60 + row, 80, 0);
        e.pattern.track[0].step[row].timing = (int8_t)offsets[row % 5];
        e.pattern.track[0].step[row].timing_set = 1;
    }
    const double block = 128.0 * 120.0 / (60.0 * 44100.0);
    const double jitter[] = {0, -0.0009, 0.0002, -0.0003, 0.0001};
    for (int i = 0; i * block < 40.0; ++i) {
        double pos = fmod(i * block, 4.0) + jitter[i % 5];
        if (pos < 0) pos = 0;
        if (pos >= 4) pos = 3.999999;
        TbClock c = clock_at(pos, 1); c.cycle_valid = 1; c.cycle_start = 0; c.cycle_end = 4;
        tb_process(&e, &c);
    }
    int ons = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
        CHECK(l.event[i].a == 60 + ons % 16); ++ons;
    }
    CHECK(ons >= 160 && ons <= 161);
    tb_stop(&e);
}

static void retrigger_and_conditions(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    e.pattern.track[0].length = 1;
    note(&e, 0, 0, 60, 50, 0);
    TbStep *s = &e.pattern.track[0].step[0];
    s->hits = 4; s->rate = 3; s->period = 2; s->offset = 2;
    const double block = 128.0 * 120.0 / (60.0 * 44100.0);
    for (int i = 0; i * block < 0.5; ++i) at(&e, i * block);
    int ons = 0, offs = 0;
    for (int i = 0; i < l.count; ++i) {
        if ((l.event[i].status & 0xf0) == 0x90) ++ons;
        if ((l.event[i].status & 0xf0) == 0x80) ++offs;
    }
    CHECK(ons == 4 && offs == 4); /* cycle one omitted, cycle two: complete group */
    tb_stop(&e);
    l.count = 0; s->period = s->offset = 0; s->hits = 8; s->rate = 1; /* 1/16 spacing */
    for (int i = 0; i * block < 0.25; ++i) at(&e, i * block);
    ons = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) ++ons;
    CHECK(ons == 2); /* step 2 starts in last look-ahead block; only one hit per step */
}

static void polymeter_through_host_loops(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    e.pattern.track[0].length = 2;
    note(&e, 0, 0, 60, 80, 0);
    e.pattern.track[0].step[0].period = 4;
    e.pattern.track[0].step[0].offset = 2;
    const double block = 128.0 * 120.0 / (60.0 * 44100.0);
    for (int i = 0; i * block < 8.0; ++i) {
        double pos = fmod(i * block, 1.0);
        if (i % 5 == 1 && pos > 0.001) pos -= 0.0009;
        TbClock c = clock_at(pos, 1); c.cycle_valid = 1; c.cycle_start = 0; c.cycle_end = 1;
        tb_process(&e, &c);
    }
    int ons = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) ++ons;
    CHECK(ons == 4); /* cycle 2 of 4 remains meaningful across one-beat host loops */
}

static void edits_and_save(void) {
    Log l = {0}; TbEngine e, restored; tb_init(&e, capture, &l); tb_init(&restored, capture, &l);
    tb_set_length(&e, 0, 64);
    tb_select(&e, 0, 63); tb_enter(&e, 100, 99);
    TbStep *s = &e.pattern.track[0].step[63];
    s->gate = 150; s->bend = -137; s->bend_set = 1; s->timing = -23; s->timing_set = 1;
    s->hits = 6; s->rate = 5; s->period = 4; s->offset = 2;
    tb_copy_step(&e); tb_select(&e, 2, 33); tb_paste_step(&e);
    CHECK(e.pattern.track[2].step[33].note == 100);
    tb_transpose(&e, -1, 0); CHECK(e.pattern.track[2].step[33].note == 99);
    CHECK(tb_undo(&e) && e.pattern.track[2].step[33].note == 100);
    CHECK(tb_redo(&e) && e.pattern.track[2].step[33].note == 99);
    char state[8192], broken[8192]; size_t len = tb_save(&e, state, sizeof state);
    CHECK(len > 0 && len < sizeof state && strlen(state) == len);
    CHECK(tb_load(&restored, state));
    CHECK(!memcmp(&e.pattern, &restored.pattern, sizeof e.pattern));
    strcpy(broken, state); broken[100] = broken[100] == 'A' ? 'B' : 'A';
    TbPattern before = restored.pattern;
    CHECK(!tb_load(&restored, broken));
    CHECK(!memcmp(&before, &restored.pattern, sizeof before));
    restored.pattern.track[0].step[0].note = 60;
    at(&restored, 0); CHECK(l.count == 0); /* restored state never starts by itself */
    TbClock stop = clock_at(0, 0); tb_process(&restored, &stop);
    at(&restored, 0); CHECK(l.count == 1 && l.event[0].a == 60);
}

static void full_state_roundtrip(void) {
    Log l = {0}; TbEngine e, restored; tb_init(&e, capture, &l); tb_init(&restored, capture, &l);
    for (int t = 0; t < TB_TRACKS; ++t) {
        TbTrack *tr = &e.pattern.track[t];
        tr->length = (uint8_t)(64 - t); tr->division = (uint8_t)(t % TB_DIVISIONS);
        tr->channel = (uint8_t)(15 - t); tr->muted = (uint8_t)(t % 2);
        tr->default_velocity = 127; tr->default_gate = TB_GATE_MAX_CODE; tr->bend_range = 24;
        for (int i = 0; i < TB_STEPS; ++i) {
            TbStep *s = &tr->step[i]; s->note = (int16_t)((i + t) % 128);
            s->velocity = 127; s->gate = TB_GATE_MAX_CODE; s->bend = (int16_t)(i % 2 ? 200 : -200); s->bend_set = 1;
            s->timing = (int8_t)(i % 2 ? 50 : -50); s->timing_set = 1;
            s->hits = 8; s->rate = 6; s->period = 16; s->offset = 16; s->cycles = 0x1f;
        }
    }
    e.pattern.advance = 16; e.pattern.selected_track = 7; e.pattern.selected_step = 127; e.pattern.page = 7;
    e.pattern.follow = e.pattern.audition = 1;
    char state[20480]; size_t n = tb_save(&e, state, sizeof state);
    CHECK(n > 6000 && n < sizeof state && !strncmp(state, "TBF:", 4) && tb_load(&restored, state));
    CHECK(!memcmp(&e.pattern, &restored.pattern, sizeof e.pattern));
    CHECK(!tb_save(&e, state, 128));
    /* 64-step-only patterns continue to emit compact legacy TB4: format. */
    for (int t = 0; t < TB_TRACKS; ++t) for (int i = 64; i < TB_STEPS; ++i) {
        memset(&e.pattern.track[t].step[i], 0, sizeof e.pattern.track[t].step[i]);
        e.pattern.track[t].step[i].note = TB_REST;
    }
    e.pattern.selected_step = 63; e.pattern.page = 3;
    n = tb_save(&e, state, 8192);
    CHECK(n > 6000 && n < 8192 && !strncmp(state, "TB4:", 4) && tb_load(&restored, state));
    CHECK(!memcmp(&e.pattern, &restored.pattern, sizeof e.pattern));
    /* Long gate curve: 1..100 = 1..100%, 101..162 = 1.5..32.0 steps (0.5-step clicks). */
    CHECK(tb_gate_code_to_pct(1) == 1 && tb_gate_code_to_pct(100) == 100);
    CHECK(tb_gate_code_to_pct(101) == 150 && tb_gate_code_to_pct(102) == 200);
    CHECK(tb_gate_code_to_pct(162) == 3200);
    CHECK(tb_gate_pct_to_code(80) == 80 && tb_gate_pct_to_code(150) == 101 && tb_gate_pct_to_code(3200) == 162);
    /* Verify MIDI engine holds a 32-step gate (code 162 = 8.0 beats at 1/16). */
    Log gl = {0}; TbEngine ge; tb_init(&ge, capture, &gl);
    tb_set_length(&ge, 0, 64);
    note(&ge, 0, 0, 48, TB_GATE_MAX_CODE, 0);
    at(&ge, 0.0);
    CHECK(gl.count == 1 && gl.event[0].status == 0x90 && gl.event[0].a == 48);
    CHECK(fabs(ge.voice[0].end - 8.0) < 1e-6);
}

static void microtiming_state_roundtrip(void) {
    Log l = {0}; TbEngine e, restored; tb_init(&e, capture, &l); tb_init(&restored, capture, &l);
    char state[8192]; CHECK(tb_save(&e, state, sizeof state));
    CHECK(!strncmp(state, "TB3:", 4)); /* no timing: readable by the previous Grid */
    TbStep *s = &e.pattern.track[2].step[3];
    s->bend = -137; s->bend_set = 1; s->timing_set = 1;
    for (int value = -50; value <= 50; ++value) {
        s->timing = (int8_t)value;
        CHECK(tb_save(&e, state, sizeof state) && !strncmp(state, "TB4:", 4));
        CHECK(tb_load(&restored, state));
        TbStep *saved = &restored.pattern.track[2].step[3];
        CHECK(saved->timing == value && saved->timing_set && saved->bend == -137 && saved->bend_set);
    }
}

static void four_cycle_switches(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    e.pattern.track[0].length = 1;
    note(&e, 0, 0, 60, 80, 0);
    TbStep *s = &e.pattern.track[0].step[0]; s->hits = 2; s->rate = 3;
    for (int i = 0; i < 4; ++i) CHECK(tb_cycle_on(s, i));
    tb_set_cycle(&e, 3, 0); /* loops 1, 2 and 3 on; loop 4 off */
    CHECK(s->period == 4 && s->cycles == 0x17);
    for (int i = 0; i < 4; ++i) CHECK(tb_cycle_on(s, i) == (i != 3));
    const double block = 128.0 * 120.0 / (60.0 * 44100.0);
    for (int i = 0; i * block < 0.99; ++i) at(&e, i * block);
    int ons = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) ++ons;
    CHECK(ons == 6); /* three complete two-hit groups, then a silent fourth cycle */
    CHECK(tb_undo(&e)); s = &e.pattern.track[0].step[0];
    for (int i = 0; i < 4; ++i) CHECK(tb_cycle_on(s, i));
    CHECK(tb_redo(&e)); s = &e.pattern.track[0].step[0];
    CHECK(s->cycles == 0x17);
}

static void all_cycle_combinations(void) {
    const double block = 128.0 * 120.0 / (60.0 * 44100.0);
    for (unsigned mask = 0; mask < 16; ++mask) {
        Log l = {0}; TbEngine e, restored;
        tb_init(&e, capture, &l); tb_init(&restored, capture, &l);
        e.pattern.track[0].length = 1;
        note(&e, 0, 0, 60, 80, 0);
        unsigned enabled = 0;
        for (int cycle = 0; cycle < 4; ++cycle) {
            if (mask & (1u << cycle)) ++enabled;
            else tb_set_cycle(&e, cycle, 0);
        }
        for (int cycle = 0; cycle < 4; ++cycle)
            CHECK(tb_cycle_on(&e.pattern.track[0].step[0], cycle) == !!(mask & (1u << cycle)));
        char state[8192]; CHECK(tb_save(&e, state, sizeof state)); CHECK(tb_load(&restored, state));
        for (int cycle = 0; cycle < 4; ++cycle)
            CHECK(tb_cycle_on(&restored.pattern.track[0].step[0], cycle) == !!(mask & (1u << cycle)));
        for (int i = 0; i * block < 1.99; ++i) at(&e, i * block);
        unsigned ons = 0;
        for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) ++ons;
        CHECK(ons == 2 * enabled); /* eight cycles: repeat the four-switch mask twice */
    }
}

static void load_previous_grid_version(void) {
    FILE *f = fopen("tests/fixtures/trackerboy-v2-state.txt", "r"); CHECK(f);
    char old[8192], next[8192]; CHECK(fgets(old, sizeof old, f)); fclose(f);
    old[strcspn(old, "\r\n")] = 0;
    Log l = {0}; TbEngine e, restored; tb_init(&e, capture, &l); tb_init(&restored, capture, &l);
    CHECK(tb_load(&e, old));
    TbStep *s = &e.pattern.track[0].step[63];
    CHECK(e.pattern.track[0].length == 64 && s->note == 74 && s->period == 4 && s->offset == 2);
    CHECK(s->bend == 37 && s->bend_set && !s->timing && !s->timing_set);
    CHECK(!s->cycles && !tb_cycle_on(s, 0) && tb_cycle_on(s, 1) && !tb_cycle_on(s, 2));
    tb_set_cycle(&e, 0, 1); /* turn legacy 2-of-4 into cycles 1 and 2 */
    CHECK(s->cycles == 0x13 && s->period == 4);
    CHECK(tb_save(&e, next, sizeof next) && !strncmp(next, "TB3:", 4));
    CHECK(tb_load(&restored, next) && restored.pattern.track[0].step[63].cycles == 0x13);
}

static void cursor_navigation(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    tb_select(&e, 0, 15); e.pattern.follow = 1;
    tb_navigate(&e, 0, 1);
    CHECK(e.pattern.selected_track == 0 && e.pattern.selected_step == 16 && e.pattern.page == 1 && !e.pattern.follow);
    tb_navigate(&e, -1, 0); CHECK(e.pattern.selected_track == 0);
    tb_navigate(&e, 1, 0); CHECK(e.pattern.selected_track == 1 && e.pattern.selected_step == 16);
    tb_navigate(&e, 100, 200); CHECK(e.pattern.selected_track == 7 && e.pattern.selected_step == TB_STEPS - 1 && e.pattern.page == TB_STEPS / TB_PAGE_ROWS - 1);
}

static void scales_and_bank_compatibility(void) {
    Log l = {0}; TbEngine e, restored; tb_init(&e, capture, &l); tb_init(&restored, capture, &l);
    TbTrack *tr = &e.pattern.track[0];
    tb_set_scale(&e, 0, 1); /* C major */
    CHECK(tb_scale_pitch(tr, 61, 1) == 62 && tb_scale_pitch(tr, 61, -1) == 60);
    tb_set_root(&e, 0, 2); /* D major */
    CHECK(tb_scale_pitch(tr, 65, 1) == 66 && tb_scale_pitch(tr, 65, -1) == 64);
    tb_enter(&e, 61, 100); CHECK(tr->step[0].note == 61); /* incoming keyboard is not quantized */
    tb_set_scale(&e, 0, TB_SCALE_RYTM);
    CHECK(tb_scale_pitch(tr, 0, 1) == 16 && tb_scale_pitch(tr, 127, -1) == 27);
    for (int n = 16; n <= 27; ++n) CHECK(tb_scale_pitch(tr, n, 1) == n);
    tb_set_scale(&e, 0, TB_SCALE_MPC_DRUMS);
    CHECK(tb_scale_pitch(tr, 0, 1) == 36 && tb_scale_pitch(tr, 127, -1) == 51);
    for (int n = 36; n <= 51; ++n) CHECK(tb_scale_pitch(tr, n, 1) == n);
    tb_set_scale(&e, 0, TB_SCALE_RYTM);
    tb_set_swing(&e, 67);
    tb_select_pattern(&e, 2);
    CHECK(e.pattern.swing == 67 && e.pattern.track[0].scale == 0);
    tb_set_scale(&e, 3, 3); tb_set_root(&e, 3, 9);
    tb_enter(&e, 72, 90);
    char bank[TB_STATE_CAP]; size_t n = tb_save(&e, bank, sizeof bank);
    CHECK(n > 60000 && n < sizeof bank && !strncmp(bank, "TB6:", 4));
    CHECK(tb_load(&restored, bank));
    CHECK(restored.active_slot == 2 && restored.pattern.swing == 67);
    CHECK(restored.pattern.track[3].scale == 3 && restored.pattern.track[3].root == 9);
    tb_select_pattern(&restored, 0);
    CHECK(restored.pattern.swing == 67 && restored.pattern.track[0].scale == TB_SCALE_RYTM);
    CHECK(restored.pattern.track[0].root == 2 && restored.pattern.track[0].step[0].note == 61);
    TbPattern before = restored.pattern;
    bank[n - 20] = bank[n - 20] == '0' ? '1' : '0';
    CHECK(!tb_load(&restored, bank) && !memcmp(&before, &restored.pattern, sizeof before));

    FILE *f = fopen("tests/fixtures/trackerboy-v5-bank.txt", "r"); CHECK(f);
    CHECK(fgets(bank, sizeof bank, f)); fclose(f);
    bank[strcspn(bank, "\r\n")] = 0;
    CHECK(tb_load(&restored, bank) && restored.active_slot == 3 && restored.pattern.swing == 50);
    CHECK(restored.pattern.track[2].step[7].note == 81);
    tb_select_pattern(&restored, 0);
    CHECK(restored.pattern.track[0].destination == UINT64_C(0x123456789abcdef0));
    CHECK(restored.pattern.track[0].step[0].note == 60);
    CHECK(!tb_cycle_on(&restored.pattern.track[0].step[0], 3));
}

static void swing_and_microtiming(void) {
    for (int swing = 50; swing <= 75; swing += 5) {
        Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
        tb_set_swing(&e, swing); note(&e, 0, 1, 61, 80, 0);
        TbClock c = clock_at(0.24, 1); c.frames = 8192; tb_process(&e, &c);
        double expected = 0.25 + (swing - 50) / 50.0 * 0.25;
        CHECK(l.count >= 1 && l.event[0].a == 61 && (l.event[0].status & 0xf0) == 0x90);
        CHECK(abs(l.event[0].offset - (int)lround((expected - 0.24) * 22050)) <= 1);
    }
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l); tb_set_swing(&e, 75);
    note(&e, 0, 1, 61, 80, 0); note(&e, 0, 2, 62, 80, 0);
    e.pattern.track[0].step[1].timing = 50; e.pattern.track[0].step[1].timing_set = 1;
    e.pattern.track[0].step[2].timing = -50; e.pattern.track[0].step[2].timing_set = 1;
    TbClock c = clock_at(0.30, 1); c.frames = 8192; tb_process(&e, &c);
    int ons[2], count = 0;
    for (int i = 0; i < l.count; ++i)
        if ((l.event[i].status & 0xf0) == 0x90 && count < 2) ons[count++] = l.event[i].a;
    CHECK(count == 2 && ons[0] == 62 && ons[1] == 61);
}

static void swing_with_cycle_masks(void) {
    const double block = 128.0 * 120.0 / (60.0 * 44100.0);
    for (unsigned mask = 0; mask < 16; ++mask) {
        Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
        tb_set_swing(&e, 67); e.pattern.track[0].length = 2;
        tb_select(&e, 0, 1); note(&e, 0, 1, 60, 80, 0);
        int enabled = 0;
        for (int cycle = 0; cycle < 4; ++cycle) {
            if (mask & (1u << cycle)) ++enabled; else tb_set_cycle(&e, cycle, 0);
        }
        for (int i = 0; i * block < 3.99; ++i) at(&e, i * block);
        int ons = 0;
        for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) ++ons;
        CHECK(ons == 2 * enabled);
    }
}

static void euclidean_fills(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    TbTrack *tr = &e.pattern.track[0];
    for (int length = 1; length <= TB_STEPS; ++length) {
        tr->length = (uint8_t)length;
        for (int pulses = 0; pulses <= length; ++pulses) {
            int rotation = (length / 3) % length, positions[TB_STEPS], count = 0;
            (void)tb_euclidean_fill(&e, 0, pulses, rotation, 16, 95);
            for (int i = 0; i < length; ++i) if (tr->step[i].note >= 0) {
                CHECK(tr->step[i].note == 16 && tr->step[i].velocity == 95);
                positions[count++] = i;
            }
            CHECK(count == pulses);
            if (count > 1) {
                int shortest = length, longest = 0;
                for (int i = 0; i < count; ++i) {
                    int next = i + 1 < count ? positions[i+1] : positions[0] + length;
                    int gap = next - positions[i];
                    if (gap < shortest) shortest = gap;
                    if (gap > longest) longest = gap;
                }
                CHECK(longest - shortest <= 1);
            }
        }
    }
    tr->length = 16;
    for (int i = 0; i < TB_STEPS; ++i) { tr->step[i].note = TB_REST; tr->step[i].velocity = 0; }
    tr->step[0].note = 60; tr->step[0].velocity = 101; tr->step[0].gate = 74;
    tr->step[20].note = 73; tr->step[20].velocity = 90;
    TbPattern before = e.pattern;
    CHECK(tb_euclidean_fill(&e, 0, 5, 2, 16, 95));
    CHECK(tr->step[0].gate == 74 && tr->step[20].note == 73); /* preserve attributes and out-of-length rows */
    CHECK(!tb_euclidean_fill(&e, 0, 5, 2, 16, 95)); /* idempotent, no extra undo */
    CHECK(tb_undo(&e) && !memcmp(&e.pattern, &before, sizeof before));
}

static void roll_velocities_and_cancellation(void) {
    const double block = 128.0 * 120.0 / (60.0 * 44100.0);
    for (int falling = 0; falling < 2; ++falling) {
        Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
        note(&e, 0, 0, 60, 80, 0);
        e.pattern.track[0].step[0].velocity = falling ? 100 : 40;
        tb_set_roll(&e, 2, 2, falling ? 40 : 100); /* two 1/16 steps, 1/32 notes */
        for (int i = 0; i * block < 0.49; ++i) at(&e, i * block);
        int count = 0;
        for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
            CHECK(count < 4 && l.event[i].a == 60);
            CHECK(l.event[i].b == (falling ? 100 - count * 20 : 40 + count * 20));
            ++count;
        }
        CHECK(count == 4);
        tb_stop(&e); CHECK(e.voice[0].note == -1 && !e.group[0].active);
    }
    /* A real following note ends the roll; a conditional note that does not
     * fire does not interrupt it. Rests carry the roll over step boundaries. */
    for (int skipped = 0; skipped < 2; ++skipped) {
        Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
        note(&e, 0, 0, 60, 80, 0); note(&e, 0, 1, 67, 80, 0);
        e.pattern.track[0].step[0].velocity = 40; tb_set_roll(&e, 2, 2, 100);
        if (skipped) { e.pattern.track[0].step[1].period = 4; e.pattern.track[0].step[1].offset = 2; }
        for (int i = 0; i * block < 0.49; ++i) at(&e, i * block);
        int count60 = 0, count67 = 0;
        for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
            if (l.event[i].a == 60) ++count60;
            if (l.event[i].a == 67) ++count67;
        }
        CHECK(count60 == (skipped ? 4 : 2) && count67 == (skipped ? 0 : 1));
    }
}

static void roll_timing_and_note_off(void) {
    {
        TimingLog l = {0}; TbEngine e; tb_init(&e, capture_timing, &l);
        e.pattern.track[0].length = 4;
        note(&e, 0, 0, 60, 50, 0);
        TbStep *s = &e.pattern.track[0].step[0];
        s->timing = -20; s->timing_set = 1; s->velocity = 40;
        tb_set_roll(&e, 2, 2, 100);
        timing_blocks(&e, &l, 1.3, 1);
        const double expected[] = {0, .125, .25, .375, .95, 1.075, 1.2};
        int ons = 0;
        for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
            CHECK(ons < 7 && fabs(l.event[i].at - expected[ons]) < 0.0001);
            CHECK(l.event[i].velocity == 40 + (ons % 4) * 20); ++ons;
        }
        CHECK(ons == 7); /* roll and velocity ramp cross the host loop */
    }
    {
        TimingLog l = {0}; TbEngine e; tb_init(&e, capture_timing, &l);
        e.pattern.swing = 60;
        note(&e, 0, 1, 60, 50, 0);
        tb_select(&e, 0, 1);
        e.pattern.track[0].step[1].timing = -20; e.pattern.track[0].step[1].timing_set = 1;
        tb_set_roll(&e, 2, 2, 100);
        timing_blocks(&e, &l, 0.74, 0);
        const double expected[] = {.25, .375, .5, .625};
        int ons = 0;
        for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
            CHECK(ons < 4 && fabs(l.event[i].at - expected[ons]) < 0.0001); ++ons;
        }
        CHECK(ons == 4); /* microtiming offsets the swung roll start */
    }
    {
        Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
        note(&e, 0, 0, 60, 80, 0); tb_set_roll(&e, 2, 2, 100);
        e.pattern.track[0].step[1].note = TB_NOTE_OFF;
        const double block = 128.0 * 120.0 / (60.0 * 44100.0);
        for (int i = 0; i * block < .49; ++i) at(&e, i * block);
        int ons = 0;
        for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) ++ons;
        CHECK(ons == 2 && e.voice[0].note == -1 && !e.group[0].active);
    }
}

static void roll_state_compatibility(void) {
    Log l = {0}; TbEngine *e = malloc(sizeof *e), *restored = malloc(sizeof *restored);
    char *bank = malloc(TB_STATE_CAP); CHECK(e && restored && bank);
    tb_init(e, capture, &l); tb_init(restored, capture, &l);
    note(e, 0, 0, 60, 80, 0);
    const int velocities[] = {0, 1, 31, 32, 63, 64, 95, 96, 127};
    for (int length = 1; length <= TB_ROLL_MAX_STEPS; ++length) for (size_t v = 0; v < sizeof velocities / sizeof velocities[0]; ++v) {
        tb_set_roll(e, length, length % TB_RATES, velocities[v]);
        CHECK(tb_save(e, bank, TB_STATE_CAP) && !strncmp(bank, "TB7:", 4));
        CHECK(tb_load(restored, bank));
        TbStep *s = &restored->pattern.track[0].step[0];
        CHECK(s->roll_length == length && s->roll_end_velocity == velocities[v] && s->rate == length % TB_RATES);
    }
    tb_init(e, capture, &l); tb_set_swing(e, 67);
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        tb_select_pattern(e, slot);
        for (int t = 0; t < TB_TRACKS; ++t) {
            TbTrack *tr = &e->pattern.track[t];
            tr->destination = UINT64_C(0x1234000000000000) + slot * TB_TRACKS + t;
            tr->scale = (uint8_t)((slot + t) % TB_SCALES); tr->root = (uint8_t)((slot + t) % 12);
            for (int i = 0; i < 64; ++i) {
                TbStep *s = &tr->step[i];
                s->note = (int16_t)((i + t) % 128); s->velocity = (uint8_t)(1 + i % 127);
                s->gate = (uint8_t)(1 + i % TB_GATE_MAX_CODE); s->rate = (uint8_t)((i + t) % TB_RATES);
                s->timing = (int8_t)(i % 101 - 50); s->timing_set = 1;
                s->period = 4; s->offset = 1; s->cycles = (uint8_t)(0x10 | (i % 16));
                s->roll_length = (uint8_t)(1 + (i + t + slot) % TB_ROLL_MAX_STEPS);
                s->roll_end_velocity = (uint8_t)((i * 7 + t) % 128);
            }
        }
    }
    size_t n = tb_save(e, bank, TB_STATE_CAP);
    CHECK(n > 60000 && n < TB_STATE_CAP && !strncmp(bank, "TB8:", 4));
    CHECK(tb_load(restored, bank));
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        TbPattern expected = slot == e->active_slot ? e->pattern : e->slots[slot];
        expected.advance = e->pattern.advance; expected.follow = e->pattern.follow;
        expected.audition = e->pattern.audition; expected.swing = e->pattern.swing;
        tb_select_pattern(restored, slot);
        CHECK(!memcmp(&expected, &restored->pattern, sizeof expected));
    }
    FILE *f = fopen("tests/fixtures/trackerboy-v6-bank.txt", "r"); CHECK(f);
    CHECK(fgets(bank, TB_STATE_CAP, f)); fclose(f); bank[strcspn(bank, "\r\n")] = 0;
    CHECK(tb_load(restored, bank) && restored->active_slot == 3 && restored->pattern.swing == 67);
    CHECK(restored->pattern.track[2].step[7].note == 81);
    tb_select_pattern(restored, 0);
    CHECK(restored->pattern.track[0].scale == TB_SCALE_RYTM && restored->pattern.track[0].root == 3);
    CHECK(restored->pattern.track[0].destination == UINT64_C(0x123456789abcdef0));
    CHECK(!tb_cycle_on(&restored->pattern.track[0].step[0], 3));
    free(bank); free(restored); free(e);
}

static void global_scale_and_root(void) {
    Log l = {0}; TbEngine *e = malloc(sizeof *e), *restored = malloc(sizeof *restored);
    char *bank = malloc(TB_STATE_CAP); CHECK(e && restored && bank);
    tb_init(e, capture, &l); tb_init(restored, capture, &l);
    tb_set_scale(e, 0, 1); tb_set_root(e, 0, 2); /* D major on track 1 */
    tb_set_scale(e, 1, 2); tb_set_root(e, 1, 5); /* F minor on track 2 */
    tb_select(e, 0, 0); tb_set_global_key(e, 1);
    CHECK(e->pattern.global_key && e->pattern.global_key_initialized);
    CHECK(e->pattern.global_scale == 1 && e->pattern.global_root == 2 && e->pattern.global_origin == 2);
    tb_set_scale(e, 1, 3); tb_set_root(e, 1, 7); /* shared G Dorian */
    CHECK(e->pattern.track[0].scale == 1 && e->pattern.track[0].root == 2);
    CHECK(e->pattern.track[1].scale == 2 && e->pattern.track[1].root == 5);
    TbTrack reference = {0}; reference.scale = 3; reference.root = 7;
    for (int track = 0; track < TB_TRACKS; ++track)
        for (int note_value = 0; note_value < 128; ++note_value)
            CHECK(tb_pattern_scale_pitch(&e->pattern, track, note_value, 1) == tb_scale_pitch(&reference, note_value, 1));
    tb_select_pattern(e, 1);
    CHECK(e->pattern.global_key && e->pattern.global_scale == 3 && e->pattern.global_root == 7);
    tb_set_global_key(e, 0);
    tb_select_pattern(e, 0);
    CHECK(!e->pattern.global_key && e->pattern.track[0].scale == 1 && e->pattern.track[0].root == 2);
    CHECK(e->pattern.track[1].scale == 2 && e->pattern.track[1].root == 5);
    tb_set_global_key(e, 1);
    CHECK(e->pattern.global_scale == 3 && e->pattern.global_root == 7); /* remembered */

    /* The TB9 bank is the same size as TB8 and covers every root, scale and
     * scope, even when rolls, destinations, swing and all slots are present. */
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        tb_select_pattern(e, slot);
        e->pattern.track[slot].destination = UINT64_C(0x1234567800000000) + slot;
        e->pattern.track[slot].step[0].note = (int16_t)(60 + slot);
        e->pattern.track[slot].step[0].roll_length = 2;
        e->pattern.track[slot].step[0].roll_end_velocity = 110;
    }
    tb_set_swing(e, 67);
    for (int scale = 0; scale < TB_SCALES; ++scale) for (int root = 0; root < 12; ++root) {
        tb_set_global_key(e, 1); tb_set_scale(e, 0, scale); tb_set_root(e, 0, root);
        for (int enabled = 0; enabled <= 1; ++enabled) {
            tb_set_global_key(e, enabled);
            size_t n = tb_save(e, bank, TB_STATE_CAP);
            CHECK(n > 60000 && n < TB_STATE_CAP && !strncmp(bank, "TB9:", 4));
            CHECK(tb_load(restored, bank));
            CHECK(restored->pattern.global_key == enabled && restored->pattern.global_key_initialized);
            CHECK(restored->pattern.global_scale == scale && restored->pattern.global_root == root && restored->pattern.global_origin == 2);
            CHECK(restored->pattern.swing == 67);
            for (int slot = 0; slot < TB_PATTERNS; ++slot) {
                tb_select_pattern(restored, slot);
                CHECK(restored->pattern.global_key == enabled && restored->pattern.global_scale == scale && restored->pattern.global_root == root);
                TbTrack *tr = &restored->pattern.track[slot];
                CHECK(tr->destination == UINT64_C(0x1234567800000000) + slot);
                CHECK(tr->step[0].note == 60 + slot && tr->step[0].roll_length == 2 && tr->step[0].roll_end_velocity == 110);
            }
        }
    }
    CHECK(tb_load(restored, bank));
    TbPattern before = restored->pattern;
    bank[100] = bank[100] == 'A' ? 'B' : 'A';
    CHECK(!tb_load(restored, bank) && !memcmp(&restored->pattern, &before, sizeof before));
    free(bank); free(restored); free(e);
}

static void reversible_key_and_input(void) {
    Log l = {0}; TbEngine *e = malloc(sizeof *e), *restored = malloc(sizeof *restored);
    char *bank = malloc(TB_STATE_CAP); CHECK(e && restored && bank);
    tb_init(e, capture, &l); tb_init(restored, capture, &l);
    tb_set_scale(e, 0, 1); tb_set_root(e, 0, 0); /* C major */
    tb_enter(e, 60, 100); tb_select(e, 0, 1); tb_enter(e, 64, 100);
    tb_set_input_scale(e, 1); tb_set_global_key(e, 1);
    TbStep *first = &e->pattern.track[0].step[0], *second = &e->pattern.track[0].step[1];
    CHECK(first->note == 60 && second->note == 64);
    CHECK(tb_pattern_step_pitch(&e->pattern, 0, first) == 60);
    tb_set_root(e, 0, 2); /* C major -> D major transposes C/E to D/F# */
    CHECK(tb_pattern_step_pitch(&e->pattern, 0, first) == 62);
    CHECK(tb_pattern_step_pitch(&e->pattern, 0, second) == 66);
    at(e, 0); CHECK(l.count == 1 && l.event[0].status == 0x90 && l.event[0].a == 62);
    tb_stop(e);
    tb_set_scale(e, 0, 0); /* Chromatic restores the unmodified source */
    CHECK(tb_pattern_step_pitch(&e->pattern, 0, first) == 60 && tb_pattern_step_pitch(&e->pattern, 0, second) == 64);
    int before = l.count; at(e, 0); CHECK(l.count == before + 1 && l.event[before].a == 60);
    tb_stop(e); tb_set_scale(e, 0, 1);
    tb_select(e, 0, 2); tb_enter(e, 67, 100); /* entered in D; root anchor is D */
    TbStep *third = &e->pattern.track[0].step[2];
    CHECK(third->note == 67 && third->key_anchor == 3 && tb_pattern_step_pitch(&e->pattern, 0, third) == 67);
    tb_set_root(e, 0, 4); /* D -> E moves the newly entered G up two */
    CHECK(tb_pattern_step_pitch(&e->pattern, 0, third) == 69);
    tb_select(e, 0, 3); tb_enter(e, 61, 90); /* Follows snap down; source remains C# */
    TbStep *fourth = &e->pattern.track[0].step[3];
    CHECK(fourth->note == 61 && tb_pattern_input_pitch(&e->pattern, 0, 61) == 61);
    tb_set_root(e, 0, 0); CHECK(tb_pattern_step_pitch(&e->pattern, 0, first) == 60);
    CHECK(tb_pattern_step_pitch(&e->pattern, 0, fourth) == 57); /* source C# entered in E, now A in C major */
    tb_set_scale(e, 0, 0);
    CHECK(tb_pattern_step_pitch(&e->pattern, 0, third) == 67 && tb_pattern_step_pitch(&e->pattern, 0, fourth) == 61);
    tb_set_scale(e, 0, TB_SCALE_RYTM); /* Rytm wraps by pitch class; in-range notes stay unchanged */
    for (int n = 0; n < 128; ++n) {
        int mapped = tb_pattern_input_pitch(&e->pattern, 0, n);
        CHECK(mapped >= 16 && mapped <= 27 && mapped % 12 == n % 12);
        if (n >= 16 && n <= 27) CHECK(mapped == n);
    }
    CHECK(tb_pattern_input_pitch(&e->pattern, 0, 60) == 24); /* C3 -> C0 */
    tb_set_scale(e, 0, TB_SCALE_MPC_DRUMS); /* MPC Drums wraps into Bank A pads 36..51 */
    for (int n = 0; n < 128; ++n) {
        int mapped = tb_pattern_input_pitch(&e->pattern, 0, n);
        CHECK(mapped >= 36 && mapped <= 51);
        if (n >= 36 && n <= 51) CHECK(mapped == n);
    }
    CHECK(tb_pattern_input_pitch(&e->pattern, 0, 52) == 36); /* Bank B01 -> A01 */
    tb_set_scale(e, 0, 1); tb_set_root(e, 0, 2);
    size_t n = tb_save(e, bank, TB_STATE_CAP);
    CHECK(n > 60000 && n < TB_STATE_CAP && !strncmp(bank, "TBB:", 4));
    CHECK(tb_load(restored, bank));
    CHECK(restored->pattern.input_scale && restored->pattern.global_key && restored->pattern.global_origin == 0);
    third = &restored->pattern.track[0].step[2]; fourth = &restored->pattern.track[0].step[3];
    CHECK(third->note == 67 && third->key_anchor == 3 && fourth->note == 61 && fourth->key_anchor == 5);
    CHECK(tb_pattern_step_pitch(&restored->pattern, 0, &restored->pattern.track[0].step[0]) == 62);
    tb_set_scale(restored, 0, 0);
    CHECK(tb_pattern_step_pitch(&restored->pattern, 0, fourth) == 61);
    free(bank); free(restored); free(e);
}

static void anchor_state_packing(void) {
    Log l = {0}; TbEngine *e = malloc(sizeof *e), *restored = malloc(sizeof *restored);
    char *bank = malloc(TB_STATE_CAP); CHECK(e && restored && bank);
    tb_init(e, capture, &l); tb_init(restored, capture, &l);
    note(e, 0, 0, 60, 80, 0);
    TbStep *s = &e->pattern.track[0].step[0];
    const int roll_lengths[] = {0, 1, 63, 64};
    const int velocities[] = {0, 1, 31, 32, 63, 64, 95, 96, 127};
    for (int anchor = 0; anchor <= 12; ++anchor)
        for (size_t r = 0; r < sizeof roll_lengths / sizeof roll_lengths[0]; ++r)
            for (size_t v = 0; v < sizeof velocities / sizeof velocities[0]; ++v) {
                s->key_anchor = (uint8_t)anchor; s->roll_length = (uint8_t)roll_lengths[r];
                s->roll_end_velocity = (uint8_t)(s->roll_length ? velocities[v] : 0);
                s->rate = 6; s->hits = 8; s->period = 16; s->offset = 16;
                s->timing = -50; s->timing_set = 1;
                CHECK(tb_save(e, bank, TB_STATE_CAP));
                CHECK(tb_load(restored, bank));
                const TbStep *q = &restored->pattern.track[0].step[0];
                CHECK(q->key_anchor == s->key_anchor && q->roll_length == s->roll_length &&
                      q->roll_end_velocity == s->roll_end_velocity && q->rate == 6 && q->hits == 8 &&
                      q->period == 16 && q->offset == 16 && q->timing == -50);
            }
    /* SCALE NOTES can be saved even if global scope has never been enabled. */
    tb_init(e, capture, &l); tb_set_input_scale(e, 1);
    CHECK(tb_save(e, bank, TB_STATE_CAP) && !strncmp(bank, "TB9:", 4));
    CHECK(tb_load(restored, bank) && restored->pattern.input_scale && !restored->pattern.global_key_initialized);
    tb_set_scale(e, 0, 1); tb_set_global_key(e, 1); tb_set_root(e, 0, 4);
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        tb_select_pattern(e, slot);
        for (int t = 0; t < TB_TRACKS; ++t) for (int step = 0; step < 64; ++step) {
            TbStep *p = &e->pattern.track[t].step[step];
            p->note = (int16_t)((slot + t + step) % 128); p->velocity = (uint8_t)(1 + step % 127);
            p->key_anchor = (uint8_t)((slot + t + step) % 13);
            p->roll_length = (uint8_t)(1 + (slot + t + step) % 64);
            p->roll_end_velocity = (uint8_t)((slot * 11 + step) % 128);
            p->timing = (int8_t)(step % 101 - 50); p->timing_set = 1;
            p->period = 4; p->offset = 1; p->cycles = (uint8_t)(0x10 | (step % 16));
        }
    }
    size_t n = tb_save(e, bank, TB_STATE_CAP);
    CHECK(n > 60000 && n < TB_STATE_CAP && !strncmp(bank, "TBB:", 4));
    CHECK(tb_load(restored, bank));
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        TbPattern expected = slot == e->active_slot ? e->pattern : e->slots[slot];
        expected.advance = e->pattern.advance; expected.follow = e->pattern.follow; expected.audition = e->pattern.audition;
        expected.swing = e->pattern.swing; expected.global_key = e->pattern.global_key;
        expected.global_scale = e->pattern.global_scale; expected.global_root = e->pattern.global_root;
        expected.global_key_initialized = e->pattern.global_key_initialized; expected.global_origin = e->pattern.global_origin;
        expected.input_scale = e->pattern.input_scale;
        tb_select_pattern(restored, slot);
        CHECK(!memcmp(&expected, &restored->pattern, sizeof expected));
    }
    /* Full 8-slot 128-step bank (TBF:) round-trip including steps 64..127 and length=128. */
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        tb_select_pattern(e, slot);
        for (int t = 0; t < TB_TRACKS; ++t) {
            e->pattern.track[t].length = (uint8_t)(65 + ((slot * 7 + t * 5) % 64));
            for (int step = 64; step < TB_STEPS; ++step) {
                TbStep *p = &e->pattern.track[t].step[step];
                p->note = (int16_t)((slot + t + step) % 128); p->velocity = (uint8_t)(1 + step % 127);
                p->key_anchor = (uint8_t)((slot + t + step) % 13);
                p->roll_length = (uint8_t)(1 + (slot + t + step) % 64);
                p->roll_end_velocity = (uint8_t)((slot * 11 + step) % 128);
                p->timing = (int8_t)(step % 101 - 50); p->timing_set = 1;
                p->period = 4; p->offset = 1; p->cycles = (uint8_t)(0x10 | (step % 16));
            }
        }
    }
    n = tb_save(e, bank, TB_STATE_CAP);
    CHECK(n > 100000 && n < TB_STATE_CAP && !strncmp(bank, "TBF:", 4));
    CHECK(tb_load(restored, bank));
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        TbPattern expected = slot == e->active_slot ? e->pattern : e->slots[slot];
        expected.advance = e->pattern.advance; expected.follow = e->pattern.follow; expected.audition = e->pattern.audition;
        expected.swing = e->pattern.swing; expected.global_key = e->pattern.global_key;
        expected.global_scale = e->pattern.global_scale; expected.global_root = e->pattern.global_root;
        expected.global_key_initialized = e->pattern.global_key_initialized; expected.global_origin = e->pattern.global_origin;
        expected.input_scale = e->pattern.input_scale;
        tb_select_pattern(restored, slot);
        CHECK(!memcmp(&expected, &restored->pattern, sizeof expected));
    }
    free(bank); free(restored); free(e);
}

static void range_clipboard(void) {
    Log l = {0}; TbEngine *e = malloc(sizeof *e); CHECK(e); tb_init(e, capture, &l);
    note(e, 0, 2, 60, 80, 0); note(e, 0, 4, 67, 75, 0);
    e->pattern.track[0].step[2].key_anchor = 3;
    e->pattern.track[0].step[4].roll_length = 2;
    e->pattern.track[0].step[4].roll_end_velocity = 120;
    TbStep expected[3]; memcpy(expected, &e->pattern.track[0].step[2], sizeof expected);
    CHECK(tb_copy_range(e, 0, 4, 2) == 3); /* reverse selection normalises */
    TbPattern before = e->pattern;
    CHECK(tb_paste_range(e, 2, 10));
    CHECK(!memcmp(&e->pattern.track[2].step[10], expected, sizeof expected));
    CHECK(tb_undo(e) && !memcmp(&e->pattern, &before, sizeof before));
    CHECK(tb_redo(e) && !memcmp(&e->pattern.track[2].step[10], expected, sizeof expected));
    before = e->pattern; unsigned history = e->undo_count;
    CHECK(!tb_paste_range(e, 2, TB_STEPS - 2)); /* never truncate at the end */
    CHECK(!memcmp(&e->pattern, &before, sizeof before) && e->undo_count == history);
    CHECK(!tb_copy_range(e, 0, -1, 2) && !tb_copy_range(e, 8, 0, 1));
    CHECK(tb_copy_range(e, 0, 0, TB_STEPS - 1) == TB_STEPS);
    CHECK(tb_paste_range(e, 3, 0));
    CHECK(!memcmp(e->pattern.track[0].step, e->pattern.track[3].step, sizeof e->pattern.track[0].step));
    CHECK(!tb_paste_range(e, 3, 1));
    free(e);
}

static void pattern_clipboard(void) {
    Log l = {0};
    TbEngine *e = malloc(sizeof *e), *restored = malloc(sizeof *restored);
    CHECK(e && restored); tb_init(e, capture, &l); tb_init(restored, capture, &l);
    note(e, 0, 2, 60, 80, 0); note(e, 7, 9, 67, 75, 0);
    e->pattern.track[0].step[2].cycles = 0x1b;
    e->pattern.track[0].step[2].period = 4;
    e->pattern.track[0].step[2].offset = 1;
    e->pattern.track[7].length = 23;
    e->pattern.track[7].channel = 11;
    e->pattern.track[7].destination = UINT64_C(0x123456789abcdef0);
    TbTrack source[TB_TRACKS]; memcpy(source, e->pattern.track, sizeof source);
    tb_copy_pattern(e);
    tb_select_pattern(e, 1);
    note(e, 1, 3, 75, 80, 0);
    tb_set_advance(e, 4); tb_set_swing(e, 65);
    tb_set_global_key(e, 1); tb_set_scale(e, 0, 1); tb_set_root(e, 0, 4);
    tb_select(e, 2, 7);
    TbPattern before = e->pattern;
    CHECK(tb_paste_pattern(e));
    CHECK(!memcmp(e->pattern.track, source, sizeof source));
    CHECK(e->pattern.selected_track == 2 && e->pattern.selected_step == 7);
    CHECK(e->pattern.advance == 4 && e->pattern.swing == 65 && e->pattern.global_key &&
          e->pattern.global_scale == 1 && e->pattern.global_root == 4);
    CHECK(tb_undo(e) && !memcmp(&e->pattern, &before, sizeof before));
    CHECK(tb_redo(e) && !memcmp(e->pattern.track, source, sizeof source));
    char *state = malloc(TB_STATE_CAP); CHECK(state);
    CHECK(tb_save(e, state, TB_STATE_CAP) && tb_load(restored, state));
    CHECK(restored->active_slot == 1 && !memcmp(restored->pattern.track, source, sizeof source));
    tb_select_pattern(restored, 0);
    CHECK(!memcmp(restored->pattern.track, source, sizeof source));
    CHECK(!restored->have_pattern && !tb_paste_pattern(restored));
    free(state); free(restored); free(e);
}

static void track_velocity_and_state(void) {
    const double block = 128.0 * 120.0 / (60.0 * 44100.0);
    Log l = {0};
    TbEngine *e = malloc(sizeof *e), *restored = malloc(sizeof *restored);
    CHECK(e && restored); tb_init(e, capture, &l); tb_init(restored, capture, &l);
    TbTrack *tr = &e->pattern.track[0];
    CHECK(tr->velocity_mode == 0 && tr->velocity_scale == 100 && tr->velocity_fixed == 100);
    tb_enter(e, 60, 40);
    tr->velocity_mode = 1; tr->velocity_scale = 150;
    tb_set_roll(e, 2, 2, 80);
    for (int i = 0; i * block < 0.49; ++i) at(e, i * block);
    const int scaled[] = {60, 80, 100, 120};
    int count = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
        CHECK(count < 4 && l.event[i].b == scaled[count]); ++count;
    }
    CHECK(count == 4 && tr->step[0].velocity == 40 && tr->step[0].roll_end_velocity == 80);
    CHECK(tb_track_velocity(tr, 100) == 127);
    tb_stop(e); l.count = 0;
    tr->velocity_mode = 2; tr->velocity_fixed = 110;
    for (int i = 0; i * block < 0.49; ++i) at(e, i * block);
    count = 0;
    for (int i = 0; i < l.count; ++i) if ((l.event[i].status & 0xf0) == 0x90) {
        CHECK(l.event[i].b == 110); ++count;
    }
    CHECK(count == 4 && tr->step[0].velocity == 40);
    tb_stop(e);
    tb_set_global_key(e, 1); tb_set_scale(e, 0, 1); tb_set_root(e, 0, 2);
    tb_select_pattern(e, 1);
    e->pattern.track[3].velocity_mode = 1;
    e->pattern.track[3].velocity_scale = 175;
    e->pattern.track[3].velocity_fixed = 88;
    char *state = malloc(TB_STATE_CAP); CHECK(state);
    size_t len = tb_save(e, state, TB_STATE_CAP);
    CHECK(len > 60000 && len < TB_STATE_CAP && !strncmp(state, "TBC:", 4));
    CHECK(tb_load(restored, state));
    CHECK(restored->pattern.global_key && restored->pattern.global_scale == 1 && restored->pattern.global_root == 2);
    CHECK(restored->pattern.track[3].velocity_mode == 1 && restored->pattern.track[3].velocity_scale == 175 &&
          restored->pattern.track[3].velocity_fixed == 88);
    tb_select_pattern(restored, 0);
    CHECK(restored->pattern.track[0].velocity_mode == 2 && restored->pattern.track[0].velocity_scale == 150 &&
          restored->pattern.track[0].velocity_fixed == 110 && restored->pattern.track[0].step[0].velocity == 40);
    TbPattern before = restored->pattern;
    state[len - 3] = state[len - 3] == 'a' ? 'b' : 'a';
    CHECK(!tb_load(restored, state) && !memcmp(&before, &restored->pattern, sizeof before));
    free(state); free(restored); free(e);
}

static void velocity_all_pattern_slots(void) {
    Log l = {0}; TbEngine *e = malloc(sizeof *e), *r = malloc(sizeof *r);
    char *state = malloc(TB_STATE_CAP); CHECK(e && r && state);
    tb_init(e, capture, &l); tb_init(r, capture, &l);
    tb_set_global_key(e, 1); tb_set_scale(e, 0, 1); tb_set_root(e, 0, 3);
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        tb_select_pattern(e, slot);
        for (int t = 0; t < TB_TRACKS; ++t) {
            TbTrack *tr = &e->pattern.track[t];
            tr->velocity_mode = (uint8_t)((slot + t) % 3);
            tr->velocity_scale = (uint8_t)(40 + slot * 20 + t);
            tr->velocity_fixed = (uint8_t)(40 + slot * 8 + t);
            tr->destination = UINT64_C(0xabc0000000000000) + (unsigned)(slot * 8 + t);
            TbStep *step = &tr->step[slot];
            step->note = (int16_t)(48 + t); step->velocity = 50; step->key_anchor = 4;
            step->roll_length = 2; step->roll_end_velocity = 90; step->rate = 2;
        }
    }
    size_t len = tb_save(e, state, TB_STATE_CAP);
    CHECK(len && len + 17 < TB_STATE_CAP && !strncmp(state, "TBC:", 4));
    CHECK(tb_load(r, state));
    for (int slot = 0; slot < TB_PATTERNS; ++slot) {
        tb_select_pattern(r, slot);
        CHECK(r->pattern.global_key && r->pattern.global_scale == 1 && r->pattern.global_root == 3);
        for (int t = 0; t < TB_TRACKS; ++t) {
            TbTrack *tr = &r->pattern.track[t];
            CHECK(tr->velocity_mode == (slot + t) % 3 && tr->velocity_scale == 40 + slot * 20 + t &&
                  tr->velocity_fixed == 40 + slot * 8 + t);
            CHECK(tr->destination == UINT64_C(0xabc0000000000000) + (unsigned)(slot * 8 + t));
            CHECK(tr->step[slot].note == 48 + t && tr->step[slot].key_anchor == 4 &&
                  tr->step[slot].roll_length == 2 && tr->step[slot].roll_end_velocity == 90);
        }
    }
    free(state); free(r); free(e);
}

static void shared_channel_orders_note_off_before_fresh_note_on(void) {
    /* Two tracks sharing a MIDI channel:
     * a note-off on a later track index must be emitted before a fresh
     * same-pitch note-on on an earlier track index, both on the exact same
     * beat and when earlier inside the same audio block. */
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    e.pattern.track[0].channel = 0;
    e.pattern.track[1].channel = 0;
    note(&e, 1, 0, 60, 100, 0); /* Track 2: 0.0 -> off at 0.25 */
    note(&e, 0, 1, 60, 80, 0);  /* Track 1: fresh note-on at 0.25 */
    at(&e, 0.0);
    play_to(&e, 0.30);
    CHECK(l.count == 3);
    CHECK(l.event[0].port == 1 && l.event[0].status == 0x90 && l.event[0].a == 60);
    CHECK(l.event[1].port == 1 && l.event[1].status == 0x80 && l.event[1].a == 60);
    CHECK(l.event[2].port == 0 && l.event[2].status == 0x90 && l.event[2].a == 60);

    memset(&l, 0, sizeof l); tb_init(&e, capture, &l);
    e.pattern.track[0].channel = 0;
    e.pattern.track[1].channel = 0;
    note(&e, 1, 0, 60, 100, 0); /* off at 0.25 */
    note(&e, 0, 1, 60, 80, 0);
    e.pattern.track[0].step[1].timing = 1; /* +0.0025 beats -> 0.2525, same block as 0.25 */
    e.pattern.track[0].step[1].timing_set = 1;
    at(&e, 0.0);
    play_to(&e, 0.249);
    CHECK(l.count == 3);
    CHECK(l.event[1].port == 1 && l.event[1].status == 0x80 && l.event[1].a == 60);
    CHECK(l.event[2].port == 0 && l.event[2].status == 0x90 && l.event[2].a == 60);
    CHECK(l.event[1].offset < l.event[2].offset);
}

static void short_forward_seek_skips_intervening_steps(void) {
    /* A forward jump shorter than one beat (e.g. 0.50 or 0.75 beats) must
     * release held notes and skip intervening steps instead of bursting them
     * all in a single audio block. */
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    note(&e, 0, 0, 60, 80, 0);
    note(&e, 0, 1, 62, 80, 0);
    note(&e, 0, 2, 64, 80, 0);
    note(&e, 0, 3, 65, 80, 0);
    at(&e, 0.0);
    CHECK(l.count == 1 && l.event[0].status == 0x90 && l.event[0].a == 60);
    at(&e, 0.75);
    CHECK(l.count == 3);
    CHECK(l.event[1].status == 0x80 && l.event[1].a == 60);
    CHECK(l.event[2].status == 0x90 && l.event[2].a == 65);

    memset(&l, 0, sizeof l); tb_init(&e, capture, &l);
    note(&e, 0, 0, 60, 80, 0);
    note(&e, 0, 1, 62, 80, 0);
    note(&e, 0, 2, 64, 80, 0);
    at(&e, 0.0);
    at(&e, 0.50);
    CHECK(l.count == 3);
    CHECK(l.event[1].status == 0x80 && l.event[1].a == 60);
    CHECK(l.event[2].status == 0x90 && l.event[2].a == 64);
}


/* Native-vs-MIDI parity: the native clip writer (tb_step_hits) must produce the same roll or
 * legacy-hit note list, with the velocity ramp and timing, as tb_process() emits over MIDI. */
typedef struct { long long base; int count; struct { int on, note, vel; long long tick; } ev[256]; } TickLog;
static int tick_capture(void *ctx, int port, uint8_t status, uint8_t a, uint8_t b, int offset) {
    (void)port; TickLog *l = ctx;
    CHECK(l->count < 256);
    l->ev[l->count].on = (status & 0xf0) == 0x90; l->ev[l->count].note = a; l->ev[l->count].vel = b;
    l->ev[l->count].tick = (l->base + offset) / 25; /* 120 BPM at 48 kHz = 25 samples per 960-PPQ tick */
    l->count++;
    return 1;
}

static void roll_parity_native_and_midi(void) {
    struct { int roll_length, rate, hits, end_velocity, timing; } cases[] = {
        {2, 2, 0, 40, 0}, {2, 1, 0, 127, 0}, {3, 3, 0, 0, 0}, {4, 5, 0, 20, 0},
        {2, 6, 0, 90, 0}, {0, 4, 3, 0, 0}, {0, 3, 4, 0, 0}, {2, 2, 0, 40, 25}, {1, 4, 0, 10, -20},
    };
    for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; ++c) {
        TickLog l = {0}; TbEngine e; tb_init(&e, tick_capture, &l);
        e.pattern.swing = 50;
        TbTrack *tr = &e.pattern.track[0];
        TbStep *s = &tr->step[1];
        s->note = 60; s->velocity = 100;
        if (cases[c].timing) { s->timing = (int8_t)cases[c].timing; s->timing_set = 1; }
        e.pattern.selected_track = 0; e.pattern.selected_step = 1;
        if (cases[c].roll_length) tb_set_roll(&e, cases[c].roll_length, cases[c].rate, cases[c].end_velocity);
        else { s->hits = (uint8_t)cases[c].hits; s->rate = (uint8_t)cases[c].rate; }
        TbClock clk = {.bpm = 120, .sample_rate = 48000, .frames = 480, .playing = 1, .valid = 1};
        for (int blk = 0; blk < 120; ++blk) { clk.ppq = blk * 0.02; l.base = (long long)blk * 480; tb_process(&e, &clk); }
        double dur = tb_division_beats(tr->division);
        TbRollHit hits[64];
        int base_v = 100, end_v = cases[c].roll_length && cases[c].end_velocity ? cases[c].end_velocity : base_v;
        double at = 1 * dur + cases[c].timing * dur / 100.0;
        int n = tb_step_hits(s, base_v, end_v, tr->default_gate, at, dur, 2 * dur, hits, 64);
        CHECK(n > 1);
        int seen = 0;
        for (int i = 0; i < l.count; ++i) {
            if (!l.ev[i].on) continue;
            CHECK(seen < n);
            CHECK(l.ev[i].note == 60 && l.ev[i].vel == hits[seen].velocity);
            CHECK(l.ev[i].tick == hits[seen].tick);
            int off = -1;
            for (int k = i + 1; k < l.count; ++k) if (!l.ev[k].on && l.ev[k].note == 60) { off = k; break; }
            CHECK(off > 0 && l.ev[off].tick - l.ev[i].tick == hits[seen].len);
            ++seen;
        }
        CHECK(seen == n);
    }
}

static void euclid_layer_mode(void) {
    TbEngine e; tb_init(&e, NULL, NULL);
    TbTrack *tr = &e.pattern.track[0];
    for (int i = 0; i < TB_STEPS; ++i) { tr->step[i].note = TB_REST; }
    tr->length = 16;
    tr->step[1].note = 50; tr->step[1].velocity = 70;  /* off-pulse note survives */
    tr->step[4].note = 61;                            /* pulse step holding another note */
    tr->step[8].note = 36;                            /* pulse step already holding the note */
    int skipped = -1;
    CHECK(tb_euclidean_layer(&e, 0, 4, 0, 36, 99, &skipped) == 2); /* steps 0 and 12 written */
    CHECK(skipped == 1);                                          /* step 4 is occupied */
    CHECK(tr->step[0].note == 36 && tr->step[0].velocity == 99 && tr->step[12].note == 36);
    CHECK(tr->step[1].note == 50 && tr->step[1].velocity == 70 && tr->step[4].note == 61 && tr->step[8].note == 36);
    CHECK(tr->step[2].note == TB_REST);
    CHECK(tb_undo(&e) && tr->step[0].note == TB_REST && tr->step[12].note == TB_REST && tr->step[1].note == 50);
    /* Overwrite stays the default behaviour and still wipes the lane. */
    CHECK(tb_euclidean_fill(&e, 0, 4, 0, 36, 99));
    CHECK(tr->step[1].note == TB_REST && tr->step[4].note == 36 && tr->step[0].note == 36);
    /* Nothing to add: no checkpoint churn, no writes. */
    CHECK(tb_euclidean_layer(&e, 0, 4, 0, 36, 99, &skipped) == 0 && skipped == 0);
}

int main(void) {
    start_and_offsets();
    euclid_layer_mode();
    roll_parity_native_and_midi();
    shared_channel_orders_note_off_before_fresh_note_on();
    short_forward_seek_skips_intervening_steps();
    lowest_midi_note();
    entry_is_not_playback_rate();
    global_entry_advance();
    eight_pattern_bank();
    pattern_switch_releases_notes();
    full_eight_pattern_roundtrip();
    previous_per_track_advance();
    overlaps_bend_and_cleanup();
    explicit_off_and_failed_send();
    loop_and_locate();
    mid_song_and_track_ports();
    repeated_jittered_loops();
    independent_tracks();
    microtiming_positions();
    microtiming_tempo_changes();
    coincident_microtiming();
    microtiming_retriggers_and_conditions();
    microtiming_across_host_loop();
    microtiming_unanticipated_wrap();
    microtiming_retriggers_across_loop();
    microtiming_jittered_loops();
    retrigger_and_conditions();
    polymeter_through_host_loops();
    edits_and_save();
    full_state_roundtrip();
    microtiming_state_roundtrip();
    four_cycle_switches();
    all_cycle_combinations();
    load_previous_grid_version();
    cursor_navigation();
    scales_and_bank_compatibility();
    swing_and_microtiming();
    swing_with_cycle_masks();
    euclidean_fills();
    roll_velocities_and_cancellation();
    roll_timing_and_note_off();
    roll_state_compatibility();
    global_scale_and_root();
    reversible_key_and_input();
    anchor_state_packing();
    range_clipboard();
    pattern_clipboard();
    track_velocity_and_state();
    velocity_all_pattern_slots();
    puts("tracker engine tests passed");
    return 0;
}
