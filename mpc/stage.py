#!/usr/bin/env python3
"""Package TrackBoy Grid + mpc-clip-bridge into one release archive for MPC OS 3.10.1."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import tarfile
import tempfile
import xml.etree.ElementTree as ET
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BUILD = HERE / "build"
FOLDER = "Stampman3000 - VST - TrackBoy"

INSTALL_BRIDGE_SH = """#!/bin/sh
# Auto-detect MPC CPU architecture and install the matching mpc-clip-bridge build.
# Run on the MPC as root (Developer Mode SSH):
#   sh install-bridge.sh        # interactive (asks before restarting MPC)
#   sh install-bridge.sh -y     # install and restart MPC immediately
#   sh install-bridge.sh -n     # install without restarting MPC
set -eu

here=$(cd "$(dirname "$0")" && pwd)
arch=$(uname -m)

case "$arch" in
    armv7*)
        target="$here/armhf"
        ;;
    aarch64)
        target="$here/aarch64"
        ;;
    *)
        echo "install-bridge.sh: unsupported architecture '$arch' (expected armv7* or aarch64)" >&2
        exit 1
        ;;
esac

if [ ! -f "$target/install.sh" ] || [ ! -f "$target/mpc_clip_bridge.so" ]; then
    echo "install-bridge.sh: no clip-bridge build bundled for '$arch' ($target)" >&2
    exit 1
fi

echo "Detected MPC arch: $arch -> using $target"
exec sh "$target/install.sh" "$@"
"""

INSTALL_TXT = """TrackBoy (MPC OS 3.10.1) — Quick Install
========================================

This zip bundles the TrackBoy VST2 plugin and the optional mpc-clip-bridge
addin. The plugin works on its own over MIDI. Install the bridge if you want
TrackBoy to read and write MPC sequence clips natively (with MPC undo).

The addin is unofficial and experimental. Back up your projects first. It is
not affiliated with Akai Professional / inMusic.

Step 1 — Install the TrackBoy VST2 plugin
-----------------------------------------
Copy the folder:
  VST2 Plugins/Stampman3000 - VST - TrackBoy/
onto your MPC SD card / SSD inside:
  VST2 Plugins/

Step 2 — Install mpc-clip-bridge (optional, for native MPC clips)
-----------------------------------------------------------------
Enable Developer Mode SSH on your MPC, then copy the clip-bridge/ folder to
your MPC and run the auto-arch installer:

  scp -r clip-bridge root@<MPC_IP>:/tmp/clip-bridge
  ssh -t root@<MPC_IP> "sh /tmp/clip-bridge/install-bridge.sh"

The installer detects Gen 1 (armhf) vs Gen 2 (aarch64), arranges for the
addin to load when the MPC app starts (including after reboot), and offers
to restart MPC.

The bridge only arms when the running MPC app matches a known firmware
profile (GNU Build ID and hook prologues). Otherwise it stays inert.

Supported firmware: MPC OS 3.10.1.12
- Gen 1 (armhf): One, One+, Live, Live II, X, X SE, Key 37, Key 61.
  Verified on MPC One.
- Gen 2 (aarch64): One G2, XL, Live III, Key 37 G2.
  Experimental / untested on hardware.
- Original Force is not supported. The bridge will not arm; TrackBoy still
  runs in MIDI fallback.

Notes:
- MIDI fallback: if you skip Step 2, disable the bridge, or the firmware
  does not match, TrackBoy falls back to MIDI and shows an amber
  "BRIDGE NOT FOUND — MIDI FALLBACK MODE" banner until the bridge connects.
- To uninstall:
    ssh -t root@<MPC_IP> "sh /data/mpc-addins/clip-bridge/uninstall.sh"
- To leave it installed but disabled, create the file
  /data/mpc-addins/clip-bridge/disabled and restart the MPC app
  (systemctl restart acvs), or set MPC_CLIP_BRIDGE_DISABLE=1 in the
  environment used to launch MPC.
"""


def find_bridge_dir(cli_path):
    candidates = []
    if cli_path:
        candidates.append(Path(cli_path))
    if os.environ.get("MPC_CLIP_BRIDGE"):
        candidates.append(Path(os.environ["MPC_CLIP_BRIDGE"]))
    candidates.extend([
        ROOT.parent.parent / "mpc-clip-bridge",
        Path.home() / "projects" / "mpc-clip-bridge",
    ])
    for cand in candidates:
        if (cand / "packaging" / "install.sh").is_file():
            return cand.resolve()
    return None


def stage_bridge_arch(bridge_dir, arch_name, bin_dir, dest_dir):
    so = bin_dir / "mpc_clip_bridge.so"
    ctl = bin_dir / "mpc-clip-ctl"
    if not so.is_file() or not ctl.is_file():
        return False
    dest_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(so, dest_dir / so.name)
    shutil.copy2(ctl, dest_dir / ctl.name)
    for fname in ("install.sh", "uninstall.sh", "addin.manifest"):
        src = bridge_dir / "packaging" / fname
        if not src.is_file():
            raise SystemExit(f"Missing {src}")
        dst = dest_dir / fname
        shutil.copy2(src, dst)
        if fname.endswith(".sh"):
            dst.chmod(0o755)
    (dest_dir / so.name).chmod(0o755)
    (dest_dir / ctl.name).chmod(0o755)
    print(f"Bundled clip-bridge ({arch_name}) from {bin_dir}")
    return True


def write_zip_preserving_modes(zip_path, root_dir):
    with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as archive:
        for path in sorted(root_dir.rglob("*")):
            if not path.is_file():
                continue
            rel = path.relative_to(root_dir).as_posix()
            info = zipfile.ZipInfo(rel)
            st = path.stat()
            info.external_attr = (stat.S_IFREG | stat.S_IMODE(st.st_mode)) << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            archive.writestr(info, path.read_bytes())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bridge-dir", help="Path to mpc-clip-bridge checkout")
    parser.add_argument("--no-bridge", action="store_true",
                        help="Stage VST2 only without bundling mpc-clip-bridge")
    args = parser.parse_args()

    source = BUILD / "skin" / FOLDER
    binary = BUILD / "trackerboy-grid.so"
    entry = BUILD / "pluginlist-entry.xml"
    if not source.is_dir() or not binary.is_file() or not entry.is_file():
        raise SystemExit("Build the plugin and skin first (mpc/build.sh)")

    bridge_dir = None if args.no_bridge else find_bridge_dir(args.bridge_dir)
    if not args.no_bridge and bridge_dir is None:
        raise SystemExit(
            "mpc-clip-bridge not found. Set MPC_CLIP_BRIDGE=/path/to/mpc-clip-bridge "
            "(or pass --no-bridge to stage VST2 only)."
        )

    with tempfile.TemporaryDirectory(prefix="trackerboy-stage-", dir=BUILD) as tmp:
        stage = Path(tmp)
        target = stage / "VST2 Plugins" / FOLDER
        shutil.copytree(source, target)
        shutil.copy2(binary, target / binary.name)
        (target / binary.name).chmod(0o755)

        node = ET.fromstring(entry.read_text())
        manifest = {
            "name": node.attrib["name"],
            "manufacturer": node.attrib["manufacturer"],
            "version": "1.9.5",
            "format": "vst2",
            "kind": "instrument",
            "uid": "0x" + node.attrib["uid"].lower().zfill(8),
            "category": node.attrib["category"],
            "numInputs": int(node.attrib["numInputs"]),
            "numOutputs": int(node.attrib["numOutputs"]),
            "file32": binary.name,
            "description": "Eight-track MIDI and native MPC clip tracker (Grid edition).",
        }
        (target / "plugin.json").write_text(json.dumps(manifest, indent=2) + "\n")

        if bridge_dir is not None:
            cb_root = stage / "clip-bridge"
            cb_root.mkdir(parents=True, exist_ok=True)
            has_armhf = stage_bridge_arch(bridge_dir, "armhf", bridge_dir / "build", cb_root / "armhf")
            has_aarch64 = stage_bridge_arch(bridge_dir, "aarch64", bridge_dir / "build" / "aarch64", cb_root / "aarch64")
            if not has_armhf:
                raise SystemExit(
                    f"Missing armhf clip-bridge build in {bridge_dir / 'build'}. "
                    f"Run {bridge_dir / 'build_armhf.sh'} (or mpc/package_release.sh) first."
                )
            if not has_aarch64:
                print("Note: aarch64 clip-bridge build not present; bundling armhf only.")
            wrapper = cb_root / "install-bridge.sh"
            wrapper.write_text(INSTALL_BRIDGE_SH)
            wrapper.chmod(0o755)
            (stage / "INSTALL.txt").write_text(INSTALL_TXT)

        files = sorted(p for p in stage.rglob("*") if p.is_file())
        (stage / "SHA256SUMS").write_text("".join(
            f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(stage).as_posix()}\n"
            for p in files
        ))

        output = BUILD / "TrackBoy-grid-stage.tar.gz"
        with tarfile.open(output, "w:gz") as archive:
            for path in sorted(stage.iterdir()):
                archive.add(path, arcname=path.name)

        zip_output = BUILD / "TrackBoy-grid-mpc3.10.1.zip"
        write_zip_preserving_modes(zip_output, stage)

        for alias in ("TrackBoy-stage.tar.gz", "TrackerBoy-grid-stage.tar.gz"):
            shutil.copy2(output, BUILD / alias)
        for alias in ("TrackBoy-mpc3.10.1.zip", "TrackerBoy-grid-mpc3.10.1.zip"):
            shutil.copy2(zip_output, BUILD / alias)

    print(f"Staged {output}")
    print(f"Release zip (VST2 + clip-bridge): {zip_output}")
    print("The archives do not install the plugin or modify MPC.settings.")


if __name__ == "__main__":
    main()
