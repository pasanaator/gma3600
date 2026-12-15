#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build and test the open powervr_sgx microkernel for Cedarview SGX545 1.0.13.

Requires Git, Bash, cc, patch, tar, xz and Python 3 with Mako (Debian
python3-mako). Read the pinned commit directly from a powervr_sgx Git tree,
including a sparse checkout. All compilation takes place in a temporary
directory. This helper never installs firmware or touches a GPU.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import urllib.request

SOURCE_COMMIT = "ec4f94e7770d099fea65b79c906449dc98f112b5"
MESA_URL = "https://archive.mesa3d.org/mesa-26.2.5.tar.xz"
MESA_BYTES = 68652756
MESA_SHA256 = "794b3d1729075dae7ebd47c7283b7ca0cdb5dec668f7f11cc0a5d82f6138a0a5"
FIRMWARE = "powervr_sgx/sgx545_ukernel.bin"
CORE_REV = 0x0001000D
BUILD_ID = "ukernel-" + SOURCE_COMMIT[:12]
# Covers the driver header, event and patch tables, and assembled payload.
IMAGE_SHA256 = "7d3204ac0d1dc05d915129509ee6480569b9ae685cc8c2c3105990e50a22b59d"


def mesa_source(archive, work):
    source = archive.open("rb") if archive else urllib.request.urlopen(MESA_URL, timeout=120)
    # Use the same verified bytes for extraction even if the cache changes.
    with source:
        data = source.read(MESA_BYTES + 1)
    if len(data) != MESA_BYTES or hashlib.sha256(data).hexdigest() != MESA_SHA256:
        raise ValueError("Mesa 26.2.5 archive size or SHA256 mismatch")
    (work / "mesa.tar.xz").write_bytes(data)


def build(source, output, archive):
    if not source.is_dir():
        raise ValueError("--source must identify a powervr_sgx Git checkout")
    if output.is_relative_to(source):
        raise ValueError("Choose an output directory outside the source checkout")
    output.mkdir(parents=True, exist_ok=False)
    report = {"status": "failed", "source_commit": SOURCE_COMMIT, "mesa_sha256": MESA_SHA256,
              "profile": 10131, "core_rev": hex(CORE_REV), "hardware_executed": False, "checks": []}
    try:
        with tempfile.TemporaryDirectory(prefix="sgx545-ukernel-") as directory, \
                (output / "build.log").open("w") as log:
            work = Path(directory)
            # Ignore all inherited experimental firmware build switches. Keep
            # assertions active in the assembly and emulator checks.
            env = {k: v for k, v in os.environ.items()
                   if not k.startswith(("UK_", "SGX_", "PYTHON"))}
            env.update(PYTHON=sys.executable, PYTHONDONTWRITEBYTECODE="1",
                       SGX_CORE="sgx545", SGX_ASM=str(work / "isa/sgx-asm"),
                       UK_BUILD_ID=BUILD_ID, UK_FEATURES="2", LC_ALL="C")

            def run(step, *args):
                print("Running", step, flush=True)
                print("==", step, file=log, flush=True)
                subprocess.run(args, cwd=work, env=env, stdout=log, stderr=subprocess.STDOUT,
                               check=True)
                report["checks"].append(step)

            run("Mako dependency", sys.executable, "-c", "import mako")
            run("pinned source", "git", "--no-replace-objects", "-C", source, "archive",
                "--format=tar", "--output=" + str(work / "source.tar"), SOURCE_COMMIT,
                "ukernel", "mesa/src/sgx/isa", "mesa/tests/isa-standalone", "mesa/patches",
                "tools/ukernel", "tools/isa/asm.py", "drm/tools", "drm/powervr_sgx")
            run("source extraction", "tar", "-xf", "source.tar")
            mesa_source(archive, work)
            run("Mesa extraction", "tar", "-xf", "mesa.tar.xz")
            run("ISA tools", "bash", "mesa/tests/isa-standalone/standalone.sh",
                work / "mesa-26.2.5", work / "isa")
            vectors = sorted((work / "mesa/src/sgx/isa/tests").glob("*.txt"))
            if not vectors:
                raise ValueError("Missing assembler test vectors")
            run("ISA vectors", work / "isa/sgx_isa_test", *vectors)
            run("serial image golden hash", sys.executable, "ukernel/golden/check.py")
            # test_emu rebuilds the exact raw binary and manifest used below.
            run("USSE emulator", sys.executable, "ukernel/test_emu.py")
            raw = work / "ukernel/sgx545_ukernel.bin"
            manifest = raw.with_suffix(".json")
            meta = json.loads(manifest.read_text())
            if (meta["core"], meta["version"], meta["features"], meta["assembler"]) != (
                    "sgx545", "1.0", 2, "sgx-asm"):
                raise ValueError("Unexpected core, interface, feature mask or assembler")
            wrapped = work / "wrapped.bin"
            run("wrapper selftest", sys.executable, "drm/tools/mkukfw.py", "--selftest")
            run("Cedarview header", sys.executable, "drm/tools/mkukfw.py", raw, "-o", wrapped,
                "--manifest", manifest, "--core-rev", hex(CORE_REV), "--build-id", BUILD_ID)
            run("firmware CRC and tables", sys.executable, "drm/tools/mkukfw.py", "--check", wrapped)
            run("DRM feature compatibility", sys.executable, "drm/tools/ukfw_features_pin.py",
                "--image", wrapped)
            if hashlib.sha256(wrapped.read_bytes()).hexdigest() != IMAGE_SHA256:
                raise ValueError("Cedarview firmware differs from the verified image")
            destination = output / "lib/firmware" / FIRMWARE
            destination.parent.mkdir(parents=True)
            shutil.copyfile(work / "ukernel/LICENSE", output / "LICENSE.ukernel")
            shutil.copyfile(manifest, output / "manifest.json")
            shutil.copyfile(wrapped, destination)
            report.update(firmware=str(destination.relative_to(output)), sha256=IMAGE_SHA256,
                          bytes=wrapped.stat().st_size, build_id=BUILD_ID,
                          raw_sha256=hashlib.sha256(raw.read_bytes()).hexdigest())
        report["status"] = "passed"
    finally:
        (output / "build-report.json").write_text(json.dumps(report, indent=2) + "\n")
    print("Cedarview firmware passed offline checks", destination)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True, help="powervr_sgx Git checkout")
    parser.add_argument("--output", type=Path, required=True, help="new directory outside the checkout")
    parser.add_argument("--mesa-archive", type=Path, help="local Mesa 26.2.5 .tar.xz instead of a download")
    args = parser.parse_args()
    try:
        if args.output.is_symlink():
            raise ValueError("Output cannot be a symbolic link")
        build(args.source.resolve(), args.output.resolve(), args.mesa_archive)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
