#!/usr/bin/env python3
"""The seal gate and the sealed records, end to end in Espressif's QEMU with an
emulated eFuse: no board, no fuse burned, no real key.

  . $IDF_PATH/export.sh && python3 components/crosspad-seal/test_apps/seal_qemu/run.py [--work DIR]

Builds the real bootloader gate against a throwaway release key, puts the same
firmware signed in slot A and unsigned in slot B, and lets them start each other.
QEMU does not model the peripheral fence (no permission control): that part is
checked on a board. Needs `idf_tools.py install qemu-xtensa`.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[3]
sys.path.insert(0, str(REPO / "tools"))
import fw_sign  # noqa: E402

FLASH = 4 << 20
SLOT_A, SLOT_B = 0x20000, 0x120000
BOOT_TIMEOUT_S = 150   # a loaded machine; an idle one needs about 10
SEAL_KEY = bytes(range(32))
# name, slot A's image (B is unsigned), the emulated eFuse, a port for espefuse
SCENARIOS = (("switch", "signed", "sealed", 5701), ("stranger", "stranger", "sealed", 5702),
             ("nokey", "signed", "none", 5703), ("readable", "signed", "readable", 5704))


def keypair(where: Path, name: str):
    key, pub = where / f"{name}.key.pem", where / f"{name}.pub.pem"
    subprocess.run(["openssl", "ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", key], check=True)
    subprocess.run(["openssl", "ec", "-in", key, "-pubout", "-out", pub], check=True, capture_output=True)
    return key, pub


def build(work: Path) -> Path:
    tree = work / "tree"
    shutil.rmtree(tree, ignore_errors=True)
    for part in ("bootloader_components/seal_gate", "components/crosspad-seal"):
        shutil.copytree(REPO / part, tree / part)
    app = tree / "app"
    shutil.copytree(HERE, app, ignore=shutil.ignore_patterns("build", "sdkconfig"))
    shutil.copytree(tree / "bootloader_components", app / "bootloader_components")
    # The gate reaches its headers relative to the repository root.
    shutil.copytree(tree / "components", app / "components")
    gate = app / "bootloader_components" / "seal_gate"
    key_dir = gate / re.search(r'^set\(release_key_dir "(.+)"\)', (gate / "CMakeLists.txt").read_text(), re.M)[1]
    key_dir.mkdir(parents=True, exist_ok=True)
    _, pub = keypair(work, "release")
    (key_dir / "fw_sign_pubkey.h").write_text(fw_sign.header_text([fw_sign.public_der(pub)]))
    r = subprocess.run(["idf.py", "build"], cwd=app, capture_output=True, text=True)
    if r.returncode:
        lines = (r.stdout + r.stderr).splitlines()
        sys.exit("\n".join(x[:400] for x in lines if "rror" in x or "undefined" in x))
    return app / "build"


def flash_image(b: Path, slot_a: bytes, slot_b: bytes) -> bytes:
    f = bytearray(b"\xff" * FLASH)
    for at, data in ((0, (b / "bootloader/bootloader.bin").read_bytes()),
                     (0x8000, (b / "partition_table/partition-table.bin").read_bytes()),
                     (0x10000, (b / "ota_data_initial.bin").read_bytes()), (SLOT_A, slot_a), (SLOT_B, slot_b)):
        f[at:at + len(data)] = data
    return bytes(f)


def qemu(work: Path, name: str, args: list) -> subprocess.Popen:
    return subprocess.Popen(["qemu-system-xtensa", "-M", "esp32s3", "-m", "4M", "-nographic",
                             "-drive", f"file={work / (name + '.flash')},if=mtd,format=raw",
                             "-drive", f"file={work / (name + '.efuse')},if=none,format=raw,id=efuse",
                             "-global", "driver=nvram.esp32s3.efuse,property=drive,value=efuse",
                             "-global", "driver=timer.esp32s3.timg,property=wdt_disable,value=true", *args],
                            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


def burn(work: Path, name: str, port: int, readable: bool) -> None:
    """Into the emulated eFuse file only: the port is QEMU's socket."""
    key = work / f"{name}.seal.key"
    key.write_bytes(SEAL_KEY)
    p = qemu(work, name, ["-global", "driver=esp32s3.gpio,property=strap_mode,value=0x07",
                          "-serial", f"tcp::{port},server,nowait"])
    try:
        time.sleep(2)
        cmd = [sys.executable, "-m", "espefuse", "--chip", "esp32s3", "--port", f"socket://localhost:{port}",
               "--before", "no_reset", "--do-not-confirm", "burn_key", "BLOCK_KEY0", str(key), "HMAC_UP"]
        r = subprocess.run(cmd + (["--no-read-protect"] if readable else []), capture_output=True, text=True, timeout=60)
        if r.returncode:
            sys.exit(f"espefuse in QEMU: {r.stdout[-1500:]}{r.stderr[-800:]}")
    finally:
        p.kill()
        p.wait()


def run(work: Path, name: str, slot_a: bytes, slot_b: bytes, b: Path, fuse: str, port: int) -> list:
    (work / f"{name}.flash").write_bytes(flash_image(b, slot_a, slot_b))
    # The chip revision the ROM and IDF expect: the default eFuse image of idf.py qemu.
    sys.path.insert(0, str(Path(os.environ["IDF_PATH"]) / "tools"))
    from idf_py_actions.qemu_ext import QEMU_TARGETS
    (work / f"{name}.efuse").write_bytes(QEMU_TARGETS["esp32s3"].default_efuse)
    if fuse != "none":
        burn(work, name, port, readable=fuse == "readable")
    p = qemu(work, name, ["-serial", "file:" + str(work / f"{name}.log")])
    log = work / f"{name}.log"
    end = time.time() + BOOT_TIMEOUT_S
    text = ""
    while time.time() < end and "T done" not in text and "abort()" not in text and "Guru" not in text:
        time.sleep(0.3)
        text = log.read_text(errors="replace") if log.exists() else ""
    p.kill()
    p.wait()
    if "T done" not in text:
        sys.exit(f"{name}: the firmware did not finish\n{text[-3000:]}")
    return re.findall(r"^T (.*?)\r?$", text, re.M)


def boots(lines: list) -> list:
    return [dict(f.split("=", 1) for f in x.split()) for x in lines if x.startswith("boot=")]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--work", type=Path, default=None)
    a = ap.parse_args()
    work = a.work or Path(tempfile.mkdtemp(prefix="seal_qemu_"))
    work.mkdir(parents=True, exist_ok=True)
    b = build(work)
    print("bootloader:", (b / "bootloader/bootloader.bin").stat().st_size, "B")
    plain = (b / "seal_qemu.bin").read_bytes()
    signed = fw_sign.sign_image(plain, work / "release.key.pem")
    strangers = fw_sign.sign_image(plain, keypair(work, "stranger")[0])
    failed = []

    def check(what: str, ok: bool, seen) -> None:
        print(("ok    " if ok else "FAIL  ") + what)
        if not ok:
            print("      ", seen)
            failed.append(what)

    with ThreadPoolExecutor(max_workers=len(SCENARIOS)) as pool:
        jobs = {name: pool.submit(run, work, name, {"signed": signed, "stranger": strangers}[image], plain, b, fuse, port)
                for name, image, fuse, port in SCENARIOS}
        out = {name: j.result() for name, j in jobs.items()}

    lines = out["switch"]
    got = boots(lines)
    check("signed and unsigned firmware start each other", [x["slot"] for x in got] ==
          ["ota_0", "ota_1", "ota_0", "ota_1", "ota_0"], got)
    check("the signed one is official, the other own", [x["class"] for x in got] ==
          ["official", "own", "official", "own", "official"], got)
    check("neither sees the other's record, each finds its own again", [x["record"] for x in got] ==
          ["ESP_ERR_NVS_NOT_FOUND", "ESP_ERR_NVS_NOT_FOUND", "written-by-official", "written-by-own",
           "written-by-official"], got)
    check("a restart leaves no secret in RAM", all(x["left"] == "0" for x in got), got)
    foreign = [x for x in lines if x.startswith("foreign=")]
    check("the other class's record does not open", bool(foreign) and
          set(foreign) == {"foreign=ESP_ERR_INVALID_STATE"}, lines)

    got = boots(out["stranger"])
    check("a signature by another key is not official", {x["class"] for x in got} == {"own"}, got)

    got = boots(out["nokey"])
    check("no seal key: plain records, shared as before", {x["class"] for x in got} == {"plain"} and
          got[1]["record"] == "written-by-plain", got)

    got = boots(out["readable"])
    check("a seal key software can read is not used", {x["class"] for x in got} == {"plain"}, got)
    print("work files:", work)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
