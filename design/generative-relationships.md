# TrackerBoy: generative relationships

Working design, 18 November 2026. This is a proposal for discussion, not a
description of implemented features. Choices marked **proposed** are defaults
to settle with Johnny before implementation.

## Implementation status

The Gen1 development build has passed local engine and VST host tests. MPC
verification is pending. The repository includes
planning primitives for seeded selection, closest-note borrowing, avoid/lock,
scale/chromatic intervals and quantized rule edits. A draft 16-rule codec and
`TBE` project-state wrapper round-trip in desktop tests while older state
formats still load. Pending edits are committed at their scheduled beat even
if it falls inside a host block, and are rebased after an in-play locate.
Avoid/lock planning also accepts a schedule mask and per-rule chance. The
desktop engine can now apply interval, contour, destination-swap and one-way
nearest-pitch-borrowing rules during playback,
with time-based windows, time-triggered note durations, note-triggered time
durations and note-triggered durations on either track. A shared event
order, source-note history and a small lookahead handle simultaneous notes
and basic microtiming. A fake-ALSA test covers swapped direct/shared outputs
and retrying a failed note-off. The matrix exposes those actions, Avoid/Lock
and Borrow Rhythm. Note-triggered periods
with offsets measured on a different clock remain unimplemented (the UI
calls that out rather than claiming otherwise).
Pitch borrowing is one-way; a reciprocal pitch swap and sequential matching
remain separate work. Nearest search is bounded to 16 cycles in each
direction because each individual condition recurs within that span; it needs
on-device timing measurements under dense use.
The on-device save format and callback cost still need verification.

In RULES, select **AVOID / LOCK**, set the source to the kick track and the
target to the bass track, then enable the rule. In **Range**, use the bipolar
control to set **Avoid**, **Original** or **Lock**, and set direction and
reach. **Avoid 100%**, **After** and **1 Step** is the simplest starting
point. Live timing uses time-based schedules and a reach of up to eight
target steps for Avoid/Lock. If several enabled Avoid/Lock or Borrow Rhythm
rules address the same track, the first supported rule with nonzero amount and
chance takes precedence.

The runtime has separate written/played attack counters that reset when the
transport stops. A pure merger and collector can build a chronological
snapshot and mark played versus suppressed attacks. The active-rule playback
path processes track events in order; the no-rule path records per-track
history for rules switched on mid-performance. Mixed durations use a bounded
recent-event history; note-triggered periods with offsets on a different clock
need additional trigger history. After an in-play seek, schedules requiring
earlier event history are bypassed until Stop/Play and report that on the
rule page; more complete seek semantics remain unresolved.

Avoid/Lock builds a cached plan in fixed per-instance storage. It matches
source attacks on the straight grid and applies the affected step's swing and
microtiming when placing the note. The scheduler records source history at
the original boundary and sends MIDI at the planned time. It protects
original sounded attack positions, leaves rests and note-offs on the grid and
carries the legacy retrigger window with a moved step. Moves that would
already be in the past fall back to the written time. Once an early note
sounds or a late note is committed, its timing survives live rule edits.
Pattern changes, transport locates and target rate or length changes clear
commitments as the step identities change. Near a morph end, the scheduler
uses the written timing where planning would require an uncommitted pattern.

The normal engine tests cover the kick and bass example at multiple block
sizes, changing rules around early and late events, and a swung attack moved
over a host loop. The VST host test covers control selection, real MIDI
dispatch through fake ALSA and project state round-trip. Remaining work
includes on-device audio and save/reopen tests, and note-counted timing rules.

## Musical intent

Give written patterns a live, global relationship layer: controlled,
quantized, harmonic chaos. A kick and bass can keep a shared feel across
pattern changes; a melody can vary in pitch or move between instruments.
The musician chooses the material, the boundaries and how much change is
allowed. Randomness supplies variation inside those boundaries.

The original steps and patterns remain editable and unchanged. The matrix
affects playback; bypassing its rules returns to the written pattern. A later
PRINT operation could capture a generated result as editable steps, but is
not needed for the first release.

## Where the matrix lives

The matrix belongs to one TrackerBoy instance and is saved with the MPC
project. It is global across that instance's eight patterns. Pattern changes
do not automatically restore an earlier rule setting: if the bass was moved
from AVOID to LOCK, it stays there when another pattern is selected.

Rules address TrackerBoy tracks, not particular hardware devices. Their
current notes, lengths, rates, MIDI channels and destinations come from the
active pattern. If a source contains no relevant notes, its relationship has
no effect. An unavailable destination remains unavailable; it must not be
silently replaced with another output.

Optional matrix snapshots could later recall a set of rule settings without
changing the note pattern. They are separate from the pattern morph and are
not an arrangement or pattern-sequencer feature.

## Interface

A dedicated RULES tab shows a compact, readable list rather than exposing
every parameter at once. Each row reads as a small musical instruction:

    WHEN        SOURCE          AFFECTS         BEHAVIOUR       AMOUNT
    Every bar   T1 rhythm       T2 rhythm       Avoid / lock    70% avoid
    Every 4     T3 phrase       T4 phrase       Swap route      On
    Every 2     T3 contour      T2 pitch        Follow / oppose Follow

Select a row to edit its full settings in a popup or inspector. Each rule has
an enable/bypass control. Suggested common controls are source track and
property, affected track and property, behaviour, amount, timing, chance,
seed and variation interval. A selected rule's main controls should be
available on Q-Links without taking away the established grid controls.

Johnny agreed that relationships should offer two ways to read their source:

- **PLAYED** (default): use source attacks eligible to play after mute and
  step conditions have been applied.
- **WRITTEN**: use the source's note steps as a silent reference, including
  steps suppressed by mute or conditions. During a morph this refers to the
  step currently chosen by the morph, before those suppressions.

Both modes refer to the prepared source snapshot, before the relationship
rules. Neither can guarantee an actual physical MIDI delivery or audible sound.

The display needs to distinguish an active value from a change waiting for a
quantized boundary. Text should use normal readable spacing. Exact layout,
number of rows and which controls deserve the first screen need design review.

## Time and variation

Separate three concepts that otherwise sound like the same thing:

1. **Apply boundary:** when an edit becomes audible: next step, beat or bar.
   Johnny chose **NEXT BAR as the default**, with step and beat selectable.
2. **Rule schedule:** when the rule is active, e.g. every X bars, every X
   source or affected-track loops, or a chosen step/event.
3. **Variation interval:** how often a new seeded selection is made: HOLD,
   or every X bars/track loops. HOLD stays the same until changed; EVOLVE
   produces different choices at each interval.

Steps belong to a specified track, because tracks can have different rates
and lengths. Bars follow the host's time signature, with the existing fallback
when meter is unavailable. Host loops must not accidentally count as a fresh
performance on every wrap.

Given the same project, seed and musical position, ordinary seeded rules
should reproduce the same result. Their choices should not depend on audio
buffer size or the order tracks happen to be processed. Turning up an amount
should retain earlier choices and add more, where the behaviour permits it.
NEW SEED deliberately changes the result.

Seeking, stopping and restarting need explicit tests. An optional evolving
rule must say whether it follows absolute transport position or restarts its
sequence on Play. Phrase memory has additional history requirements, below.
For schedules counted in notes, Johnny chose **start the note count fresh
after Stop and Play**. The treatment of an in-play seek is still to be defined.

## Kick and bass: avoid / lock

The source is a TrackerBoy kick track; the destination is a bass track. The
control is bipolar: AVOID through ORIGINAL to LOCK. At the centre the bass
plays its written rhythm. Increasing either side changes progressively more
eligible bass attacks, within a chosen maximum distance.

Proposed initial behaviour:

- **LOCK:** move an eligible bass attack onto a nearby kick.
- **AVOID:** move a bass attack that coincides with a kick into a nearby gap.
- **Direction:** BEFORE, AFTER or EITHER; **reach** limits the move. EITHER's
  choice is seeded. These are settings, not hard-coded musical assumptions.
- The bass note's pitch, velocity, gate and applicable step attributes travel
  with it. At a collision, find a legal alternative or leave the note at its
  original position; never silently discard it.
- If there are no relevant source kicks in reach, leave that note unchanged.

One-based, straight 16-step example, with AFTER selected for avoidance:

    Kick:            1   5   9  13
    Written bass:    1   4   9  12
    Full avoid:      2   4  10  12
    Full lock:       1   5   9  13

This example defines an avoidance clash as the same grid position. A wider
avoidance window may be useful, but must be a separate, understandable
setting. Conditions, mute, rolls, swing and microtiming affect what
"played kick" means: the agreed PLAYED mode uses a source step's eligible
initial attack after mute and step conditions. Proposed default: individual
roll repeats are excluded as separate reference attacks.
The planner cannot know whether a later physical MIDI send will fail, so this
means musically eligible to play, not verified audible sound.

Track grids can differ. We must choose whether closeness is measured on the
straight musical grid or at swung/microtimed attack times. Proposed starting
point: decide placement on the straight grid, then apply the affected note's
swing and microtiming. Offer a time-based alternative only if it proves useful.
The planner must consider events across bar and loop boundaries, never schedule
newly chosen events in the past, and handle source or destination edits while
playing without doubling events.

## Motifs and instruments

These are distinct behaviours, not synonyms:

- **Swap destinations:** each track's own phrase, timing and track velocity
  treatment play through the other track's destination and MIDI channel.
- **Swap pitches:** each track keeps its own timing and destination but uses
  the other track's note material.
- **Borrow rhythm:** the affected track uses the source rhythm while keeping
  its own note material and destination.

For **borrow rhythm**, Johnny chose **closest note in time** as the default.
For each source attack, choose the affected track's nearest eligible written
note on the musical timeline. Its pitch, velocity, gate and other note
attributes travel with it; the source supplies the attack position. The same
note can be nearest to more than one borrowed hit, and some written notes may
not be selected. This is playback behaviour: written notes remain unchanged.

    Borrowed hits:       1     5      9     13
    Bass notes:        C at 2  G at 6  D at 11
    Result:              C     G      D      D

The implemented match uses straight grid positions across adjacent cycles,
including tracks with different lengths and rates. Ties choose the earlier
note. The borrowed attack sounds at the source's swung and microtimed time
and uses the target note's gate, velocity, retrigger settings and route. Target
note-offs stay at their original positions. Target conditions determine which
notes can be matched. PLAYED also respects source mute and conditions, while
WRITTEN uses the source's silent written rhythm. An empty source leaves the
target playing as written, and an empty target supplies no notes.

At 100% amount and chance, source hits replace target hits during the active
time window. Lower settings independently select source hits to add and
target hits to replace, using the rule seed. This can change density. Source
and target each read from the original pattern snapshot, so two opposite
rules can exchange rhythms without feeding generated hits back into one another.

The current engine is monophonic per track. Simultaneous notes sent to the
same destination and MIDI channel, overlapping gates, active rolls and a
route swap while a note is held need explicit collision and note-off tests.
Note-offs must go to the destination and channel where the note was started.
The existing direct-hardware plus shared-instance output behaviour must stay
intact. No claim of chord support is implied.

## Pitch and harmony

New pitch rules default to SCALE; CHROMATIC is an explicit per-rule option.
SCALE uses the existing shared root and scale when global scope is selected,
otherwise the affected track's scale. CHROMATIC permits semitones outside the
scale for that rule only and does not change keyboard input or the global key.
The final playback path must not re-snap a chromatic rule's result back into
the scale accidentally.

Johnny wants both of these pitch relationships available in the matrix:

- **CONTOUR:** follow or oppose the direction of the source melody, while
  allowing the affected part to retain its own notes and range.
- **INTERVAL:** follow the source at a selected interval, such as a third or
  an octave below. Distinguish scale degrees from semitones when defining it.

Johnny's example: "X steps follow interval fifth, track 2". A rule could
affect one track's existing notes and follow track 2 at a fifth for a chosen
step schedule. Johnny wants both **every X steps** and **for X steps**, with
the relevant values editable rather than a fixed choice of examples. They can
also be combined: for example, every 4 steps, for 2 steps. Their start/offset
and the track whose step clock is used need explicit controls.

This principle applies across the matrix: source, affected track/property,
behaviour, interval, direction, amount, timing, duration, variation and other
musically relevant values should be editable wherever they apply. Show the
controls relevant to the selected behaviour, rather than presenting every
possible parameter on every rule. Valid ranges and interaction rules must be
specified rather than silently clamped or hard-coded to the examples.

The interface should offer direction (above/below) and make the interval type
explicit: a scale-degree fifth follows the selected scale; an exact perfect
fifth is seven semitones. These can differ in some scales. Johnny chose to
**keep following the source's last note during source rests**. What happens
before its first note, and after a seek or transport reset, still needs an
explicit deterministic definition.

Other proposed pitch actions include copying pitch and varying an interval.
Select semitones or scale degrees explicitly, with limits for range and
amount. For C major, for example, C to D is one scale degree; C to C-sharp is
one semitone. The RYTM trigger scale wraps generated scale pitches by octave
into E-1–D#0, matching the existing input behaviour; explicit CHROMATIC
semitone rules can still leave that range. The default relationship and
details such as how far a contour-following note moves remain open decisions.

Underlying note and key-anchor data remain intact. Changes to the existing
global key should continue to work; generated notes must respond coherently
without destroying the ability to return to the original chromatic pattern.
Chord-aware attraction is future work: the current model supplies single notes,
not a chord or an inferred harmonic progression.

## How rules combine

Proposed playback order:

1. Resolve the current pattern or morph and evaluate source step conditions.
2. Apply rhythm relationships to the affected material.
3. Apply pitch and phrase relationships.
4. Apply destination relationships and schedule MIDI output.

By default each rule reads the same prepared source snapshot; it does not
automatically read another rule's output. Rules affecting the same material
apply in their visible order. This avoids unbounded circular relationships
and processing-order accidents. An explicit way to listen to generated output
can be designed later. The exact ordering of conditions, movement, swing and
microtiming must be captured in executable examples before implementation.

Morphing supplies the material to the global matrix; it does not create two
simultaneous copies of the matrix. Existing morph routing and velocity rules
remain in effect. Source notes introduced by a morph are eligible for the
relationships according to the same snapshot and timing rules.

## Phrase memory: later design

"Previous phrase mutates into next phrase" depends on actual history. A
fixed seed alone is not enough to make it reproduce after jumping into the
middle of a project. We need to decide what constitutes a phrase, which
history survives save/reopen, and what happens at start, seek and host-loop
wrap. This is a separate design topic; do not imply it works in the initial
set of stateless seeded relationships.

## Engineering and verification

Keep work on the audio thread bounded: fixed limits, no file I/O or unbounded
allocation during playback, deterministic planning and short lock holds. The
current scheduler works track by track and will need a coordinated, bounded
lookahead for inter-track and before-the-kick choices. Tempo changes, differing
track rates, the host loop, note-offs and rapid live edits require explicit
coverage. Preserve the current transport, keyboard, morph and routing behaviour.

The current project state buffer and wrapper chunk are both 65,536 bytes, with
eight-pattern saves already close to that limit. The current largest TBD bank
is 62,618 bytes; after the 16-byte instance wrapper and a reserved terminator,
2,901 bytes remain in the 65,536-byte buffer. A compact rule bank may fit,
but its exact worst-case encoding and host behaviour must be verified before
selecting a storage extension. New code must
load existing projects, validate corrupt input, and round-trip all rule
settings, seeds and any explicitly persisted phase. Older builds may not read
new state; use a separate test-project copy and retain a rollback build.

Before hardware installation, specify and run deterministic examples for
each behaviour, mixed rules, collisions, scale and chromatic output, morphs,
conditions, tempo/meter changes, loop wraps, save/reopen and note-off failure.
Then run the silent ARM host tests. Hardware checks should verify the same
musical cases and CPU use before the system is relied on in a project.
Restarting the MPC app requires Johnny to save the project and approve it.

## Decisions to finish together

- Number of simultaneous rules and how rules are selected/edited on the screen.
- Exactly which step/beat/bar schedules to expose beyond the agreed NEXT BAR
  default for applying control changes.
- Straight-grid versus sounded-time matching, and how wide AVOID's conflict
  window should be.
- For rhythm borrowing, closest note in time is agreed; finish the treatment of
  ties, conditions, microtiming and explicit note-offs. Decide separately how
  pitch swaps match notes when event counts differ.
- Fixed versus evolving seed behaviour after Stop, seek, host-loop wrap and
  save/reopen; phrase history remains a separate decision.
- How live changes interact with a playing morph, an unavailable output, and
  multiple tracks targeting the same MIDI destination/channel.
- Whether optional matrix snapshots belong in the initial release or later.
