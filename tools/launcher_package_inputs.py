#!/usr/bin/env python3
"""The files a package needs beside the image, for the launcher's build directory.

  launcher_package_inputs.py build_v2

The launcher reads nothing from the `assets` partition, but every firmware that
installs a package, back to the first one with a Store, wants an assets.bin in
it: an almost empty file, and the all-zero id launcher/main/image_desc.c names.
Refuses an image that does not fit the `launcher` partition.
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fw_image_desc

LAUNCHER_SIZE = 0x1D0000     # components/boot_handover/include/boot_handover/logic.hpp
SIGNATURE_ROOM = 4096        # what make_fw_package.py appends stays inside
KIT = "launcher"


def write(build_dir: Path) -> None:
    image = build_dir / "CrossPad.bin"
    desc = fw_image_desc.read(image)
    if not desc or desc["kit_id"] != KIT:
        raise SystemExit(f"{image}: not the launcher")
    size = image.stat().st_size
    if size > LAUNCHER_SIZE - SIGNATURE_ROOM:
        raise SystemExit(f"{image}: {size} bytes, the launcher partition holds {LAUNCHER_SIZE}")
    (build_dir / "assets.bin").write_bytes(b"The launcher has no assets.\n")
    (build_dir / "assets_id.txt").write_text(desc["assets_id"] + "\n")
    (build_dir / "app_versions.json").write_text(json.dumps({"apps": {}}) + "\n")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    write(Path(sys.argv[1]))
