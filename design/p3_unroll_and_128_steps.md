# P3 Design Note: Native Trig Conditions (Unrolling), 128-Step Patterns & Native Bank Persistence

Status:
- **§1 (Native Trig Conditions by Unrolling):** Plan only (not implemented).
- **§2 (128-Step Patterns):** Implemented (`TB_STEPS = 128`, `TBF:` sparse state, `TbStepMask`, 512-note client-side `REPLACE` split).
- **§3 (Persisted Native Pattern Bank `|NB1:`):** Implemented (sparse per-slot/per-lane encoding inside plugin state).

---

## 1. Native Trig Conditions by Unrolling

### Problem
TrackBoy's step conditions (`period`, `offset`, and 4-cycle bitmask `cycles`) are evaluated at runtime by `tb_core_step_condition()` in MIDI mode. In Native Mode, the MPC plays clips directly and MPC notes only store per-note `prob` (0–100%), with no deterministic `A:B` / cycle-mask trig condition.

### Proposed Design
Compile a conditioned track of base length `L` steps and effective repeat count `C` passes into a plain MPC clip of length `U = L × C` steps (where `U ≤ TB_MPC_EXT_MAX_STEPS = 128`).

1. **Computing `C` (unroll factor & 128-step budget):**
   - For a track, take the LCM of every conditioned step's cycle count (`4` for a custom 4-cycle mask; `period` for `offset:period`).
   - Only allow unrolling when `L × C ≤ 128`:
     - `16`-step base loop → up to `C = 8` passes (`128` steps).
     - `32`-step base loop → up to `C = 4` passes (`128` steps).
     - `64`-step base loop → up to `C = 2` passes (`128` steps).
   - If a requested condition would push `L × C > 128`, clamp/reject it in the UI with a short notice (`"MAX 128 STEPS"`).

2. **Interaction with P2 View-Only Lanes:**
   - **Never unroll a view-only lane:** if `ml->view_only != 0` (`TB_MPC_VIEW_ONLY_LEN` for clips `> 128` steps or boundary-rounding notes, or `TB_MPC_VIEW_ONLY_NOTES` when MPC reports `> 2048` notes), all condition edits are blocked by `native_lane_editable()` just like note edits.
   - **TrackBoy-owned unrolled lanes stay editable:** because `U = L × C ≤ 128` and note placement stays within `[0, 128*240 - 121]`, an unrolled TrackBoy clip will never trigger `TB_MPC_VIEW_ONLY_LEN`.
   - **External MPC growth / overflow:** if the user later lengthens an unrolled clip past 128 steps on the MPC or adds enough notes to exceed `TB_MPC_EXT_MAX_NOTES` (2,048), `poll_once()` marks the lane `view_only`; TrackBoy drops the condition overlay for that lane and displays it read-only without writing back.

3. **Model & Grid View (Base Pass):**
   - Store a lightweight per-lane condition overlay in TrackBoy (per-slot, per-`mpc_col`): `base_len` (0 = not unrolled / normal clip), `unroll_cycles`, and per-base-step `{period, offset, cycles}` (for steps `0..base_len-1`).
   - When `base_len > 0`, the Grid displays and edits the **base pass** (`0..base_len-1`), showing the step's condition badge (`1:2`, `3:4`, `1-3-`) just like MIDI mode.
   - Playhead row wraps into the base pass (`play_row % base_len`), with an optional pass indicator (`PASS 2/4`) in the status bar so the user can see which cycle is currently playing.

4. **Fan-Out of Edits, Rolls, and Copy/Paste:**
   - **Single-step / chord / velocity / gate / timing / pitch / clear edit** on base step `s`: rewrite step `s` across all passes `p = 0..C-1` at clip step `p * base_len + s`, emitting the note(s) only on passes where `tb_step_condition_matches(cond, p)` is true and leaving other passes empty at that step. Send as a clip-level `REPLACE` (automatically chunked at 512 notes by `exec_write_op()` when dense).
   - **Rolls (`roll_length` / `rate` / `roll_end_velocity`):** generate the roll's `TbMpcRawNote` hits relative to step `s`, then clone them into every active pass `p` shifted by `p * base_len * 240` ticks (clamping any tail that crosses `U * 240`).
   - **Length edit:** changing `length` updates `base_len`, recomputes `U = base_len * C` (rejecting or reducing `C` if `U > 128`), queues `SET_LEN` for `U * 240` ticks, and re-renders the unrolled clip.
   - **Copy / Paste:**
     - Step/range copy copies the base-pass cell **plus** its condition metadata; pasting onto another step fans out across passes on the target lane (updating the target lane's `C` if needed).
     - Track/pattern copy carries both the base cells and condition overlay; switching native patterns pushes the already-unrolled clip (`SET_LEN U` + `REPLACE`).

5. **Round-Trip (MPC Clip → Conditions):**
   - **Lossless path (optional `|NB2:` or overlay section):** persist the small per-slot condition overlay inside TrackBoy's state chunk keyed by `(slot, mpc_col)` alongside a CRC32/hash of the unrolled clip notes. On reload, if the live clip matches the hash, restore `base_len` and step conditions immediately without pushing anything to the MPC.
   - **Inference fallback (no overlay or external MPC edit):** attempt period detection on the readback clip of length `U`: test candidate divisors `base_len` (`U/4`, `U/3`, `U/2`, preferring 16/8/32). A candidate matches if every step `s ∈ [0..base_len-1]` has identical note/vel/gate/timing across all passes where it is non-empty, and the occupied pass bitmask corresponds to a valid `period`/`offset` or 4-cycle mask.
   - **Degradation on conflict:** if the user edits one pass directly on the MPC touchscreen (making pass 1 differ from pass 3), inference fails cleanly → drop the condition overlay for that lane and display the full `U`-step clip as a normal flat clip (never silently discard the user's MPC edit).

### Effort & Risk
- **Effort:** Medium (~3–4 days, ~400–600 LOC across `mpc_adapter.c`, `state` overlay, and host tests; no bridge changes required).
- **Risk:** Medium.
  - **512-note client-side `REPLACE` split (already solved in client):** `exec_write_op()` in `src/mpc_ext_client.c` already splits writes `> 512` notes into chunk 0 (`del_t0..del_t1` + first 512 notes) followed by append-only chunks (`0..0` + remaining notes), respecting `mpc-clip-bridge`'s `CB_MAX_BATCH_NOTES = 512` with zero bridge changes. Dense 4-voice unrolled clips exceeding 512 notes succeed cleanly, at the minor cost of taking two MPC Undo steps instead of one.
  - **Track vs. sequence length:** unrolling a 32-step track ×4 requires a 128-step (8-bar) track loop. `SET_LEN` sets the track loop length, not the MPC sequence length—passes beyond the MPC sequence length are only heard once the user lengthens the sequence on the MPC.
  - **UX surprise:** editing a clip in MPC's native Grid/Piano Roll shows the unrolled clip, and editing a single pass breaks the condition abstraction back to a flat clip.

---

## 2. 128-Step Patterns (8-Bar Loops) — Implemented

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

---

## 3. Persisted Native Pattern Bank (`|NB1:`) — Implemented

### Format & Backward Compatibility
- Stored inside TrackBoy's existing VST2 state chunk (`get_param("state")` / `set_param("state")`); no sidecar files.
- Appended as an optional versioned suffix **`|NB1:<base64>`** before `|MODE=MIDI`:
  - Old saves without `|NB1:` load unchanged.
  - Single-pattern native saves (when `native_slots[1..7]` are uninitialized and `active_slot == 0`) omit `|NB1:` and remain **byte-identical**.
- **Sparse binary payload (CRC32-protected):**
  - Header: `NB\x01`, `active_slot | (compact_meta ? 0x80 : 0)`, `slot_mask`.
  - When `compact_meta` is set (MIDI engine step arrays/destinations/velocity overrides are blank), TrackBoy emits a compact single-slot base (`TB3:` or `TBF:`) instead of an empty 62 KB 8-slot MIDI bank, and stores the 68-byte active slot / swing / global key / per-slot scale+root metadata inside `NB1` — keeping dense 8-slot native projects around ~15–25 KB (well inside both the legacy 64 KB budget and the current 160 KB `TB_STATE_CAP`).
  - Per initialized slot: `lane_count`, and per editable (non-`view_only`) lane: `mpc_col`, `length`, `note_count`, and sparse notes (`3` bytes for standard `len=240, prob=100, tick_off=0`; `5–7` bytes with `len_ticks`, optional `prob`, optional `tick_off`). Step index uses 7 bits (`0..127`), natively supporting 128-step patterns.

### Reload Lifecycle & Track Keying
- `set_param("state")` restores `native_slots[0..7]` in RAM. The restored bank survives the bridge's first connection and an epoch handoff during project load. Writing a pattern still requires a user action.
- `get_param("state")` serializes saved lanes from each slot. A view-only live track keeps its last editable data in the bank, and pattern switching leaves the protected clip on the MPC untouched.
- `native_push_slot()` matches lanes by `mpc_col`. The updated bridge adds `loop_len` to row 0 `LIST` replies so TrackBoy can distinguish an independent track loop from a track following the sequence. In an overlength sequence, TrackBoy uses the unlooped track's own notes to determine whether it fits. Older bridge versions still report only effective playback length.
