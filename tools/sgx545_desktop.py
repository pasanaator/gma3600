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
import tempfile
import time

from sgx545_desktop_verify import find_game, mesa_environment, validate_glx, verify, verify_gles
from sgx545_desktop_load import warn_kernel
from sgx545_open_build import build as modules, kernel_build_dir
from sgx545_open_firmware import SOURCE_COMMIT, build as firmware
from sgx545_mesa import stage as mesa

TOOLS = Path(__file__).resolve().parent
CACHE = Path.home() / ".cache/gma3600"


def build_perfmicro(source, out):
    # Use the same committed objects as the render driver, including offline.
    bench = out / "sgx_perfmicro.c"
    bench.write_bytes(subprocess.check_output([
        "git", "--no-replace-objects", "-C", source, "show",
        SOURCE_COMMIT + ":mesa/tests/perf/sgx_perfmicro.c"],
        env=dict(os.environ, GIT_NO_LAZY_FETCH="1")))
    patch = TOOLS.parent / "experimental/sgx545/open/sgx_perfmicro.patch"
    subprocess.run(["patch", "--batch", "--fuzz=0", "-p1", "-d", out, "-i", patch], check=True)
    subprocess.run(["cc", "-m64", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-D_POSIX_C_SOURCE=200809L", "-DEGL_NO_PLATFORM_SPECIFIC_TYPES",
                    bench, "-l:libEGL.so.1", "-l:libGLESv2.so.2", "-o", out / "sgx-perfmicro"],
                   check=True)


def build_gles(out):
    subprocess.run(["cc", "-m64", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-DEGL_NO_PLATFORM_SPECIFIC_TYPES", TOOLS / "sgx545_gles.c",
                    TOOLS / "sgx545_desktop_gles.c", "-l:libEGL.so.1", "-l:libGLESv2.so.2",
                    "-o", out / "desktop-gles"], check=True)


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
    build_gles(out)
    build_perfmicro(source, out)
    firmware(source, out / "firmware", args.mesa_archive)
    mesa(out / "mesa", args.cache.resolve(), args.offline, True)
    print("Private desktop build prepared in", out)


def session_environment(root):
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("LIBGL_", "MESA_", "GALLIUM_", "DRI_", "LD_", "SGX_",
                                "GBM_", "__GLX_", "__EGL_", "EGL_", "GLX_", "SGX545_"))}
    env.update(mesa_environment(root / "mesa"))
    env.update(XDG_SESSION_TYPE="x11", SGX545_BUILD=str(root))
    env.pop("LC_ALL", None)
    return env


def display_card(render):
    # The render node belongs to the auxiliary child, the KMS card to its
    # PCI parent. Minor numbers can shift after the firmware console exits.
    pci = render.resolve(strict=True).parents[2]
    cards = [path.name for path in (pci / "drm").glob("card*")
             if re.fullmatch(r"card[0-9]+", path.name)]
    if pci.name != "0000:00:02.0" or len(cards) != 1:
        raise ValueError("Cannot identify the GMA3600 KMS card for this render node")
    return Path("/dev/dri") / cards[0]


def drm_nodes(auxiliary=Path("/sys/bus/auxiliary/devices")):
    devices = list(auxiliary.glob("gma3600.sgx_open.*/drm/renderD*"))
    if len(devices) != 1 or not re.fullmatch("renderD[0-9]+", devices[0].name):
        raise ValueError("Expected one SGX render node")
    card = display_card(devices[0])
    node = Path("/dev/dri") / devices[0].name
    for path in (card, node):
        if not path.is_char_device() or path.is_symlink():
            raise ValueError(f"Missing DRM device {path}")
    return card, node


def xorg_options(root, card):
    """Select the PCI display exclusively, even when SGX exposes a second card."""
    if not re.fullmatch(r"/dev/dri/card[0-9]+", str(card)):
        raise ValueError("Invalid KMS card path")
    directory = Path(tempfile.mkdtemp(dir=root, prefix="xorg-"))
    config = directory / "xorg.conf"
    fragments = directory / "xorg.conf.d"
    fragments.mkdir()
    # Xorg still reads /usr/share/X11/xorg.conf.d for system input drivers.
    # Supply both local paths so installed ShadowFB profiles cannot take over.
    (fragments / "20-gma3600.conf").write_text(f'''Section "Device"
    Identifier "GMA3600 KMS"
    Driver "modesetting"
    BusID "PCI:0:2:0"
    Option "kmsdev" "{card}"
    Option "AccelMethod" "glamor"
    Option "SWcursor" "true"
    Option "PageFlip" "false"
EndSection
''')
    config.write_text('''Section "ServerFlags"
    Option "AutoAddGPU" "false"
    Option "AutoBindGPU" "false"
EndSection

Section "Screen"
    Identifier "GMA3600 Screen"
    Device "GMA3600 KMS"
    DefaultDepth 24
EndSection

Section "ServerLayout"
    Identifier "SGX545 Desktop"
    Screen 0 "GMA3600 Screen"
EndSection
''')
    log = directory / "Xorg.log"
    print(f"Xorg display {card} (PCI:0:2:0). Log: {log}", flush=True)
    return ["-config", str(config), "-configdir", str(fragments), "-logfile", str(log)]


def start(root, automatic=False, *, fast=False, diagnostics=False):
    if os.geteuid() == 0 or os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"):
        raise ValueError("Start as your normal user from a local text console")
    if not os.isatty(0) or not (vt := re.fullmatch(r"/dev/tty([1-9][0-9]*)", os.ttyname(0))):
        raise ValueError("Xorg requires a local virtual terminal")
    if not automatic:
        warn_kernel(os.uname().release)
    for name in ("startx", "dbus-run-session", "glxinfo", "xfce4-session", "xauth"):
        if not shutil.which(name):
            raise ValueError("Missing " + name)
    card, render = drm_nodes()
    if not os.access(render, os.R_OK | os.W_OK):
        raise ValueError("No accessible SGX render node. Check the module log and render group")
    env = session_environment(root)
    server = "/usr/lib/xorg/Xorg"
    if not os.access(server, os.X_OK) or os.stat(server).st_mode & 0o6000:
        raise ValueError("Expected Debian's unprivileged Xorg executable")
    options = ["--automatic"] if automatic else []
    if fast:
        # Xorg's glamor contexts need less queue depth. session_environment
        # removes this override in the X client before launching any games.
        env["SGX_SLOTS"] = "3"
        options.append("--fast")
    if diagnostics:
        options.append("--diagnostics")
    os.execvpe("startx", ["startx", "/usr/bin/python3", "-B", str(TOOLS / "sgx545_desktop.py"),
                          "session", str(root), *options, "--", server, ":0", "vt" + vt[1],
                          "-keeptty", "-nolisten", "tcp", *xorg_options(root, card)], env)


def session(root, automatic=False, *, fast=False, diagnostics=False):
    if os.geteuid() == 0 or not os.environ.get("DISPLAY"):
        raise ValueError("The X11 session must run as your desktop user")
    env = session_environment(root)
    info = subprocess.check_output(["glxinfo"], env=dict(env, LC_ALL="C"), text=True, timeout=60)
    (root / "glxinfo.txt").write_text(info)
    gl = validate_glx(info)
    print("Direct GLX:", gl["renderer"], gl["version"], flush=True)
    if fast:
        # Start xfwm4 without redirecting each window through the compositor.
        # Mesa interval zero by default, still allowing applications to set it.
        env["PATH"] = str(TOOLS / "sgx545-xfce") + os.pathsep + env["PATH"]
        # A saved xfwm4 restart command can bypass the wrapper or persist
        # --compositor=off. Keep the test's session cache separate across boots.
        env["XDG_CACHE_HOME"] = str(CACHE / "fast-desktop")
        env["vblank_mode"] = "1"
        env["SGX545_FAST"] = "1"
    if diagnostics:
        env["SGX545_DIAGNOSTICS"] = "1"
    client = ["/usr/bin/python3", "-B", str(TOOLS / "sgx545_autotest.py"), str(root)] if automatic else ["xfce4-session"]
    os.execvpe("dbus-run-session", ["dbus-run-session", "--", *client], env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    b = sub.add_parser("build")
    b.add_argument("output", type=Path)
    b.add_argument("--source", type=Path, default=CACHE / "powervr_sgx")
    b.add_argument("--cache", type=Path, default=CACHE / "mesa-0.2.4")
    b.add_argument("--kdir", type=Path, default=kernel_build_dir())
    b.add_argument("--mesa-archive", type=Path)
    b.add_argument("--offline", action="store_true")
    b.add_argument("--jobs", type=int, default=2)
    sub.add_parser("start").add_argument("output", type=Path)
    client = sub.add_parser("session", help="internal startx client")
    client.add_argument("output", type=Path)
    client.add_argument("--automatic", action="store_true")
    client.add_argument("--fast", action="store_true")
    client.add_argument("--diagnostics", action="store_true")
    v = sub.add_parser("verify")
    v.add_argument("pid", nargs="?", type=int, help="optional Minecraft Java PID")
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
            session(root, args.automatic, fast=args.fast, diagnostics=args.diagnostics)
        else:
            report = root / ("game-" + str(time.time_ns()))
            pid = find_game() if args.pid is None else args.pid
            print("Sampling Java PID", pid, "for 10 seconds. Return to the game now.", flush=True)
            data = verify(root / "mesa", pid, report, 10)
            print(data["renderer"], data["completed_renders"], "completed render jobs in 10 s")
            print("Full GLX and game activity report:", report, flush=True)
            frames = verify_gles(root, report)
            print("GLES2 verified", len(frames), "textured draws with readback and SGX completions")
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        parser.exit(1, f"SGX545 desktop stopped ({error})\n")


if __name__ == "__main__":
    main()
