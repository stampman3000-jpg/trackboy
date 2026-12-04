"""Package and check both TrackBoy catalogue zips for CI."""

import json
from pathlib import Path
import re
import subprocess
import sys
from zipfile import ZipFile

# vst.json stores 1.1.1.0 as 1110. Use stage.py's three-part release version.
VERSION = "1.1.1"
DIST = Path("dist")


def warn_about_doc_versions():
    versions = re.compile(
        r"(?:--version\s+v?|/trackboy/releases/(?:tag|download)/v|TrackBoy(?:-|[\s(]+`?v?))"
        r"(\d+\.\d+\.\d+)\b(?!\.\d)", re.IGNORECASE,
    )
    docs = (Path("README.md"), Path("INSTALL.md"), Path("AGENTS.md"), *sorted(Path("docs").rglob("*.md")))
    for doc in docs:
        if not doc.is_file():
            continue
        for line, content in enumerate(doc.read_text(encoding="utf-8").splitlines(), 1):
            for old_version in sorted(set(versions.findall(content)) - {VERSION}):
                print(f"::warning file={doc},line={line}::TrackBoy documentation names {old_version}, current release is {VERSION}")


if __name__ == "__main__":
    subprocess.run(
        [sys.executable, "mpc/stage.py", "--no-bridge", "--version", VERSION, "-o", str(DIST)],
        check=True,
    )

    # stage.py runs the catalogue checks, including ELF validation. Require
    # both packages and match each manifest to the version and arch in its name.
    expected = {f"TrackBoy-{VERSION}-mpc-{arch}.zip": arch for arch in ("armv7", "aarch64")}
    found = {path.name for path in DIST.glob("*.zip")}
    if found != expected.keys():
        raise SystemExit(f"Expected {sorted(expected)} in {DIST}, found {sorted(found)}")

    for filename, arch in expected.items():
        path = DIST / filename
        with ZipFile(path) as archive:
            manifest = json.loads(archive.read(f"TrackBoy-{VERSION}/mpc-plugin.json"))
        if (manifest["version"], manifest["arch"]) != (VERSION, arch):
            raise SystemExit(f"{path}: expected version {VERSION} and architecture {arch}")
        print(f"OK: {path.name}")

    warn_about_doc_versions()
