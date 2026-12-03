#!/usr/bin/env python3
"""Package catalogue-standard TrackBoy plugin zips (armv7 + aarch64) via
open-mpc sdk_release.py + catalog_check.py, and a separate optional
clip-bridge-<version>.zip archive.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BUILD = HERE / "build"
FOLDER = "Stampman3000 - VST - TrackBoy"
PLUGIN_ID = "trackboy"
MANUFACTURER = "Stampman3000"
SOURCE_REPO = "stampman3000-jpg/trackboy"
LICENSE = "MIT"
DESCRIPTION = (
    "Tracker-style MIDI and native MPC clip sequencer plugin with dynamic "
    "project tracks, 4-voice polyphony, Euclid generator, and automatic MIDI fallback."
)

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

README_BRIDGE_TXT = """mpc-clip-bridge — Optional Native Clip Companion for TrackBoy
=============================================================

WARNING — UNOFFICIAL / EXPERIMENTAL
-----------------------------------
mpc-clip-bridge is an optional, unofficial LD_PRELOAD addin for Akai MPC OS
3.10.1.12. It is NOT affiliated with or supported by Akai Professional or
inMusic. Back up your projects and SD card before installing.

1. Optional — TrackBoy works without it
---------------------------------------
You do NOT need this addin to use TrackBoy. Without mpc-clip-bridge installed,
TrackBoy loads normally in MIDI fallback mode and displays an amber top-bar
banner ("BRIDGE NOT FOUND — MIDI FALLBACK MODE") to remind you.

2. What mpc-clip-bridge does
----------------------------
Loaded into /usr/bin/MPC via LD_PRELOAD, mpc-clip-bridge serves a local Unix
domain socket (/run/mpc-ext.sock) that lets TrackBoy:
- Discover project tracks dynamically (names, track types, plugin names)
- Read and write native MPC sequence / Clip Matrix notes without moving MPC's
  UI selection
- Resize track/clip loop lengths using MPC's own CommandFactory (preserving
  native Undo/Redo, Grid View redraw, and .xpj saving)

3. Safety gate (GNU Build ID + hook prologues)
----------------------------------------------
At startup, mpc_clip_bridge.so checks:
  1. /proc/self/exe == "/usr/bin/MPC"
  2. CPU architecture and exact 20-byte GNU Build ID match a verified profile
  3. All 3 non-PC-relative hook prologues match verbatim in memory

If ANY check fails (for example after an MPC OS firmware update), the library
refuses to arm and stays completely inert; TrackBoy automatically falls back
to MIDI mode.

4. Hardware support status (MPC OS 3.10.1.12)
---------------------------------------------
- Gen 1 (armhf — MPC One, One+, Live, Live II, X, X SE, Key 37, Key 61):
  Verified on Gen 1 MPC One (Build ID 851d050eb03ce0b8663aaa572b2599813cbf53d4).
- Gen 2 (aarch64 — MPC One G2, XL, Live III, Key 37 G2):
  Built, UNTESTED ON HARDWARE (Build ID 8b28179d89277a5f73c30be90740766e6166b837).
- Original Akai Force:
  UNSUPPORTED. The bridge will refuse to arm; TrackBoy runs in MIDI mode.

5. Install (Developer Mode SSH required)
----------------------------------------
Copy the unpacked clip-bridge-<version>/ folder to your MPC and run the
auto-arch installer:

  scp -r clip-bridge-<version> root@<MPC_IP>:/tmp/clip-bridge
  ssh -t root@<MPC_IP> "sh /tmp/clip-bridge/install-bridge.sh"

install-bridge.sh detects armv7* vs aarch64 via uname -m, installs to
/data/mpc-addins/clip-bridge/, places the systemd drop-in so it persists
across reboots, and offers to restart MPC (acvs).

6. Kill switches (disable without uninstalling)
-----------------------------------------------
- File switch:
    ssh root@<MPC_IP> "touch /data/mpc-addins/clip-bridge/disabled && systemctl restart acvs"
- Environment switch:
    Set MPC_CLIP_BRIDGE_DISABLE=1 in the MPC launch environment.

7. Uninstall
------------
  ssh -t root@<MPC_IP> "sh /data/mpc-addins/clip-bridge/uninstall.sh"
"""


def find_open_mpc(cli_path):
    candidates = []
    if cli_path:
        candidates.append(Path(cli_path))
    for env in ("OPEN_MPC", "MPC_VST"):
        if os.environ.get(env):
            candidates.append(Path(os.environ[env]))
    candidates.extend([
        Path("/tmp/open-mpc-latest"),
        ROOT.parent.parent / "mpc-vst-plugins",
        Path.home() / "projects" / "mpc-vst-plugins",
        Path("/tmp/open-mpc-vst-plugins"),
    ])
    for cand in candidates:
        if (cand / "tools" / "sdk_release.py").is_file() and (cand / "tools" / "catalog_check.py").is_file():
            return cand.resolve()
    return None


def find_bridge_dir(cli_path):
    candidates = []
    if cli_path:
        candidates.append(Path(cli_path))
    if os.environ.get("MPC_CLIP_BRIDGE"):
        candidates.append(Path(os.environ["MPC_CLIP_BRIDGE"]))
    candidates.extend([
        ROOT.parent.parent / "mpc-clip-bridge-public",
        Path.home() / "projects" / "mpc-clip-bridge-public",
    ])
    for cand in candidates:
        if (cand / "packaging" / "install.sh").is_file():
            return cand.resolve()
    return None


def build_sdk_folder(version):
    skin_src = BUILD / "skin" / FOLDER
    entry_xml = BUILD / "pluginlist-entry.xml"
    arm32_so = BUILD / "trackboy-arm32.so"
    arm64_so = BUILD / "trackboy-arm64.so"

    if not skin_src.is_dir() or not entry_xml.is_file():
        raise SystemExit("Build TrackBoy skin and binaries first (./mpc/build.sh)")
    if not arm32_so.is_file() and not arm64_so.is_file():
        raise SystemExit("No built TrackBoy .so found in mpc/build/ (run ./mpc/build.sh)")

    sdk_root = BUILD / "sdk" / FOLDER
    if sdk_root.exists():
        shutil.rmtree(sdk_root)
    shutil.copytree(skin_src, sdk_root)

    # Stamp version.xml to match release version (X.Y.Z.0)
    (sdk_root / "version.xml").write_text(
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<plugincontent version="1.0">\n'
        f'    <version>{version}.0</version>\n'
        '    <uiversion>0.1.0.0</uiversion>\n'
        '</plugincontent>\n',
        encoding="utf-8",
    )

    vst_dir = sdk_root / "VST"
    vst_dir.mkdir(parents=True, exist_ok=True)
    node = ET.fromstring(entry_xml.read_text())
    manifest = {
        "name": node.attrib["name"],
        "manufacturer": MANUFACTURER,
        "version": version,
        "format": "vst2",
        "kind": "instrument",
        "uid": "0x" + node.attrib["uid"].lower().zfill(8),
        "category": node.attrib.get("category", "Synth"),
        "numInputs": int(node.attrib.get("numInputs", "0")),
        "numOutputs": int(node.attrib.get("numOutputs", "2")),
    }
    if arm32_so.is_file():
        dst = vst_dir / "trackboy-arm32.so"
        shutil.copy2(arm32_so, dst)
        dst.chmod(0o755)
        manifest["file32"] = "VST/trackboy-arm32.so"
    if arm64_so.is_file():
        dst = vst_dir / "trackboy-arm64.so"
        shutil.copy2(arm64_so, dst)
        dst.chmod(0o755)
        manifest["file64"] = "VST/trackboy-arm64.so"

    manifest["description"] = DESCRIPTION
    manifest["license"] = LICENSE
    manifest["url"] = f"https://github.com/{SOURCE_REPO}"
    (sdk_root / "plugin.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return sdk_root


def package_plugin_zips(open_mpc, sdk_folder, version, out_dir):
    out_dir.mkdir(parents=True, exist_ok=True)
    cmd = [
        sys.executable,
        str(open_mpc / "tools" / "sdk_release.py"),
        str(sdk_folder),
        "--version", version,
        "--id", PLUGIN_ID,
        "--repo", SOURCE_REPO,
        "--license", LICENSE,
        "-o", str(out_dir),
    ]
    subprocess.run(cmd, check=True)

    zips = []
    for arch in ("armv7", "aarch64"):
        z = out_dir / f"TrackBoy-{version}-mpc-{arch}.zip"
        if z.is_file():
            zips.append(z)
    if not zips:
        raise SystemExit("sdk_release.py produced no TrackBoy zips")

    for z in zips:
        print(f"=== catalog_check.py --catalog: {z.name} ===")
        subprocess.run([
            sys.executable,
            str(open_mpc / "tools" / "catalog_check.py"),
            str(z),
            "--catalog",
            "--expect-id", PLUGIN_ID,
            "--expect-repo", SOURCE_REPO,
            "--require-portable",
        ], check=True)
    return zips


def stage_bridge_arch(bridge_dir, arch_name, bin_dir, dest_dir):
    so = bin_dir / "mpc_clip_bridge.so"
    ctl = bin_dir / "mpc-clip-ctl"
    if not so.is_file() or not ctl.is_file():
        raise SystemExit(f"Missing {arch_name} clip-bridge build in {bin_dir}")
    dest_dir.mkdir(parents=True, exist_ok=True)
    shutil.copy2(so, dest_dir / so.name)
    shutil.copy2(ctl, dest_dir / ctl.name)
    (dest_dir / so.name).chmod(0o755)
    (dest_dir / ctl.name).chmod(0o755)
    for fname in ("install.sh", "uninstall.sh", "addin.manifest"):
        src = bridge_dir / "packaging" / fname
        if not src.is_file():
            raise SystemExit(f"Missing {src}")
        dst = dest_dir / fname
        shutil.copy2(src, dst)
        dst.chmod(0o755 if fname.endswith(".sh") else 0o644)


def package_bridge_zip(bridge_dir, version, out_dir):
    out_dir.mkdir(parents=True, exist_ok=True)
    top_name = f"clip-bridge-{version}"
    zip_path = out_dir / f"{top_name}.zip"

    with tempfile.TemporaryDirectory(prefix="clip-bridge-stage-", dir=BUILD) as tmp:
        stage = Path(tmp)
        top = stage / top_name
        top.mkdir(parents=True, exist_ok=True)

        stage_bridge_arch(bridge_dir, "armhf", bridge_dir / "build", top / "armhf")
        stage_bridge_arch(bridge_dir, "aarch64", bridge_dir / "build" / "aarch64", top / "aarch64")

        wrapper = top / "install-bridge.sh"
        wrapper.write_text(INSTALL_BRIDGE_SH, encoding="utf-8", newline="\n")
        wrapper.chmod(0o755)

        readme = top / "README-BRIDGE.txt"
        readme.write_text(README_BRIDGE_TXT.replace("<version>", version), encoding="utf-8", newline="\n")
        readme.chmod(0o644)

        files = sorted(p for p in top.rglob("*") if p.is_file())
        sums = "".join(
            f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(top).as_posix()}\n"
            for p in files
        )
        (top / "SHA256SUMS").write_text(sums, encoding="utf-8", newline="\n")

        with zipfile.ZipFile(zip_path, "w", zipfile.ZIP_DEFLATED) as zf:
            for p in sorted(top.rglob("*")):
                if not p.is_file():
                    continue
                rel = p.relative_to(stage).as_posix()
                info = zipfile.ZipInfo(rel, date_time=(2026, 1, 1, 0, 0, 0))
                info.create_system = 3
                mode = 0o755 if (p.stat().st_mode & stat.S_IXUSR) else 0o644
                info.external_attr = (stat.S_IFREG | mode) << 16
                info.compress_type = zipfile.ZIP_DEFLATED
                zf.writestr(info, p.read_bytes())

    print(f"Packaged optional bridge archive: {zip_path} ({zip_path.stat().st_size / 1e3:.1f} KB)")
    return zip_path


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--version", default="1.1.0", help="Release version (default: 1.1.0)")
    ap.add_argument("-o", "--out", default=str(ROOT / "dist"), help="Output directory (default: dist)")
    ap.add_argument("--open-mpc", help="Path to open-mpc/mpc-vst-plugins checkout with tools/sdk_release.py")
    ap.add_argument("--bridge-dir", help="Path to mpc-clip-bridge checkout")
    ap.add_argument("--no-bridge", action="store_true", help="Skip building clip-bridge-<ver>.zip")
    args = ap.parse_args()

    open_mpc = find_open_mpc(args.open_mpc)
    if open_mpc is None:
        raise SystemExit(
            "open-mpc tools/sdk_release.py not found. Set OPEN_MPC=/path/to/open-mpc/mpc-vst-plugins (latest main)."
        )

    out_dir = Path(args.out).resolve()
    sdk_folder = build_sdk_folder(args.version)
    package_plugin_zips(open_mpc, sdk_folder, args.version, out_dir)

    if not args.no_bridge:
        bridge_dir = find_bridge_dir(args.bridge_dir)
        if bridge_dir is None:
            raise SystemExit(
                "mpc-clip-bridge not found. Set MPC_CLIP_BRIDGE=/path/to/mpc-clip-bridge (or pass --no-bridge)."
            )
        package_bridge_zip(bridge_dir, args.version, out_dir)


if __name__ == "__main__":
    main()
