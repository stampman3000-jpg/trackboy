#ifndef TRACKERBOY_RELATIONSHIP_RUNTIME_H
#define TRACKERBOY_RELATIONSHIP_RUNTIME_H

#include "relationship_rules.h"

/* A lookahead up to 64 steps needs to remember which original events have
 * already fired. The 256-entry ring is safe only while the planner never
 * revisits identities separated by 256 or more steps in the same epoch. */
#define TB_REL_LEDGER_SIZE 256
#define TB_REL_EVENT_HISTORY 128
#define TB_REL_FIRST_EVENTS 64
typedef struct {
    int64_t step[TB_REL_TRACKS][TB_REL_LEDGER_SIZE];
    uint8_t valid[TB_REL_TRACKS][TB_REL_LEDGER_SIZE];
} TbRelLedger;

typedef struct { double beat; int16_t pitch; uint8_t valid; } TbRelSource;
typedef struct {
    double beat[TB_REL_EVENT_HISTORY];
    uint64_t ordinal[TB_REL_EVENT_HISTORY];
    double first_beat[TB_REL_FIRST_EVENTS];
    uint8_t first_valid[TB_REL_FIRST_EVENTS];
    uint16_t head, size;
} TbRelEventHistory;

typedef struct {
    double position; /* continuous musical time, including known host-loop wraps */
    double step_origin[TB_REL_TRACKS], step_beats[TB_REL_TRACKS];
    double beat_origin, beat_beats;
    double bar_origin, bar_beats;
    int playing;
} TbRelClock;

typedef struct {
    TbRelBank active, desired;
    uint32_t pending;
    double apply_at[TB_REL_RULES];
    uint64_t written_attacks[TB_REL_TRACKS], played_attacks[TB_REL_TRACKS];
    TbRelSource written_source[TB_REL_TRACKS][2], played_source[TB_REL_TRACKS][2];
    TbRelEventHistory written_history[TB_REL_TRACKS], played_history[TB_REL_TRACKS];
    uint8_t sources_lost;
} TbRelRuntime;

void tb_rel_runtime_init(TbRelRuntime *runtime, const TbRelBank *initial);
int tb_rel_runtime_edit(TbRelRuntime *runtime, int index, const TbRelRule *value, const TbRelClock *clock);
double tb_rel_runtime_next(const TbRelRuntime *runtime);
void tb_rel_runtime_commit(TbRelRuntime *runtime, double position);
int tb_rel_runtime_rebase(TbRelRuntime *runtime, const TbRelClock *clock);

/* Called once per chronologically dispatched initial attack; written is
 * always counted, and played is counted only if eligible after conditions. */
void tb_rel_runtime_attack(TbRelRuntime *runtime, int track, int played);
void tb_rel_runtime_source(TbRelRuntime *runtime, int track, int played, int pitch, double beat);
void tb_rel_runtime_reset_counts(TbRelRuntime *runtime);
void tb_rel_runtime_reset_sources(TbRelRuntime *runtime);
void tb_rel_runtime_shift_sources(TbRelRuntime *runtime, double offset);

void tb_rel_ledger_reset(TbRelLedger *ledger);
int tb_rel_ledger_seen(const TbRelLedger *ledger, int track, int64_t step);
int tb_rel_ledger_mark(TbRelLedger *ledger, int track, int64_t step);

#endif
