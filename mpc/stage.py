#!/usr/bin/env python3
"""Package the built TrackBoy Grid plugin for the MPC OS 3.10.1 external-plugin menu."""
import hashlib
import json
from pathlib import Path
import shutil
import tarfile
import tempfile
import xml.etree.ElementTree as ET
import zipfile

HERE = Path(__file__).resolve().parent
BUILD = HERE / "build"
FOLDER = "johnny - VST - TrackBoy"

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
        "description": "Eight-track MIDI and native MPC clip tracker (Grid edition).",
    }
    (target / "plugin.json").write_text(json.dumps(manifest, indent=2) + "\n")
    files = sorted(p for p in stage.rglob("*") if p.is_file())
    (stage / "SHA256SUMS").write_text("".join(
        f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(stage)}\n" for p in files))
    output = BUILD / "TrackBoy-grid-stage.tar.gz"
    with tarfile.open(output, "w:gz") as archive:
        for path in sorted(stage.iterdir()):
            archive.add(path, arcname=path.name)
    zip_output = BUILD / "TrackBoy-grid-mpc3.10.1.zip"
    with zipfile.ZipFile(zip_output, "w", zipfile.ZIP_DEFLATED) as archive:
        for path in sorted(target.rglob("*")):
            if path.is_file():
                archive.write(path, path.relative_to(target.parent))
    for alias in ("TrackBoy-stage.tar.gz", "TrackerBoy-grid-stage.tar.gz"):
        shutil.copy2(output, BUILD / alias)
    for alias in ("TrackBoy-mpc3.10.1.zip", "TrackerBoy-grid-mpc3.10.1.zip"):
        shutil.copy2(zip_output, BUILD / alias)
print(f"Staged {output}")
print(f"Copyable plugin folder: {zip_output}")
print("The archives do not install the plugin or modify MPC.settings.")
