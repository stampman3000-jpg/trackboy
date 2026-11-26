#include "relationship_runtime.h"
#include "relationship_math.h"
#include <math.h>
#include <string.h>

void tb_rel_runtime_init(TbRelRuntime *runtime, const TbRelBank *initial) {
    if (!runtime) return;
    memset(runtime, 0, sizeof *runtime);
    if (initial) runtime->active = *initial;
    else tb_rel_bank_init(&runtime->active);
    runtime->desired = runtime->active;
}

int tb_rel_runtime_edit(TbRelRuntime *r, int index, const TbRelRule *value, const TbRelClock *clock) {
    if (!r || index < 0 || index >= TB_REL_RULES || !tb_rel_rule_valid(value) || !clock) return 0;
    uint32_t mask = UINT32_C(1) << index;
    if (tb_rel_rule_equal(&r->desired.rule[index], value)) return 1; /* host echoes must not postpone a change */
    if (tb_rel_rule_equal(&r->active.rule[index], value)) {
        r->desired.rule[index] = *value; r->pending &= ~mask; return 1;
    }
    double boundary = 0;
    if (clock->playing) {
        double origin = value->apply_boundary == TB_REL_APPLY_STEP ? clock->step_origin[value->clock_track] :
                        value->apply_boundary == TB_REL_APPLY_BEAT ? clock->beat_origin : clock->bar_origin;
        double interval = value->apply_boundary == TB_REL_APPLY_STEP ? clock->step_beats[value->clock_track] :
                          value->apply_boundary == TB_REL_APPLY_BEAT ? clock->beat_beats : clock->bar_beats;
        boundary = tb_rel_next_boundary(clock->position, origin, interval);
        if (!isfinite(boundary)) return 0;
    }
    r->desired.rule[index] = *value;
    if (!clock->playing) { r->active.rule[index] = *value; r->pending &= ~mask; }
    else { r->pending |= mask; r->apply_at[index] = boundary; }
    return 1;
}

double tb_rel_runtime_next(const TbRelRuntime *r) {
    if (!r) return HUGE_VAL;
    double next = HUGE_VAL;
    for (int i = 0; i < TB_REL_RULES; ++i)
        if ((r->pending & (UINT32_C(1) << i)) && r->apply_at[i] < next) next = r->apply_at[i];
    return next;
}

void tb_rel_runtime_commit(TbRelRuntime *r, double position) {
    if (!r || !isfinite(position)) return;
    for (int i = 0; i < TB_REL_RULES; ++i) {
        uint32_t mask = UINT32_C(1) << i;
        if ((r->pending & mask) && r->apply_at[i] <= position + 1e-10) {
            r->active.rule[i] = r->desired.rule[i]; r->pending &= ~mask;
        }
    }
}

int tb_rel_runtime_rebase(TbRelRuntime *r, const TbRelClock *clock) {
    if (!r || !clock) return 0;
    if (!clock->playing) { r->active = r->desired; r->pending = 0; return 1; }
    double next[TB_REL_RULES];
    for (int i = 0; i < TB_REL_RULES; ++i) if (r->pending & (UINT32_C(1) << i)) {
        const TbRelRule *v = &r->desired.rule[i];
        double origin = v->apply_boundary == TB_REL_APPLY_STEP ? clock->step_origin[v->clock_track] :
                        v->apply_boundary == TB_REL_APPLY_BEAT ? clock->beat_origin : clock->bar_origin;
        double interval = v->apply_boundary == TB_REL_APPLY_STEP ? clock->step_beats[v->clock_track] :
                          v->apply_boundary == TB_REL_APPLY_BEAT ? clock->beat_beats : clock->bar_beats;
        next[i] = tb_rel_next_boundary(clock->position, origin, interval);
        if (!isfinite(next[i])) return 0;
    }
    for (int i = 0; i < TB_REL_RULES; ++i) if (r->pending & (UINT32_C(1) << i)) r->apply_at[i] = next[i];
    return 1;
}

void tb_rel_runtime_attack(TbRelRuntime *r, int track, int played) {
    if (!r || track < 0 || track >= TB_REL_TRACKS) return;
    if (r->written_attacks[track] != UINT64_MAX) ++r->written_attacks[track];
    if (played && r->played_attacks[track] != UINT64_MAX) ++r->played_attacks[track];
}

static void remember_source(TbRelSource history[2], int pitch, double beat) {
    TbRelSource next = {.beat=beat, .pitch=(int16_t)pitch, .valid=1};
    if (history[0].valid && fabs(beat - history[0].beat) <= 1e-10) { history[0] = next; return; }
    if (history[1].valid && fabs(beat - history[1].beat) <= 1e-10) { history[1] = next; return; }
    if (!history[0].valid || beat >= history[0].beat) { history[1] = history[0]; history[0] = next; }
    else if (!history[1].valid || beat >= history[1].beat) history[1] = next;
}

static void remember_event(TbRelEventHistory *history, double beat, uint64_t ordinal) {
    /* Adjacent microtimed steps can sound in reverse grid order. Keep their
     * ordinals in straight-grid order for note-counted rule windows. */
    if (history->size && ordinal>1) {
        int previous=(history->head+TB_REL_EVENT_HISTORY-1)%TB_REL_EVENT_HISTORY;
        if (history->beat[previous]>beat+1e-10 && history->ordinal[previous]==ordinal-1) {
            history->ordinal[previous]=ordinal;
            if (ordinal<=TB_REL_FIRST_EVENTS) {
                history->first_beat[ordinal-1]=history->beat[previous]; history->first_valid[ordinal-1]=1;
            }
            --ordinal;
        }
    }
    history->beat[history->head]=beat;
    history->ordinal[history->head]=ordinal;
    if (ordinal && ordinal<=TB_REL_FIRST_EVENTS) {
        history->first_beat[ordinal-1]=beat; history->first_valid[ordinal-1]=1;
    }
    history->head=(uint16_t)((history->head+1)%TB_REL_EVENT_HISTORY);
    if (history->size<TB_REL_EVENT_HISTORY) ++history->size;
}

void tb_rel_runtime_source(TbRelRuntime *r, int track, int played, int pitch, double beat) {
    if (!r || track < 0 || track >= TB_REL_TRACKS || pitch < 0 || pitch > 127 || !isfinite(beat)) return;
    tb_rel_runtime_attack(r, track, played);
    remember_source(r->written_source[track], pitch, beat);
    remember_event(&r->written_history[track], beat, r->written_attacks[track]);
    if (played) {
        remember_source(r->played_source[track], pitch, beat);
        remember_event(&r->played_history[track], beat, r->played_attacks[track]);
    }
}

void tb_rel_runtime_reset_sources(TbRelRuntime *r) {
    if (!r) return;
    memset(r->written_source, 0, sizeof r->written_source);
    memset(r->played_source, 0, sizeof r->played_source);
    for (int t=0; t<TB_REL_TRACKS; ++t) {
        r->written_history[t].head=r->written_history[t].size=0;
        r->played_history[t].head=r->played_history[t].size=0;
        memset(r->written_history[t].first_valid,0,sizeof r->written_history[t].first_valid);
        memset(r->played_history[t].first_valid,0,sizeof r->played_history[t].first_valid);
    }
}

void tb_rel_runtime_shift_sources(TbRelRuntime *r, double offset) {
    if (!r || !isfinite(offset) || offset==0) return;
    for (int t = 0; t < TB_REL_TRACKS; ++t) for (int i = 0; i < 2; ++i) {
        if (r->written_source[t][i].valid) r->written_source[t][i].beat -= offset;
        if (r->played_source[t][i].valid) r->played_source[t][i].beat -= offset;
    }
    for (int t=0; t<TB_REL_TRACKS; ++t) {
        TbRelEventHistory *histories[2]={&r->written_history[t],&r->played_history[t]};
        for (int h=0; h<2; ++h) for (int i=0; i<histories[h]->size; ++i) {
            int slot=(histories[h]->head+TB_REL_EVENT_HISTORY-1-i)%TB_REL_EVENT_HISTORY;
            histories[h]->beat[slot] -= offset;
        }
        for (int h=0; h<2; ++h) for (int i=0; i<TB_REL_FIRST_EVENTS; ++i)
            if (histories[h]->first_valid[i]) histories[h]->first_beat[i] -= offset;
    }
}

void tb_rel_runtime_reset_counts(TbRelRuntime *r) {
    if (!r) return;
    memset(r->written_attacks, 0, sizeof r->written_attacks);
    memset(r->played_attacks, 0, sizeof r->played_attacks);
    for (int t=0; t<TB_REL_TRACKS; ++t) {
        r->written_history[t].head=r->written_history[t].size=0;
        r->played_history[t].head=r->played_history[t].size=0;
        memset(r->written_history[t].first_valid,0,sizeof r->written_history[t].first_valid);
        memset(r->played_history[t].first_valid,0,sizeof r->played_history[t].first_valid);
    }
}

void tb_rel_ledger_reset(TbRelLedger *ledger) {
    if (ledger) memset(ledger->valid,0,sizeof ledger->valid);
}

int tb_rel_ledger_seen(const TbRelLedger *ledger, int track, int64_t step) {
    if (!ledger || track<0 || track>=TB_REL_TRACKS || step<0) return 0;
    size_t slot=(size_t)((uint64_t)step % TB_REL_LEDGER_SIZE);
    return ledger->valid[track][slot] && ledger->step[track][slot]==step;
}

int tb_rel_ledger_mark(TbRelLedger *ledger, int track, int64_t step) {
    if (!ledger || track<0 || track>=TB_REL_TRACKS || step<0) return 0;
    size_t slot=(size_t)((uint64_t)step % TB_REL_LEDGER_SIZE);
    if (ledger->valid[track][slot] && ledger->step[track][slot]==step) return 0;
    ledger->step[track][slot]=step; ledger->valid[track][slot]=1;
    return 1;
}
