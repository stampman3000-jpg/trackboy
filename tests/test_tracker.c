#include "tracker.h"
#include "relationship_math.h"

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

typedef struct { Log log; TbEngine *engine; uint64_t destination[4096]; } RouteLog;

static int capture_route(void *ctx, int port, uint8_t status, uint8_t a, uint8_t b, int offset) {
    RouteLog *r=ctx;
    int before=r->log.count;
    int ok=capture(&r->log,port,status,a,b,offset);
    if (ok) r->destination[before]=r->engine->voice[port].destination;
    return ok;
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
                s->velocity = (uint8_t)(1 + (slot + t + i) % 127); s->gate = (uint8_t)(1 + (slot * 17 + i) % 200);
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
        tr->default_velocity = 127; tr->default_gate = 200; tr->bend_range = 24;
        for (int i = 0; i < TB_STEPS; ++i) {
            TbStep *s = &tr->step[i]; s->note = (int16_t)((i + t) % 128);
            s->velocity = 127; s->gate = 200; s->bend = (int16_t)(i % 2 ? 200 : -200); s->bend_set = 1;
            s->timing = (int8_t)(i % 2 ? 50 : -50); s->timing_set = 1;
            s->hits = 8; s->rate = 6; s->period = 16; s->offset = 16; s->cycles = 0x1f;
        }
    }
    e.pattern.advance = 16; e.pattern.selected_track = 7; e.pattern.selected_step = 63; e.pattern.page = 3;
    e.pattern.follow = e.pattern.audition = 1;
    char state[8192]; size_t n = tb_save(&e, state, sizeof state);
    CHECK(n > 6000 && n < sizeof state && tb_load(&restored, state));
    CHECK(!memcmp(&e.pattern, &restored.pattern, sizeof e.pattern));
    CHECK(!tb_save(&e, state, 128));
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
    tb_navigate(&e, 100, 100); CHECK(e.pattern.selected_track == 7 && e.pattern.selected_step == 63 && e.pattern.page == 3);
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
    for (int length = 1; length <= TB_STEPS; ++length) for (size_t v = 0; v < sizeof velocities / sizeof velocities[0]; ++v) {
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
            for (int i = 0; i < TB_STEPS; ++i) {
                TbStep *s = &tr->step[i];
                s->note = (int16_t)((i + t) % 128); s->velocity = (uint8_t)(1 + i % 127);
                s->gate = (uint8_t)(1 + i % 200); s->rate = (uint8_t)((i + t) % TB_RATES);
                s->timing = (int8_t)(i % 101 - 50); s->timing_set = 1;
                s->period = 4; s->offset = 1; s->cycles = (uint8_t)(0x10 | (i % 16));
                s->roll_length = (uint8_t)(1 + (i + t + slot) % TB_STEPS);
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
        for (int t = 0; t < TB_TRACKS; ++t) for (int step = 0; step < TB_STEPS; ++step) {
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
    CHECK(!tb_paste_range(e, 2, 62)); /* never truncate at the end */
    CHECK(!memcmp(&e->pattern, &before, sizeof before) && e->undo_count == history);
    CHECK(!tb_copy_range(e, 0, -1, 2) && !tb_copy_range(e, 8, 0, 1));
    CHECK(tb_copy_range(e, 0, 0, 63) == 64);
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
    e->launch_mode=2; e->launch_bars=3; e->launch_seed=255; e->launch_target=7;
    len=tb_save(e,state,TB_STATE_CAP);
    CHECK(len && len+17<TB_STATE_CAP && !strncmp(state,"TBD:",4));
    CHECK(tb_load(r,state));
    CHECK(r->launch_mode==2 && r->launch_bars==3 && r->launch_seed==255 && r->launch_target==7);
    for (int slot=0;slot<TB_PATTERNS;++slot) {
        tb_select_pattern(r,slot);
        CHECK(r->pattern.global_key && r->pattern.global_scale==1 && r->pattern.global_root==3);
        for (int t=0;t<TB_TRACKS;++t) {
            TbTrack *tr=&r->pattern.track[t];
            CHECK(tr->velocity_mode==(slot+t)%3 && tr->velocity_scale==40+slot*20+t &&
                  tr->velocity_fixed==40+slot*8+t);
            CHECK(tr->destination==UINT64_C(0xabc0000000000000)+(unsigned)(slot*8+t));
            CHECK(tr->step[slot].note==48+t && tr->step[slot].key_anchor==4 &&
                  tr->step[slot].roll_length==2 && tr->step[slot].roll_end_velocity==90);
        }
    }
    free(state); free(r); free(e);
}

static void transition_patterns(TbEngine *e) {
    tb_select_pattern(e, 1);
    for (int row=0; row<16; ++row) note(e, 0, row, 72, 80, 0);
    tb_select_pattern(e, 0);
    for (int row=0; row<16; ++row) note(e, 0, row, 60, 80, 0);
}

static int run_morph(int seed, int bars_index, int *sequence) {
    static const int lengths[] = {1, 2, 4, 8};
    TbEngine *e = calloc(1, sizeof *e); Log *l = calloc(1, sizeof *l); CHECK(e && l);
    tb_init(e, capture, l); transition_patterns(e);
    TbPattern source = e->pattern, target = e->slots[1];
    e->launch_mode = 2; e->launch_bars = (uint8_t)bars_index; e->launch_seed = (uint8_t)seed;
    at(e, 0); tb_launch_pattern(e, 1);
    int out=0, has_source=0, has_target=0;
    int end_step = (4 + 4 * lengths[bars_index]) * 4;
    for (int i=1; i<=end_step; ++i) {
        int before=l->count; play_to(e, i * 0.25);
        for (int j=before;j<l->count;++j) if ((l->event[j].status & 0xf0)==0x90) {
            CHECK(l->event[j].a==60 || l->event[j].a==72);
            if (i>=16 && i<end_step) { sequence[out++]=l->event[j].a; has_source |= l->event[j].a==60; has_target |= l->event[j].a==72; }
        }
        if (i<end_step) CHECK(e->active_slot==0);
    }
    CHECK(e->active_slot==1 && !e->morph_state);
    CHECK(!memcmp(&e->slots[0], &source, sizeof source));
    CHECK(!memcmp(&e->pattern, &target, sizeof target));
    CHECK(has_source && has_target);
    free(l); free(e); return out;
}

static void morph_uses_each_patterns_velocity(void) {
    TbEngine *e = calloc(1, sizeof *e); Log *l = calloc(1, sizeof *l); CHECK(e && l);
    for (int scenario = 0; scenario < 3; ++scenario) {
        memset(l, 0, sizeof *l); tb_init(e, capture, l); transition_patterns(e);
        TbTrack *source = &e->pattern.track[0], *target = &e->slots[1].track[0];
        source->velocity_mode = scenario == 0 ? 1 : 2;
        source->velocity_scale = 200; source->velocity_fixed = 120;
        target->velocity_mode = scenario == 0 ? 2 : scenario == 1 ? 0 : 1;
        target->velocity_fixed = 60; target->velocity_scale = 50; target->default_velocity = 31;
        for (int row = 0; row < 16; ++row) {
            source->step[row].velocity = scenario == 0 ? 30 : 50;
            target->step[row].velocity = scenario == 1 ? 0 : scenario == 2 ? 80 : 100;
            if (scenario == 2) {
                target->step[row].roll_length = 1;
                target->step[row].rate = 2;
                target->step[row].roll_end_velocity = 40;
            }
        }
        e->morph_state = 2; e->morph_mode = 2; e->morph_target = 1;
        e->morph_seed = 42; e->morph_start = 0; e->morph_end = 4;
        int sources = 0, targets = 0, roll_ends = 0;
        for (int i = 0; i < 32; ++i) {
            int before = l->count; play_to(e, i * 0.125);
            for (int j = before; j < l->count; ++j) {
                Event ev = l->event[j];
                if ((ev.status & 0xf0) != 0x90) continue;
                if (ev.a == 60) { CHECK(ev.b == (scenario == 0 ? 60 : 120)); ++sources; }
                else {
                    CHECK(ev.a == 72);
                    if (scenario == 0) CHECK(ev.b == 60);
                    else if (scenario == 1) CHECK(ev.b == 31);
                    else { CHECK(ev.b == 40 || ev.b == 20); roll_ends += ev.b == 20; }
                    ++targets;
                }
            }
        }
        CHECK(sources && targets && (scenario != 2 || roll_ends));
    }
    free(l); free(e);
}

static void relationship_chronological_scheduler_matches_playback(void) {
    TbEngine *plain = calloc(1, sizeof *plain), *ordered = calloc(1, sizeof *ordered);
    Log *a = calloc(1, sizeof *a), *b = calloc(1, sizeof *b);
    CHECK(plain && ordered && a && b);
    tb_init(plain, capture, a); tb_init(ordered, capture, b);
    for (int t = 0; t < 4; ++t) {
        TbTrack *tr = &plain->pattern.track[t]; tr->length = (uint8_t)(7 + t * 3); tr->division = (uint8_t)(2 + t % 3);
        for (int row = 0; row < tr->length; row += 2) {
            TbStep *s = &tr->step[row]; s->note = (int16_t)(48 + t * 5 + row); s->velocity = (uint8_t)(70 + row);
            s->gate = 70; s->timing = (int8_t)((row % 3 - 1) * 35); s->timing_set = 1;
            if (row % 4 == 0) { s->hits = 2; s->rate = 3; }
            if (row % 6 == 0) { s->period = 4; s->offset = 1; s->cycles = 0x1b; }
        }
    }
    plain->pattern.swing = 62; ordered->pattern = plain->pattern;
    TbRelRule *rule = &ordered->relationships.active.rule[0];
    rule->enabled = 1; rule->behaviour = TB_REL_GROOVE; rule->amount = 0;
    double step = 128.0 * 120 / (60 * 44100);
    for (int i = 0; i < 900; ++i) {
        TbClock c = clock_at(fmod(i * step, 2.0), 1);
        c.cycle_valid = 1; c.cycle_start = 0; c.cycle_end = 2;
        tb_process(plain, &c); tb_process(ordered, &c);
    }
    for (int t = 0; t < TB_TRACKS; ++t) {
        int i = 0, j = 0;
        for (;;) {
            while (i < a->count && a->event[i].port != t) ++i;
            while (j < b->count && b->event[j].port != t) ++j;
            if (i == a->count || j == b->count) { CHECK(i == a->count && j == b->count); break; }
            Event x = a->event[i++], y = b->event[j++];
            CHECK(x.status == y.status && x.a == y.a && x.b == y.b && x.offset == y.offset);
        }
    }
    free(plain); free(ordered); free(a); free(b);
}

static void relationship_interval_playback(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    note(&e, 1, 0, 60, 80, 0); note(&e, 1, 2, 62, 80, 0);
    note(&e, 0, 0, 36, 80, 0); note(&e, 0, 1, 38, 80, 0); note(&e, 0, 2, 40, 80, 0);
    e.pattern.track[0].scale = 1;
    TbRelRule *r = &e.relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0;
    r->interval=4; r->amount=100;
    e.relationships.desired.rule[0] = *r;
    at(&e, 0); play_to(&e, .25); play_to(&e, .5);
    int found = 0, pitches[] = {67,67,69};
    for (int i = 0; i < l.count; ++i) if (l.event[i].port == 0 && (l.event[i].status & 0xf0) == 0x90) {
        CHECK(found < 3 && l.event[i].a == pitches[found]); ++found;
    }
    CHECK(found == 3 && e.pattern.track[0].step[0].note == 36);
    CHECK(e.relationships.written_attacks[1] == 2 && e.relationships.played_attacks[1] == 2);

    TbClock stopped = clock_at(0, 0); tb_process(&e, &stopped); l.count=0;
    e.pattern.track[1].muted=1; r->source_mode=TB_REL_WRITTEN;
    r->interval=6; r->interval_unit=TB_REL_SEMITONES; r->pitch_mode=TB_REL_CHROMATIC;
    at(&e, 0);
    CHECK(l.count == 1 && l.event[0].port == 0 && l.event[0].a == 66);
    CHECK(e.relationships.written_attacks[1] == 1 && e.relationships.played_attacks[1] == 0);
    e.relationships.desired.rule[0] = *r;
    tb_process(&e, &stopped); l.count=0; r->source_mode=TB_REL_PLAYED;
    at(&e, 0);
    CHECK(l.count == 1 && l.event[0].port == 0 && l.event[0].a == 36);

    Log midlog = {0}; TbEngine mid; tb_init(&mid, capture, &midlog);
    note(&mid, 1, 0, 60, 80, 0); note(&mid, 0, 1, 36, 80, 0);
    mid.pattern.track[0].scale=1;
    at(&mid, 0); /* source attack happens before a rule is enabled */
    TbRelRule later = mid.relationships.desired.rule[0];
    later.enabled=1; later.behaviour=TB_REL_INTERVAL; later.source_track=1; later.target_track=0;
    later.interval=4; later.amount=100; later.apply_boundary=TB_REL_APPLY_STEP;
    TbRelClock rc = {.position=.1,.playing=1}; rc.step_beats[0]=.25;
    CHECK(tb_rel_runtime_edit(&mid.relationships, 0, &later, &rc));
    play_to(&mid, .249);
    int heard = 0;
    for (int i=0; i<midlog.count; ++i) if (midlog.event[i].port == 0 && (midlog.event[i].status & 0xf0) == 0x90)
        { CHECK(midlog.event[i].a == 67); ++heard; }
    CHECK(heard == 1);

    TbEngine rytm; Log rytm_log={0}; tb_init(&rytm,capture,&rytm_log);
    note(&rytm,1,0,60,80,0); note(&rytm,0,0,36,80,0); rytm.pattern.track[0].scale=TB_SCALE_RYTM;
    TbRelRule *rr=&rytm.relationships.active.rule[0];
    rr->enabled=1; rr->behaviour=TB_REL_INTERVAL; rr->source_track=1; rr->target_track=0;
    rr->interval=7; rr->interval_unit=TB_REL_SEMITONES; rr->amount=100;
    at(&rytm,0); heard=0;
    for (int i=0; i<rytm_log.count; ++i) if (rytm_log.event[i].port==0 && (rytm_log.event[i].status&0xf0)==0x90)
        { CHECK(rytm_log.event[i].a==19); ++heard; } /* G3 wraps by octave to the RYTM G-1 trigger */
    CHECK(heard==1);
    rytm.relationships.desired.rule[0]=*rr; TbClock rst=clock_at(0,0); tb_process(&rytm,&rst); rytm_log.count=0;
    rr->pitch_mode=TB_REL_CHROMATIC; at(&rytm,0); heard=0;
    for (int i=0; i<rytm_log.count; ++i) if (rytm_log.event[i].port==0 && (rytm_log.event[i].status&0xf0)==0x90)
        { CHECK(rytm_log.event[i].a==67); ++heard; }
    CHECK(heard==1 && rytm.pattern.track[0].step[0].note==36);
}

static void relationship_note_count_schedule(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    note(&e, 1, 0, 60, 80, 0);
    for (int row=0; row<8; ++row) note(&e, 0, row, 36, 80, 0);
    e.pattern.track[0].scale=1;
    TbRelRule *r=&e.relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0;
    r->interval=4; r->amount=100; r->period_unit=TB_REL_TARGET_EVENTS; r->duration_unit=TB_REL_TARGET_EVENTS;
    r->every=4; r->duration=2;
    e.relationships.desired.rule[0]=*r;
    for (int row=0; row<8; ++row) play_to(&e, row*.25);
    int expected[]={67,67,36,36,67,67,36,36}, found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90) {
        CHECK(found < 8 && l.event[i].a == expected[found]); ++found;
    }
    CHECK(found==8);
    TbClock stopped=clock_at(0,0); tb_process(&e,&stopped); l.count=0;
    at(&e, 0);
    found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(l.event[i].a==67); ++found; }
    CHECK(found==1 && e.relationships.played_attacks[0]==1);
}

static void relationship_windows_follow_host_bar_origin(void) {
    Log l={0}; TbEngine e; tb_init(&e,capture,&l);
    note(&e,1,4,60,80,0); note(&e,0,6,36,80,0); e.pattern.track[0].scale=1;
    TbRelRule *r=&e.relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0;
    r->interval=4; r->amount=100; r->period_unit=TB_REL_BARS; r->duration_unit=TB_REL_BEATS;
    TbClock c=clock_at(1,1); c.time_sig_numerator=3; c.time_sig_denominator=4; c.bar_valid=1; c.bar_start=1;
    tb_process(&e,&c); play_clock_to(&e,&c,1.5);
    int found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(l.event[i].a==67); ++found; }
    CHECK(found==1);
}

static void relationship_time_trigger_note_duration(void) {
    Log l={0}; TbEngine e; tb_init(&e,capture,&l);
    note(&e,1,0,60,80,0);
    for (int row=0; row<4; ++row) note(&e,0,row,36,80,0);
    e.pattern.track[0].scale=1;
    TbRelRule *r=&e.relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0;
    r->interval=4; r->amount=100; r->period_unit=TB_REL_BARS; r->every=1;
    r->duration_unit=TB_REL_TARGET_EVENTS; r->duration=2;
    for (int row=0; row<4; ++row) play_to(&e,row*.25);
    int expected[]={67,67,36,36}, found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(found<4 && l.event[i].a==expected[found]); ++found; }
    CHECK(found==4);
    for (int row=4; row<=16; ++row) play_to(&e,row*.25);
    found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90 && l.event[i].a==67) ++found;
    CHECK(found==3); /* the next bar starts a fresh two-note window */
}

static void relationship_note_history_wraps(void) {
    Log l={0}; TbEngine *e=calloc(1,sizeof *e); CHECK(e); tb_init(e,capture,&l);
    e->pattern.track[0].length=64; e->pattern.track[0].division=6; e->pattern.track[0].scale=1;
    e->pattern.track[1].length=64; e->pattern.track[1].division=6;
    for (int row=0; row<64; ++row) note(e,0,row,36,70,0);
    note(e,1,0,60,70,0);
    TbRelRule *r=&e->relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0;
    r->interval=4; r->amount=100; r->period_unit=TB_REL_BARS; r->duration_unit=TB_REL_TARGET_EVENTS; r->duration=8;
    double block=128.0*120/(60*44100);
    for (int i=0; i*block<16; ++i) { TbClock c=clock_at(i*block,1); tb_process(e,&c); }
    int found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90) {
        CHECK(l.event[i].a==(found%48<8 ? 67 : 36)); ++found;
    }
    CHECK(found==193 && e->relationships.played_history[0].size==TB_REL_EVENT_HISTORY);
    CHECK(e->relationships.played_history[0].first_valid[0] && e->relationships.played_history[0].first_valid[63]);
    CHECK(fabs(e->relationships.played_history[0].first_beat[63] - 63.0/12) < 1e-9);
    free(e);

    e=calloc(1,sizeof *e); CHECK(e); l.count=0; tb_init(e,capture,&l);
    e->pattern.track[0].length=e->pattern.track[1].length=64;
    e->pattern.track[0].division=e->pattern.track[1].division=6; e->pattern.track[0].scale=1;
    for (int row=0; row<64; ++row) { note(e,0,row,36,70,0); note(e,1,row,60,70,0); }
    r=&e->relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0;
    r->interval=4; r->amount=100; r->period_unit=TB_REL_SOURCE_EVENTS; r->every=64;
    r->duration_unit=TB_REL_STEPS; r->duration=2;
    for (int i=0; i*block<16; ++i) { TbClock c=clock_at(i*block,1); tb_process(e,&c); }
    found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90) {
        CHECK(l.event[i].a==(found%64<2 ? 67 : 36)); ++found;
    }
    CHECK(found==193 && e->relationships.played_history[1].size==TB_REL_EVENT_HISTORY);
    free(e);
}

static void relationship_time_trigger_counts_source_mode(void) {
    Log l={0}; TbEngine e; tb_init(&e,capture,&l);
    note(&e,1,0,60,80,0); note(&e,1,2,64,80,0);
    e.pattern.track[1].step[2].period=4; e.pattern.track[1].step[2].offset=2;
    for (int row=0; row<4; ++row) note(&e,0,row,36,80,0);
    e.pattern.track[0].scale=1;
    TbRelRule *r=&e.relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0;
    r->interval=4; r->amount=100; r->period_unit=TB_REL_BARS; r->duration_unit=TB_REL_SOURCE_EVENTS; r->duration=2;
    e.relationships.desired.rule[0]=*r;
    for (int row=0; row<4; ++row) play_to(&e,row*.25);
    int found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(l.event[i].a==67); ++found; }
    CHECK(found==4); /* a condition-skipped source note does not consume PLAYED duration */
    TbClock stopped=clock_at(0,0); tb_process(&e,&stopped); l.count=0; r->source_mode=TB_REL_WRITTEN;
    for (int row=0; row<4; ++row) play_to(&e,row*.25);
    int expected[]={67,67,71,36}; found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(found<4 && l.event[i].a==expected[found]); ++found; }
    CHECK(found==4);
}

static void relationship_note_trigger_mixed_duration(void) {
    for (int mode=0; mode<2; ++mode) {
        Log l={0}; TbEngine e; tb_init(&e,capture,&l);
        for (int row=0; row<8; ++row) note(&e,0,row,36,80,0);
        note(&e,1,0,60,80,0); note(&e,1,2,60,80,0); note(&e,1,4,60,80,0);
        e.pattern.track[0].scale=1;
        TbRelRule *r=&e.relationships.active.rule[0];
        r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0; r->interval=4; r->amount=100;
        r->period_unit=TB_REL_SOURCE_EVENTS; r->every=2;
        r->duration_unit=mode ? TB_REL_TARGET_EVENTS : TB_REL_STEPS; r->duration=2;
        for (int row=0; row<8; ++row) play_to(&e,row*.25);
        int expected[]={67,67,36,36,67,67,36,36}, found=0;
        for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
            { CHECK(found<8 && l.event[i].a==expected[found]); ++found; }
        CHECK(found==8);
    }
}

static void relationship_time_period_with_note_offset(void) {
    Log l={0}; TbEngine e; tb_init(&e,capture,&l);
    for (int row=0; row<8; ++row) note(&e,0,row,36,80,0);
    note(&e,1,0,60,80,0); note(&e,1,4,60,80,0); e.pattern.track[0].scale=1;
    TbRelRule *r=&e.relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0;
    r->interval=4; r->amount=100; r->period_unit=TB_REL_BARS; r->every=1;
    r->duration_unit=TB_REL_STEPS; r->duration=2; r->offset_unit=TB_REL_SOURCE_EVENTS; r->offset=2;
    for (int row=0; row<8; ++row) play_to(&e,row*.25);
    int expected[]={36,36,36,36,67,67,36,36}, found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(found<8 && l.event[i].a==expected[found]); ++found; }
    CHECK(found==8);
}

static void relationship_note_trigger_respects_grid_order(void) {
    Log l={0}; TbEngine e; tb_init(&e,capture,&l);
    note(&e,1,0,60,80,0); note(&e,1,1,62,80,0); note(&e,1,2,64,80,0); note(&e,0,2,36,80,0);
    e.pattern.track[1].step[1].timing=50; e.pattern.track[1].step[2].timing=-50;
    e.pattern.track[0].scale=1; e.pattern.swing=75;
    TbRelRule *r=&e.relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0; r->interval=4; r->amount=100;
    r->period_unit=TB_REL_SOURCE_EVENTS; r->every=2; r->duration_unit=TB_REL_STEPS; r->duration=1;
    at(&e,0); play_to(&e,.375); play_to(&e,.5);
    int found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(l.event[i].a==71); ++found; }
    CHECK(found==1); /* source step 3 is third by grid, even though it sounded before step 2 */
}

static void relationship_follows_straight_grid_with_microtiming(void) {
    Log l={0}; TbEngine e; tb_init(&e,capture,&l);
    note(&e,1,0,60,80,0); note(&e,1,1,62,80,0); note(&e,0,1,36,80,0);
    e.pattern.track[0].scale=1;
    e.pattern.track[0].step[1].timing=-50; e.pattern.track[0].step[1].timing_set=1;
    e.pattern.track[1].step[1].timing=50; e.pattern.track[1].step[1].timing_set=1;
    TbRelRule *r=&e.relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0; r->interval=4; r->amount=100;
    r->period_unit=TB_REL_SOURCE_EVENTS; r->duration_unit=TB_REL_SOURCE_EVENTS; r->offset_unit=TB_REL_SOURCE_EVENTS;
    r->every=2; r->duration=1; r->offset=1;
    at(&e,0); play_to(&e,.125);
    int heard=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(l.event[i].a==69); ++heard; }
    CHECK(heard==1); /* source D is scheduled after this early target, but both are on step 2 */
    e.relationships.desired.rule[0]=*r; TbClock stopped=clock_at(0,0); tb_process(&e,&stopped); l.count=0;
    r->duration_unit=TB_REL_STEPS;
    at(&e,0); play_to(&e,.125); heard=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(l.event[i].a==69); ++heard; }
    CHECK(heard==1); /* the anticipated source event also opens a time window */

    TbEngine second; Log log2={0}; tb_init(&second,capture,&log2);
    note(&second,1,0,60,80,0); note(&second,1,1,62,80,0); note(&second,0,0,36,80,0);
    second.pattern.track[0].scale=1;
    second.pattern.track[0].step[0].timing=50; second.pattern.track[0].step[0].timing_set=1;
    second.pattern.track[1].step[1].timing=-50; second.pattern.track[1].step[1].timing_set=1;
    second.relationships.active.rule[0]=*r;
    second.relationships.active.rule[0].duration_unit=TB_REL_SOURCE_EVENTS;
    second.relationships.active.rule[0].offset=0;
    at(&second,0); play_to(&second,.125);
    heard=0;
    for (int i=0; i<log2.count; ++i) if (log2.event[i].port==0 && (log2.event[i].status&0xf0)==0x90)
        { CHECK(log2.event[i].a==67); ++heard; }
    CHECK(heard==1); /* the early next-step D must not replace this step's C */
}

static void relationship_sources_remain_unmodified(void) {
    Log l={0}; TbEngine e; tb_init(&e,capture,&l);
    note(&e, 0, 0, 36, 80, 0); note(&e, 1, 0, 64, 80, 0); note(&e, 2, 0, 60, 80, 0);
    TbRelRule *a=&e.relationships.active.rule[0], *b=&e.relationships.active.rule[1];
    a->enabled=1; a->behaviour=TB_REL_INTERVAL; a->source_track=2; a->target_track=1;
    a->interval=7; a->interval_unit=TB_REL_SEMITONES; a->pitch_mode=TB_REL_CHROMATIC; a->amount=100;
    *b=*a; b->source_track=1; b->target_track=0; b->interval=0;
    at(&e,0);
    int heard0=0, heard1=0;
    for (int i=0; i<l.count; ++i) if ((l.event[i].status & 0xf0)==0x90) {
        if (l.event[i].port==0) { CHECK(l.event[i].a==64); ++heard0; }
        if (l.event[i].port==1) { CHECK(l.event[i].a==67); ++heard1; }
    }
    CHECK(heard0==1 && heard1==1);
    CHECK(e.pattern.track[0].step[0].note==36 && e.pattern.track[1].step[0].note==64);
}

static void relationship_source_survives_failed_midi_off(void) {
    Log l={0}; TbEngine e; tb_init(&e,capture,&l);
    note(&e,1,0,60,80,0); note(&e,1,1,62,80,0); note(&e,0,2,36,80,0);
    e.pattern.track[0].scale=1;
    TbRelRule *r=&e.relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0; r->interval=4; r->amount=100;
    at(&e,0); l.fail_off=1; play_to(&e,.2); play_to(&e,.25); play_to(&e,.3);
    CHECK(e.relationships.played_attacks[1]==2);
    l.fail_off=0; play_to(&e,.4); play_to(&e,.5);
    int heard=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(l.event[i].a==69); ++heard; }
    CHECK(heard==1); /* D was eligible even though its MIDI send was blocked */
}

static void relationship_contour_playback(void) {
    Log l={0}; TbEngine e; tb_init(&e,capture,&l);
    note(&e,1,0,60,80,0); note(&e,1,1,62,80,0);
    note(&e,0,0,60,80,0); note(&e,0,1,60,80,0);
    e.pattern.track[0].scale=1;
    TbRelRule *r=&e.relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_CONTOUR; r->source_track=1; r->target_track=0;
    r->interval=1; r->amount=100;
    at(&e,0); play_to(&e,.25);
    int expected[]={60,62}, found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(found < 2 && l.event[i].a==expected[found]); ++found; }
    CHECK(found==2);
    TbClock stopped=clock_at(0,0); e.relationships.desired.rule[0]=*r;
    tb_process(&e,&stopped); l.count=0; r->contour_mode=TB_REL_OPPOSE;
    at(&e,0); play_to(&e,.25);
    int opposed[]={60,59}; found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(found < 2 && l.event[i].a==opposed[found]); ++found; }
    CHECK(found==2);
}

static void relationship_borrow_nearest_pitch(void) {
    Log l={0}; TbEngine e; tb_init(&e,capture,&l);
    note(&e,1,0,60,80,0); note(&e,1,4,64,80,0);
    note(&e,0,2,36,80,0); note(&e,0,3,38,80,0);
    TbRelRule *r=&e.relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_SWAP_PITCH; r->source_track=1; r->target_track=0;
    r->amount=100; r->pitch_mode=TB_REL_CHROMATIC;
    at(&e,0); play_to(&e,.5); play_to(&e,.75);
    int expected[]={60,64}, found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(found<2 && l.event[i].a==expected[found]); ++found; }
    CHECK(found==2); /* equal distances pick the earlier note; a later note can be nearer */

    e.relationships.desired.rule[0]=*r; TbClock stopped=clock_at(0,0); tb_process(&e,&stopped); l.count=0;
    e.pattern.track[1].step[4].period=4; e.pattern.track[1].step[4].offset=2;
    at(&e,0); play_to(&e,.75);
    found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(l.event[i].a==60); ++found; }
    CHECK(found==2); /* PLAYED skips the source condition */
    tb_process(&e,&stopped); l.count=0; r->source_mode=TB_REL_WRITTEN;
    at(&e,0); play_to(&e,.75);
    found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(found<2 && l.event[i].a==expected[found]); ++found; }
    CHECK(found==2); /* WRITTEN can borrow the skipped note */

    TbEngine sparse; Log sparse_log={0}; tb_init(&sparse,capture,&sparse_log);
    sparse.pattern.track[1].length=3; note(&sparse,1,2,64,80,0);
    sparse.pattern.track[1].step[2].period=16; sparse.pattern.track[1].step[2].offset=16;
    sparse.pattern.track[0].length=64; note(&sparse,0,48,36,80,0);
    sparse.relationships.active.rule[0]=*r; sparse.relationships.active.rule[0].source_mode=TB_REL_PLAYED;
    at(&sparse,12);
    found=0;
    for (int i=0; i<sparse_log.count; ++i) if (sparse_log.event[i].port==0 && (sparse_log.event[i].status&0xf0)==0x90)
        { CHECK(sparse_log.event[i].a==64); ++found; }
    CHECK(found==1); /* nearest note is in a neighbouring 16-cycle condition */

    TbEngine morph; Log morph_log={0}; tb_init(&morph,capture,&morph_log);
    morph.pattern.track[1].length=1; note(&morph,0,0,36,80,0);
    morph.slots[1].track[1].step[0].note=64; morph.slots[1].track[1].step[0].velocity=100;
    morph.morph_state=2; morph.morph_mode=2; morph.morph_start=0; morph.morph_end=32;
    morph.morph_seed=1; morph.morph_target=1; morph.relationships.active.rule[0]=*r;
    at(&morph,0); found=0;
    for (int i=0; i<morph_log.count; ++i) if (morph_log.event[i].port==0 && (morph_log.event[i].status&0xf0)==0x90)
        { CHECK(morph_log.event[i].a==64); ++found; }
    CHECK(found==1); /* note first appears well after 16 one-step source cycles */
}

static void relationship_destination_swap_releases_original_route(void) {
    RouteLog *l=calloc(1,sizeof *l); TbEngine *e=calloc(1,sizeof *e); CHECK(l && e);
    l->engine=e; tb_init(e,capture_route,l);
    note(e,0,0,60,80,0); note(e,1,0,67,80,0);
    e->pattern.track[0].channel=0; e->pattern.track[0].destination=111;
    e->pattern.track[1].channel=5; e->pattern.track[1].destination=222;
    TbRelRule *r=&e->relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_SWAP_DESTINATION; r->source_track=0; r->target_track=1; r->amount=100;
    at(e,0);
    CHECK(l->log.count==2);
    CHECK(l->log.event[0].port==0 && l->log.event[0].status==0x95 && l->destination[0]==222);
    CHECK(l->log.event[1].port==1 && l->log.event[1].status==0x90 && l->destination[1]==111);
    r->enabled=0; play_to(e,.1); CHECK(l->log.count==2); /* changing a rule does not cut held notes */
    l->log.fail_off=1; play_to(e,.2); l->log.fail_off=0; play_to(e,.21); /* retry on the original route */
    CHECK(l->log.count==4);
    for (int i=2; i<4; ++i) {
        Event x=l->log.event[i]; CHECK((x.status&0xf0)==0x80);
        if (x.port==0) CHECK(x.status==0x85 && l->destination[i]==222);
        else CHECK(x.port==1 && x.status==0x80 && l->destination[i]==111);
    }
    tb_init(e,capture_route,l); l->log.count=0;
    note(e,0,0,60,80,100); e->pattern.track[1].channel=5; e->pattern.track[1].destination=222;
    r=&e->relationships.active.rule[0]; r->enabled=1; r->behaviour=TB_REL_SWAP_DESTINATION;
    r->source_track=0; r->target_track=1; r->amount=100;
    at(e,0); CHECK(l->log.count==2 && l->log.event[0].status==0xe5 && l->log.event[1].status==0x95);
    tb_stop(e); CHECK(l->log.count==4 && l->log.event[2].status==0x85 && l->log.event[3].status==0xe5);
    for (int i=0; i<4; ++i) CHECK(l->destination[i]==222);
    tb_init(e,capture_route,l); l->log.count=0;
    note(e,0,0,60,80,0); e->pattern.track[0].step[0].hits=2; e->pattern.track[0].step[0].rate=3;
    e->pattern.track[1].channel=5; e->pattern.track[1].destination=222;
    r=&e->relationships.active.rule[0]; r->enabled=1; r->behaviour=TB_REL_SWAP_DESTINATION;
    r->source_track=0; r->target_track=1; r->amount=100;
    at(e,0); r->enabled=0; at(e,.0625);
    CHECK(l->log.count==3 && l->log.event[0].status==0x95 && l->log.event[1].status==0x85 && l->log.event[2].status==0x95);
    for (int i=0; i<3; ++i) CHECK(l->destination[i]==222); /* a roll keeps its first hit's route */
    tb_init(e,capture_route,l); l->log.count=0;
    for (int t=0; t<3; ++t) { note(e,t,0,60+t,80,0); e->pattern.track[t].channel=(uint8_t)t; e->pattern.track[t].destination=(uint64_t)(100+t); }
    r=&e->relationships.active.rule[0]; r->enabled=1; r->behaviour=TB_REL_SWAP_DESTINATION;
    r->source_track=0; r->target_track=1; r->amount=100;
    e->relationships.active.rule[1]=*r;
    e->relationships.active.rule[1].source_track=1; e->relationships.active.rule[1].target_track=2;
    at(e,0); CHECK(l->log.count==3);
    int expected_channel[]={2,0,1}; uint64_t expected_destination[]={102,100,101};
    for (int i=0; i<3; ++i) {
        int t=l->log.event[i].port;
        CHECK((l->log.event[i].status&15)==expected_channel[t] && l->destination[i]==expected_destination[t]);
    }
    free(e); free(l);
}

static void relationship_repeatable_across_block_sizes(void) {
    int sizes[] = {64,128,256}; Log *logs[3];
    for (int pass=0; pass<3; ++pass) {
        TbEngine *e=calloc(1,sizeof *e); logs[pass]=calloc(1,sizeof *logs[pass]); CHECK(e && logs[pass]);
        tb_init(e,capture,logs[pass]);
        for (int row=0; row<16; ++row) {
            note(e,0,row,48+row%5,70,0);
            e->pattern.track[0].step[row].timing=(int8_t)((row%3-1)*40);
            if (row%3==0) {
                note(e,1,row,60+row%7,80,0);
                e->pattern.track[1].step[row].timing=(int8_t)((row%5-2)*20);
                if (row%6==0) { e->pattern.track[1].step[row].period=4; e->pattern.track[1].step[row].offset=1; e->pattern.track[1].step[row].cycles=0x1b; }
            }
        }
        e->pattern.track[0].scale=1; e->pattern.swing=57;
        TbRelRule *r=&e->relationships.active.rule[0];
        r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0;
        r->interval=4; r->amount=55; r->chance=75; r->seed=132;
        r->variation_mode=TB_REL_EVOLVE; r->variation_unit=TB_REL_BARS; r->variation_every=1;
        double step=sizes[pass]*120.0/(60*44100);
        for (int block=0; block*step<8.0; ++block) {
            TbClock c=clock_at(block*step,1); c.frames=sizes[pass]; tb_process(e,&c);
        }
        free(e);
    }
    for (int pass=1; pass<3; ++pass) {
        int first=0, second=0;
        for (;;) {
            while (first<logs[0]->count && (logs[0]->event[first].port!=0 || (logs[0]->event[first].status&0xf0)!=0x90)) ++first;
            while (second<logs[pass]->count && (logs[pass]->event[second].port!=0 || (logs[pass]->event[second].status&0xf0)!=0x90)) ++second;
            if (first==logs[0]->count || second==logs[pass]->count) { CHECK(first==logs[0]->count && second==logs[pass]->count); break; }
            CHECK(logs[0]->event[first++].a==logs[pass]->event[second++].a);
        }
    }
    for (int i=0; i<3; ++i) free(logs[i]);
}

static void relationship_edits_split_audio_blocks(void) {
    Log l = {0}; TbEngine e; tb_init(&e, capture, &l);
    note(&e, 0, 1, 64, 80, 0);
    at(&e, .1);
    TbRelRule rule = e.relationships.desired.rule[0];
    rule.enabled = 1; rule.behaviour = TB_REL_INTERVAL; rule.apply_boundary = TB_REL_APPLY_STEP;
    TbRelClock clock = {.position=.1, .playing=1};
    clock.step_beats[0] = .25;
    CHECK(tb_rel_runtime_edit(&e.relationships, 0, &rule, &clock));
    CHECK(!e.relationships.active.rule[0].enabled);
    play_to(&e, .249); /* 128 frames at 120 BPM crosses step boundary .25 */
    CHECK(e.relationships.active.rule[0].enabled && !e.relationships.pending);
    CHECK(l.count == 1 && l.event[0].a == 64 && l.event[0].offset > 0);
    at(&e, .250); /* overlapped host block must not retrigger it */
    CHECK(l.count == 1);

    rule.amount = 40; rule.apply_boundary = TB_REL_APPLY_BAR;
    clock.position = .25; clock.bar_beats = 4;
    CHECK(tb_rel_runtime_edit(&e.relationships, 0, &rule, &clock));
    CHECK(e.relationships.apply_at[0] == 4);
    at(&e, 8.1); /* a locate moves a pending change to the next bar there */
    CHECK(e.relationships.pending && e.relationships.apply_at[0] == 12);
    CHECK(e.relationships.active.rule[0].amount != 40);
    at(&e, 11.999);
    CHECK(!e.relationships.pending && e.relationships.active.rule[0].amount == 40);

    TbEngine loop; tb_init(&loop, capture, &l);
    rule = loop.relationships.desired.rule[0];
    rule.enabled=1; rule.behaviour=TB_REL_GROOVE; rule.apply_boundary=TB_REL_APPLY_STEP;
    clock.position=.9; clock.step_beats[0]=.25;
    CHECK(tb_rel_runtime_edit(&loop.relationships, 0, &rule, &clock));
    TbClock c = clock_at(.999, 1); c.cycle_valid=1; c.cycle_start=0; c.cycle_end=1;
    tb_process(&loop, &c);
    CHECK(loop.loop_offset == 1 && loop.relationships.active.rule[0].enabled && !loop.relationships.pending);
    rule.amount=25; clock.position=1.1;
    CHECK(tb_rel_runtime_edit(&loop.relationships, 0, &rule, &clock));
    tb_rel_runtime_attack(&loop.relationships, 0, 1);
    tb_rel_runtime_source(&loop.relationships, 3, 1, 62, 1.25);
    tb_select_pattern(&loop, 1); /* immediate pattern changes use tb_stop internally */
    CHECK(loop.relationships.written_attacks[0] == 1 && loop.relationships.pending);
    CHECK(loop.relationships.apply_at[0] == .25); /* pending beat follows the new timeline */
    CHECK(loop.relationships.played_source[3][0].valid && loop.relationships.played_source[3][0].beat == .25);
    c.playing=0; tb_process(&loop, &c);
    CHECK(!loop.relationships.pending && loop.relationships.active.rule[0].amount == 25);
    CHECK(!loop.relationships.written_attacks[0] && !loop.relationships.played_attacks[0]);
}

typedef struct {
    double start, beat[128];
    int pitch[128], velocity[128];
    size_t count;
} GrooveLog;

static int capture_groove(void *context, int track, uint8_t status, uint8_t a, uint8_t b, int frame) {
    GrooveLog *log = context;
    if (track == 1 && (status & 0xf0) == 0x90) {
        CHECK(log->count < sizeof log->beat / sizeof log->beat[0]);
        log->beat[log->count] = log->start + frame / 22050.0;
        log->velocity[log->count] = b;
        log->pitch[log->count++] = a;
    }
    return 1;
}

static void relationship_rhythm_borrowing(void) {
    /* At full amount, the source supplies every attack time. Matching uses
     * the written grid, so microtiming on either track cannot change a tie. */
    for (int mode=0;mode<4;++mode) {
        TbEngine *e=calloc(1,sizeof *e);
        CHECK(e);
        GrooveLog log={0};
        tb_init(e,capture_groove,&log);
        for (int row=0;row<16;row+=4) note(e,0,row,36,50,0);
        e->pattern.track[0].step[4].timing=40;
        e->pattern.track[0].step[12].period=2;
        e->pattern.track[0].step[12].offset=2;
        note(e,1,1,60,80,0); note(e,1,5,67,80,0); note(e,1,10,74,80,0);
        e->pattern.track[1].step[1].timing=-20;
        e->pattern.track[1].step[1].velocity=67;
        e->pattern.track[1].step[5].velocity=82;
        e->pattern.track[1].step[10].velocity=94;
        e->pattern.track[0].muted=mode==1 || mode==2;
        if (mode==3) for (int i=0;i<16;++i) e->pattern.track[0].step[i].note=TB_REST;
        TbRelRule rule=e->relationships.active.rule[0];
        rule.enabled=1; rule.behaviour=TB_REL_BORROW; rule.target_track=1; rule.amount=100;
        rule.source_mode=mode==2 ? TB_REL_WRITTEN : TB_REL_PLAYED;
        CHECK(tb_relationship_edit(e,0,&rule));
        int frames=mode==2 ? 257 : 128;
        for (int block=0;block*frames<4*22050;++block) {
            log.start=block*frames/22050.0;
            TbClock clock=clock_at(log.start,1); clock.frames=frames;
            tb_process(e,&clock);
        }
        const double borrowed[]={0,1.1,2,3}, written[]={.2,1.25,2.5};
        const int pitch[]={60,67,74,74}, velocity[]={67,82,94,94};
        int from_source=mode==0 || mode==2, expected_count=mode==2 ? 4 : 3;
        /* A final block can also include an attack at the next cycle start. */
        CHECK(log.count==(size_t)expected_count ||
              (from_source && log.count==(size_t)expected_count+1 && log.beat[expected_count]>=4-1.01/22050));
        for (int i=0;i<expected_count;++i) {
            CHECK(fabs(log.beat[i]-(from_source ? borrowed[i] : written[i]))<=1.01/22050);
            CHECK(log.pitch[i]==pitch[i] && log.velocity[i]==velocity[i]);
        }
        CHECK(e->relationships.written_attacks[1]==3);
        CHECK(e->pattern.track[1].step[0].note==TB_REST && e->pattern.track[1].step[1].note==60);
        free(e);
    }
}

static void relationship_groove_playback(void) {
    for (int pass = 0; pass < 3; ++pass) for (int lock = 0; lock <= 1; ++lock) {
        const int frames[] = {64, 128, 257};
        TbEngine *e = calloc(1, sizeof *e);
        TbGrooveWorkspace *workspace = calloc(1, sizeof *workspace);
        CHECK(e && workspace);
        GrooveLog log = {0};
        tb_init(e, capture_groove, &log);
        e->groove = workspace;
        for (int row = 0; row < 16; row += 4) note(e,0,row,36,50,0);
        note(e,1,0,48,80,0); note(e,1,3,50,80,0);
        note(e,1,8,52,80,0); note(e,1,11,53,80,0);
        TbRelRule r = e->relationships.active.rule[0];
        r.enabled = 1; r.behaviour = TB_REL_GROOVE; r.target_track = 1;
        r.direction = lock ? TB_REL_EITHER : TB_REL_AFTER;
        r.amount = lock ? 100 : -100;
        CHECK(tb_relationship_edit(e,0,&r));
        for (int block = 0; block * frames[pass] < 8 * 22050; ++block) {
            log.start = block * frames[pass] / 22050.0;
            TbClock clock = clock_at(log.start,1); clock.frames = frames[pass];
            tb_process(e,&clock);
        }
        const double avoid_position[] = {.25,.75,2.25,2.75};
        const double lock_position[] = {0,1,2,3};
        const int pitch[] = {48,50,52,53};
        /* A block may also include the first attack of the third cycle. */
        CHECK(log.count >= 8 && log.count <= 9);
        for (size_t i = 0; i < 8; ++i) {
            double expected = 4 * (i / 4) + (lock ? lock_position[i%4] : avoid_position[i%4]);
            CHECK(fabs(log.beat[i] - expected) <= 1.01/22050);
            CHECK(log.pitch[i] == pitch[i%4]);
        }
        CHECK(e->relationships.played_attacks[1] >= 8);
        CHECK(e->pattern.track[1].step[0].note == 48 && e->pattern.track[1].step[1].note == TB_REST);
        free(workspace); free(e);
    }
}

static void relationship_groove_pending_edits(void) {
    TbEngine *e = calloc(1, sizeof *e);
    TbGrooveWorkspace *workspace = calloc(1, sizeof *workspace);
    CHECK(e && workspace);
    GrooveLog log={0}; tb_init(e,capture_groove,&log); e->groove=workspace;
    /* Move a bass note early from step 4 to kick at step 2. Disabling the
     * rule after the early attack must suppress the original step. */
    note(e,0,2,36,50,0); note(e,1,4,60,50,0);
    TbRelRule r=e->relationships.active.rule[0];
    r.enabled=1; r.behaviour=TB_REL_GROOVE; r.target_track=1;
    r.direction=TB_REL_BEFORE; r.amount=100; r.reach=2; r.apply_boundary=TB_REL_APPLY_STEP;
    CHECK(tb_relationship_edit(e,0,&r));
    for (int block=0;block<200;++block) {
        log.start=block*128/22050.0;
        TbClock clock=clock_at(log.start,1); tb_process(e,&clock);
        if (block==100) { r.enabled=0; CHECK(tb_relationship_edit(e,0,&r)); }
    }
    CHECK(log.count==1 && fabs(log.beat[0]-.5)<=1.01/22050);
    CHECK(e->relationships.played_attacks[1]==1);
    tb_stop(e); log.count=0;
    note(e,0,0,36,50,0); note(e,0,2,TB_REST,50,0);
    note(e,1,0,61,50,0); note(e,1,4,TB_REST,50,0);
    /* Preserve a late commitment when the rule is bypassed before its due
     * time. A collision on the straight grid redirects the bass two steps. */
    note(e,0,1,36,50,0);
    e->rel_clock.playing=0;
    r.enabled=1; r.direction=TB_REL_AFTER; r.amount=-100;
    CHECK(tb_relationship_edit(e,0,&r));
    for (int block=0;block<110;++block) {
        log.start=block*128/22050.0;
        TbClock clock=clock_at(log.start,1); tb_process(e,&clock);
        if (block==1) { r.enabled=0; CHECK(tb_relationship_edit(e,0,&r)); }
    }
    CHECK(log.count==1 && log.pitch[0]==61 && fabs(log.beat[0]-.5)<=1.01/22050);
    free(workspace); free(e);
}

static void relationship_groove_crosses_host_loop(void) {
    TbEngine *e=calloc(1,sizeof *e);
    TbGrooveWorkspace *workspace=calloc(1,sizeof *workspace);
    CHECK(e && workspace);
    GrooveLog log={0}; tb_init(e,capture_groove,&log); e->groove=workspace;
    e->pattern.swing=60;
    note(e,0,3,36,50,0); note(e,1,3,61,50,0);
    e->pattern.track[1].step[3].timing=-20;
    TbRelRule r=e->relationships.active.rule[0];
    r.enabled=1; r.behaviour=TB_REL_GROOVE; r.target_track=1; r.direction=TB_REL_AFTER;
    r.amount=-100;
    CHECK(tb_relationship_edit(e,0,&r));
    /* The original attack sounds at .75. Its next grid position is beat 1,
     * with the original -20% microtiming retained. A short host cycle wraps
     * before then, so the note is already committed when that wrap occurs. */
    for (int block=0; block<190; ++block) {
        log.start=block*128/22050.0;
        TbClock clock=clock_at(fmod(log.start,.9),1);
        clock.cycle_valid=1; clock.cycle_start=0; clock.cycle_end=.9;
        tb_process(e,&clock);
    }
    CHECK(log.count==1 && log.pitch[0]==61 && fabs(log.beat[0]-.95)<=1.01/22050);
    CHECK(e->relationships.played_attacks[1]==1);
    free(workspace); free(e);
}

static void relationship_edit_uses_transport_clock(void) {
    TbEngine e; tb_init(&e,NULL,NULL);
    TbRelRule rule=e.relationships.desired.rule[0];
    rule.enabled=1; rule.behaviour=TB_REL_INTERVAL; rule.source_track=1; rule.amount=100;
    CHECK(tb_relationship_edit(&e,0,&rule) && e.relationships.active.rule[0].enabled);
    at(&e,.1); rule.amount=40;
    CHECK(tb_relationship_edit(&e,0,&rule));
    CHECK(e.relationships.pending && e.relationships.apply_at[0]==4 && e.relationships.active.rule[0].amount==100);
    at(&e,3.999);
    CHECK(!e.relationships.pending && e.relationships.active.rule[0].amount==40);

    TbEngine meter; tb_init(&meter,NULL,NULL);
    TbClock c=clock_at(.1,1); c.time_sig_numerator=4; c.time_sig_denominator=4; c.bar_valid=1; c.bar_start=0;
    tb_process(&meter,&c);
    rule=meter.relationships.desired.rule[0]; rule.enabled=1; rule.behaviour=TB_REL_INTERVAL; rule.amount=100;
    CHECK(tb_relationship_edit(&meter,0,&rule) && meter.relationships.apply_at[0]==4);
    play_clock_to(&meter,&c,.99);
    c.ppq=1; c.time_sig_numerator=3; tb_process(&meter,&c);
    CHECK(meter.relationships.pending && meter.relationships.apply_at[0]==3);
    play_clock_to(&meter,&c,2.999);
    CHECK(!meter.relationships.pending && meter.relationships.active.rule[0].enabled);

    TbEngine missing; tb_init(&missing,NULL,NULL); at(&missing,.1);
    rule=missing.relationships.desired.rule[0]; rule.enabled=1; rule.behaviour=TB_REL_INTERVAL; rule.amount=100;
    CHECK(tb_relationship_edit(&missing,0,&rule) && missing.relationships.apply_at[0]==4);
    c=clock_at(.2,1); c.valid=0; tb_process(&missing,&c);
    CHECK(missing.relationships.sources_lost && !missing.running);
    c=clock_at(8.1,1); tb_process(&missing,&c);
    CHECK(missing.relationships.pending && missing.relationships.apply_at[0]==12);
}

static void relationship_phase_survives_pattern_switch(void) {
    Log l={0}; TbEngine e; tb_init(&e,capture,&l);
    note(&e,0,2,36,80,0); e.pattern.track[0].scale=1;
    e.slots[1]=e.pattern;
    TbRelRule *r=&e.relationships.active.rule[0];
    r->enabled=1; r->behaviour=TB_REL_INTERVAL; r->source_track=1; r->target_track=0;
    r->interval=4; r->amount=100; r->period_unit=TB_REL_BARS; r->every=2;
    r->duration_unit=TB_REL_BEATS; r->duration=2;
    e.loop_offset=4; e.running=e.high_water_valid=1; e.rel_clock.playing=1;
    tb_rel_runtime_source(&e.relationships,1,1,60,4.25);
    tb_select_pattern(&e,1);
    CHECK(e.rel_performance_offset==4 && e.relationships.played_source[1][0].beat==.25);
    at(&e,.5);
    int found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90)
        { CHECK(l.event[i].a==36); ++found; }
    CHECK(found==1); /* performance beat 4.5 is outside the first two beats of an eight-beat window */
    note(&e,0,3,36,80,0); r->every=1; r->offset=1; r->offset_unit=TB_REL_SOURCE_EVENTS;
    play_to(&e,.75); found=0;
    for (int i=0; i<l.count; ++i) if (l.event[i].port==0 && (l.event[i].status&0xf0)==0x90 && l.event[i].a==67) ++found;
    CHECK(found==1); /* the first-note anchor follows the shifted timeline too */
    TbClock stopped=clock_at(0,0); tb_process(&e,&stopped);
    CHECK(e.rel_performance_offset==0);
}

static void relationship_project_state(void) {
    TbEngine *e = calloc(1, sizeof *e), *restored = calloc(1, sizeof *restored);
    Log *l = calloc(1, sizeof *l); char *state = malloc(TB_STATE_CAP), *before = malloc(TB_STATE_CAP);
    CHECK(e && restored && l && state && before);
    tb_init(e, capture, l); tb_init(restored, capture, l);
    note(e, 0, 0, 60, 80, 0);
    size_t legacy_len = tb_save(e, before, TB_STATE_CAP);
    CHECK(legacy_len && !strncmp(before, "TB3:", 4));
    for (int full = 0; full < 2; ++full) {
        if (full) {
            for (int slot = 1; slot < TB_PATTERNS; ++slot) {
                tb_select_pattern(e, slot); note(e, slot, 0, 60+slot, 80, 0);
                e->pattern.track[slot].destination = UINT64_C(0x1234000000000000) + (unsigned)slot;
            }
            e->launch_mode = 2; e->launch_seed = 42;
        }
        for (int i = 0; i < TB_REL_RULES; ++i) {
            TbRelRule *r = &e->relationships.desired.rule[i];
            r->enabled = 1; r->behaviour = (uint8_t)(1+i%6);
            r->source_track = (uint8_t)(i%8); r->target_track = (uint8_t)((i+1)%8);
            r->seed = 1000 + (unsigned)i; r->every = (uint16_t)(i+1);
            r->duration = (uint16_t)(i+2); r->amount = (int8_t)(i*10-75);
            r->interval = (int16_t)(i-8); r->pitch_mode = (uint8_t)(i%2);
        }
        size_t n = tb_save(e, state, TB_STATE_CAP);
        CHECK(n && n + 16 < TB_STATE_CAP && !strncmp(state, "TBE:", 4));
        CHECK(tb_load(restored, state));
        CHECK(restored->active_slot == e->active_slot && restored->pattern.track[full ? 7 : 0].step[0].note == (full ? 67 : 60));
        for (int i = 0; i < TB_REL_RULES; ++i) {
            TbRelRule *r = &restored->relationships.desired.rule[i];
            CHECK(r->enabled && r->seed == 1000u + (unsigned)i && r->every == i+1 && r->amount == i*10-75);
        }
        CHECK(tb_save(restored, before, TB_STATE_CAP) == n && !strcmp(state, before));
        state[n-1] = state[n-1] == '0' ? '1' : '0';
        CHECK(!tb_load(restored, state));
        CHECK(tb_save(restored, state, TB_STATE_CAP) == n && !strcmp(state, before));
        state[100] = state[100] == 'A' ? 'B' : 'A';
        CHECK(!tb_load(restored, state));
        CHECK(tb_save(restored, state, TB_STATE_CAP) == n && !strcmp(state, before));
    }
    /* Opening an older project resets the global matrix to its default. */
    tb_init(e, capture, l); note(e, 0, 0, 61, 80, 0);
    CHECK(tb_save(e, state, TB_STATE_CAP) && tb_load(restored, state));
    CHECK(restored->relationships.desired.rule[0].enabled == 0 && restored->relationships.desired.rule[0].apply_boundary == TB_REL_APPLY_BAR);
    free(before); free(state); free(l); free(restored); free(e);
}

static void pattern_transitions(void) {
    int a[256], b[256], c[256];
    for (int duration=0; duration<4; ++duration) {
        int n=run_morph(42,duration,a), n2=run_morph(42,duration,b), n3=run_morph(43,duration,c);
        CHECK(n==n2 && n==n3 && n>0);
        CHECK(!memcmp(a,b,(size_t)n*sizeof *a));
        CHECK(memcmp(a,c,(size_t)n*sizeof *a));
    }
    TbEngine *e=calloc(1,sizeof *e); Log *l=calloc(1,sizeof *l); CHECK(e && l);
    tb_init(e,capture,l); transition_patterns(e); e->launch_mode=1;
    at(e,0); tb_launch_pattern(e,1);
    for (int i=1;i<16;++i) play_to(e,i*.25);
    CHECK(e->active_slot==0); play_to(e,3.999); CHECK(e->active_slot==1);
    tb_select_pattern(e,0); e->launch_mode=2; at(e,0); tb_launch_pattern(e,1);
    play_to(e,.25); tb_stop(e); CHECK(!e->morph_state && e->active_slot==0);
    /* An armed morph while stopped begins on the bar when playback starts. */
    tb_launch_pattern(e,1); TbClock stopped=clock_at(0,0); tb_process(e,&stopped);
    CHECK(e->morph_state==1); at(e,0); CHECK(e->morph_state==2 && fabs(e->morph_start)<1e-9);
    tb_stop(e);
    /* Launch settings survive a project save, but an in-flight mix does not. */
    e->launch_mode=2; e->launch_bars=3; e->launch_seed=73; e->launch_target=4;
    char *state=malloc(TB_STATE_CAP); TbEngine *restored=calloc(1,sizeof *restored); CHECK(state && restored);
    size_t n=tb_save(e,state,TB_STATE_CAP); CHECK(n && n+17<TB_STATE_CAP && !strncmp(state,"TBD:",4));
    tb_init(restored,capture,l); CHECK(tb_load(restored,state));
    CHECK(restored->launch_mode==2 && restored->launch_bars==3 && restored->launch_seed==73 && restored->launch_target==4 && !restored->morph_state);
    state[n-9] = state[n-9]=='0' ? '1' : '0'; CHECK(!tb_load(restored,state));
    /* End-of-bar follows a reported 3/4 meter, not an assumed four beats. */
    tb_init(e,capture,l); transition_patterns(e); e->launch_mode=1;
    TbClock meter=clock_at(0,1); meter.time_sig_numerator=3; meter.time_sig_denominator=4; meter.bar_valid=1;
    tb_process(e,&meter); tb_launch_pattern(e,1);
    for (int i=1;i<=11;++i) play_clock_to(e,&meter,i*.25);
    CHECK(e->active_slot==0); play_clock_to(e,&meter,2.999); CHECK(e->active_slot==1);
    /* A missing meter must not use a stale bar start with the 4/4 fallback. */
    tb_init(e,capture,l); transition_patterns(e); e->launch_mode=1;
    TbClock fallback=clock_at(3.1,1); fallback.bar_valid=1; fallback.bar_start=3.0;
    tb_process(e,&fallback); tb_launch_pattern(e,1); fallback.ppq=3.2; tb_process(e,&fallback);
    CHECK(e->morph_state==2 && fabs(e->morph_start-4.0)<1e-9);
    /* A morph continues over repeated MPC transport-loop wraps. */
    memset(l,0,sizeof *l); tb_init(e,capture,l); transition_patterns(e);
    e->launch_mode=2; e->launch_bars=1; e->launch_seed=42;
    double block=128.0*120.0/(60.0*44100.0);
    for (int i=0;i<2300 && e->active_slot==0;++i) {
        TbClock loop=clock_at(fmod(i*block,4.0),1);
        loop.cycle_valid=1; loop.cycle_start=0; loop.cycle_end=4;
        loop.time_sig_numerator=4; loop.time_sig_denominator=4; loop.bar_valid=1;
        tb_process(e,&loop);
        if (i==20) tb_launch_pattern(e,1);
    }
    CHECK(e->active_slot==1 && !e->morph_state);
    /* A failed note-off keeps the source pattern until the release succeeds. */
    memset(l,0,sizeof *l); tb_init(e,capture,l); transition_patterns(e); e->launch_mode=1;
    at(e,0); tb_launch_pattern(e,1);
    for (int i=1;i<16;++i) play_to(e,i*.25);
    l->fail_off=1; play_to(e,3.999); CHECK(e->active_slot==0 && e->morph_state==2);
    l->fail_off=0; play_to(e,4.01); CHECK(e->active_slot==1 && !e->morph_state);
    free(restored); free(state); free(l); free(e);
}

static void shared_channel_orders_note_off_before_fresh_note_on(void) {
    /* Two tracks sharing a MIDI channel with no relationship rules active:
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

int main(void) {
    start_and_offsets();
    shared_channel_orders_note_off_before_fresh_note_on();
    short_forward_seek_skips_intervening_steps();
    lowest_midi_note();
    entry_is_not_playback_rate();
    global_entry_advance();
    eight_pattern_bank();
    pattern_switch_releases_notes();
    full_eight_pattern_roundtrip();
    morph_uses_each_patterns_velocity();
    relationship_chronological_scheduler_matches_playback();
    relationship_interval_playback();
    relationship_note_count_schedule();
    relationship_windows_follow_host_bar_origin();
    relationship_time_trigger_note_duration();
    relationship_note_history_wraps();
    relationship_time_trigger_counts_source_mode();
    relationship_note_trigger_mixed_duration();
    relationship_time_period_with_note_offset();
    relationship_note_trigger_respects_grid_order();
    relationship_follows_straight_grid_with_microtiming();
    relationship_sources_remain_unmodified();
    relationship_source_survives_failed_midi_off();
    relationship_contour_playback();
    relationship_borrow_nearest_pitch();
    relationship_destination_swap_releases_original_route();
    relationship_repeatable_across_block_sizes();
    relationship_groove_playback();
    relationship_rhythm_borrowing();
    relationship_groove_pending_edits();
    relationship_groove_crosses_host_loop();
    relationship_edits_split_audio_blocks();
    relationship_edit_uses_transport_clock();
    relationship_phase_survives_pattern_switch();
    relationship_project_state();
    pattern_transitions();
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
