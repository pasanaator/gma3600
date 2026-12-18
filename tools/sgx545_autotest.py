#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the private desktop and sample SGX activity until logout."""
from contextlib import redirect_stdout
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import time

from sgx545_desktop_verify import (GameCountError, activity, find_game, identity, mesa_environment,
                                   snapshot, validate_glx, verify_gles)

INTERVAL = 10
FILES = ("glxinfo.txt", "glxinfo-B.txt", "gles2.log", "gles2.json", "report.json", "status.txt")


def bundle(directory):
    # Publish only known test outputs. Never include JVM arguments, the
    # environment, game files, screenshots, or arbitrary launcher logs.
    dest = directory.parent / "sgx545-results.tar.gz"
    tmp = directory / "archive.tmp"
    with tarfile.open(tmp, "w:gz") as archive:
        for name in FILES:
            path = directory / name
            if path.is_file() and not path.is_symlink():
                archive.add(path, arcname=name, recursive=False)
    tmp.replace(dest)
    return dest


def watch(gallium, report, results, wait, proc=Path("/proc")):
    """Take consecutive samples, even if the first one was on the title screen."""
    previous = None
    windows = 0
    last_message = None
    while True:
        updated = False
        try:
            pid = find_game(proc)
            process = proc / str(pid)
            start = identity(process)
            clients = snapshot(process, gallium, start)
            now = time.monotonic()
            if previous is None or previous[:2] != (pid, start):
                previous = (pid, start, now, clients)
                message = "Java detected. Enter a world and move around for at least 20 seconds."
            else:
                _, _, then, before = previous
                previous = (pid, start, now, clients)
                delta = activity(before, clients)
                windows += 1
                updated = True
                report.update(delta, seconds=round(now - then, 3), verified_windows=windows,
                              private_gallium=True, visible_minecraft_confirmed=False)
                message = (f"Java SGX activity verified. Sample {windows} had "
                           f"{delta['completed_renders']} completed 3D jobs. "
                           "Check the visible world and F3 FPS.")
        except GameCountError as error:
            previous = None
            if error.count == 0 and windows:
                message = (f"Game no longer detected. Verified SGX samples saved: {windows}. "
                           "Log out to finish or reopen Minecraft to keep testing.")
            elif error.count == 0:
                message = "Open Minecraft 1.7.10 with a native launcher. Waiting for LWJGL."
            else:
                message = "Multiple LWJGL games found. Leave only Minecraft open."
        except OSError:
            previous = None
            message = "Game process unavailable. Waiting for the native Java game."
        except ValueError as error:
            previous = None
            message = f"Waiting for a working SGX game context ({error})."
        if updated:
            temp = results / "report.tmp"
            temp.write_text(json.dumps(report, indent=2) + "\n")
            temp.replace(results / "report.json")
        if message != last_message:
            print(message, flush=True)
            (results / "status.txt").write_text(message + "\n")
            bundle(results)
            last_message = message
        if wait(INTERVAL if previous else 2):
            return


def run(root, results, wait):
    env = mesa_environment(root / "mesa")
    full = (root / "glxinfo.txt").read_text()
    report = validate_glx(full)
    (results / "glxinfo.txt").write_text(full)
    print("Direct GLX confirmed:", report["renderer"], report["version"], flush=True)
    try:
        brief = subprocess.check_output(["glxinfo", "-B"], text=True, env=env, timeout=60)
    except (OSError, subprocess.SubprocessError) as error:
        print("Brief GLX output unavailable. Full GLX saved.", error, flush=True)
    else:
        (results / "glxinfo-B.txt").write_text(brief)
        print(brief, flush=True)
    print("Results:", bundle(results), flush=True)
    try:
        verify_gles(root, results)
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        # Keep collecting Java evidence independently if EGL fails.
        print("GLES2 check failed:", error, flush=True)
        (results / "gles2.json").write_text(json.dumps({"pixel_checks_passed": False,
                                                        "error": str(error)}) + "\n")
    else:
        print("GLES2 passed both textured readbacks and SGX completion checks.", flush=True)
    bundle(results)
    watch(Path(env["LD_LIBRARY_PATH"]) / "libgallium-26.2.5.so", report, results, wait)


def supervise(root):
    if os.geteuid() == 0 or not os.environ.get("DISPLAY"):
        raise ValueError("The automatic test requires the unprivileged SGX desktop")
    results = root.parent / "results"
    results.mkdir(mode=0o700)
    log = results / "monitor.log"
    log.touch(mode=0o600)
    desktop = subprocess.Popen(["xfce4-session"])

    def wait(seconds):
        try:
            desktop.wait(timeout=seconds)
            return True
        except subprocess.TimeoutExpired:
            return False

    # A separate viewer lets the user close the terminal without stopping
    # the test. Xfce's exit ends both the session and the sampling loop.
    if wait(2):
        return desktop.returncode
    viewer = None
    try:
        try:
            viewer = subprocess.Popen(["xfce4-terminal", "--disable-server",
                                       "--title=SGX545 desktop test", "-x",
                                       "/usr/bin/tail", "-n", "+1", "-f", str(log)])
        except OSError as error:
            print("Status terminal unavailable:", error, file=sys.stderr)
        with log.open("a", buffering=1) as stream, redirect_stdout(stream):
            try:
                run(root, results, wait)
            except (OSError, ValueError, subprocess.SubprocessError) as error:
                print("Automatic checks stopped:", error, flush=True)
        return desktop.wait()
    finally:
        if viewer and viewer.poll() is None:
            viewer.terminate()
            try:
                viewer.wait(timeout=3)
            except subprocess.TimeoutExpired:
                viewer.kill()
                viewer.wait()


if __name__ == "__main__":
    sys.exit(supervise(Path(sys.argv[1])))
