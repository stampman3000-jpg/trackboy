#ifndef TRACKERBOY_RELATIONSHIP_MATH_H
#define TRACKERBOY_RELATIONSHIP_MATH_H

#include <stddef.h>
#include <stdint.h>
#include "tracker.h"

/* These are pure planning primitives, not MIDI output or saved project state. */
typedef struct {
    double beat;              /* straight musical time, in quarter-note beats */
    int64_t cycle;
    uint8_t track, row;
    TbStep step;               /* the original complete step travels with it */
    int16_t sounding_note;     /* resolved against the current scale and key */
    uint8_t pitch_override;    /* playback uses sounding_note without re-snapping */
    uint8_t channel;
    uint64_t destination;
} TbRelNote;

typedef struct {
    TbRelNote note;
    uint8_t played; /* eligible after mute and step conditions */
} TbRelAttack;

/* Merge up to eight already-sorted track streams into one chronological
 * snapshot. Simultaneous events are ordered by track then row, but callers
 * must process a whole simultaneous group before evaluating relationships.
 * Input and output must not overlap; on error no output is written. */
size_t tb_rel_merge_attacks(const TbRelAttack *const tracks[TB_TRACKS],
                            const size_t counts[TB_TRACKS], TbRelAttack *out, size_t capacity);

/* A stable selection: raising amount adds choices without changing old ones. */
int tb_rel_selected(uint32_t seed, uint32_t epoch, uint8_t track, uint8_t row,
                    unsigned amount_percent);

/* Find the nearest note in musical time. Equal distances choose the earlier
 * note. Input must include adjacent cycles if those are eligible matches. */
int tb_rel_nearest(const TbRelNote *notes, size_t count, double beat);

/* Last eligible source note at or before beat; -1 means no source yet. */
int tb_rel_previous(const TbRelNote *notes, size_t count, double beat);

/* Compare the last two distinct source attack times: -1, 0 or +1. The caller
 * supplies resolved sounding pitches. Returns 0 until two notes exist or if
 * the source repeats its pitch. */
int tb_rel_contour(const TbRelNote *notes, size_t count, double beat);

/* Collect eligible initial attacks on the straight grid from one track.
 * The requested half-open interval must not extend beyond an armed morph's
 * end: split at that boundary and collect again after it is committed. */
size_t tb_rel_collect(const TbEngine *engine, int track, double start, double end,
                      int source_mode, TbRelNote *out, size_t capacity);

/* Same straight-grid snapshot, including written attacks suppressed by mute
 * or conditions and marking which ones are eligible to play. */
size_t tb_rel_collect_attacks(const TbEngine *engine, int track, double start, double end,
                              TbRelAttack *out, size_t capacity);

/* Original grid identities in the straight-grid interval [start,end),
 * including rests, explicit offs and suppressed attacks. Each returned beat
 * is its sounded time. Results follow grid-identity order, which may differ
 * from sounded order with microtiming. Select the same nominal target window
 * used by the groove planner; sounded-range selection could omit moved notes.
 * On capacity/error, no output is written. As with tb_rel_collect, a pending
 * morph end cannot be crossed, including by a late sounded boundary. */
size_t tb_rel_collect_boundaries(const TbEngine *engine, int track, double start, double end,
                                 TbRelAttack *out, size_t capacity);

/* Move by diatonic degrees in the affected track's active scale, or by exact
 * chromatic semitones. Results stay within the MIDI 0..127 range. */
int tb_rel_scale_interval(const TbPattern *pattern, int track, int note, int degrees);
int tb_rel_semitone_interval(int note, int semitones);

/* Follow the last source note at an interval, preserving written target
 * steps. Both input arrays and the output must be distinct. */
size_t tb_rel_follow_interval(const TbPattern *pattern, int track,
                              const TbRelNote *source, size_t source_count,
                              const TbRelNote *target, size_t target_count,
                              TbRelNote *out, size_t capacity,
                              int interval, int unit, int pitch_mode,
                              int note_low, int note_high, unsigned amount,
                              uint32_t seed, uint32_t epoch);

/* Swap two tracks' destination/channel pairs while retaining their phrases. */
size_t tb_rel_route(const TbRelNote *input, size_t count, TbRelNote *out, size_t capacity,
                    uint64_t destination, uint8_t channel);

enum { TB_REL_MATCH_NEAREST, TB_REL_MATCH_SEQUENCE };
size_t tb_rel_swap_pitch(const TbPattern *pattern, int track,
                         const TbRelNote *source, size_t source_count,
                         const TbRelNote *target, size_t target_count,
                         TbRelNote *out, size_t capacity, int match_mode, int pitch_mode,
                         int note_low, int note_high, unsigned amount,
                         uint32_t seed, uint32_t epoch);

/* Apply an interval, contour or pitch-swap rule to prepared attacks. The
 * optional schedule mask is supplied by the transport planner. */
size_t tb_rel_apply_pitch(const TbRelRule *rule, const TbPattern *pattern,
                          const TbRelNote *source, size_t source_count,
                          const TbRelNote *target, size_t target_count,
                          const uint8_t *schedule, TbRelNote *out, size_t capacity,
                          uint32_t epoch);

/* Per-source-hit nearest note borrowing. Returns the required output count;
 * if capacity is insufficient it returns SIZE_MAX and does not write output.
 * Input and output arrays must not overlap. A missing source means bypass;
 * a missing destination produces no notes. */
size_t tb_rel_borrow(const TbRelNote *source, size_t source_count,
                     const TbRelNote *target, size_t target_count,
                     TbRelNote *out, size_t capacity);

typedef enum { TB_REL_EITHER, TB_REL_BEFORE, TB_REL_AFTER } TbRelDirection;

/* Move target attacks towards nearby source attacks (positive amount) or
 * away from coincident ones (negative). The output retains every target step;
 * a blocked move stays put. Input and output arrays must not overlap. */
size_t tb_rel_groove(const TbRelNote *source, size_t source_count,
                     const TbRelNote *target, size_t target_count,
                     TbRelNote *out, size_t capacity, double step_beats,
                     unsigned reach_steps, int amount, TbRelDirection direction,
                     uint32_t seed, uint32_t epoch);

/* Apply a groove rule to attacks eligible in the optional schedule mask.
 * The transport planner converts the rule's reach into target-grid steps. */
size_t tb_rel_apply_groove(const TbRelRule *rule,
                           const TbRelNote *source, size_t source_count,
                           const TbRelNote *target, size_t target_count,
                           const uint8_t *schedule, TbRelNote *out, size_t capacity,
                           double step_beats, unsigned reach_steps, uint32_t epoch);

/* Window-independent avoid/lock planning: moves never occupy another
 * original attack, and competing moves have a stable winner. For an interior
 * region, the caller must include at least 2*reach of target attacks and
 * 3*reach of source attacks on either side. Arrays must not overlap. */
size_t tb_rel_canonical_groove(const TbRelRule *rule,
                               const TbRelNote *source, size_t source_count,
                               const TbRelNote *target, size_t target_count,
                               const uint8_t *schedule, TbRelNote *out, size_t capacity,
                               double step_beats, unsigned reach_steps, uint32_t epoch);
/* Like the canonical planner, but permits a distinct variation epoch for
 * every target attack. This keeps evolving choices stable across windows. */
size_t tb_rel_canonical_groove_epochs(const TbRelRule *rule,
                                      const TbRelNote *source, size_t source_count,
                                      const TbRelNote *target, size_t target_count,
                                      const uint8_t *schedule, const uint32_t *epochs,
                                      TbRelNote *out, size_t capacity,
                                      double step_beats, unsigned reach_steps);

enum { TB_REL_MOVE_ERROR=-1, TB_REL_MOVE_EXPIRED, TB_REL_MOVE_NEW, TB_REL_MOVE_KEEP_OLD };
/* Reconcile one original event after a live replan. A fired event or one
 * already due under the old plan stays suppressed. An unfired future event
 * whose new time is in the past retains its old time. The caller must
 * separately resolve collisions and retain old plans across a boundary. */
int tb_rel_reconcile_move(double old_time, double new_time, double boundary,
                          int already_fired, double *chosen);

/* Reconcile one track's note-preserving plan at a live edit boundary. Starting
 * from the previous collision-free plan, accept only future new positions
 * that are free; otherwise keep the old position. `pending[i]` is false for
 * fired or expired events. Both plans must have the same event identities
 * in the same order, and buffers must not overlap. */
size_t tb_rel_reconcile_plan(const TbRelNote *old_plan, const TbRelNote *new_plan,
                             const uint8_t *fired, size_t count, double boundary,
                             TbRelNote *out, uint8_t *pending, size_t capacity);

/* Reconcile plans after steps are added or deleted. Both inputs are complete
 * sounded-time snapshots sorted by original step identity, and the old window
 * must cover all identities in the new window. Deleted notes are cancelled;
 * an added note that would be in the past is not replayed. A surviving note
 * moved into the past retains its old future time. The ledger is consulted
 * only for emission: fired positions still participate in collision choices,
 * so repeated calls reconstruct the same plan. Conflicts involving a newly
 * added note return CONFLICT without modifying out or written. Scratch and
 * output must be separate from each other and from both input arrays. */
enum { TB_REL_EDIT_ERROR=-1, TB_REL_EDIT_CONFLICT=0, TB_REL_EDIT_OK=1 };
typedef struct {
    TbRelNote plan[TB_REL_LEDGER_SIZE];
    size_t new_index[TB_REL_LEDGER_SIZE];
    uint8_t added[TB_REL_LEDGER_SIZE], emit[TB_REL_LEDGER_SIZE];
} TbRelEditScratch;
int tb_rel_reconcile_edit(const TbRelNote *old_plan, size_t old_count,
                          const TbRelNote *new_plan, size_t new_count, int track_length,
                          double boundary, const TbRelLedger *ledger, TbRelEditScratch *scratch,
                          TbRelNote *out, size_t capacity, size_t *written);

/* Preallocate this outside the audio callback. Reuse is safe between calls,
 * but one scratch object cannot be shared by simultaneous planners. */
typedef struct {
    TbRelNote old_sound[TB_REL_LEDGER_SIZE], new_sound[TB_REL_LEDGER_SIZE], plan[TB_REL_LEDGER_SIZE];
    uint8_t fired[TB_REL_LEDGER_SIZE], pending[TB_REL_LEDGER_SIZE];
} TbRelPlanScratch;

/* Prepare one block from overlapping old/new collision-free grid plans.
 * The original step identities must be sorted and cover fewer than 256 steps.
 * The caller acknowledges an event only after it has actually been dispatched.
 * Sounded-time collisions from swing/microtiming need separate handling. */
size_t tb_rel_plan_block(const TbRelNote *old_plan, const TbRelNote *new_plan,
                         size_t count, int track_length, double boundary,
                         double start, double end, const TbRelLedger *ledger,
                         TbRelNote *out, size_t capacity);
size_t tb_rel_plan_block_scratch(const TbRelNote *old_plan, const TbRelNote *new_plan,
                                 size_t count, int track_length, double boundary,
                                 double start, double end, const TbRelLedger *ledger,
                                 TbRelNote *out, size_t capacity, TbRelPlanScratch *scratch);
int tb_rel_ack_note(TbRelLedger *ledger, const TbRelNote *note, int track_length);

/* Playback event stream for one target track. Original contains every grid
 * boundary, including rests, explicit note-offs and conditionally skipped
 * attacks; its `played` flag says whether a note attack is eligible. Planned
 * contains exactly those eligible attacks, with their sounded times. Both
 * arrays must describe the same unchanged pattern snapshot; planned attacks
 * must not have coincident sounded times. Source events
 * retain the original attack time for cross-track history. Grid events keep
 * rests, note-offs and suppressed attacks at their original times. Moved
 * events supply the attack boundary at its planned time. Simultaneous events
 * order source, grid, then moved; actual voice releases still precede these.
 *
 * Each input may be in any order. Out must not overlap either input. On an
 * error or insufficient capacity, no output is written. */
enum { TB_REL_TIMELINE_SOURCE, TB_REL_TIMELINE_GRID, TB_REL_TIMELINE_MOVED };
typedef struct { TbRelNote note; uint8_t kind, played; } TbRelTimelineEvent;
size_t tb_rel_merge_timeline(const TbRelAttack *original, size_t original_count,
                             const TbRelNote *planned, size_t planned_count,
                             TbRelTimelineEvent *out, size_t capacity);

/* Single-track reference dispatcher for integration tests. Uses the real
 * voice, note-off and retrigger machinery, but is not wired into tb_process.
 * Events must be the complete, sorted timeline for an unchanged snapshot;
 * calls must cover consecutive, non-overlapping time spans. */
int tb_rel_reference_span(TbEngine *engine, int track, const TbRelTimelineEvent *events,
                          size_t count, double start, double end, double samples_per_beat, int frames);

enum { TB_REL_SOUND_ERROR=-1, TB_REL_SOUND_BASE_COLLISION=0, TB_REL_SOUND_OK=1 };
/* Convert a straight-grid attack to sounded time. Swing is interpolated
 * between target-track grid points, then that note's microtiming is applied. */
double tb_rel_sound_time(const TbRelNote *note, double step_beats, int swing);
/* Reconcile moves after swing and microtiming. If original sounded attacks
 * already coincide, return BASE_COLLISION without writing: the caller can
 * preserve the existing track and surface the conflict instead of silently
 * dropping an additional note. Buffers must not overlap. */
int tb_rel_sound_reconcile(const TbRelNote *old_grid, const TbRelNote *new_grid,
                           const uint8_t *fired, size_t count, double step_beats,
                           int swing, double boundary, TbRelNote *out,
                           uint8_t *pending, size_t capacity);
/* Apply the same check and prepare one block of sounded events. On any
 * error or baseline collision, neither output nor `written` is changed. */
int tb_rel_plan_sounded_block(const TbRelNote *old_grid, const TbRelNote *new_grid,
                              size_t count, int track_length, double step_beats, int swing,
                              double boundary, double start, double end, const TbRelLedger *ledger,
                              TbRelNote *out, size_t capacity, size_t *written);
int tb_rel_plan_sounded_block_scratch(const TbRelNote *old_grid, const TbRelNote *new_grid,
                                      size_t count, int track_length, double step_beats, int swing,
                                      double boundary, double start, double end, const TbRelLedger *ledger,
                                      TbRelNote *out, size_t capacity, size_t *written, TbRelPlanScratch *scratch);

/* Active for duration units every period units, beginning at origin. */
int tb_rel_window(int64_t position, int64_t origin, uint32_t period, uint32_t duration);

/* The same window in musical beats, allowing the period and duration to have
 * different units after conversion (e.g. every 4 bars for 8 track steps). */
int tb_rel_beat_window(double position, double origin, double period, double duration);

typedef struct {
    double origin, step, beat, bar, source_loop, target_loop;
} TbRelTimeUnits;

#define TB_REL_WINDOW_SOURCE_MAX 1024
#define TB_REL_WINDOW_TARGET_MAX 256
typedef struct {
    TbRelNote source[TB_REL_WINDOW_SOURCE_MAX], target[TB_REL_WINDOW_TARGET_MAX];
    uint8_t schedule[TB_REL_WINDOW_TARGET_MAX];
    uint32_t epoch[TB_REL_WINDOW_TARGET_MAX];
} TbRelGrooveScratch;
enum { TB_REL_WINDOW_ERROR=-1, TB_REL_WINDOW_UNSUPPORTED=0, TB_REL_WINDOW_OK=1,
       TB_REL_WINDOW_TRANSITION=2, TB_REL_WINDOW_CAPACITY=3 };
/* Build a static, straight-grid groove window from the real pattern. The
 * caller owns scratch outside the audio callback. The result includes 2x
 * reach of target context either side; use the requested centre for output.
 * variation_origin is the origin of the independently chosen variation clock.
 * Note-count schedules, morph transitions and reach above 64 steps are
 * explicitly rejected until their live scheduling is implemented. */
int tb_rel_groove_window(const TbEngine *engine, const TbRelRule *rule,
                         const TbRelTimeUnits *units, double variation_origin, double start, double end,
                         TbRelGrooveScratch *scratch, TbRelNote *out,
                         size_t capacity, size_t *written);

/* Live timing cache. A move is at most eight target steps. Fixed storage
 * is owned by the plugin instance and shared one track at a time for planning. */
#define TB_GROOVE_REACH 8
#define TB_GROOVE_CACHE 64
typedef struct { int64_t step; double original, due, legacy_width; } TbGrooveMove;
typedef struct {
    TbTrack source, target;
    TbRelRule rule;
    TbRelTimeUnits units;
    double start, end, variation_origin, morph_start, morph_end;
    int swing, morph_state, morph_target, morph_mode, morph_seed, has_timed;
    size_t count, delayed_count;
    TbGrooveMove move[TB_GROOVE_CACHE], delayed[TB_GROOVE_CACHE];
} TbGrooveTrack;

typedef struct TbGrooveWorkspace {
    TbRelGrooveScratch scratch;
    TbRelNote plan[TB_REL_WINDOW_TARGET_MAX];
    TbGrooveTrack track[TB_TRACKS];
    TbRelLedger committed;
    int in_use;
} TbGrooveWorkspace;

enum { TB_TIMING_READY, TB_TIMING_SELF, TB_TIMING_COUNTED, TB_TIMING_REACH_LIMIT };
int tb_rel_timing_support(const TbEngine *engine, const TbRelRule *rule);
int tb_rel_timing_active(const TbEngine *engine, const TbRelRule *rule);

/* Evaluate a time-based schedule with independently chosen units for its
 * period, duration and offset. Returns -1 if invalid or if an event-counted
 * unit needs the stateful transport planner instead. */
int tb_rel_time_schedule(const TbRelRule *rule, const TbRelTimeUnits *units, double position);

/* Strictly next boundary on a regular beat grid. The caller supplies the
 * relevant step, beat or bar length and the host's logical time origin. */
double tb_rel_next_boundary(double beat, double origin, double interval);

#endif
