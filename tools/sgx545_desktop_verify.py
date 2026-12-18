#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Collect direct GLX identity and per-client SGX545 activity for a running Java game."""
import argparse
import json
import os
from pathlib import Path
import re
import select
import subprocess
import time


def mesa_environment(root):
    root = root.resolve(strict=True)
    lib = root / "opt/sgx/lib"
    if ":" in str(lib) or any(c.isspace() for c in str(lib)):
        raise ValueError("Invalid private Mesa path")
    for path in (lib / "libgallium-26.2.5.so", lib / "libGLX_mesa.so.0",
                 lib / "dri/gma3600_dri.so", lib / "dri/sgx_dri.so", root / "egl.json"):
        if not path.resolve(strict=True).is_relative_to(root) or not path.is_file():
            raise ValueError("Private Mesa staging is incomplete")
    # Keep display authentication local. Never inherit a forced software driver,
    # a renderer override, a preload or a global library search path.
    env = {k: os.environ[k] for k in ("DISPLAY", "HOME", "XAUTHORITY", "XDG_RUNTIME_DIR")
           if k in os.environ}
    env.update(PATH="/usr/bin:/bin", LC_ALL="C", __GLX_VENDOR_LIBRARY_NAME="mesa",
               LD_LIBRARY_PATH=str(lib),
               LIBGL_DRIVERS_PATH=str(lib / "dri"), GBM_BACKENDS_PATH=str(lib / "gbm"),
               __EGL_VENDOR_LIBRARY_FILENAMES=str(root / "egl.json"))
    return env


def validate_glx(text):
    def field(name):
        values = [line.partition(":")[2].strip() for line in text.splitlines()
                  if line.strip().startswith(name + ":")]
        if not values or len(set(values)) != 1:
            raise ValueError("Missing or inconsistent " + name)
        return values[0]

    renderer = field("OpenGL renderer string")
    if renderer != "PowerVR SGX545" or field("direct rendering") != "Yes":
        raise ValueError("Direct PowerVR SGX545 rendering required")
    version = field("OpenGL version string")
    if not re.fullmatch(r"2\.1 Mesa 26\.2\.5(?: .+)?", version):
        raise ValueError("Unexpected desktop OpenGL or Mesa version")
    return {"renderer": renderer, "version": version, "direct": True}


def client_counters(text):
    fields = {}
    for line in text.splitlines():
        key, _, value = line.partition(":")
        if key in ("drm-driver", "drm-client-id", "drm-engine-render", "drm-sgx-completed-renders"):
            if key in fields:
                raise ValueError("Duplicate DRM counter")
            fields[key] = value.strip()
    if fields.get("drm-driver") != "powervr_sgx":
        return None

    def number(key, suffix=""):
        value = fields.get(key, "")
        if not re.fullmatch("[0-9]{1,20}" + suffix, value):
            raise ValueError("Missing or invalid " + key)
        result = int(value.removesuffix(suffix))
        if result >= 1 << 64:
            raise ValueError("Out-of-range DRM counter")
        return result

    complete = "drm-sgx-completed-renders"
    return (number("drm-client-id"), number("drm-engine-render", " ns"),
            number(complete) if complete in fields else None)


def identity(process):
    # Avoid cmdline and environ. Minecraft arguments can contain access tokens.
    if Path(os.readlink(process / "exe")).name != "java":
        raise ValueError("Expected the game's Java PID")
    # /proc/PID/stat field 22, after the final ')' of the process name.
    fields = (process / "stat").read_bytes().rpartition(b")")[2].split()
    if len(fields) < 20 or not fields[19].isdigit():
        raise ValueError("Cannot identify the Java process")
    return fields[19]


class GameCountError(ValueError):
    def __init__(self, count):
        self.count = count
        super().__init__(f"Found {count} LWJGL JVMs. Specify the game's Java PID after verify")


def find_game(proc=Path("/proc")):
    """Identify a single native LWJGL 2 JVM without reading arguments or environment."""
    games = []
    for process in proc.iterdir():
        if not process.name.isdecimal():
            continue
        try:
            if process.stat().st_uid != os.getuid():
                continue
            start = identity(process)
            with (process / "maps").open(errors="surrogateescape") as maps:
                if not any(re.match(r"^\S+ r-x[ps] .*/liblwjgl(?:64)?\.so(?: \(deleted\))?$",
                                    line) for line in maps):
                    continue
            if identity(process) == start:
                games.append(int(process.name))
        except (OSError, ValueError):
            continue
    if len(games) != 1:
        raise GameCountError(len(games))
    return games[0]


def check_mapping(process, gallium):
    expected = gallium.resolve(strict=True)
    file = expected.stat()
    found = False
    with (process / "maps").open(errors="surrogateescape") as stream:
        for line in stream:
            parts = line.rstrip("\n").split(None, 5)
            if len(parts) != 6 or "x" not in parts[1]:
                continue
            path = parts[5]
            name = Path(path.removesuffix(" (deleted)")).name
            if name in ("swrast_dri.so", "kms_swrast_dri.so", "libvulkan_lvp.so"):
                raise ValueError("Software graphics driver mapped by graphics process")
            if not name.startswith("libgallium"):
                continue
            major, minor = parts[3].split(":")
            if (path != str(expected) or int(parts[4]) != file.st_ino or
                    os.makedev(int(major, 16), int(minor, 16)) != file.st_dev):
                raise ValueError("Unexpected Gallium library mapped by graphics process")
            found = True
    if not found:
        raise ValueError("Process has no executable mapping of private Gallium")


def render_clients(process, gallium):
    check_mapping(process, gallium)
    clients = {}
    for fd in (process / "fdinfo").iterdir():
        try:
            row = client_counters(fd.read_text(errors="replace"))
        except FileNotFoundError:
            continue  # Process closed this descriptor while enumerating.
        if row:
            # dup() descriptors refer to a single DRM client.
            clients[row[0]] = row[1:]
    if not clients:
        raise ValueError("Process has no open powervr_sgx DRM client")
    return clients


def snapshot(process, gallium, start):
    if identity(process) != start:
        raise ValueError("Java PID changed")
    clients = render_clients(process, gallium)
    if identity(process) != start:
        raise ValueError("Java PID changed during sampling")
    return clients


def activity(before, after, require_completions=True):
    busy = completed = 0
    count = 0
    for client in before.keys() & after.keys():
        old_ns, old_jobs = before[client]
        new_ns, new_jobs = after[client]
        if new_ns < old_ns or (old_jobs is None) != (new_jobs is None):
            raise ValueError("Inconsistent SGX client counters")
        if old_jobs is not None and new_jobs < old_jobs:
            raise ValueError("SGX completed render counter regressed")
        if new_ns == old_ns:
            continue
        if new_jobs is None and require_completions:
            raise ValueError("Missing per-client SGX render completions")
        busy += new_ns - old_ns
        if new_jobs is not None:
            completed += new_jobs - old_jobs
        count += 1
    if not busy:
        raise ValueError("No render engine time increase on a persistent DRM client")
    if require_completions and not completed:
        raise ValueError("No completed 3D jobs on a busy DRM client")
    return {"active_clients": count, "render_engine_ns": busy,
            "completed_renders": completed, "verified_3d_activity": completed > 0}


def measure_gles(child, gallium):
    # The parent owns this unreaped child. Its PID cannot be reused.
    frames = []
    previous = None
    for stage in (b"R", b"0", b"1"):
        if not select.select([child.stdout], [], [], 60)[0] or child.stdout.read(1) != stage:
            raise ValueError("GLES2 renderer or pixel check failed. See gles2.log")
        clients = render_clients(Path("/proc") / str(child.pid), gallium)
        if previous is not None:
            frames.append(activity(previous, clients))
        previous = clients
        child.stdin.write(stage)
        child.stdin.flush()
    if child.wait(timeout=15):
        raise ValueError("GLES2 context cleanup failed")
    return frames


def verify_gles(build, report):
    env = mesa_environment(build / "mesa")
    env["EGL_PLATFORM"] = "x11"
    gallium = Path(env["LD_LIBRARY_PATH"]) / "libgallium-26.2.5.so"
    with (report / "gles2.log").open("xb") as log, subprocess.Popen(
            [build / "desktop-gles"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=log, env=env) as child:
        try:
            frames = measure_gles(child, gallium)
        finally:
            if child.poll() is None:
                child.kill()
    data = {"renderer": "PowerVR SGX545", "pixel_checks_passed": True, "frames": frames}
    (report / "gles2.json").write_text(json.dumps(data, indent=2) + "\n")
    return frames


def verify(mesa, pid, output, seconds, require_completions=True, proc=Path("/proc")):
    if pid <= 0 or not 1 <= seconds <= 600:
        raise ValueError("Expected a positive PID and 1 to 600 seconds")
    process = proc / str(pid)
    start = identity(process)
    env = mesa_environment(mesa)
    gallium = Path(env["LD_LIBRARY_PATH"]) / "libgallium-26.2.5.so"
    output.mkdir(mode=0o700)
    with (output / "glxinfo.txt").open("xb") as log:
        result = subprocess.run(["glxinfo"], stdout=log, stderr=subprocess.DEVNULL,
                                timeout=60, env=env)
    if result.returncode:
        raise ValueError("glxinfo failed")
    report = validate_glx((output / "glxinfo.txt").read_text(errors="replace"))
    before = snapshot(process, gallium, start)
    then = time.monotonic()
    time.sleep(seconds)
    after = snapshot(process, gallium, start)
    report.update(activity(before, after, require_completions))
    report.update(seconds=round(time.monotonic() - then, 3), private_gallium=True,
                  visible_minecraft_confirmed=False)
    with (output / "report.json").open("x") as stream:
        json.dump(report, stream, indent=2)
        stream.write("\n")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mesa", type=Path, required=True, help="sgx545_mesa.py staging root")
    parser.add_argument("--pid", type=int, required=True, help="running Minecraft Java PID")
    parser.add_argument("--output", type=Path, required=True, help="new private report directory")
    parser.add_argument("--seconds", type=int, default=10)
    parser.add_argument("--engine-only", action="store_true", help="diagnostics only, cannot pass without completions")
    args = parser.parse_args()
    try:
        report = verify(args.mesa, args.pid, args.output, args.seconds, not args.engine_only)
    except (ValueError, OSError, subprocess.TimeoutExpired) as e:
        reason = e.strerror if isinstance(e, OSError) else str(e)
        parser.exit(1, f"Desktop verification failed ({reason})\n")
    print(json.dumps(report, indent=2))
    print("Visible Minecraft rendering and a usable desktop still require user confirmation.")
    return 0 if report["verified_3d_activity"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
