# Installing TrackBoy

The local TrackBoy 1.2.0 build produces two archives in the Open MPC portable catalogue layout. For the previous published build, use the same steps with its archive name. [TrackBoy 1.1.1](https://github.com/stampman3000-jpg/trackboy/releases/tag/v1.1.1)

1. **`TrackBoy-1.2.0-mpc-armv7.zip`** — Gen 1 MPC (32-bit ARM: MPC One, One+, Live, Live II, X, X SE, Key 37, Key 61). The previous 1.1.1 build was verified on a Gen1 MPC One.
2. **`TrackBoy-1.2.0-mpc-aarch64.zip`** — Gen 2 MPC (64-bit ARM: MPC One G2, XL, Live III, Key 37 G2). Untested on hardware.
TrackBoy works standalone over MIDI. For native clip editing, get the standalone **Clip Bridge** addin for your MPC generation. [Clip Bridge install guide](https://github.com/stampman3000-jpg/mpc-clip-bridge#install)

---

## Step 1 — Install the TrackBoy VST2 Plugin

Download the zip matching your MPC generation (`-mpc-armv7.zip` for Gen 1, `-mpc-aarch64.zip` for Gen 2) and unzip it. It unpacks to `TrackBoy-1.2.0/` containing `portable/Stampman3000 - VST - TrackBoy/`, `install.sh`, `uninstall.sh`, `mpc-plugin.json`, `INSTALL.md`, and `SHA256SUMS`.

### Option A — Drag-and-drop onto SD card / SSD (MPC OS 3.10.1+, no SSH needed)

1. Turn on **Enable Enhancements** and **External Plugin Support** under **Preferences → Enhancements**.
2. Copy the folder `TrackBoy-1.2.0/portable/Stampman3000 - VST - TrackBoy/` onto your MPC SD card or SSD inside `VST2 Plugins/`.
   - Result: `<drive>/VST2 Plugins/Stampman3000 - VST - TrackBoy/plugin.json` (plus `Plugin Skins/`, `VST/trackboy-arm32.so` or `VST/trackboy-arm64.so`, `version.xml`, `plugin-meta.xml`, `mpc-plugin.json`).
3. Restart MPC if needed, then add **TrackBoy** from **External VST Plugins → Stampman3000**.

### Option B — Scripted install over SSH (MPC OS 3.9.1 & 3.10.1+)

1. Save any open project on your MPC.
2. Copy the unpacked folder to `/tmp/` and run the included Open MPC installer:
   ```sh
   scp -r TrackBoy-1.2.0 root@<MPC_IP>:/tmp/
   ssh -t root@<MPC_IP> "sh /tmp/TrackBoy-1.2.0/install.sh"
   ```
   The installer verifies `SHA256SUMS` and CPU architecture, stops MPC, installs `portable/Stampman3000 - VST - TrackBoy/`, backs up and updates `MPC.settings`, and restarts MPC.
3. To uninstall the plugin later:
   ```sh
   ssh -t root@<MPC_IP> "sh /tmp/TrackBoy-1.2.0/uninstall.sh"
   ```

---

## Step 2 — Optionally install Clip Bridge for native MPC clips

> **Experimental / Unofficial:** `mpc-clip-bridge` is an optional `LD_PRELOAD` addin for `/usr/bin/MPC` on MPC OS `3.10.1.12`. Back up your projects and SD card first. Not affiliated with Akai Professional or inMusic.

### Hardware status
- **Gen 1 (`armhf`, Build ID `851d050eb03ce0b8663aaa572b2599813cbf53d4`):** Verified on Gen 1 MPC One (`3.10.1.12`).
- **Gen 2 (`aarch64`, Build ID `8b28179d89277a5f73c30be90740766e6166b837`):** Community-tested (partial) on MPC Live III (`3.10.1.12`) using a Clip Bridge source build from `6168796`. Clip Bridge 1.3.0's focus and transport offsets for Gen 2 come from static analysis and are untested. [Clip Bridge hardware coverage](https://github.com/stampman3000-jpg/mpc-clip-bridge#supported-builds)
- **Original Akai Force:** Unsupported (bridge refuses to arm; TrackBoy runs in MIDI mode).

### Safety gate
At startup, `mpc_clip_bridge.so` verifies `/proc/self/exe == "/usr/bin/MPC"`, architecture + exact 20-byte GNU Build ID, and all three non-PC-relative hook prologues. If any check fails (for example after a firmware update), it stays completely inert and TrackBoy runs in MIDI mode with its top-bar amber banner:

`BRIDGE NOT FOUND — MIDI FALLBACK MODE (INSTALL CLIP-BRIDGE FOR NATIVE CLIPS)`

### Install via Developer Mode SSH

1. Choose the standalone Clip Bridge zip for your MPC generation and follow the addin's instructions using its `install.sh`. Use Clip Bridge 1.3.0 or newer for the USB keyboard's instant focus and Space play/stop. Clip Bridge 1.0.1 or newer is enough for native clips. [Clip Bridge install guide](https://github.com/stampman3000-jpg/mpc-clip-bridge#install)
2. Verify that the bridge socket is live.
   ```sh
   ssh root@<MPC_IP> "/data/mpc-addins/clip-bridge/mpc-clip-ctl hello"
   ```

### Kill switches & uninstall
- **Disable without uninstalling:**
  ```sh
  ssh root@<MPC_IP> "touch /data/mpc-addins/clip-bridge/disabled && systemctl restart acvs"
  ```
  (Or set `MPC_CLIP_BRIDGE_DISABLE=1` in the MPC launch environment.)
- **Uninstall completely:**
  ```sh
  ssh -t root@<MPC_IP> "sh /data/mpc-addins/clip-bridge/uninstall.sh"
  ```
