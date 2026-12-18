# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the actual measurement protocol without a display or GPU."""
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import sgx545_autotest as auto
import sgx545_perfmicro as perf

PROGRAM = r"""
import sys
def send(line, ack):
    print(line, flush=True)
    sys.stdin.buffer.read(1) == ack or sys.exit(1)
send("renderer: PowerVR SGX545 (OpenGL ES 2.0 Mesa 26.2.5)", b"R")
for name in "fill fill-blend tex verts rows".split():
    send("begin " + name, b"B")
    send("end 40 2.500000000", b"E")
"""


class ThroughputTests(unittest.TestCase):
    def measure(self, program=PROGRAM, jobs=40):
        samples = [{5: (100, 1)}, {5: (501, 1 + jobs)}] * 5
        with subprocess.Popen([sys.executable, "-c", program], stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE) as child, \
                patch.object(perf, "render_clients", side_effect=samples):
            try:
                return perf.measure(child, Path("/private/gallium"))
            finally:
                if child.poll() is None:
                    child.kill()

    def test_each_workload_timed_separately(self):
        cases = self.measure(jobs=51)
        self.assertEqual(tuple(cases), perf.CASES)
        for result in cases.values():
            self.assertEqual(result["fps"], 16)
            self.assertEqual(result["completed_renders"], 51)
            self.assertTrue(result["verified_3d_activity"])

    def test_benchmark_result_archived_without_raw_log(self):
        samples = [{5: (100, 1)}, {5: (501, 51)}] * 5
        with tempfile.TemporaryDirectory() as tmp, \
                patch.object(perf, "mesa_environment", return_value={"LD_LIBRARY_PATH": "/private"}), \
                patch.object(perf, "render_clients", side_effect=samples):
            root = Path(tmp)
            results = root / "results"
            results.mkdir()
            exe = root / "sgx-perfmicro"
            exe.write_text(f"#!{sys.executable}\n" + PROGRAM)
            exe.chmod(0o700)
            perf.benchmark(root, results, "fast")
            with tarfile.open(auto.bundle(results)) as archive:
                self.assertEqual(archive.getnames(), ["perfmicro.json"])
                data = json.load(archive.extractfile("perfmicro.json"))
            self.assertEqual(data["desktop_profile"], "fast")
            self.assertEqual(tuple(data["cases"]), perf.CASES)
            self.assertEqual(data["cases"]["tex"]["fps"], 16)

    def test_failed_or_short_cases_never_pass(self):
        for original, replacement in [("PowerVR SGX545", "llvmpipe"), ("rows", "verts"),
                                      ("2.500000000", "0.010000000"), ("end 40", "end 0"),
                                      ("    send(\"end", "    sys.exit(1)\n    send(\"end")]:
            with self.subTest(replacement=replacement), self.assertRaises(ValueError):
                self.measure(PROGRAM.replace(original, replacement))
        with self.assertRaisesRegex(ValueError, "Too few"):
            self.measure(jobs=39)
