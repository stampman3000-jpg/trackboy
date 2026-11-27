# Shift research

On an MPC One (Gen1) running MPC OS 3.10.1, the passive, nonblocking ALSA sequencer
subscriber in `shift_probe.c` received `-11` (EAGAIN) when trying to connect
from the hardware Private MIDI port while MPC was running. It sent no events
and did not grab input. This does not prove all ways of observing Shift are
impossible; it does rule out assuming this straightforward subscription works.

Akai's UI reference says Shift selects the data wheel's fine increment. The
separate TrackerBoy Input Probe 0.4 logs raw cursor parameter values and RESET
markers only, so an on-device coarse-versus-Shift wheel test can determine
whether this particular grid control exposes distinguishable events.

On the One, the probe recorded normal wheel writes rounded to hundredths and
Shift-wheel writes rounded to thousandths of the normalized cursor range. The
smaller Shift increments remained visible on the grid cursor itself. The
generator gave only the top-left grid cell hardware focus: after RESET was
touched, tapping another cell changed the selection but left the wheel on
RESET. Tapping the top-left cell restored cursor focus, after which both normal and Shift wheel movements were confirmed to move the highlight.
Grid 1.6 makes every grid cell focusable and uses the measured difference for
range selection. Selection, range copy/paste and undo were confirmed on the
MPC. The focus change was insufficient: after COPY or PASTE the track had to be reselected,
and the jog could jump to the bottom. Avoid assuming that setting
`acceptsHWFocus` alone solves the problem; capture Grid's actual cursor writes
and host focus transitions before attempting another fix.
