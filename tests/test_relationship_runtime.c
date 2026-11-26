#include "relationship_runtime.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

int main(void) {
    TbRelRuntime r; tb_rel_runtime_init(&r, NULL);
    TbRelClock clock = {.position=3.25,.step_beats={.25,.5},.beat_beats=1,.bar_beats=4,.playing=1};
    TbRelRule edit = r.desired.rule[0]; edit.enabled=1; edit.behaviour=TB_REL_GROOVE; edit.amount=-70;
    CHECK(tb_rel_runtime_edit(&r, 0, &edit, &clock));
    CHECK(!r.active.rule[0].enabled && r.desired.rule[0].amount == -70 && tb_rel_runtime_next(&r) == 4);
    clock.position = 3.9; CHECK(tb_rel_runtime_edit(&r, 0, &edit, &clock) && tb_rel_runtime_next(&r) == 4);
    tb_rel_runtime_commit(&r, 3.99); CHECK(!r.active.rule[0].enabled);
    tb_rel_runtime_commit(&r, 4); CHECK(r.active.rule[0].enabled && r.active.rule[0].amount == -70);
    CHECK(isinf(tb_rel_runtime_next(&r)));
    clock.position = 4.1; edit.apply_boundary=TB_REL_APPLY_STEP; edit.amount=30;
    CHECK(tb_rel_runtime_edit(&r, 0, &edit, &clock) && tb_rel_runtime_next(&r) == 4.25);
    TbRelRule other = r.desired.rule[1]; other.enabled=1; other.behaviour=TB_REL_GROOVE;
    other.clock_track=1; other.apply_boundary=TB_REL_APPLY_STEP;
    CHECK(tb_rel_runtime_edit(&r, 1, &other, &clock) && r.apply_at[1] == 4.5);
    CHECK(tb_rel_runtime_rebase(&r, &clock) && r.apply_at[0] == 4.25 && r.apply_at[1] == 4.5);
    tb_rel_runtime_commit(&r, 4.5);
    CHECK(r.active.rule[1].enabled && !r.pending);
    edit.amount=31; CHECK(tb_rel_runtime_edit(&r, 0, &edit, &clock) && tb_rel_runtime_next(&r) == 4.25);
    edit.amount=40; CHECK(tb_rel_runtime_edit(&r, 0, &edit, &clock) && tb_rel_runtime_next(&r) == 4.25);
    TbRelRule original = r.active.rule[0];
    CHECK(tb_rel_runtime_edit(&r, 0, &original, &clock) && isinf(tb_rel_runtime_next(&r)));
    edit.apply_boundary=TB_REL_APPLY_BAR; CHECK(tb_rel_runtime_edit(&r, 0, &edit, &clock));
    clock.position=1; CHECK(tb_rel_runtime_rebase(&r, &clock) && tb_rel_runtime_next(&r) == 4);
    clock.bar_beats=0; CHECK(!tb_rel_runtime_rebase(&r, &clock) && tb_rel_runtime_next(&r) == 4);
    clock.playing=0; CHECK(tb_rel_runtime_rebase(&r, &clock) && r.active.rule[0].amount == 40 && !r.pending);
    edit.chance=101; CHECK(!tb_rel_runtime_edit(&r, 0, &edit, &clock) && r.active.rule[0].amount == 40);
    tb_rel_runtime_attack(&r, 2, 1); tb_rel_runtime_attack(&r, 2, 0);
    tb_rel_runtime_attack(&r, 3, 1);
    CHECK(r.written_attacks[2] == 2 && r.played_attacks[2] == 1 && r.played_attacks[3] == 1);
    r.written_attacks[2] = UINT64_MAX;
    tb_rel_runtime_attack(&r, 2, 0); CHECK(r.written_attacks[2] == UINT64_MAX);
    tb_rel_runtime_reset_counts(&r);
    CHECK(!r.written_attacks[2] && !r.played_attacks[2] && !r.played_attacks[3]);
    tb_rel_runtime_source(&r,0,1,64,.25); tb_rel_runtime_source(&r,0,1,60,0);
    CHECK(r.played_history[0].ordinal[0]==2 && r.played_history[0].ordinal[1]==1);
    CHECK(r.played_history[0].first_valid[0] && r.played_history[0].first_beat[0]==0 && r.played_history[0].first_beat[1]==.25);
    tb_rel_runtime_reset_counts(&r); tb_rel_runtime_reset_sources(&r);
    CHECK(!r.played_history[0].first_valid[0]);
    TbRelLedger ledger={0};
    CHECK(tb_rel_ledger_mark(&ledger,0,0) && !tb_rel_ledger_mark(&ledger,0,0));
    CHECK(tb_rel_ledger_mark(&ledger,0,64) && tb_rel_ledger_mark(&ledger,0,128));
    CHECK(tb_rel_ledger_seen(&ledger,0,0) && tb_rel_ledger_seen(&ledger,0,64) && tb_rel_ledger_seen(&ledger,0,128));
    CHECK(tb_rel_ledger_mark(&ledger,1,0) && tb_rel_ledger_seen(&ledger,1,0));
    CHECK(tb_rel_ledger_mark(&ledger,0,256) && !tb_rel_ledger_seen(&ledger,0,0));
    tb_rel_ledger_reset(&ledger);
    CHECK(!tb_rel_ledger_seen(&ledger,0,256) && !tb_rel_ledger_seen(&ledger,1,0));
    puts("Relationship quantized-edit runtime passed");
    return 0;
}
