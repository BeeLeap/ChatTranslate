"""Build the LeviLauncher-importable .mcmod archive from the Xmake output."""

from __future__ import annotations

import hashlib
import json
import zipfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "bin" / "ChatTranslate"


def main() -> int:
    root_manifest = json.loads((ROOT / "manifest.json").read_text(encoding="utf-8-sig"))
    manifest = json.loads((SOURCE / "manifest.json").read_text(encoding="utf-8-sig"))
    if manifest != root_manifest:
        raise SystemExit(
            "Stale build manifest: bin/ChatTranslate/manifest.json does not match manifest.json. "
            "Remove bin/ChatTranslate and run a clean Xmake build before packaging."
        )
    entry = manifest["entry"]
    members = ["manifest.json", entry, f"{Path(entry).stem}.pdb", "modmenu.json"]

    for member in members:
        if not (SOURCE / member).is_file():
            raise SystemExit(f"Missing build output: {SOURCE / member}")

    # ModMenuBE reads this adapter from the installed mod folder, so it must be
    # part of the same .mcmod archive as the DLL.  Validate it before writing.
    json.loads((SOURCE / "modmenu.json").read_text(encoding="utf-8-sig"))

    destination_dir = ROOT / "dist"
    destination_dir.mkdir(exist_ok=True)
    # The outer file name must match manifest.name. LeviLauncher 1.2.0-beta.7 stores
    # the imported file under content/<outer name>.mcmod but resolves assets by
    # content/<manifest.name>.mcmod; adding a version suffix makes those disagree.
    destination = destination_dir / f"{manifest['name']}.mcmod"

    # A .mcmod is a ZIP whose mod manifest and entry file sit at the archive root.
    with zipfile.ZipFile(destination, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for member in members:
            archive.write(SOURCE / member, arcname=member)

    with zipfile.ZipFile(destination, "r") as archive:
        names = archive.namelist()
        if names != members:
            raise SystemExit(f"Unexpected archive members: {names}")
        archived_manifest = json.loads(archive.read("manifest.json").decode("utf-8-sig"))
        if archived_manifest != manifest:
            raise SystemExit("Archived manifest differs from the build manifest")
        for member in members:
            if archive.read(member) != (SOURCE / member).read_bytes():
                raise SystemExit(f"Archived bytes differ from build output: {member}")

    digest = hashlib.sha256(destination.read_bytes()).hexdigest().upper()
    checksum = destination.with_name(destination.name + ".sha256")
    checksum.write_text(f"{digest}  {destination.name}\n", encoding="ascii")

    print(f"MOD: {destination}")
    print(f"SIZE: {destination.stat().st_size}")
    print(f"SHA256: {digest}")
    print("MEMBERS:")
    for member in members:
        print(f"  {member} ({(SOURCE / member).stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
