#!/usr/bin/env python3
"""Package the built prototype for the MPC OS 3.10.1 external-plugin menu."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import tarfile
import tempfile
import xml.etree.ElementTree as ET
import zipfile

HERE = Path(__file__).resolve().parent
BUILD = HERE / "build"
FOLDER = "johnny - VST - TrackBoy"
PUBLIC = os.environ.get("TRACKERBOY_PUBLIC", "0") in ("1", "true", "TRUE", "yes")

PUBLIC_README = """TrackBoy Grid (Public 1-Tab Build for Gen 1 MPC One, MPC OS 3.10.1.12)
======================================================================

1. STANDARD VST2 INSTALL (Standalone MIDI Mode)
   - Copy the `johnny - VST - TrackBoy` folder into `VST2 Plugins/` on your MPC
     SD card / drive (per Open MPC external plugin instructions).
   - Works out-of-the-box as an 8-track MIDI tracker plugin (no firmware addin
     required).

2. OPTIONAL NATIVE MPC CLIP MODE (`mpc-clip-bridge`) — USE AT YOUR OWN RISK
   - TrackBoy automatically detects `/run/mpc-ext.sock` if `mpc-clip-bridge` is
     installed on your MPC One (`3.10.1.12`).
   - When active, TrackBoy mirrors and edits native MPC clips directly:
       * Pattern 1 = Main / Sequence (`row 0`)
       * Patterns 2–8 = Clip Matrix Rows 1–7
       * Live playhead cursor, per-track loop & clip length (`Length`),
         1-column chords (`G4 C5 E5`), `MPC DRUMS` scale (`C1..D#2`), and
         one-tap `CLR STEP`.
   - DISCLAIMER: `mpc-clip-bridge` is an unofficial, experimental `LD_PRELOAD`
     addin requiring Developer Mode SSH. Try it at your own risk, always back
     up your projects and SD card first, and note that it refuses to arm on any
     firmware other than exact MPC OS 3.10.1.12.
"""

source = BUILD / "skin" / FOLDER
binary = BUILD / "trackerboy-grid.so"
entry = BUILD / "pluginlist-entry.xml"
if not source.is_dir() or not binary.is_file() or not entry.is_file():
    raise SystemExit("Build the plugin and skin first")

with tempfile.TemporaryDirectory(prefix="trackerboy-stage-", dir=BUILD) as tmp:
    stage = Path(tmp)
    target = stage / "VST2 Plugins" / FOLDER
    shutil.copytree(source, target)
    shutil.copy2(binary, target / binary.name)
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
        "description": "Eight-track MIDI and native MPC clip tracker (Grid edition)." if PUBLIC else "Experimental eight-track MIDI tracker.",
    }
    (target / "plugin.json").write_text(json.dumps(manifest, indent=2) + "\n")
    if PUBLIC:
        (stage / "README-INSTALL.txt").write_text(PUBLIC_README)
    files = sorted(p for p in stage.rglob("*") if p.is_file())
    (stage / "SHA256SUMS").write_text("".join(
        f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(stage)}\n" for p in files))
    output = BUILD / ("TrackBoy-public-stage.tar.gz" if PUBLIC else "TrackBoy-grid-stage.tar.gz")
    with tarfile.open(output, "w:gz") as archive:
        for path in sorted(stage.iterdir()):
            archive.add(path, arcname=path.name)
    zip_output = BUILD / ("TrackBoy-public-mpc3.10.1.zip" if PUBLIC else "TrackBoy-grid-mpc3.10.1.zip")
    with zipfile.ZipFile(zip_output, "w", zipfile.ZIP_DEFLATED) as archive:
        for path in sorted(target.rglob("*")):
            if path.is_file():
                archive.write(path, path.relative_to(target.parent))
        if PUBLIC:
            archive.writestr("README-INSTALL.txt", PUBLIC_README)
    if not PUBLIC:
        for alias in ("TrackBoy-stage.tar.gz", "TrackerBoy-grid-stage.tar.gz"):
            shutil.copy2(output, BUILD / alias)
        for alias in ("TrackBoy-mpc3.10.1.zip", "TrackerBoy-grid-mpc3.10.1.zip"):
            shutil.copy2(zip_output, BUILD / alias)
print(f"Staged {output}")
print(f"Copyable plugin folder: {zip_output}")
print("The archives do not install the plugin or modify MPC.settings.")
