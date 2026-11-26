#include "relationship_math.h"

#include <math.h>
#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

typedef struct { double start, on_time[64]; int on_note[64], count, off_count, fail_off; } TimelineTrace;
static int timeline_send(void *context, int port, uint8_t status, uint8_t a, uint8_t b, int frame) {
    TimelineTrace *trace=context; (void)port; (void)b;
    if ((status&0xf0)==0x80) {
        if (trace->fail_off) return 0;
        ++trace->off_count;
    }
    if ((status&0xf0)==0x90) {
        CHECK(trace->count<64);
        trace->on_time[trace->count]=trace->start+frame/1000.0;
        trace->on_note[trace->count++]=a;
    }
    return 1;
}

static void test_edit_reconciliation(void) {
    TbRelNote old[] = {{.beat=1,.row=0,.step={.note=60}}, {.beat=1.5,.row=2,.step={.note=62}},
                       {.beat=2,.row=4,.step={.note=64}}, {.beat=2.5,.row=6,.step={.note=66}}};
    TbRelNote next[] = {{.beat=.5,.row=0,.step={.note=60}}, {.beat=1,.row=2,.step={.note=63}},
                        {.beat=2.1,.row=5,.step={.note=65}}, {.beat=2.75,.row=6,.step={.note=66}},
                        {.beat=1,.row=7,.step={.note=67}}};
    TbRelLedger ledger={0}; TbRelEditScratch *scratch=calloc(1,sizeof *scratch); CHECK(scratch);
    TbRelNote out[8], untouched[8]; size_t n=99;
    CHECK(tb_rel_reconcile_edit(old,4,next,5,16,1.25,&ledger,scratch,out,8,&n)==TB_REL_EDIT_OK && n==3);
    CHECK(out[0].row==2 && out[0].beat==1.5 && out[0].step.note==63); /* updated note, retained time */
    CHECK(out[1].row==5 && out[1].beat==2.1 && out[2].row==6 && out[2].beat==2.75);
    CHECK(tb_rel_ack_note(&ledger,&out[0],16));
    CHECK(tb_rel_reconcile_edit(old,4,next,5,16,1.25,&ledger,scratch,out,8,&n)==TB_REL_EDIT_OK && n==2);
    CHECK(out[0].row==5 && out[0].beat==2.1 && out[1].row==6 && out[1].beat==2.75);
    next[3].beat=2.1; /* the added and surviving notes cannot occupy the same time */
    memset(out,0x5a,sizeof out); memcpy(untouched,out,sizeof out); n=99;
    CHECK(tb_rel_reconcile_edit(old,4,next,5,16,1.25,&ledger,scratch,out,8,&n)==TB_REL_EDIT_CONFLICT);
    CHECK(n==99 && !memcmp(out,untouched,sizeof out));
    next[3].beat=2.75;
    CHECK(tb_rel_reconcile_edit(old,4,next,5,16,1.25,&ledger,scratch,out,1,&n)==TB_REL_EDIT_ERROR);
    CHECK(n==99 && !memcmp(out,untouched,sizeof out));
    next[3].row=next[2].row;
    CHECK(tb_rel_reconcile_edit(old,4,next,5,16,1.25,&ledger,scratch,out,8,&n)==TB_REL_EDIT_ERROR);
    TbRelNote old_pair[]={{.beat=1,.row=0,.step={.note=60}},{.beat=1.25,.row=1,.step={.note=62}}};
    TbRelNote new_pair[]={old_pair[0],old_pair[1]}; new_pair[0].beat=new_pair[1].beat=1.5;
    tb_rel_ledger_reset(&ledger);
    CHECK(tb_rel_reconcile_edit(old_pair,2,new_pair,2,16,1,&ledger,scratch,out,8,&n)==TB_REL_EDIT_OK && n==2);
    CHECK(out[0].beat==1.5 && out[1].beat==1.25);
    CHECK(tb_rel_ack_note(&ledger,&out[0],16));
    CHECK(tb_rel_reconcile_edit(old_pair,2,new_pair,2,16,1,&ledger,scratch,out,8,&n)==TB_REL_EDIT_OK && n==1);
    CHECK(out[0].row==1 && out[0].beat==1.25); /* fired winner still reserves its position */
    free(scratch);
}

static void test_timeline(void) {
    /* The first note moves across an explicit off; the second sounds early
     * on a rest. A condition-suppressed attack keeps its original boundary. */
    TbRelAttack original[] = {
        {{.beat=0,   .track=1,.row=0,.step={.note=60,.hits=3,.rate=2}},1},
        {{.beat=.25, .track=1,.row=1,.step={.note=TB_NOTE_OFF}},1},
        {{.beat=.5,  .track=1,.row=2,.step={.note=TB_REST}},1},
        {{.beat=.75, .track=1,.row=3,.step={.note=64,.roll_length=2,.rate=1}},1},
        {{.beat=1,   .track=1,.row=4,.step={.note=67}},0}
    };
    TbRelNote planned[] = {original[3].note, original[0].note};
    planned[0].beat=.5; planned[1].beat=.25;
    TbRelTimelineEvent events[12], untouched[12];
    size_t n=tb_rel_merge_timeline(original,5,planned,2,events,12);
    CHECK(n==8);
    CHECK(events[0].kind==TB_REL_TIMELINE_SOURCE && events[0].note.row==0);
    CHECK(events[1].kind==TB_REL_TIMELINE_GRID && events[1].note.step.note==TB_NOTE_OFF);
    CHECK(events[2].kind==TB_REL_TIMELINE_MOVED && events[2].note.row==0 && events[2].note.step.hits==3);
    CHECK(events[3].kind==TB_REL_TIMELINE_GRID && events[3].note.step.note==TB_REST);
    CHECK(events[4].kind==TB_REL_TIMELINE_MOVED && events[4].note.row==3 && events[4].note.step.roll_length==2);
    CHECK(events[5].kind==TB_REL_TIMELINE_SOURCE && events[5].note.row==3 && events[5].note.beat==.75);
    CHECK(events[6].kind==TB_REL_TIMELINE_SOURCE && events[6].note.row==4 && !events[6].played);
    CHECK(events[7].kind==TB_REL_TIMELINE_GRID && events[7].note.row==4 && !events[7].played);
    memset(events,0x5a,sizeof events); memcpy(untouched,events,sizeof events);
    CHECK(tb_rel_merge_timeline(original,5,planned,2,events,7)==SIZE_MAX && !memcmp(events,untouched,sizeof events));
    CHECK(tb_rel_merge_timeline(original,5,planned,1,events,12)==SIZE_MAX && !memcmp(events,untouched,sizeof events));
    planned[0].beat=planned[1].beat;
    CHECK(tb_rel_merge_timeline(original,5,planned,2,events,12)==SIZE_MAX && !memcmp(events,untouched,sizeof events));
    planned[0].beat=.5;
    planned[0].row=planned[1].row;
    CHECK(tb_rel_merge_timeline(original,5,planned,2,events,12)==SIZE_MAX && !memcmp(events,untouched,sizeof events));
    planned[0]=original[3].note; planned[0].beat=.5; planned[0].step.note=65;
    CHECK(tb_rel_merge_timeline(original,5,planned,2,events,12)==SIZE_MAX && !memcmp(events,untouched,sizeof events));
    planned[0]=original[3].note; planned[0].beat=.5; planned[0].step.velocity=98;
    CHECK(tb_rel_merge_timeline(original,5,planned,2,events,12)==SIZE_MAX && !memcmp(events,untouched,sizeof events));
    original[3].note.row=original[0].note.row;
    CHECK(tb_rel_merge_timeline(original,5,planned,2,events,12)==SIZE_MAX && !memcmp(events,untouched,sizeof events));
    CHECK(tb_rel_merge_timeline(NULL,0,NULL,0,NULL,0)==0);
}

static void test_pattern_timeline(void) {
    TbEngine *e=calloc(1,sizeof *e);
    TbRelGrooveScratch *scratch=calloc(1,sizeof *scratch);
    TbRelNote *plan=calloc(TB_REL_WINDOW_TARGET_MAX,sizeof *plan);
    CHECK(e && scratch && plan); tb_init(e,NULL,NULL);
    TbTrack *kick=&e->pattern.track[0], *bass=&e->pattern.track[1];
    kick->step[0].note=36;
    bass->step[0].note=60; bass->step[0].hits=3; bass->step[0].rate=2;
    bass->step[1].note=TB_NOTE_OFF;
    bass->step[3].note=64; bass->step[3].roll_length=2;
    bass->step[4].note=67; bass->step[4].period=2; bass->step[4].offset=2;
    TbRelBank bank; tb_rel_bank_init(&bank); TbRelRule r=bank.rule[0];
    r.enabled=1; r.behaviour=TB_REL_GROOVE; r.source_track=0; r.target_track=1;
    r.amount=-100; r.direction=TB_REL_AFTER; r.reach=1;
    TbRelTimeUnits units={.origin=0,.step=.25,.beat=1,.bar=4,.source_loop=4,.target_loop=4};
    size_t n=0;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,1,scratch,plan,TB_REL_WINDOW_TARGET_MAX,&n)==TB_REL_WINDOW_OK);
    CHECK(n==2 && plan[0].beat==.25 && plan[1].beat==.75);
    for (size_t i=0;i<n;++i) plan[i].beat=tb_rel_sound_time(&plan[i],.25,50);
    TbRelAttack original[16], untouched[16];
    memset(original,0x5a,sizeof original); memcpy(untouched,original,sizeof original);
    CHECK(tb_rel_collect_boundaries(e,1,0,1.5,original,1)==SIZE_MAX && !memcmp(original,untouched,sizeof original));
    size_t count=tb_rel_collect_boundaries(e,1,0,1.5,original,16);
    CHECK(count==6 && original[1].note.step.note==TB_NOTE_OFF && !original[4].played);
    TbRelTimelineEvent timeline[16];
    size_t used=tb_rel_merge_timeline(original,count,plan,n,timeline,16);
    CHECK(used==9);
    CHECK(timeline[0].kind==TB_REL_TIMELINE_SOURCE && timeline[0].note.row==0);
    CHECK(timeline[1].kind==TB_REL_TIMELINE_GRID && timeline[1].note.step.note==TB_NOTE_OFF);
    CHECK(timeline[2].kind==TB_REL_TIMELINE_MOVED && timeline[2].note.row==0 && timeline[2].note.step.hits==3);
    CHECK(timeline[4].kind==TB_REL_TIMELINE_SOURCE && timeline[4].note.row==3);
    CHECK(timeline[5].kind==TB_REL_TIMELINE_MOVED && timeline[5].note.step.roll_length==2);
    CHECK(timeline[6].kind==TB_REL_TIMELINE_SOURCE && !timeline[6].played);
    CHECK(timeline[7].kind==TB_REL_TIMELINE_GRID && !timeline[7].played);
    for (int pass=0;pass<3;++pass) {
        const double block[]={.05,.2,.5}; TimelineTrace trace={0};
        TbEngine *render=calloc(1,sizeof *render); CHECK(render);
        tb_init(render,timeline_send,&trace); render->pattern=e->pattern;
        for (double start=0;start<1.5-1e-10;start+=block[pass]) {
            trace.start=start;
            CHECK(tb_rel_reference_span(render,1,timeline,used,start,fmin(start+block[pass],1.5),1000,1000));
        }
        const double expected[]={.25,.375,.75,.875,1,1.125};
        CHECK(trace.count==6);
        for (int i=0;i<6;++i) {
            CHECK(fabs(trace.on_time[i]-expected[i])<.0011);
            CHECK(trace.on_note[i]==(i<2 ? 60 : 64));
        }
        free(render);
    }
    TimelineTrace trace={0}; TbEngine *render=calloc(1,sizeof *render); CHECK(render);
    tb_init(render,timeline_send,&trace); render->pattern=e->pattern;
    CHECK(tb_rel_reference_span(render,1,timeline,used,0,.3,1000,1000));
    CHECK(trace.count==1 && render->voice[1].note==60);
    trace.start=.3; trace.fail_off=1;
    CHECK(tb_rel_reference_span(render,1,timeline,used,.3,.4,1000,1000));
    CHECK(trace.count==1 && render->voice[1].note==60 && trace.off_count==0);
    trace.start=.4; trace.fail_off=0;
    CHECK(tb_rel_reference_span(render,1,timeline,used,.4,.5,1000,1000));
    CHECK(render->voice[1].note==-1 && trace.off_count==1);
    free(render);
    bass->step[2].timing=-50;
    CHECK(tb_rel_collect_boundaries(e,1,.5,.75,original,16)==1 && original[0].note.row==2 && original[0].note.beat==.375);
    bass->step[3].timing=50; e->morph_state=2; e->morph_end=.8;
    memset(original,0x5a,sizeof original); memcpy(untouched,original,sizeof original);
    CHECK(tb_rel_collect_boundaries(e,1,.75,.8,original,16)==SIZE_MAX && !memcmp(original,untouched,sizeof original));
    free(plan); free(scratch); free(e);
}

static void test_groove_window(void) {
    TbEngine *e = calloc(1, sizeof *e);
    TbRelGrooveScratch *scratch = calloc(1, sizeof *scratch);
    TbRelPlanScratch *plan_scratch = calloc(1, sizeof *plan_scratch);
    TbRelNote *whole = calloc(TB_REL_WINDOW_TARGET_MAX, sizeof *whole);
    TbRelNote *part = calloc(TB_REL_WINDOW_TARGET_MAX, sizeof *part);
    CHECK(e && scratch && plan_scratch && whole && part);
    tb_init(e, NULL, NULL);
    for (int i = 0; i < 16; i += 4) e->pattern.track[0].step[i].note = 36;
    const int rows[] = {0,3,8,11};
    for (int i = 0; i < 4; ++i) e->pattern.track[1].step[rows[i]].note = 48 + i;
    TbRelBank bank; tb_rel_bank_init(&bank); TbRelRule r = bank.rule[0];
    r.enabled=1; r.behaviour=TB_REL_GROOVE; r.source_track=0; r.target_track=1;
    r.amount=-100; r.direction=TB_REL_AFTER; r.reach=2;
    TbRelTimeUnits units = {.origin=0,.step=.25,.beat=1,.bar=4,.source_loop=4,.target_loop=4};
    size_t n = 999;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,4,scratch,whole,TB_REL_WINDOW_TARGET_MAX,&n)==TB_REL_WINDOW_OK);
    CHECK(n >= 4 && whole[0].beat==.25 && whole[1].beat==.75 && whole[2].beat==2.25 && whole[3].beat==2.75);
    CHECK(whole[0].step.note==48 && e->pattern.track[1].step[0].note==48);
    /* Snapshot through sounded-time blocks: each original identity fires once,
     * with identical musical timing regardless of the host block size. */
    size_t new_count=n, old_count=0; r.amount=0;
    e->pattern.track[1].step[3].timing=-20;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,4,scratch,part,TB_REL_WINDOW_TARGET_MAX,&old_count)==TB_REL_WINDOW_OK);
    r.amount=-100;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,4,scratch,whole,TB_REL_WINDOW_TARGET_MAX,&new_count)==TB_REL_WINDOW_OK);
    CHECK(old_count==new_count);
    for (int pass=0; pass<3; ++pass) {
        const double block[]={.07,.31,.9};
        TbRelLedger ledger={0}; int heard=0; TbRelNote events[TB_REL_WINDOW_TARGET_MAX];
        for (double start=0;start<4-1e-10;start+=block[pass]) {
            size_t event_count=0;
            CHECK(tb_rel_plan_sounded_block_scratch(part,whole,old_count,16,.25,60,0,start,fmin(start+block[pass],4),
                                                    &ledger,events,TB_REL_WINDOW_TARGET_MAX,&event_count,plan_scratch)==TB_REL_SOUND_OK);
            for (size_t i=0;i<event_count;++i) {
                CHECK(events[i].cycle==0);
                const double expected[]={.30,.75,2.30,2.80};
                CHECK(heard<4 && fabs(events[i].beat-expected[heard])<1e-9);
                CHECK(tb_rel_ack_note(&ledger,&events[i],16)); ++heard;
            }
        }
        CHECK(heard==4);
    }
    e->pattern.track[0].muted=1;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,4,scratch,part,TB_REL_WINDOW_TARGET_MAX,&n)==TB_REL_WINDOW_OK && part[0].beat==0);
    r.source_mode=TB_REL_WRITTEN;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,4,scratch,part,TB_REL_WINDOW_TARGET_MAX,&n)==TB_REL_WINDOW_OK && part[0].beat==.25);
    e->pattern.track[0].muted=0; r.source_mode=TB_REL_PLAYED;
    e->pattern.track[0].step[0].period=2; e->pattern.track[0].step[0].offset=2;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,4,scratch,part,TB_REL_WINDOW_TARGET_MAX,&n)==TB_REL_WINDOW_OK && part[0].beat==0);
    r.source_mode=TB_REL_WRITTEN;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,4,scratch,part,TB_REL_WINDOW_TARGET_MAX,&n)==TB_REL_WINDOW_OK && part[0].beat==.25);
    e->pattern.track[0].step[0].period=0; r.source_mode=TB_REL_PLAYED;
    e->pattern.track[1].step[0].period=2; e->pattern.track[1].step[0].offset=2;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,4,scratch,part,TB_REL_WINDOW_TARGET_MAX,&n)==TB_REL_WINDOW_OK && part[0].row==3);
    e->pattern.track[1].step[0].period=0;
    r.variation_mode=TB_REL_EVOLVE; r.variation_unit=TB_REL_BEATS; r.amount=-70;
    size_t all_count=0, part_count=0;
    CHECK(tb_rel_groove_window(e,&r,&units,.5,0,8,scratch,whole,TB_REL_WINDOW_TARGET_MAX,&all_count)==TB_REL_WINDOW_OK);
    CHECK(tb_rel_groove_window(e,&r,&units,.5,2,6,scratch,part,TB_REL_WINDOW_TARGET_MAX,&part_count)==TB_REL_WINDOW_OK);
    for (size_t i=0;i<all_count;++i) {
        double original=whole[i].cycle*4+whole[i].row*.25;
        if (original<2 || original>=6) continue;
        int found=0;
        for (size_t j=0;j<part_count;++j) if (part[j].cycle==whole[i].cycle && part[j].row==whole[i].row) {
            CHECK(part[j].beat==whole[i].beat); found=1; break;
        }
        CHECK(found);
    }
    uint32_t random=0x5f9a37u;
    for (int trial=0;trial<200;++trial) {
        for (int row=0;row<16;++row) {
            random=random*1664525u+1013904223u;
            e->pattern.track[0].step[row].note=(random&4) ? 36 : TB_REST;
            e->pattern.track[1].step[row].note=(random&16) ? 48+row : TB_REST;
        }
        random=random*1664525u+1013904223u;
        r.seed=random; r.reach=(uint16_t)(1+(random%4)); r.amount=(random&32) ? -70 : 70;
        r.direction=(uint8_t)((random>>8)%3); r.chance=(uint8_t)((random>>12)%101);
        r.every=3; r.duration=2; r.period_unit=TB_REL_BEATS; r.duration_unit=TB_REL_BEATS;
        CHECK(tb_rel_groove_window(e,&r,&units,.5,0,12,scratch,whole,TB_REL_WINDOW_TARGET_MAX,&all_count)==TB_REL_WINDOW_OK);
        CHECK(tb_rel_groove_window(e,&r,&units,.5,4,8,scratch,part,TB_REL_WINDOW_TARGET_MAX,&part_count)==TB_REL_WINDOW_OK);
        for (size_t i=0;i<all_count;++i) {
            double original=whole[i].cycle*4+whole[i].row*.25;
            if (original<4 || original>=8) continue;
            int found=0;
            for (size_t j=0;j<part_count;++j) if (part[j].cycle==whole[i].cycle && part[j].row==whole[i].row) {
                CHECK(fabs(part[j].beat-whole[i].beat)<1e-10); found=1; break;
            }
            CHECK(found);
        }
    }
    n=999; part[0].beat=123;
    r.period_unit=TB_REL_SOURCE_EVENTS;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,4,scratch,part,TB_REL_WINDOW_TARGET_MAX,&n)==TB_REL_WINDOW_UNSUPPORTED);
    CHECK(n==999 && part[0].beat==123);
    r.period_unit=TB_REL_STEPS; r.reach_unit=TB_REL_BARS; r.reach=64;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,4,scratch,part,TB_REL_WINDOW_TARGET_MAX,&n)==TB_REL_WINDOW_UNSUPPORTED);
    r.reach_unit=TB_REL_STEPS; r.reach=2;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,4,scratch,part,1,&n)==TB_REL_WINDOW_CAPACITY);
    e->morph_state=2; e->morph_end=4.5;
    CHECK(tb_rel_groove_window(e,&r,&units,0,0,4,scratch,part,TB_REL_WINDOW_TARGET_MAX,&n)==TB_REL_WINDOW_TRANSITION);
    CHECK(n==999 && part[0].beat==123);
    free(part); free(whole); free(plan_scratch); free(scratch); free(e);
}

int main(void) {
    test_edit_reconciliation();
    test_timeline();
    test_pattern_timeline();
    test_groove_window();
    TbRelAttack first[] = {{{.beat=0,.track=0,.row=0,.step={.note=60}},1},
                           {{.beat=1,.track=0,.row=4,.step={.note=64}},0}};
    TbRelAttack second[] = {{{.beat=.5,.track=1,.row=2,.step={.note=36}},1},
                            {{.beat=1,.track=1,.row=4,.step={.note=38}},1}};
    const TbRelAttack *streams[TB_TRACKS] = {first, second};
    size_t counts[TB_TRACKS] = {2,2}; TbRelAttack merged[4], previous[4];
    CHECK(tb_rel_merge_attacks(streams, counts, merged, 4) == 4);
    CHECK(merged[0].note.beat == 0 && merged[1].note.beat == .5 &&
          merged[2].note.track == 0 && merged[3].note.track == 1 && !merged[2].played);
    memcpy(previous, merged, sizeof merged);
    CHECK(tb_rel_merge_attacks(streams, counts, merged, 3) == SIZE_MAX && !memcmp(previous, merged, sizeof merged));
    second[1].note.beat = .25; /* reject unsorted sources without partial writes */
    CHECK(tb_rel_merge_attacks(streams, counts, merged, 4) == SIZE_MAX && !memcmp(previous, merged, sizeof merged));
    second[1].note.beat = 1;
    TbRelNote source[] = {{.beat=0}, {.beat=1}, {.beat=2}, {.beat=3}};
    TbRelNote bass[] = {{.beat=.25,.step={.note=36,.velocity=80,.gate=50},.sounding_note=36},
                        {.beat=1.25,.step={.note=43,.velocity=90,.gate=60},.sounding_note=43},
                        {.beat=2.5,.step={.note=50,.velocity=100,.gate=70,.roll_length=2,.cycles=0x1b},.sounding_note=50}};
    TbRelNote output[4] = {0};
    CHECK(tb_rel_borrow(source, 4, bass, 3, output, 4) == 4);
    CHECK(output[0].step.note == 36 && output[1].step.note == 43 && output[2].step.note == 50 && output[3].step.note == 50);
    CHECK(output[2].step.velocity == 100 && output[2].step.gate == 70 && output[2].beat == 2);
    CHECK(output[2].step.roll_length == 2 && output[2].step.cycles == 0x1b);
    CHECK(bass[2].beat == 2.5); /* written notes remain untouched */
    TbRelNote tie[] = {{.beat=1.5}, {.beat=.5}};
    CHECK(tb_rel_nearest(tie, 2, 1) == 1); /* earlier, not input order */
    TbRelNote with_rest[] = {{.beat=1,.step={.note=TB_REST}}, {.beat=2,.step={.note=60}}};
    CHECK(tb_rel_nearest(with_rest, 2, 1) == 1); /* rests cannot be borrowed */
    TbRelNote adjacent[] = {{.beat=-.25,.step={.note=45}}, {.beat=3.5,.step={.note=60}}};
    CHECK(tb_rel_nearest(adjacent, 2, 0) == 0); /* caller includes adjacent cycles */
    CHECK(tb_rel_previous(bass, 3, 1.5) == 1); /* last note continues across a rest */
    CHECK(tb_rel_previous(bass, 3, 0) == -1);  /* no invented source before its first note */
    CHECK(tb_rel_contour(bass, 3, .25) == 0 && tb_rel_contour(bass, 3, 1.5) == 1);
    TbRelNote descending[] = {{.beat=0,.step={.note=72},.sounding_note=72}, {.beat=1,.step={.note=67},.sounding_note=67},
                              {.beat=2,.step={.note=67},.sounding_note=67}};
    CHECK(tb_rel_contour(descending, 3, 1.5) == -1);
    CHECK(tb_rel_contour(descending, 3, 2) == 0);
    TbPattern pattern; tb_pattern_init(&pattern);
    pattern.track[0].scale = 1; /* C major */
    CHECK(tb_rel_scale_interval(&pattern, 0, 60, 4) == 67); /* C to G: fifth above */
    CHECK(tb_rel_scale_interval(&pattern, 0, 60, -4) == 53); /* C to F: fifth below */
    CHECK(tb_rel_scale_interval(&pattern, 0, 61, 0) == 60); /* out-of-key source snaps down */
    CHECK(tb_rel_semitone_interval(60, 6) == 66); /* chromatic F# stays F# */
    pattern.global_key = 1; pattern.global_scale = 1; pattern.global_root = 2; /* D major */
    CHECK(tb_rel_scale_interval(&pattern, 0, 62, 4) == 69);
    CHECK(tb_rel_semitone_interval(0, -7) == 0 && tb_rel_semitone_interval(127, 7) == 127);
    pattern.global_key = 0; pattern.track[0].scale = 1;
    pattern.track[0].scale = TB_SCALE_RYTM;
    CHECK(tb_rel_scale_interval(&pattern,0,60,0)==24); /* C3 wraps to C0 */
    CHECK(tb_rel_scale_interval(&pattern,0,60,4)==16); /* four trigger positions wrap to E-1 */
    pattern.track[0].scale = TB_SCALE_MPC_DRUMS;
    CHECK(tb_rel_scale_interval(&pattern,0,36,0)==36); /* Pad A01 stays C1 */
    CHECK(tb_rel_scale_interval(&pattern,0,51,1)==36); /* Pad A16 + 1 wraps to A01 */
    CHECK(tb_rel_scale_interval(&pattern,0,52,0)==36); /* Bank B01 wraps to A01 */
    pattern.track[0].scale = 1;
    TbRelNote melody[] = {{.beat=0,.row=0,.step={.note=60},.sounding_note=60},
                           {.beat=2,.row=8,.step={.note=67},.sounding_note=67}};
    TbRelNote targets[] = {{.beat=-1,.row=0,.step={.note=36},.sounding_note=36},
                            {.beat=1,.row=4,.step={.note=40,.velocity=77},.sounding_note=40},
                            {.beat=3,.row=12,.step={.note=43},.sounding_note=43}};
    TbRelNote followed[3];
    CHECK(tb_rel_follow_interval(&pattern, 0, melody, 2, targets, 3, followed, 3,
                                 4, TB_REL_DEGREES, TB_REL_SCALE, 0, 127, 100, 1, 0) == 3);
    CHECK(!followed[0].pitch_override && followed[0].sounding_note == 36);
    CHECK(followed[1].sounding_note == 67 && followed[2].sounding_note == 74);
    CHECK(followed[1].step.note == 40 && followed[1].step.velocity == 77);
    CHECK(tb_rel_follow_interval(&pattern, 0, melody, 2, targets, 3, followed, 3,
                                 6, TB_REL_SEMITONES, TB_REL_CHROMATIC, 0, 127, 100, 1, 0) == 3);
    CHECK(followed[1].sounding_note == 66 && followed[1].pitch_override); /* F# stays chromatic */
    CHECK(tb_rel_follow_interval(&pattern, 0, melody, 2, targets, 3, followed, 3,
                                 6, TB_REL_SEMITONES, TB_REL_SCALE, 0, 127, 100, 1, 0) == 3);
    CHECK(followed[1].sounding_note == 65); /* SCALE snaps F# down to F */
    targets[0].destination=1; targets[0].channel=2;
    CHECK(tb_rel_route(targets, 3, followed, 3, UINT64_C(0x12345678), 7) == 3);
    CHECK(followed[0].destination == UINT64_C(0x12345678) && followed[0].channel == 7);
    CHECK(followed[0].step.note == 36 && targets[0].destination == 1 && targets[0].channel == 2);
    CHECK(tb_rel_route(targets, 3, followed, 3, 0, 16) == SIZE_MAX);
    CHECK(tb_rel_swap_pitch(&pattern, 0, melody, 2, targets, 3, followed, 3,
                            TB_REL_MATCH_NEAREST, TB_REL_SCALE, 0, 127, 100, 1, 0) == 3);
    CHECK(followed[0].sounding_note == 60 && followed[1].sounding_note == 60 && followed[2].sounding_note == 67);
    CHECK(followed[1].beat == targets[1].beat && followed[1].step.note == 40 && followed[1].step.velocity == 77);
    CHECK(tb_rel_swap_pitch(&pattern, 0, melody, 2, targets, 3, followed, 3,
                            TB_REL_MATCH_SEQUENCE, TB_REL_SCALE, 0, 127, 100, 1, 0) == 3);
    CHECK(followed[0].sounding_note == 60 && followed[1].sounding_note == 67 && followed[2].sounding_note == 60);
    TbRelBank bank; tb_rel_bank_init(&bank); TbRelRule *rule = &bank.rule[0];
    rule->enabled=1; rule->behaviour=TB_REL_INTERVAL; rule->interval=4; rule->amount=100;
    uint8_t mask[] = {1,0,1};
    CHECK(tb_rel_apply_pitch(rule, &pattern, melody, 2, targets, 3, mask, followed, 3, 0) == 3);
    CHECK(!followed[0].pitch_override && !followed[1].pitch_override && followed[2].sounding_note == 74);
    rule->behaviour=TB_REL_CONTOUR; rule->interval=1;
    CHECK(tb_rel_apply_pitch(rule, &pattern, melody, 2, targets, 3, NULL, followed, 3, 0) == 3);
    CHECK(followed[2].sounding_note == 45); /* melody rose; G -> A */
    rule->contour_mode=TB_REL_OPPOSE;
    CHECK(tb_rel_apply_pitch(rule, &pattern, melody, 2, targets, 3, NULL, followed, 3, 0) == 3);
    CHECK(followed[2].sounding_note == 41); /* melody rose; G -> F */
    rule->behaviour=TB_REL_SWAP_PITCH; rule->match_mode=TB_REL_MATCH_SEQUENCE;
    CHECK(tb_rel_apply_pitch(rule, &pattern, melody, 2, targets, 3, NULL, followed, 3, 0) == 3);
    CHECK(followed[0].sounding_note == 60 && followed[1].sounding_note == 67 && followed[2].sounding_note == 60);
    TbRelNote chromatic_source[] = {{.beat=0,.step={.note=66},.sounding_note=66}};
    rule->pitch_mode=TB_REL_CHROMATIC; rule->interval_unit=TB_REL_DEGREES;
    CHECK(tb_rel_apply_pitch(rule, &pattern, chromatic_source, 1, targets, 3, NULL, followed, 3, 0) == 3);
    CHECK(followed[0].pitch_override && followed[0].sounding_note == 66); /* no hidden scale snap */
    TbEngine *engine = calloc(1, sizeof *engine); CHECK(engine); tb_init(engine, NULL, NULL);
    TbTrack *track = &engine->pattern.track[0]; track->length = 4; track->scale = 1;
    engine->pattern.input_scale = 1;
    track->step[0].note = 61; track->step[2].note = 64;
    track->step[2].period = 4; track->step[2].cycles = 0x1b; track->step[2].offset = 1;
    TbRelNote collected[16];
    CHECK(tb_rel_collect(engine, 0, 0, 4, TB_REL_PLAYED, collected, 16) == 7);
    CHECK(collected[0].step.note == 61 && collected[0].sounding_note == 60);
    CHECK(tb_rel_collect(engine, 0, 0, 4, TB_REL_WRITTEN, collected, 16) == 8);
    TbRelAttack attacks[16];
    CHECK(tb_rel_collect_attacks(engine, 0, 0, 4, attacks, 16) == 8);
    int eligible = 0;
    for (int i = 0; i < 8; ++i) eligible += attacks[i].played;
    CHECK(eligible == 7 && attacks[0].note.step.note == 61 && attacks[0].note.sounding_note == 60);
    track->muted = 1;
    CHECK(tb_rel_collect(engine, 0, 0, 4, TB_REL_PLAYED, collected, 16) == 0);
    CHECK(tb_rel_collect(engine, 0, 0, 4, TB_REL_WRITTEN, collected, 16) == 8);
    CHECK(tb_rel_collect_attacks(engine, 0, 0, 4, attacks, 16) == 8);
    for (int i = 0; i < 8; ++i) CHECK(!attacks[i].played);
    track->muted = 0; engine->morph_state = 2; engine->morph_end = 2;
    CHECK(tb_rel_collect(engine, 0, 0, 4, TB_REL_WRITTEN, collected, 16) == SIZE_MAX);
    CHECK(tb_rel_collect(engine, 0, 0, 2, TB_REL_WRITTEN, collected, 16) == 4);
    track->length = 0;
    CHECK(tb_rel_collect(engine, 0, 0, 2, TB_REL_WRITTEN, collected, 16) == SIZE_MAX);
    free(engine);
    CHECK(tb_rel_borrow(NULL, 0, bass, 3, output, 4) == 3 && output[1].step.note == 43);
    CHECK(tb_rel_borrow(source, 4, NULL, 0, output, 4) == 0);
    memset(output, 0x5a, sizeof output); TbRelNote before[4]; memcpy(before, output, sizeof before);
    CHECK(tb_rel_borrow(source, 4, bass, 3, output, 3) == SIZE_MAX);
    CHECK(!memcmp(before, output, sizeof output));
    TbRelNote kick[] = {{.beat=0}, {.beat=1}, {.beat=2}, {.beat=3}};
    TbRelNote rhythm[] = {{.beat=0,.row=0,.step={.note=36,.velocity=42}},
                          {.beat=.75,.row=3,.step={.note=38,.velocity=52}},
                          {.beat=2,.row=8,.step={.note=40,.velocity=62}},
                          {.beat=2.75,.row=11,.step={.note=41,.velocity=72}}};
    CHECK(tb_rel_groove(kick, 4, rhythm, 4, output, 4, .25, 2, -100, TB_REL_AFTER, 42, 0) == 4);
    CHECK(output[0].beat == .25 && output[1].beat == .75 && output[2].beat == 2.25 && output[3].beat == 2.75);
    CHECK(output[0].step.note == 36 && output[2].step.velocity == 62 && rhythm[0].beat == 0);
    CHECK(tb_rel_groove(kick, 4, rhythm, 4, output, 4, .25, 2, 100, TB_REL_EITHER, 42, 0) == 4);
    for (int i = 0; i < 4; ++i) CHECK(output[i].beat == i);
    CHECK(tb_rel_groove(kick, 4, rhythm, 4, output, 4, .25, 2, 0, TB_REL_EITHER, 42, 0) == 4);
    for (int i = 0; i < 4; ++i) CHECK(output[i].beat == rhythm[i].beat);
    TbRelNote blocked[] = {{.beat=0,.row=0}, {.beat=.25,.row=1}};
    CHECK(tb_rel_groove(kick, 4, blocked, 2, output, 4, .25, 1, -100, TB_REL_AFTER, 42, 0) == 2);
    CHECK(output[0].beat == 0 && output[1].beat == .25); /* no note lost in a collision */
    CHECK(tb_rel_groove(kick, 4, rhythm, 4, output, 4, .25, 1, -100, TB_REL_BEFORE, 42, 0) == 4);
    CHECK(output[0].beat == 0); /* do not invent attacks before transport origin */
    CHECK(output[2].beat == 1.75); /* move one step earlier */
    CHECK(tb_rel_groove(kick, 4, rhythm, 4, output, 4, DBL_MAX, 2, -100, TB_REL_AFTER, 42, 0) == SIZE_MAX);
    rule->behaviour=TB_REL_GROOVE; rule->amount=-100; rule->direction=TB_REL_AFTER; rule->chance=100;
    uint8_t groove_window[] = {1,1,0,1};
    CHECK(tb_rel_apply_groove(rule, kick, 4, rhythm, 4, groove_window, output, 4, .25, 2, 0) == 4);
    CHECK(output[0].beat == .25 && output[2].beat == 2); /* only attacks in the window move */
    rule->chance=0;
    CHECK(tb_rel_apply_groove(rule, kick, 4, rhythm, 4, NULL, output, 4, .25, 2, 0) == 4);
    for (int i = 0; i < 4; ++i) CHECK(output[i].beat == rhythm[i].beat);
    rule->chance=100;
    CHECK(tb_rel_canonical_groove(rule, kick, 4, rhythm, 4, NULL, output, 4, .25, 2, 0) == 4);
    CHECK(output[0].beat==.25 && output[1].beat==.75 && output[2].beat==2.25 && output[3].beat==2.75);
    rule->amount=100; rule->direction=TB_REL_EITHER;
    CHECK(tb_rel_canonical_groove(rule, kick, 4, rhythm, 4, NULL, output, 4, .25, 2, 0) == 4);
    for (int i=0; i<4; ++i) CHECK(output[i].beat==i);
    TbRelNote one_kick[]={{.beat=.5}};
    TbRelNote compete[]={{.beat=.25,.row=1,.step={.note=36}}, {.beat=.75,.row=3,.step={.note=38}}};
    CHECK(tb_rel_canonical_groove(rule,one_kick,1,compete,2,NULL,output,4,.25,1,0)==2);
    CHECK(output[0].beat==.5 && output[1].beat==.75); /* equal-distance tie chooses earlier original */
    TbRelNote window_source[12], window_target[12], whole[12], partial[8];
    for (int i=0; i<12; ++i) {
        window_source[i]=(TbRelNote){.beat=i*.5,.step={.note=36}};
        window_target[i]=(TbRelNote){.beat=i*.5+.25,.row=(uint8_t)i,.step={.note=(int16_t)(48+i)}};
    }
    CHECK(tb_rel_canonical_groove(rule,window_source,12,window_target,12,NULL,whole,12,.25,1,0)==12);
    CHECK(tb_rel_canonical_groove(rule,window_source,12,window_target+2,8,NULL,partial,8,.25,1,0)==8);
    for (int i=2; i<6; ++i) CHECK(whole[i+2].beat==partial[i].beat); /* sufficient halo, same interior */
    uint32_t epochs[12]={0}; TbRelNote epoch_reference[12];
    CHECK(tb_rel_canonical_groove_epochs(rule,window_source,12,window_target,12,NULL,epochs,whole,12,.25,1)==12);
    CHECK(tb_rel_canonical_groove(rule,window_source,12,window_target,12,NULL,epoch_reference,12,.25,1,0)==12);
    for (int i=0; i<12; ++i) CHECK(whole[i].beat==epoch_reference[i].beat);
    for (int i=0; i<12; ++i) epochs[i]=(uint32_t)(i/4);
    CHECK(tb_rel_canonical_groove_epochs(rule,window_source,12,window_target,12,NULL,epochs,whole,12,.25,1)==12);
    CHECK(tb_rel_canonical_groove_epochs(rule,window_source,12,window_target+2,8,NULL,epochs+2,partial,8,.25,1)==8);
    for (int i=2; i<6; ++i) CHECK(whole[i+2].beat==partial[i].beat); /* independent epochs and overlapping windows */
    CHECK(tb_rel_canonical_groove_epochs(rule,window_source,12,window_target,12,NULL,NULL,whole,12,.25,1)==SIZE_MAX);
    TbRelNote sources[64], target_grid[64], all_plan[64], local_plan[64];
    size_t ns=0, nt=0;
    for (int i=0; i<64; ++i) {
        if (i%4==0 || i%7==0) sources[ns++]=(TbRelNote){.beat=i*.25,.step={.note=36}};
        if (i%3!=2) target_grid[nt++]=(TbRelNote){.beat=i*.25,.row=(uint8_t)i,.step={.note=(int16_t)(36+i)}};
    }
    size_t sb=0,se=ns,tb=0,te=nt;
    while (sb<ns && sources[sb].beat<2.5) ++sb;
    while (se>sb && sources[se-1].beat>13.5) --se;
    while (tb<nt && target_grid[tb].beat<3) ++tb;
    while (te>tb && target_grid[te-1].beat>13) --te;
    for (int direction=TB_REL_EITHER; direction<=TB_REL_AFTER; ++direction) for (int sign=-1; sign<=1; sign+=2) {
        rule->direction=(uint8_t)direction; rule->amount=(int8_t)(sign*70);
        CHECK(tb_rel_canonical_groove(rule,sources,ns,target_grid,nt,NULL,all_plan,64,.25,2,3)==nt);
        CHECK(tb_rel_canonical_groove(rule,sources+sb,se-sb,target_grid+tb,te-tb,NULL,local_plan,64,.25,2,3)==te-tb);
        for (size_t i=tb; i<te; ++i) if (target_grid[i].beat>=4 && target_grid[i].beat<=12)
            CHECK(all_plan[i].beat==local_plan[i-tb].beat);
    }
    uint32_t random=7;
    for (int trial=0; trial<80; ++trial) {
        ns=nt=0;
        for (int i=0; i<64; ++i) {
            random=random*1664525u+1013904223u;
            if ((random>>28)<5) sources[ns++]=(TbRelNote){.beat=i*.25,.step={.note=36}};
            random=random*1664525u+1013904223u;
            if ((random>>28)<10) target_grid[nt++]=(TbRelNote){.beat=i*.25,.row=(uint8_t)i,.step={.note=(int16_t)(36+i)}};
        }
        unsigned reach=(unsigned)(trial%4+1);
        double left=4, right=12, target_halo=2*reach*.25, source_halo=3*reach*.25;
        sb=tb=0; se=ns; te=nt;
        while (sb<ns && sources[sb].beat<left-source_halo) ++sb;
        while (se>sb && sources[se-1].beat>right+source_halo) --se;
        while (tb<nt && target_grid[tb].beat<left-target_halo) ++tb;
        while (te>tb && target_grid[te-1].beat>right+target_halo) --te;
        rule->direction=(uint8_t)(trial%3); rule->amount=(int8_t)((trial&1) ? 70 : -70);
        CHECK(tb_rel_canonical_groove(rule,sources,ns,target_grid,nt,NULL,all_plan,64,.25,reach,(uint32_t)trial)==nt);
        CHECK(tb_rel_canonical_groove(rule,sources+sb,se-sb,target_grid+tb,te-tb,NULL,local_plan,64,.25,reach,(uint32_t)trial)==te-tb);
        for (size_t i=0; i<nt; ++i) {
            CHECK(all_plan[i].step.note==target_grid[i].step.note && all_plan[i].beat>=0);
            for (size_t j=0; j<i; ++j) CHECK(fabs(all_plan[i].beat-all_plan[j].beat)>1e-10);
            if (i>=tb && i<te && target_grid[i].beat>=left && target_grid[i].beat<=right)
                CHECK(all_plan[i].beat==local_plan[i-tb].beat);
        }
    }
    TbRelNote sound_old[]={{.beat=.25,.row=1,.step={.note=60,.timing=50}},
                            {.beat=.5,.row=2,.step={.note=62}}};
    TbRelNote sound_new[2], sound_out[2]; uint8_t sound_pending[2];
    memcpy(sound_new,sound_old,sizeof sound_old); sound_new[0].beat=.375;
    CHECK(fabs(tb_rel_sound_time(&sound_new[0],.25,75)-.5625)<1e-10); /* interpolated swing plus microtiming */
    CHECK(tb_rel_sound_reconcile(sound_old,sound_new,NULL,2,.25,50,0,sound_out,sound_pending,2)==TB_REL_SOUND_OK);
    CHECK(sound_pending[0] && sound_pending[1] && sound_out[0].beat==.375 && sound_out[1].beat==.5);
    double sound_sizes[]={.07,.13,.25};
    for (int pass=0; pass<3; ++pass) {
        TbRelLedger sound_ledger={0}; int heard=0; double expected[]={.375,.5};
        for (double start=0; start<.8-1e-10; start+=sound_sizes[pass]) {
            size_t written=99; double end=fmin(.8,start+sound_sizes[pass]);
            CHECK(tb_rel_plan_sounded_block(sound_old,sound_new,2,16,.25,50,0,start,end,&sound_ledger,sound_out,2,&written)==TB_REL_SOUND_OK);
            for (size_t i=0; i<written; ++i) {
                CHECK(heard<2 && fabs(sound_out[i].beat-expected[heard])<1e-10);
                CHECK(tb_rel_ack_note(&sound_ledger,&sound_out[i],16)); ++heard;
            }
        }
        CHECK(heard==2);
    }
    sound_old[1].step.timing=-50; sound_new[1].step.timing=-50;
    memset(sound_out,0x5a,sizeof sound_out); TbRelNote sound_untouched[2]; memcpy(sound_untouched,sound_out,sizeof sound_out);
    CHECK(tb_rel_sound_reconcile(sound_old,sound_new,NULL,2,.25,50,0,sound_out,sound_pending,2)==TB_REL_SOUND_BASE_COLLISION);
    CHECK(!memcmp(sound_out,sound_untouched,sizeof sound_out)); /* preserve the original conflicting pattern */
    TbRelLedger conflict_ledger={0}; size_t conflict_written=99;
    CHECK(tb_rel_plan_sounded_block(sound_old,sound_new,2,16,.25,50,0,0,1,&conflict_ledger,sound_out,2,&conflict_written)==TB_REL_SOUND_BASE_COLLISION);
    CHECK(conflict_written==99 && !memcmp(sound_out,sound_untouched,sizeof sound_out));
    CHECK(isnan(tb_rel_sound_time(&sound_old[0],.25,76)));
    double chosen=-1;
    CHECK(tb_rel_reconcile_move(2,.9,1,0,&chosen)==TB_REL_MOVE_KEEP_OLD && chosen==2);
    CHECK(tb_rel_reconcile_move(.5,1.3,1,0,&chosen)==TB_REL_MOVE_EXPIRED);
    CHECK(tb_rel_reconcile_move(1.2,1.3,1,0,&chosen)==TB_REL_MOVE_NEW && chosen==1.3);
    CHECK(tb_rel_reconcile_move(.5,1.3,1,1,&chosen)==TB_REL_MOVE_EXPIRED);
    CHECK(tb_rel_reconcile_move(.5,.8,1,0,&chosen)==TB_REL_MOVE_EXPIRED);
    CHECK(tb_rel_reconcile_move(NAN,1,1,0,&chosen)==TB_REL_MOVE_ERROR);
    TbRelNote old_moves[]={{.beat=1.2,.track=0,.row=1,.step={.note=48}},
                           {.beat=1.5,.track=0,.row=2,.step={.note=50}},
                           {.beat=2,.track=0,.row=3,.step={.note=52}}};
    TbRelNote new_moves[3], reconciled[3]; uint8_t pending[3], fired[3]={0};
    memcpy(new_moves,old_moves,sizeof old_moves);
    new_moves[0].beat=.9; new_moves[1].beat=2; new_moves[2].beat=1.4;
    CHECK(tb_rel_reconcile_plan(old_moves,new_moves,fired,3,1,reconciled,pending,3)==3);
    CHECK(pending[0] && pending[1] && pending[2]);
    CHECK(reconciled[0].beat==1.2 && reconciled[1].beat==1.5 && reconciled[2].beat==1.4);
    fired[0]=1; new_moves[0].beat=1.8;
    CHECK(tb_rel_reconcile_plan(old_moves,new_moves,fired,3,1,reconciled,pending,3)==3 && !pending[0]);
    new_moves[2].row=4;
    CHECK(tb_rel_reconcile_plan(old_moves,new_moves,fired,3,1,reconciled,pending,3)==SIZE_MAX);
    TbRelNote old_chain[]={{.beat=1.2,.row=1,.step={.note=48}}, {.beat=1.4,.row=2,.step={.note=50}}};
    TbRelNote new_chain[2], chain_out[2]; uint8_t chain_fired[]={0,0}, chain_pending[2];
    memcpy(new_chain,old_chain,sizeof old_chain); new_chain[0].beat=1.1; new_chain[1].beat=1.2;
    CHECK(tb_rel_reconcile_plan(old_chain,new_chain,chain_fired,2,1,chain_out,chain_pending,2)==2);
    CHECK(chain_out[0].beat==1.1 && chain_out[1].beat==1.2);
    chain_fired[0]=1;
    CHECK(tb_rel_reconcile_plan(old_chain,new_chain,chain_fired,2,1,chain_out,chain_pending,2)==2);
    CHECK(!chain_pending[0] && chain_pending[1] && chain_out[1].beat==1.2); /* first note firing must not change the next plan */
    TbRelNote old_blocks[]={{.beat=.75,.row=0,.step={.note=45}}, {.beat=1.25,.row=1,.step={.note=48}},
                            {.beat=1.5,.row=2,.step={.note=50}}, {.beat=2,.row=3,.step={.note=52}}};
    TbRelNote new_blocks[4], events[4];
    memcpy(new_blocks,old_blocks,sizeof old_blocks);
    new_blocks[0].beat=1.1; new_blocks[1].beat=.9; new_blocks[2].beat=2; new_blocks[3].beat=1.4;
    double sizes[]={.05,.17,.4}; /* the .4 pass splits exactly at a logical host-loop wrap */
    for (int pass=0; pass<3; ++pass) {
        TbRelLedger ledger={0}; CHECK(tb_rel_ack_note(&ledger,&old_blocks[0],16));
        int heard=0, expected_notes[]={48,52,50}; double expected_beats[]={1.25,1.4,1.5};
        for (double start=1; start<2.3-1e-10; start+=sizes[pass]) {
            double end=fmin(2.3,start+sizes[pass]);
            size_t count=tb_rel_plan_block(old_blocks,new_blocks,4,16,1,start,end,&ledger,events,4);
            CHECK(count!=SIZE_MAX);
            for (size_t i=0; i<count; ++i) {
                CHECK(heard<3 && events[i].step.note==expected_notes[heard] && fabs(events[i].beat-expected_beats[heard])<1e-10);
                CHECK(tb_rel_ack_note(&ledger,&events[i],16)); ++heard;
            }
        }
        CHECK(heard==3); /* same notes and times regardless of block size */
    }
    TbRelLedger block_ledger={0}; CHECK(tb_rel_ack_note(&block_ledger,&old_blocks[0],16));
    memset(events,0x5a,sizeof events); TbRelNote untouched[4]; memcpy(untouched,events,sizeof events);
    CHECK(tb_rel_plan_block(old_blocks,new_blocks,4,16,1,1,2.2,&block_ledger,events,2)==SIZE_MAX);
    CHECK(!memcmp(events,untouched,sizeof events));
    TbRelNote old_fuzz[12], new_fuzz[12], baseline[12], again[12];
    uint8_t none_fired[12]={0}, some_fired[12], base_pending[12], again_pending[12];
    for (int trial=0; trial<80; ++trial) {
        for (int i=0; i<12; ++i) {
            random=random*1664525u+1013904223u;
            old_fuzz[i]=(TbRelNote){.beat=1+i*.25,.row=(uint8_t)i,.step={.note=(int16_t)(48+i)}};
            new_fuzz[i]=old_fuzz[i]; new_fuzz[i].beat=1+((random>>16)%12)*.25;
            some_fired[i]=(uint8_t)((random>>8)&1);
        }
        CHECK(tb_rel_reconcile_plan(old_fuzz,new_fuzz,none_fired,12,1,baseline,base_pending,12)==12);
        CHECK(tb_rel_reconcile_plan(old_fuzz,new_fuzz,some_fired,12,1,again,again_pending,12)==12);
        for (int i=0; i<12; ++i) {
            CHECK(again[i].beat==baseline[i].beat);
            CHECK(again_pending[i]==(uint8_t)(base_pending[i] && !some_fired[i]));
        }
    }
    TbRelNote dense[16], planned[16];
    for (int i = 0; i < 16; ++i) dense[i] = (TbRelNote){.beat=i*.25,.row=i,.step={.note=36+i,.velocity=60+i}};
    for (int amount = -100; amount <= 100; amount += 10) {
        CHECK(tb_rel_groove(kick, 4, dense, 16, planned, 16, .25, 4, amount, TB_REL_EITHER, 7, 2) == 16);
        for (int i = 0; i < 16; ++i) {
            CHECK(planned[i].step.note == dense[i].step.note && planned[i].step.velocity == dense[i].step.velocity);
            for (int j = 0; j < i; ++j) CHECK(fabs(planned[i].beat-planned[j].beat) > 1e-10);
        }
    }
    for (int i = 0; i < 16; ++i) CHECK(tb_rel_window(i, 0, 4, 2) == (i % 4 < 2));
    CHECK(!tb_rel_window(2, 3, 4, 2) && tb_rel_window(3, 3, 4, 2));
    CHECK(!tb_rel_window(3, 0, 0, 2) && !tb_rel_window(3, 0, 4, 0));
    CHECK(tb_rel_beat_window(0, 0, 16, 2) && tb_rel_beat_window(1.75, 0, 16, 2));
    CHECK(!tb_rel_beat_window(2, 0, 16, 2) && tb_rel_beat_window(16, 0, 16, 2)); /* 4 bars, 8 sixteenths */
    CHECK(!tb_rel_beat_window(3, 4, 16, 2) && tb_rel_beat_window(4, 4, 16, 2));
    TbRelTimeUnits units = {.origin=0, .step=.25, .beat=1, .bar=4, .source_loop=3, .target_loop=5};
    rule->every=4; rule->period_unit=TB_REL_BARS; rule->duration=8; rule->duration_unit=TB_REL_STEPS;
    rule->offset=1; rule->offset_unit=TB_REL_BEATS;
    CHECK(!tb_rel_time_schedule(rule, &units, .75));
    CHECK(tb_rel_time_schedule(rule, &units, 1) && tb_rel_time_schedule(rule, &units, 2.75));
    CHECK(!tb_rel_time_schedule(rule, &units, 3) && tb_rel_time_schedule(rule, &units, 17));
    rule->period_unit=TB_REL_SOURCE_EVENTS;
    CHECK(tb_rel_time_schedule(rule, &units, 17) == -1); /* requires live note count */
    CHECK(tb_rel_next_boundary(3.75, 0, 4) == 4);
    CHECK(tb_rel_next_boundary(4, 0, 4) == 8); /* a change at the bar waits for the next bar */
    CHECK(tb_rel_next_boundary(4.1, 0, 3) == 6); /* 3/4 bar */
    CHECK(tb_rel_next_boundary(7.25, 4, .5) == 7.5);
    CHECK(fabs(tb_rel_next_boundary(.3, 0, .1) - .4) < 1e-12);
    CHECK(isnan(tb_rel_next_boundary(1, 0, 0)));
    for (int t = 0; t < 8; ++t) for (int row = 0; row < 64; ++row) {
        CHECK(!tb_rel_selected(42, 0, t, row, 0));
        CHECK(tb_rel_selected(42, 0, t, row, 100));
        for (unsigned amount = 0; amount < 100; ++amount)
            CHECK(!tb_rel_selected(42, 0, t, row, amount) || tb_rel_selected(42, 0, t, row, amount+1));
    }
    int different = 0;
    for (int row = 0; row < 64; ++row)
        different |= tb_rel_selected(42, 0, 0, row, 50) != tb_rel_selected(42, 1, 0, row, 50);
    CHECK(different);
    puts("Relationship planning primitives passed");
    return 0;
}
