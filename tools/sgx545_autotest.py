#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the private desktop and sample SGX activity until logout."""
from contextlib import redirect_stdout
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tarfile
import time

from sgx545_desktop_verify import (GameCountError, activity, find_game, identity, mesa_environment,
                                   snapshot, validate_glx, verify_gles)

INTERVAL = 10
FILES = ("glxinfo.txt", "glxinfo-B.txt", "gles2.log", "gles2.json", "report.json",
         "gl-errors.json", "status.txt")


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


def enum_errors(data):
    """Keep only GL entry points and enum tokens, never free-form messages."""
    for line in data.decode("ascii", errors="replace").splitlines():
        if not line.startswith("Mesa: error: GL_INVALID_ENUM in "):
            continue
        call = re.search(r"\bgl[A-Z][A-Za-z0-9_]{1,63}\b", line)
        tokens = re.findall(r"\b(?:GL_[A-Z0-9_]{1,64}|0x[0-9a-fA-F]{1,8})\b", line.partition(" in ")[2])
        yield (call[0] if call else "unknown", *tokens[:4])


def game_errors(process, start):
    """Sample only Mesa's private log held open by this verified Java process."""
    try:
        descriptors = list((process / "fd").iterdir())
    except OSError:
        return
    for fd in descriptors:
        try:
            path = fd.readlink()
            if path.parent != Path("/tmp") or not re.fullmatch(
                    rf"mesa_.+_{process.name}_[a-zA-Z0-9_]{{6,8}}\.log", path.name):
                continue
            # Recheck the file and process after opening. Never follow a
            # replacement symlink or block on a pipe when the JVM exits.
            with os.fdopen(os.open(path, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW), "rb") as log:
                info = os.fstat(log.fileno())
                if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid()
                        or not os.path.samestat(info, fd.stat()) or identity(process) != start):
                    continue
                # Bound work even for a game reporting errors every frame.
                if info.st_size > 65536:
                    data = log.read(32768).rpartition(b"\n")[0]
                    log.seek(info.st_size - 32768)
                    data += b"\n" + log.read(32768).partition(b"\n")[2]
                else:
                    data = log.read(65536)
                yield from enum_errors(data)
        except (OSError, ValueError):
            continue


def watch(gallium, report, results, wait, proc=Path("/proc")):
    """Take consecutive samples, even if the first one was on the title screen."""
    previous = None
    windows = 0
    errors = []
    last_message = None
    while True:
        updated = False
        old_count = len(errors)
        try:
            pid = find_game(proc)
            process = proc / str(pid)
            start = identity(process)
            clients = snapshot(process, gallium, start)
            now = time.monotonic()
            for entry in game_errors(process, start):
                if entry not in errors and len(errors) < 32:
                    errors.append(entry)
                    print("Java GL_INVALID_ENUM (1280):", *entry, flush=True)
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
        if len(errors) != old_count:
            data = [{"error": "GL_INVALID_ENUM", "call": call, "enums": enums}
                    for call, *enums in errors]
            (results / "gl-errors.json").write_text(json.dumps(data, indent=2) + "\n")
        if message != last_message or len(errors) != old_count:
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
    # Mesa opens MESA_LOG_FILE with truncation. Use separate files so
    # the compositor, launcher and game cannot overwrite each other's errors.
    env = dict(os.environ, MESA_DEBUG="1", MESA_LOG_FILE_AUTO="1", MESA_LOG_LEVEL="error")
    desktop = subprocess.Popen(["xfce4-session"], env=env)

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
