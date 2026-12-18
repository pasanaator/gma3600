#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Install missing Debian packages and run the complete single-boot desktop test."""
import argparse
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import tempfile

import sgx545_desktop as desktop
import sgx545_desktop_load as loader

BOOT = "module_blacklist=gma500_gfx modprobe.blacklist=gma3600 systemd.unit=multi-user.target"
PACKAGES = """
build-essential patch git binutils ca-certificates xz-utils
python3 python3-mako sqv kmod udev libpam-systemd acl xinit xauth xserver-xorg-core
xserver-xorg-input-libinput xfce4-session xfwm4 xfce4-panel xfdesktop4 xfce4-settings thunar
xfce4-terminal dbus-x11 mesa-utils libgl1 libglx0 libegl1 libgles2 libegl-dev libgles-dev
libgl-dev libllvm19 libelf1t64 libdrm2 libglvnd0 libx11-6 libx11-xcb1 libxcb1 libxcb-dri3-0
libxcb-present0 libxcb-sync1 libxcb-xfixes0 libxcb-randr0 libxshmfence1 libxxf86vm1
libwayland-client0 libwayland-server0 libexpat1 zlib1g libzstd1
""".split()


def missing_packages():
    packages = PACKAGES.copy()
    # Locally built kernels may provide a prepared tree without a Debian package.
    if not (desktop.kernel_build_dir() / "include/config/kernel.release").is_file():
        packages.append(f"linux-headers-{os.uname().release}")
    # dpkg-query exits 1 when even one requested package is absent.
    query = subprocess.run(["dpkg-query", "-W", "-f=${Package} ${Architecture} ${db:Status-Status}\\n",
                            *packages], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if query.returncode not in (0, 1):
        raise ValueError(query.stderr.strip())
    # A known but uninstalled package can have an empty Architecture field.
    installed = {line.split()[0] for line in query.stdout.splitlines()
                 if line.endswith((" amd64 installed", " all installed"))}
    return [pkg for pkg in packages if pkg not in installed]


def install():
    missing = missing_packages()
    if missing:
        print("Installing missing Debian dependencies:", " ".join(missing), flush=True)
        subprocess.run(["sudo", "apt-get", "update"], check=True)
        subprocess.run(["sudo", "apt-get", "install", "--no-install-recommends",
                        "--no-remove", "-y", *missing], check=True)


def check_console():
    if os.geteuid() == 0:
        raise ValueError("Run ./sgx545 as your desktop user. It calls sudo where needed.")
    system = platform.freedesktop_os_release()
    if system.get("ID") != "debian" or system.get("VERSION_ID") != "13":
        raise ValueError("This installer targets Debian 13 amd64")
    if (os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY") or
            not os.isatty(0) or not re.fullmatch(r"/dev/tty[1-9][0-9]*", os.ttyname(0))):
        raise ValueError("Use the local text console after the one-time GRUB edit")
    if not shutil.which("sudo"):
        raise ValueError("Your desktop account needs sudo for package and module loading")
    loader.preflight(Path("/sys"), os.uname().release, os.uname().machine)
    # Do this before installing packages or compiling anything.
    lock = Path("/sys/kernel/security/lockdown")
    if lock.is_file() and re.search(r"\[(integrity|confidentiality)\]", lock.read_text()):
        raise ValueError("Kernel lockdown requires signed modules. This build is unsigned.")
    for path in (desktop.TOOLS, Path.home()):
        if any(c.isspace() or c in ":*?[]" for c in str(path)):
            raise ValueError("Use home and checkout paths without spaces, colons or shell wildcards")


def launch(root, *, fast=True, diagnostics=False):
    subprocess.run(["sudo", "/usr/bin/python3", "-I", desktop.TOOLS / "sgx545_desktop_load.py",
                    root, *(["--fast"] if fast else [])], check=True)
    # On a fresh console the login's group list predates the install. Grant
    # access only to the new SGX render node for the life of that device.
    _, render = desktop.drm_nodes()
    if not os.access(render, os.R_OK | os.W_OK):
        subprocess.run(["sudo", "/usr/bin/setfacl", "-m", f"u:{os.getuid()}:rw", render],
                       check=True)
    desktop.start(root, automatic=True, fast=fast, diagnostics=diagnostics)


def main():
    parser = argparse.ArgumentParser(prog="./sgx545", description=__doc__, epilog=f"One-boot GRUB options: {BOOT}")
    parser.add_argument("--jobs", type=int, choices=range(1, 5), default=2)
    parser.add_argument("--compat", action="store_true",
                        help="Use normal Xfce compositing, queue depth and CPU wake latency")
    parser.add_argument("--diagnostics", action="store_true",
                        help="Enable extra Mesa logging to trace Java OpenGL error 1280")
    args = parser.parse_args()
    try:
        check_console()
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\nBoot without nomodeset, adding once in GRUB:\n"
                       f"{BOOT}\nNo changes made. See docs/SGX545-DESKTOP.md\n")
    try:
        install()
        runs = Path.home() / "sgx545-desktop"
        runs.mkdir(mode=0o700, exist_ok=True)
        run = Path(tempfile.mkdtemp(dir=runs, prefix="run-"))
        root = run / "build"
        print("Private build and results directory:", run, flush=True)
        subprocess.run(["/usr/bin/python3", "-B", desktop.TOOLS / "sgx545_desktop.py", "build",
                        root, "--jobs", str(args.jobs)], check=True)
        desktop.mesa_environment(root / "mesa")
        launch(root, fast=not args.compat, diagnostics=args.diagnostics)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.exit(1, f"SGX545 setup stopped ({error}). If loading began, reboot normally.\n")


if __name__ == "__main__":
    main()
