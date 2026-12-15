#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Build a private SGX545 desktop stack, or start a single local Xorg session."""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

from sgx545_desktop_verify import mesa_environment, validate_glx, verify
from sgx545_open_build import KERNEL, build as modules
from sgx545_open_firmware import build as firmware
from sgx545_mesa import stage as mesa

TOOLS = Path(__file__).resolve().parent
CACHE = Path.home() / ".cache/gma3600"


def build(args):
    out = args.output.resolve()
    if any(c.isspace() or c == ":" for c in str(out)):
        raise ValueError("Choose a private output path without spaces or colons")
    source = args.source.resolve()
    if args.offline and (not source.exists() or not args.mesa_archive):
        raise ValueError("Offline build requires a local source and Mesa archive")
    if args.jobs < 1:
        raise ValueError("Expected a positive job count")
    for cmd in ("cc", "git", "patch", "tar", "make", "sqv", "dpkg-deb", "nm", "ldd"):
        if not shutil.which(cmd):
            raise ValueError("Missing " + cmd)
    subprocess.run([sys.executable, "-c", "import mako"], check=True)
    modules(source, args.kdir.resolve(), out, args.jobs, args.offline)
    firmware(source, out / "firmware", args.mesa_archive)
    mesa(out / "mesa", args.cache.resolve(), args.offline, True)
    print("Private desktop build prepared in", out)


def session_environment(root):
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("LIBGL_", "MESA_", "GALLIUM_", "DRI_", "LD_", "SGX_",
                                "GBM_", "__GLX_", "__EGL_", "EGL_", "GLX_"))}
    env.update(mesa_environment(root / "mesa"))
    env.update(XDG_SESSION_TYPE="x11", SGX545_BUILD=str(root))
    env.pop("LC_ALL", None)
    return env


def start(root):
    if os.geteuid() == 0 or os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"):
        raise ValueError("Start as your normal user from a local text console")
    if not os.isatty(0) or not (vt := re.fullmatch(r"/dev/tty([1-9][0-9]*)", os.ttyname(0))):
        raise ValueError("Xorg requires a local virtual terminal")
    if os.uname().release != KERNEL:
        raise ValueError("Wrong kernel")
    for name in ("startx", "dbus-run-session", "glxinfo", "xfce4-session", "xauth"):
        if not shutil.which(name):
            raise ValueError("Missing " + name)
    devices = list(Path("/sys/bus/auxiliary/devices").glob("gma3600.sgx_open.*/drm/renderD*"))
    if len(devices) != 1 or not os.access(Path("/dev/dri") / devices[0].name, os.R_OK | os.W_OK):
        raise ValueError("No accessible SGX render node. Check the module log and render group")
    env = session_environment(root)
    server = "/usr/lib/xorg/Xorg"
    if not os.access(server, os.X_OK) or os.stat(server).st_mode & 0o6000:
        raise ValueError("Expected Debian's unprivileged Xorg executable")
    os.execvpe("startx", ["startx", "/usr/bin/python3", "-B", str(TOOLS / "sgx545_desktop.py"),
                          "session", str(root), "--", server, ":0", "vt" + vt[1],
                          "-keeptty", "-nolisten", "tcp"], env)


def session(root):
    if os.geteuid() == 0 or not os.environ.get("DISPLAY"):
        raise ValueError("The X11 session must run as your desktop user")
    env = session_environment(root)
    info = subprocess.check_output(["glxinfo"], env=dict(env, LC_ALL="C"), text=True, timeout=60)
    (root / "glxinfo.txt").write_text(info)
    gl = validate_glx(info)
    print("Direct GLX:", gl["renderer"], gl["version"], flush=True)
    os.execvpe("dbus-run-session", ["dbus-run-session", "--", "xfce4-session"], env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    b = sub.add_parser("build")
    b.add_argument("output", type=Path)
    b.add_argument("--source", type=Path, default=CACHE / "powervr_sgx")
    b.add_argument("--cache", type=Path, default=CACHE / "mesa-0.2.4")
    b.add_argument("--kdir", type=Path, default=Path("/lib/modules") / KERNEL / "build")
    b.add_argument("--mesa-archive", type=Path)
    b.add_argument("--offline", action="store_true")
    b.add_argument("--jobs", type=int, default=2)
    sub.add_parser("start").add_argument("output", type=Path)
    sub.add_parser("session", help="internal startx client").add_argument("output", type=Path)
    v = sub.add_parser("verify")
    v.add_argument("pid", type=int, help="Minecraft Java PID")
    v.add_argument("--output", type=Path, default=os.environ.get("SGX545_BUILD"))
    args = parser.parse_args()
    try:
        if not args.output:
            raise ValueError("Specify --output BUILD or use the SGX545 desktop terminal")
        root = args.output.resolve()
        if args.action == "build":
            build(args)
        elif args.action == "start":
            start(root)
        elif args.action == "session":
            session(root)
        else:
            report = root / ("game-" + str(time.time_ns()))
            data = verify(root / "mesa", args.pid, report, 10)
            print(data["renderer"], data["completed_renders"], "completed render jobs in 10 s")
            print("Full GLX and game activity report:", report)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.exit(1, f"SGX545 desktop stopped ({error})\n")


if __name__ == "__main__":
    main()
