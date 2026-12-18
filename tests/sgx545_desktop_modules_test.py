#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check the desktop load plan against Debian's actual modules without loading any.

Developer-only, with Debian kmod on PATH. Supply the output of the desktop
build, its headers directory and the deb from the following command.

    apt download linux-image-6.12.117+deb13-amd64=6.12.117-1
    python3 tests/sgx545_desktop_modules_test.py BUILD KDIR linux-image-*.deb

For another release pass --image-sha256 with the package digest from the
signed Debian index and use the matching headers and desktop build.
"""
import argparse
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from sgx545_desktop_load import PREREQUISITES, stage_files, warn_kernel

IMAGE_SHA256 = "ca712d36790184f6ac125ce2b20ea4e2202ae6bb7817b7de268f1f0115ccda73"


def check(build, kdir, image, root, image_sha256=IMAGE_SHA256):
    release = (kdir / "include/config/kernel.release").read_text().strip()
    if not release or release in (".", "..") or "/" in release:
        raise ValueError("Invalid kernel release")
    warn_kernel(release)
    with image.open("rb") as package:
        if hashlib.file_digest(package, "sha256").hexdigest() != image_sha256:
            raise ValueError("Kernel image does not match the expected SHA-256 digest")
        package.seek(0)
        subprocess.run(["dpkg-deb", "-x", "-", root], stdin=package, check=True)
    (root / "lib").symlink_to("usr/lib")
    modules = root / "lib/modules" / release
    if not modules.is_dir():
        raise ValueError(f"Kernel image does not contain modules for {release}")
    extra = modules / "extra"
    extra.mkdir()
    stage_files(build, extra, release)
    # stage_files also verifies the private firmware, outside the installed
    # search paths. depmod ignores files other than kernel modules.
    result = subprocess.run(["depmod", "-b", root, "-e", "-E", kdir / "Module.symvers",
                             release], capture_output=True, text=True, check=True)
    if result.stderr:
        raise ValueError(result.stderr)
    config = root / "empty-config"
    config.mkdir()

    def dependencies(name):
        lines = subprocess.check_output(["modprobe", "--show-depends", "-C", config,
                                         "-d", root, "-S", release, name], text=True)
        files = set()
        for line in lines.splitlines():
            if line.startswith("builtin "):
                continue
            if not line.startswith("insmod "):
                raise ValueError(f"Unexpected kmod instruction {line!r}")
            path = Path(line.removeprefix("insmod ").strip()).resolve(strict=True)
            files.add(path.relative_to(modules.resolve()))
        return files

    helpers = set()
    for name in PREREQUISITES:
        helpers.update(dependencies(name))
    if not helpers or any(path.parts[0] != "kernel" for path in helpers):
        raise ValueError("Expected only Debian modules during dependency loading")
    for name in ("gma3600", "powervr_sgx"):
        required = dependencies(name)
        required.remove(Path("extra") / (name + ".ko"))
        if required - helpers:
            raise ValueError(f"Missing prerequisites for {name}: {required - helpers}")
        print(f"{name} resolved with {len(required)} Debian module dependencies")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("kdir", type=Path)
    parser.add_argument("image", type=Path)
    parser.add_argument("--image-sha256", default=IMAGE_SHA256,
                        help="Expected Debian image package SHA-256 (defaults to 6.12.117-1 amd64)")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        check(args.build, args.kdir, args.image, Path(directory), args.image_sha256)
