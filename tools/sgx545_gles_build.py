#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Cross-link a private Intel GLES2 client. Never load the resulting libraries."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from sgx545_initializer_build import PACKAGES, ROOT, obtain, run
from sgx545_legacy_audit import parse_dynamic

INTEL = ("libEGL", "libIMGegl", "libGLESv2", "libglslcompiler", "libusc", "libsrv_um",
         "libpvr2d", "libpvrPVR2D_BLITWSEGL", "libpvrPVR2D_FRONTWSEGL",
         "libpvrPVR2D_FLIPWSEGL", "libpvrPVR2D_LINUXFBWSEGL")
RUNTIME = ("ld-2.15.so", "libc.so.6", "libm.so.6", "libpthread.so.0", "librt.so.1", "libdl.so.2")


def inspect(path, names):
    with path.open("rb") as stream:
        header = stream.read(20)
    if header[:6] != b"\x7fELF\x01\x01" or header[18:20] != b"\x03\0":
        raise ValueError(f"{path} must be i386 ELF")
    needed, _ = parse_dynamic(subprocess.check_output(["readelf", "-d", path], text=True))
    missing = set(needed) - names
    if missing:
        raise ValueError(f"{path} has unresolved dependencies {sorted(missing)}")
    return needed


def build(dest, cache, cc, include, offline):
    if dest.exists() or dest.is_symlink():
        raise ValueError("Choose a new private output directory")
    for item in ("EGL/egl.h", "GLES2/gl2.h", "KHR/khrplatform.h"):
        if not (include / item).is_file():
            raise ValueError(f"Missing {include / item} (Debian libegl-dev libgles-dev libgl-dev)")
    cache.mkdir(mode=0o700, parents=True, exist_ok=True)
    packages = [obtain(cache, meta, offline) for meta in PACKAGES]
    dest.mkdir(mode=0o700, parents=True)
    lib = dest / "lib"
    client = dest / "sgx545-gles"
    tools = ROOT / "tools"
    with tempfile.TemporaryDirectory(dir=dest) as tmp:
        sysroot = Path(tmp)
        for package in packages:
            run(["dpkg-deb", "--extract", str(package), tmp])
        run(["bash", tools / "sgx545_render_transport_build.sh", str(lib)])
        for name in RUNTIME:
            shutil.copyfile(sysroot / "lib/i386-linux-gnu" / name, lib / name)
        (lib / "ld-2.15.so").chmod(0o700)
        (lib / "ld-linux.so.2").symlink_to("ld-2.15.so")
        for stem in INTEL:
            source = sysroot / "usr/lib/intel-cdv" / (stem + ".so.1.7.862890")
            shutil.copyfile(source, lib / (stem + ".so"))
        (lib / "libEGL.so.1").symlink_to("libEGL.so")
        (lib / "libGLESv2.so.2").symlink_to("libGLESv2.so")
        shutil.copyfile(sysroot / "usr/share/doc/cedarview-graphics-drivers/copyright",
                        dest / "INTEL-LICENSE.txt")
        headers = sysroot / "usr/include"
        run([cc, "-m32", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
             "-DEGL_NO_PLATFORM_SPECIFIC_TYPES", "-fno-pie", "-no-pie", "-nostdlib",
             "-isystem", headers / "i386-linux-gnu", "-isystem", headers,
             "-isystem", include, "-idirafter", "/usr/include/x86_64-linux-gnu",
             tools / "sgx545_initializer_start.S", tools / "sgx545_gles_main.c",
             tools / "sgx545_gles.c", "-L" + str(lib), "-Wl,-rpath-link," + str(lib),
             "-Wl,-z,now,-z,relro,-z,noexecstack", "-Wl,--no-as-needed",
             "-l:libdrm.so.2", "-l:libEGL.so", "-l:libGLESv2.so", "-l:libc.so.6",
             "-Wl,--dynamic-linker,/lib/ld-linux.so.2", "-o", client])
    names = {path.name for path in lib.iterdir()}
    artifacts = {}
    for path in [client, *sorted(lib.iterdir())]:
        artifacts[str(path.relative_to(dest))] = {
            "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
            "needed": inspect(path, names),
        }
    report = {"packages": PACKAGES, "artifacts": artifacts, "hardware_executed": False,
              "scope": "ELF32 build and DT_NEEDED closure only. EGL selects WSEGL dynamically."}
    (dest / "gles.json").write_text(json.dumps(report, indent=2) + "\n")
    print("Private i386 GLES2 client linked, no Intel code executed:", client)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--include", type=Path, default=Path("/usr/include"))
    parser.add_argument("--cache", type=Path, default=Path.home() / ".cache/gma3600/initializer-packages")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--offline", action="store_true")
    args = parser.parse_args()
    try:
        build(args.output.absolute(), args.cache.absolute(), args.cc, args.include.absolute(), args.offline)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, str(error) + "\n")


if __name__ == "__main__":
    main()
