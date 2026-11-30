# P3 Design Note: Native Trig Conditions (Unrolling) & 128-Step Patterns

Status: **Plan only** (not implemented).

---

## 1. Native Trig Conditions by Unrolling

### Problem
TrackBoy's step conditions (`period`, `offset`, and 4-cycle bitmask `cycles`) are evaluated at runtime by `tb_core_step_condition()` in MIDI mode. In Native Mode, the MPC plays clips directly and MPC notes only store per-note `prob` (0–100%), with no deterministic `A:B` / cycle-mask trig condition.

### Proposed Design
Compile a conditioned track of base length `L` steps and effective repeat count `C` passes into a plain MPC clip of length `U = L × C` steps (where `U ≤ TB_MPC_EXT_MAX_STEPS`, i.e., `≤ 64` today or `≤ 128` after §2).

1. **Computing `C` (unroll factor):**
   - For a track, take the LCM of every conditioned step's cycle count (`4` for a custom 4-cycle mask; `period` for `offset:period`).
   - Only allow unrolling when `L × C ≤ max_steps` (e.g. a 16-step loop supports up to `C = 4` passes = 64 steps; a 32-step loop supports `C = 2` passes today, or `C = 4` once 128 steps lands).
   - If a requested condition would push `L × C > max_steps`, clamp/reject it in the UI with a short notice (e.g. `"MAX 64 STEPS"` / `"MAX 128 STEPS"`).

2. **Model & Grid View (Base Pass):**
   - Store a lightweight per-lane condition overlay in TrackBoy (per-slot, per-`mpc_col`): `base_len` (0 = not unrolled / normal clip), `unroll_cycles`, and per-base-step `{period, offset, cycles}` (for steps `0..base_len-1`).
   - When `base_len > 0`, the Grid displays and edits the **base pass** (`0..base_len-1`), showing the step's condition badge (`1:2`, `3:4`, `1-3-`) just like MIDI mode.
   - Playhead row wraps into the base pass (`play_row % base_len`), with an optional pass indicator (`PASS 2/4`) in the status bar so the user can see which cycle is currently playing.

3. **Fan-Out of Edits, Rolls, and Copy/Paste:**
   - **Single-step / chord / velocity / gate / timing / pitch / clear edit** on base step `s`: rewrite step `s` across all passes `p = 0..C-1` at clip step `p * base_len + s`, emitting the note(s) only on passes where `tb_step_condition_matches(cond, p)` is true and leaving other passes empty at that step. Send as a single clip-level `REPLACE` (or one per-step `REPLACE` per pass; full-clip `REPLACE` keeps it a single MPC Undo step).
   - **Rolls (`roll_length` / `rate` / `roll_end_velocity`):** generate the roll's `TbMpcRawNote` hits relative to step `s`, then clone them into every active pass `p` shifted by `p * base_len * 240` ticks (clamping any tail that crosses `U * 240`).
   - **Length edit:** changing `length` updates `base_len`, recomputes `U = base_len * C` (rejecting or reducing `C` if `U > max_steps`), queues `SET_LEN` for `U * 240` ticks, and re-renders the unrolled clip.
   - **Copy / Paste:**
     - Step/range copy copies the base-pass cell **plus** its condition metadata; pasting onto another step fans out across passes on the target lane (updating the target lane's `C` if needed).
     - Track/pattern copy carries both the base cells and condition overlay; switching native patterns pushes the already-unrolled clip (`SET_LEN U` + `REPLACE`).

4. **Round-Trip (MPC Clip → Conditions):**
   - **When MPC edits a clip externally or after plugin reload:**
     - **Lossless path (optional sidecar):** persist the small per-slot condition overlay alongside TrackBoy's state chunk (or per-project view store) keyed by `(slot, mpc_col)` with a content hash of the unrolled clip. If the live clip matches the hash on reload, restore the exact `base_len` and step conditions immediately.
     - **Inference fallback (no sidecar or external MPC edit):** attempt period detection on the readback clip of length `U`: test candidate divisors `base_len` (`U/4`, `U/3`, `U/2`, preferring 16/8/32). A candidate matches if every step `s ∈ [0..base_len-1]` has identical note/vel/gate/timing across all passes where it is non-empty, and the occupied pass bitmask corresponds to a valid `period`/`offset` or 4-cycle mask.
     - **Degradation on conflict:** if the user edits one pass directly on the MPC touchscreen (making pass 1 differ from pass 3), inference fails cleanly → drop the condition overlay for that lane and display the full `U`-step clip as a normal flat clip (never silently discard the user's MPC edit).

### Effort & Risk
- **Effort:** Medium (~3–5 days, ~450–700 LOC across `mpc_adapter.c`, `state.c` / view store, and host tests; no bridge changes required).
- **Risk:** Medium-High.
  - **Batch cap:** `mpc-clip-bridge` caps a single `REPLACE` at `CB_MAX_BATCH_NOTES = 512` notes (`proto.h`). Dense 4-voice chords + rolls unrolled ×4 can approach or exceed 512 notes and require chunked region `REPLACE`s (which splits MPC Undo).
  - **Track vs. sequence length:** unrolling a 16-step track ×4 requires a 64-step track loop (4 bars). As found in P1, `SET_LEN` sets the track loop length, not the MPC sequence length—if the MPC sequence is only 1 or 2 bars, passes 3–4 will never be reached until the user lengthens the sequence on the MPC.
  - **UX surprise:** editing a clip in MPC's native Grid/Piano Roll shows the unrolled 64-step clip, and editing a single pass breaks the condition abstraction back to a flat clip.

---

## 2. 128-Step Patterns (8-Bar Loops)

### Scope & Affected Areas

1. **Core Engine (`src/tracker.h`, `src/tracker.c`):**
   - Bump `TB_STEPS` from `64` to `128`.
   - `TbTrack.length` (`uint8_t`, 0..255) and `TbPattern.selected_step` (`uint8_t`) already fit `128` without type changes.
   - `TbStep.roll_length` (`uint8_t`) fits `0..128`, **but** check `state.c` bit-packing: today `roll_length` is packed as 6 bits in `flags` + 1 bit in `hits` (range `0..127`, bit 6 = `64`). Supporting `roll_length == 128` either caps roll length at `64` (recommended—64 steps = 4 bars of roll is already huge) or allocates 1 extra bit in the new state version.

2. **State Serialization (`src/state.c`, `src/tracker.h`, `mpc/vst2-loop.patch`):**
   - **Critical size constraint:** at 64 steps, `RAW_V4` is 5,708 bytes (`7,616` B64 chars/pattern), so 8 populated patterns take ~61 KB—already near the `TB_STATE_CAP = 65536` ceiling in `tracker.h` and `char chunk[65536]` in `mpc/vst2-loop.patch`.
   - Naively doubling `RAW_V4` to 128 steps produces `11,340` raw bytes (`15,124` B64 chars/pattern) → **~122 KB** for 8 patterns, overflowing both `TB_STATE_CAP` and `w->chunk[65536]`.
   - **Recommended state version (`TBB:` / version 11):**
     - Bump `TB_STATE_CAP` and `vst2-loop.patch` `w->chunk` to `131072` (128 KB) or `163840` (160 KB) as a safe upper bound, **and** consider sparse step encoding (16-byte step-presence bitmap per track + only non-rest steps) so real-world 8-pattern banks shrink from ~61 KB down to ~5–25 KB while worst-case full 128-step banks still fit cleanly.
     - Keep `TB2:`, `TB3:`, `TB4:`, `TB7:`, `TBA:` decoders intact so every existing saved project loads identically (filling steps `64..127` as `TB_REST`).
     - Optionally keep emitting `TBA:` when all tracks have `length <= 64` and steps `64..127` are empty, so 64-step projects stay byte-identical and backward-compatible.

3. **Native Bridge Client (`src/mpc_ext_client.h`, `src/mpc_ext_client.c`):**
   - Bump `TB_MPC_EXT_MAX_STEPS` from `64` to `128`. `TbMpcLane.length` (`uint8_t`) already holds `1..128`.
   - **Note buffer cap:** `mpc-clip-bridge` already reads up to `CB_MAX_READ_NOTES = 2048` notes on `READ`, while `REPLACE` caps at `CB_MAX_BATCH_NOTES = 512`.
     - Raising `TB_MPC_EXT_MAX_NOTES` to `1024` (or `2048`) prevents silent truncation when reading dense 128-step clips.
     - For `TB_MPC_OP_REPLACE_CLIP` when `batch_count > 512`, either split into two region `REPLACE`s (`[0, 64*240)` and `[64*240, 128*240)`) in `exec_write_op` (zero bridge change!) or bump `CB_MAX_BATCH_NOTES` in `mpc-clip-bridge`.

4. **Grid Paging & Skin Parameters (`mpc/generate.py`, `src/mpc_adapter.c`, `tests/test_skin.py`):**
   - `TB_PAGE_ROWS` stays `16`; pages grow from `0..3` (`01-16`..`49-64`) to `0..7` (`01-16`..`113-128`).
   - Update parameter `max` in `mpc/generate.py` (without reordering `mpc/params.lock`!):
     - `length`: `max: 128`
     - `page`: `max: 7`
     - `eu_pulses`: `max: 128` (and `eu_rotate` `max: 127`)
     - `roll_length`: keep `max: 64` (or `128`)
   - Note: changing a VST parameter's `min`/`max` rescales normalized `0.0..1.0` automation values in existing MPC projects if anyone automated `length`/`page`/`eu_pulses`. Document this or keep `page` stepper-only (automation is rarely used on `page`, but `length` should be checked).
   - Update Quick Guide text (`"Select all 64 steps"` → `"Select all 128 steps"`).

5. **128-Bit Selection & Clipboard Masks (`src/mpc_adapter.c`):**
   - `sel_mask`, `copied_mask`, `native_copied_mask`, and every helper (`mask_bit`, `mask_first`, `mask_last`, `mask_count`, `select_span`, shift/paste masks) currently use `uint64_t` and `UINT64_C(1) << st`.
   - Replace with a small value type:
     ```c
     typedef struct { uint64_t lo, hi; } TbStepMask;
     ```
     with inline helpers (`tb_mask_zero`, `tb_mask_all`, `tb_mask_bit`, `tb_mask_set`, `tb_mask_clear`, `tb_mask_any`, `tb_mask_count`, `tb_mask_first`, `tb_mask_last`, `tb_mask_shr`, `tb_mask_shl`). Avoid `__uint128_t` because ARMv7 (32-bit Gen 1 MPC One) does not support `__uint128_t`!

6. **Memory & Stack Impact (Critical for ARMv7 + Audio Thread):**
   Struct sizes approximately double when `TB_STEPS` and `TB_MPC_EXT_MAX_STEPS` go `64 → 128`:

   | Struct / Buffer | Today (64 steps) | At 128 steps | Allocation |
   | --- | --- | --- | --- |
   | `TbPattern` | ~9.2 KB | ~18.6 KB | inside `TbEngine` |
   | `TbEngine` (42 patterns incl. 16 undo + 16 redo) | ~386 KB | ~775 KB | heap (`Adapter`) |
   | `TbMpcLane` | ~3.2 KB | ~6.3 KB | inside snaps / slots |
   | `TbMpcExtSnap` (32 lanes) | ~106 KB | ~208 KB | heap + **stack!** |
   | `Adapter` total (incl. `native_slots[8]` + copy) | ~1.55 MB | ~3.1 MB | heap (`calloc`) |

   **Stack hotspots that MUST move off the stack before shipping 128 steps:**
   - `src/mpc_adapter.c:629` — `TbMpcExtSnap fresh;` in `sync_mpc_ext()` (**~208 KB** on the audio/UI thread stack). Move to a scratch field on `Adapter`.
   - `src/mpc_adapter.c:1090` — `TbMpcLane remapped[TB_MPC_EXT_MAX_COLS];` in `native_push_slot()` (**~207 KB** on stack). Move to a scratch field on `Adapter`.
   - `src/mpc_ext_client.c:645` — `TbMpcExtSnap next;` in `poll_thread()` (**~208 KB** on the background pthread stack, plus `TbMpcRawNote raw[1024]` = 24 KB in `poll_once()`). Move `next` and `raw` onto `TbMpcExt` (or `calloc` once at thread start).
   - `src/state.c:300` — `TbPattern patterns[TB_PATTERNS];` in `tb_load()` (**~149 KB** on stack). Heap-allocate temporarily during `tb_load()` (not called on real-time audio render).
   - Also check `TbMpcRawNote raw[TB_MPC_EXT_MAX_NOTES]` locals in `mpc_adapter.c` (`native_push_slot`, `native_commit_selection`, `native_queue_full_clip`): at 1024 notes that's 24 KB each — move to one scratch array on `Adapter`.

   Heap impact (~3.1 MB per TrackBoy instance) is negligible on MPC One (2 GB RAM), and removing the large stack locals actually makes 32-bit ARMv7 *safer* than today.

### Effort & Risk
- **Effort:** Medium (~3–4 days, ~350–500 LOC across `tracker.{h,c}`, `state.c`, `mpc_ext_client.{h,c}`, `mpc_adapter.c`, `mpc/generate.py`, `mpc/vst2-loop.patch`, and unit/host tests).
- **Risk:** Low-Medium if done cleanly.
  - Main pitfalls: (1) forgetting to move the 3 big stack locals off the audio/pthread stacks, (2) overflowing `TB_STATE_CAP` / `vst2-loop.patch` `chunk[65536]` on full 8-pattern saves, (3) normalized VST param range shift on `length`/`eu_pulses` for old MPC automation, and (4) `REPLACE` clips >512 notes hitting `CB_MAX_BATCH_NOTES`.
  - Doing **128-step patterns first** makes **native unrolling (§1)** much more useful (a 32-step loop can unroll ×4 into 128 steps instead of capping at ×2).
