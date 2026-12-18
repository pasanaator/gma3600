#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a separate GMA3600 KMS parent and open SGX545 DRM render child."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from sgx545_desktop_load import warn_kernel
from sgx545_open_firmware import SOURCE_COMMIT

ROOT = Path(__file__).resolve().parents[1]
UPSTREAM = "https://github.com/The1TrueJoe/powervr_sgx.git"
PATCHES = ROOT / "experimental/sgx545/open/patches"


def kernel_build_dir():
    return Path("/lib/modules") / os.uname().release / "build"


def prepare(source, out, run, offline=False):
    if not source.exists():
        if offline:
            raise ValueError("Missing offline source")
        run(["git", "init", "-q", source])
    check = subprocess.run(["git", "--no-replace-objects", "-C", source, "cat-file", "-e",
                            SOURCE_COMMIT + "^{commit}"], stderr=subprocess.DEVNULL,
                           env=dict(os.environ, GIT_NO_LAZY_FETCH="1"))
    if check.returncode:
        if offline:
            raise ValueError("Missing pinned source commit in offline cache")
        run(["git", "-C", source, "fetch", "--depth=1", UPSTREAM, SOURCE_COMMIT])
    with tempfile.TemporaryDirectory(dir=out) as directory:
        work = Path(directory)
        # Use committed objects directly. Local edits and generated objects in
        # the source tree must not enter the module or its interface header.
        run(["git", "--no-replace-objects", "-C", source, "archive", "--format=tar",
             "--output=" + str(work / "src.tar"), SOURCE_COMMIT, "drm/powervr_sgx",
             "docs/uapi", "drm/gma500", "LICENSE", "LICENSES"])
        run(["tar", "-xf", work / "src.tar", "-C", work])
        shutil.copytree(work / "drm/powervr_sgx", out / "render")
        shutil.copytree(work / "LICENSES", out / "LICENSES")
        shutil.copyfile(work / "LICENSE", out / "LICENSE")
        patch, = (work / "drm/gma500").glob("0001-*.patch")
        data = patch.read_bytes()
        header = data[data.index(b"diff --git a/include/drm/gma500_sgx.h "):]
        run(["patch", "--batch", "--fuzz=0", "-p1", "-d", out / "render"], input=header)
    for patch in sorted(PATCHES.glob("*.patch")):
        run(["patch", "--batch", "--fuzz=0", "-p1", "-d", out / "render", "-i", patch])
    parent = ROOT / "kernel/gma3600"
    host = out / "host"
    (host / "include/drm").mkdir(parents=True)
    for path in parent.iterdir():
        if path.name == "Makefile" or path.suffix in (".c", ".h") and not path.name.endswith(".mod.c"):
            shutil.copyfile(path, host / path.name)
    shutil.copyfile(out / "render/include/drm/gma500_sgx.h", host / "include/drm/gma500_sgx.h")


def build(source, kdir, out, jobs, offline=False):
    release = (kdir / "include/config/kernel.release").read_text().strip()
    if not release or any(c.isspace() for c in release):
        raise ValueError(f"Invalid kernel release in {kdir}")
    warn_kernel(release)
    config = (kdir / ".config").read_text().splitlines()
    for feature in ("X86_64", "AUXILIARY_BUS", "DRM", "DRM_SCHED", "DRM_GPUVM",
                    "DRM_EXEC", "DRM_GEM_SHMEM_HELPER"):
        if not any(f"CONFIG_{feature}={state}" in config for state in ("m", "y")):
            raise ValueError(f"Headers lack CONFIG_{feature}")
    if jobs <= 0 or out.is_relative_to(source) or source.is_relative_to(out):
        raise ValueError("Use separate output/source directories and a positive job count")
    out.mkdir(mode=0o700, parents=True)
    result = {"status": "failed", "kernel": release, "profile": 10131, "core_rev": "0001000d",
              "source": UPSTREAM, "commit": SOURCE_COMMIT, "hardware_executed": False, "modules": {}}
    try:
        with (out / "build.log").open("w") as log:
            def run(args, **kwargs):
                print("+", *args, file=log, flush=True)
                subprocess.run(args, stdout=log, stderr=subprocess.STDOUT, check=True, **kwargs)

            prepare(source, out, run, offline)
            targets = (("host", "gma3600", ["SGX_HOST=1", "SGX_OPEN_HOST=1"], b"parm=sgx_open:"),
                       ("render", "powervr_sgx", ["CONFIG_DRM_POWERVR_SGX=m",
                         "CONFIG_DRM_POWERVR_SGX_GMA500=y", "KCFLAGS=-DCONFIG_DRM_POWERVR_SGX_GMA500=1"],
                        b"alias=auxiliary:gma3600.sgx_open"))
            for folder, name, flags, marker in targets:
                print("Building", name, flush=True)
                run(["make", "-C", kdir, "M=" + str(out / folder), *flags, "-j", str(jobs), "modules"])
                module = out / folder / (name + ".ko")
                data = module.read_bytes()
                if (b"vermagic=" + release.encode() + b" " not in data or marker not in data
                        or data[18:20] != b"\x3e\x00"):
                    raise ValueError(f"Unexpected architecture, kernel or interface in {module.name}")
                result["modules"][name] = hashlib.sha256(data).hexdigest()
        result["status"] = "passed"
    finally:
        (out / "build-report.json").write_text(json.dumps(result, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=Path.home() / ".cache/gma3600/powervr_sgx")
    parser.add_argument("--kdir", type=Path, default=kernel_build_dir())
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    args = parser.parse_args()
    try:
        build(args.source.resolve(), args.kdir.resolve(), args.output.resolve(), args.jobs)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{error}\nCheck {args.output}/build.log if created\n")
    print("GMA3600 and open SGX545 modules built without loading:", args.output)


if __name__ == "__main__":
    main()
