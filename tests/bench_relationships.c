#define _POSIX_C_SOURCE 200809L
#include "tracker.h"
#include "relationship_math.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* Engine-only stress benchmark: it does not include ALSA or the MPC app. */
static int discard(void *context, int port, uint8_t status, uint8_t a, uint8_t b, int frame) {
    (void)context; (void)port; (void)status; (void)a; (void)b; (void)frame;
    return 1;
}

static uint64_t ns(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC, &t)) return 0;
    return (uint64_t)t.tv_sec * UINT64_C(1000000000) + (uint64_t)t.tv_nsec;
}

static int run(int mode) {
    TbEngine *e = calloc(1, sizeof *e);
    TbGrooveWorkspace *workspace = calloc(1, sizeof *workspace);
    if (!e || !workspace) { free(e); free(workspace); return 0; }
    tb_init(e, discard, NULL);
    e->groove = workspace;
    for (int t = 0; t < TB_TRACKS; ++t) {
        TbTrack *track = &e->pattern.track[t];
        track->division = 6; track->length = 16; track->scale = 1;
        for (int row = 0; row < 16; ++row) {
            track->step[row].note = (int16_t)(48 + (row + t) % 24);
            track->step[row].velocity = 100; track->step[row].gate = 80;
            track->step[row].timing = (int8_t)((row % 3 - 1) * 40);
        }
    }
    if (mode==3) {
        TbTrack *source=&e->pattern.track[7];
        for (int row=1; row<16; ++row) source->step[row].note=TB_REST;
        source->step[0].period=16; source->step[0].offset=16;
    }
    if (mode) for (int i = 0; i < TB_REL_RULES; ++i) {
        TbRelRule *r = &e->relationships.active.rule[i];
        r->enabled = 1; r->behaviour = mode==3 ? TB_REL_SWAP_PITCH : TB_REL_INTERVAL;
        r->source_track = (uint8_t)(mode==3 ? 7 : i % TB_TRACKS); r->target_track = (uint8_t)(mode >= 2 ? 0 : (i + 1) % TB_TRACKS);
        r->amount = 100; r->interval = (int16_t)(mode == 2 ? 127 : i % 7 - 3);
        r->variation_mode = TB_REL_EVOLVE; r->variation_unit = TB_REL_BARS;
        if (mode==4) { r->period_unit=TB_REL_BARS; r->duration_unit=TB_REL_TARGET_EVENTS; r->duration=8; }
    }
    if (mode == 5) {
        for (int i = 0; i < TB_TRACKS; ++i) {
            TbRelRule *r = &e->relationships.active.rule[i];
            r->behaviour = TB_REL_GROOVE;
            r->source_track = (uint8_t)((i+1)%TB_TRACKS);
            r->target_track = (uint8_t)i;
            r->amount = -100; r->reach = TB_GROOVE_REACH;
            r->direction = TB_REL_AFTER;
            /* Leave gaps in both tracks so conflict and move searches run. */
            for (int j = 0; j < 16; ++j)
                if ((j+i)%4 == 3) e->pattern.track[i].step[j].note = TB_REST;
        }
    }
    enum { BLOCKS = 15000, BINS = 10001 };
    unsigned histogram[BINS] = {0};
    uint64_t total = 0, maximum = 0;
    for (int i = 0; i < BLOCKS; ++i) {
        TbClock c = {.ppq=i * (128.0 * 120 / (60 * 44100)), .bpm=120,
                     .sample_rate=44100, .frames=128, .playing=1, .valid=1};
        uint64_t before = ns(); tb_process(e, &c); uint64_t elapsed = ns() - before;
        total += elapsed;
        if (elapsed > maximum) maximum = elapsed;
        unsigned bin = elapsed / 1000 >= BINS ? BINS - 1 : (unsigned)(elapsed / 1000);
        ++histogram[bin];
    }
    unsigned sum = 0, p99 = 0;
    for (unsigned i = 0; i < BINS; ++i) { sum += histogram[i]; if (sum >= BLOCKS * 99 / 100) { p99 = i; break; } }
    printf("%s: mean %.1f us, p99 %s %u us, max %.1f us per 128-frame block\n",
           mode == 5 ? "8 avoid rules + 8 interval rules" : mode == 4 ? "16 bar / note windows" : mode == 3 ? "16 sparse pitch borrowers" : mode == 2 ? "16 extreme intervals on one track" : mode == 1 ? "16 interval rules" : "no rules",
           (double)total / BLOCKS / 1000,
           p99 == BINS - 1 ? ">=" : "<", p99 == BINS - 1 ? p99 : p99 + 1, (double)maximum / 1000);
    free(workspace); free(e);
    return 1;
}

static int groove_reference(void) {
    enum { NOTES=128, RUNS=500 };
    TbRelNote source[NOTES], target[NOTES], out[NOTES];
    TbRelBank bank; tb_rel_bank_init(&bank);
    TbRelRule *r=&bank.rule[0]; r->enabled=1; r->behaviour=TB_REL_GROOVE;
    r->amount=-100; r->direction=TB_REL_AFTER;
    for (int i=0; i<NOTES; ++i) {
        source[i]=(TbRelNote){.beat=i*.5,.step={.note=36}};
        target[i]=(TbRelNote){.beat=i*.5,.row=(uint8_t)(i%64),.step={.note=48}};
    }
    uint64_t before=ns();
    for (int i=0; i<RUNS; ++i)
        if (tb_rel_canonical_groove(r,source,NOTES,target,NOTES,NULL,out,NOTES,.25,4,0)!=NOTES) return 0;
    printf("avoid/lock reference: %.1f us per 128-note planning pass (not yet real-time integrated)\n",
           (double)(ns()-before)/RUNS/1000);
    return 1;
}

static int sounded_plan_reference(void) {
    enum { NOTES=128, RUNS=500 };
    TbRelNote old[NOTES], next[NOTES], out[NOTES]; TbRelLedger ledger={0};
    for (int i=0; i<NOTES; ++i) {
        old[i]=(TbRelNote){.beat=i*.25,.cycle=i/64,.row=(uint8_t)(i%64),.step={.note=48}};
        next[i]=old[i];
    }
    uint64_t before=ns();
    for (int i=0; i<RUNS; ++i) {
        size_t written=0;
        if (tb_rel_plan_sounded_block(old,next,NOTES,64,.25,50,0,0,.006,&ledger,out,NOTES,&written)!=TB_REL_SOUND_OK) return 0;
    }
    printf("sounded block reference: %.1f us per 128-note pass (not yet real-time integrated)\n",
           (double)(ns()-before)/RUNS/1000);
    return 1;
}

int main(void) {
    puts("Engine only; excludes ALSA, wrapper and MPC workload. Run on target hardware for meaningful timing.");
    return run(0) && run(1) && run(2) && run(3) && run(4) && run(5) && groove_reference() && sounded_plan_reference() ? 0 : 1;
}
