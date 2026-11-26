# Multiple-instance MIDI routing probe

`duplicate_names.c` opens two ALSA sequencer clients with the same client and
port name for 12 seconds. It emits no MIDI events and closes both clients.

On Johnny's MPC One (3.10.1), both clients appeared separately in ALSA, but
MPC 3 created two input ports with the identical visible name `TB Route Probe
Output`. Both disappeared shortly after the probe closed. This confirms that
one port per plugin instance is possible, but matching names alone are not
sufficient to distinguish the instances in the device list. Stable per-instance
names and save/reopen routing have not yet been demonstrated. Grid continues
using its existing ports to preserve current projects' routing.

`rename.c` creates one silent port, changes the ALSA client name and then
recreates the port. On the same MPC, renaming the client changed MPC's input
name from `TB Identity 001 Output` to `TB Identity 002 Output`; recreating the
port kept the updated name. The temporary port disappeared after the probe
closed.

`instance_host.c` loads two Grid 1.5 candidates without sending MIDI, checks
that their identities differ, saves their chunks, then recreates and restores
the instances in reverse order. On the One, both saved names returned and both
temporary clients disappeared on close. A real MPC project save/reopen with
multiple instances is still needed to verify that track routing follows those
restored identities. Grid 1.5.0 was installed on 13 November 2026 after this
test; Grid 1.4.0 is backed up on the SD card.
