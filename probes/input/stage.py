#!/usr/bin/env python3
"""Create a self-contained, uniquely named test plugin without installing it."""
import hashlib
import json
from pathlib import Path
import shutil
import tarfile
import tempfile
import xml.etree.ElementTree as ET

here = Path(__file__).resolve().parent
build = here / 'build'
folder = 'Stampman3000 - VST - TrackerBoy Input Probe'
source = build / 'skin' / folder
binary = build / 'trackerboy-input-probe.so'
entry = ET.fromstring((build / 'pluginlist-entry.xml').read_text())
with tempfile.TemporaryDirectory(prefix='tb-input-stage-', dir=build) as temp:
    stage = Path(temp)
    target = stage / 'VST2 Plugins' / folder
    shutil.copytree(source, target)
    shutil.copy2(binary, target / binary.name)
    manifest = {'name': entry.attrib['name'], 'manufacturer': entry.attrib['manufacturer'],
                'version': '0.4.0', 'format': 'vst2', 'kind': 'instrument',
                'uid': '0x' + entry.attrib['uid'].lower().zfill(8),
                'category': entry.attrib['category'], 'numInputs': int(entry.attrib['numInputs']),
                'numOutputs': int(entry.attrib['numOutputs']), 'file32': binary.name,
                'description': 'Silent TrackerBoy touch and data wheel probe.'}
    (target / 'plugin.json').write_text(json.dumps(manifest, indent=2) + '\n')
    files = sorted(x for x in stage.rglob('*') if x.is_file())
    (stage / 'SHA256SUMS').write_text(''.join(
        f'{hashlib.sha256(x.read_bytes()).hexdigest()}  {x.relative_to(stage)}\n' for x in files))
    with tarfile.open(build / 'trackerboy-input-stage.tar.gz', 'w:gz') as archive:
        for x in sorted(stage.iterdir()): archive.add(x, arcname=x.name)
print('Staged input probe; nothing was installed.')
