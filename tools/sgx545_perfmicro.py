# SPDX-License-Identifier: GPL-2.0-only
"""Measure the pinned upstream GLES2 workloads with per-client SGX evidence."""
import json
import os
from pathlib import Path
import re
import select
import subprocess
import time

from sgx545_desktop_verify import activity, mesa_environment, render_clients
from sgx545_open_firmware import SOURCE_COMMIT

CASES = ("fill", "fill-blend", "tex", "verts", "rows")
SECONDS = 2


def record(child):
    """Read one bounded line even if a driver hang stalls a partial write."""
    deadline = time.monotonic() + 30
    line = b""
    while len(line) < 160:
        remain = deadline - time.monotonic()
        if remain <= 0 or not select.select([child.stdout], [], [], remain)[0]:
            raise ValueError("GLES2 benchmark timed out")
        chunk = os.read(child.stdout.fileno(), 160 - len(line))
        if not chunk:
            break
        line += chunk
        if line.endswith(b"\n"):
            return line[:-1].decode("ascii")
    raise ValueError("Incomplete GLES2 benchmark record or failed pixel check")


def measure(child, gallium):
    def resume(stage):
        child.stdin.write(stage)
        child.stdin.flush()

    process = Path("/proc") / str(child.pid)
    if not re.fullmatch(r"renderer: PowerVR SGX545 \(OpenGL ES 2\.0 Mesa 26\.2\.5(?: [^()]+)?\)",
                        record(child)):
        raise ValueError("Expected direct SGX545 GLES2 benchmark context")
    resume(b"R")
    cases = {}
    for case in CASES:
        if record(child) != "begin " + case:
            raise ValueError(f"Missing GLES2 warm-up for {case}")
        before = render_clients(process, gallium)
        resume(b"B")
        match = re.fullmatch(r"end ([1-9][0-9]{0,8}) ([0-9]{1,2}\.[0-9]{9})", record(child))
        if not match or float(match[2]) < SECONDS:
            raise ValueError(f"Invalid GLES2 timing for {case}")
        frames, seconds = int(match[1]), float(match[2])
        counters = activity(before, render_clients(process, gallium))
        # One synchronous pixel read per timed frame forces an actual render.
        if counters["completed_renders"] < frames:
            raise ValueError(f"Too few completed SGX renders for {case}")
        resume(b"E")
        fps = frames / seconds
        cases[case] = dict(counters, frames=frames, seconds=seconds, fps=round(fps, 2),
                           pixel_check_passed=True)
        print(f"GLES2 {case}: {fps:.1f} offscreen FPS", flush=True)
    if child.wait(timeout=10):
        raise ValueError("GLES2 benchmark cleanup failed")
    return cases


def benchmark(root, results, profile):
    env = mesa_environment(root / "mesa")
    env["EGL_PLATFORM"] = "x11"
    gallium = Path(env["LD_LIBRARY_PATH"]) / "libgallium-26.2.5.so"
    print("Measuring GLES2 at 720x480. Leave the desktop idle for about 10 seconds.", flush=True)
    with (results / "perfmicro.log").open("xb") as log, subprocess.Popen(
            [root / "sgx-perfmicro", "-c", "-s", str(SECONDS)], env=env, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=log) as child:
        try:
            cases = measure(child, gallium)
        finally:
            if child.poll() is None:
                child.kill()
    report = {"benchmark": "sgx_perfmicro", "upstream": SOURCE_COMMIT, "desktop_profile": profile,
              "renderer": "PowerVR SGX545", "api": "OpenGL ES 2.0", "surface": "EGL pbuffer",
              "width": 720, "height": 480, "clear_frames": True, "cases": cases}
    (results / "perfmicro.json").write_text(json.dumps(report, indent=2) + "\n")
