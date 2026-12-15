# SPDX-License-Identifier: GPL-2.0-only
"""Capture glxinfo and sample simulated procfs without opening a display or DRM."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import sgx545_desktop_verify as desktop

GLX = """name of display: :0
direct rendering: Yes
OpenGL renderer string: PowerVR SGX545
OpenGL version string: 2.1 Mesa 26.2.5
GLX visuals follow
"""


def fdinfo(client=9, ns=100, jobs=3):
    return (f"drm-driver:\tpowervr_sgx\ndrm-client-id:\t{client}\n"
            f"drm-engine-render:\t{ns} ns\ndrm-sgx-completed-renders:\t{jobs}\n")


class DesktopTests(unittest.TestCase):
    def test_require_direct_sgx_identity(self):
        self.assertTrue(desktop.validate_glx(GLX)["direct"])
        for output in (GLX.replace("Yes", "No"), GLX.replace("SGX545", "SGX540"),
                       GLX.replace("PowerVR SGX545", "llvmpipe"),
                       GLX.replace("Mesa 26.2.5", "Mesa 25.0.7"),
                       GLX + "OpenGL renderer string: softpipe\n", ""):
            with self.subTest(output=output), self.assertRaises(ValueError):
                desktop.validate_glx(output)

    def test_counter_format(self):
        self.assertEqual(desktop.client_counters(fdinfo()), (9, 100, 3))
        self.assertIsNone(desktop.client_counters(fdinfo().replace("powervr_sgx", "gma3600")))
        for bad in (fdinfo(ns=-1), fdinfo(jobs=2**64), fdinfo() + fdinfo(),
                    fdinfo().replace(" ns", " ms"), fdinfo(client="invalid")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                desktop.client_counters(bad)

    def test_require_progress_on_same_client(self):
        old = {9: (100, 2), 10: (10, 5)}
        for counters in ({11: (200, 3)}, {9: (110, 2)}, {9: (99, 3)}, {9: (120, 1)},
                         {9: (110, 2), 10: (10, 6)}, {9: (110, None)}, old):
            with self.subTest(counters=counters), self.assertRaises(ValueError):
                desktop.activity(old, counters)
        with self.assertRaises(ValueError):
            desktop.activity({9: (100, None)}, {9: (200, None)})
        report = desktop.activity({9: (100, None)}, {9: (200, None)}, False)
        self.assertFalse(report["verified_3d_activity"])

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.proc = self.root / "proc"
        self.process = self.proc / "123"
        self.fd = self.process / "fdinfo"
        self.fd.mkdir(parents=True)
        (self.process / "exe").symlink_to("/example/private/bin/java")
        (self.process / "stat").write_text("123 (name with ) parens) S " + "0 " * 18 + "456 100")
        self.lib = self.root / "opt/sgx/lib"
        (self.lib / "dri").mkdir(parents=True)
        for name in ("libGLX_mesa.so.0", "dri/gma3600_dri.so", "dri/sgx_dri.so", "../../../egl.json"):
            (self.lib / name).touch()
        self.gallium = self.lib / "libgallium-26.2.5.so"
        self.gallium.touch()
        st = self.gallium.stat()
        self.mapping = (f"1-2 r-xp 0 {os.major(st.st_dev):x}:{os.minor(st.st_dev):x} "
                        f"{st.st_ino} {self.gallium}\n")
        (self.process / "maps").write_text(self.mapping)
        (self.fd / "0").write_text("pos: 0\n")
        (self.fd / "42").write_text(fdinfo())
        (self.fd / "43").write_text(fdinfo())

    def test_invalid_identity_and_mappings(self):
        self.assertEqual(desktop.identity(self.process), b"456")
        with self.assertRaisesRegex(ValueError, "PID changed"):
            desktop.snapshot(self.process, self.gallium, b"455")
        for text in (self.mapping.replace("r-xp", "r--p"), self.mapping.replace(".so", ".so (deleted)"),
                     self.mapping.replace(str(self.lib), "/usr/lib"), self.mapping.replace(
                         f" {self.gallium.stat().st_ino} ", " 0 "),
                     self.mapping + self.mapping.replace(self.gallium.name, "swrast_dri.so")):
            (self.process / "maps").write_text(text)
            with self.assertRaises(ValueError):
                desktop.check_mapping(self.process, self.gallium)
        (self.process / "exe").unlink()
        (self.process / "exe").symlink_to("/bin/glxinfo")
        with self.assertRaisesRegex(ValueError, "Java"):
            desktop.identity(self.process)

    def test_private_full_capture_and_duplicate_descriptors(self):
        def run(args, **kw):
            self.assertEqual(args, ["glxinfo"])
            self.assertEqual(kw["env"]["LD_LIBRARY_PATH"], str(self.lib))
            for key in ("DRI_PRIME", "MESA_LOADER_DRIVER_OVERRIDE", "LIBGL_ALWAYS_SOFTWARE", "LD_PRELOAD"):
                self.assertNotIn(key, kw["env"])
            kw["stdout"].write(GLX.encode())
            return subprocess.CompletedProcess(args, 0)

        def advance(seconds):
            self.assertEqual(seconds, 10)
            for name in ("42", "43"):
                (self.fd / name).write_text(fdinfo(ns=350, jobs=7))

        out = self.root / "report"
        with patch("subprocess.run", side_effect=run), patch("time.sleep", side_effect=advance), \
                patch.dict(os.environ, {"DRI_PRIME": "1", "LD_PRELOAD": "/secret",
                                         "LIBGL_ALWAYS_SOFTWARE": "1", "MESA_LOADER_DRIVER_OVERRIDE": "sgx"}):
            result = desktop.verify(self.root, 123, out, 10, proc=self.proc)
        self.assertEqual(result["active_clients"], 1)
        self.assertEqual(result["render_engine_ns"], 250)
        self.assertEqual(result["completed_renders"], 4)
        self.assertTrue(result["verified_3d_activity"])
        self.assertFalse(result["visible_minecraft_confirmed"])
        self.assertEqual((out / "glxinfo.txt").read_text(), GLX)
        self.assertEqual(out.stat().st_mode & 0o077, 0)
        data = (out / "report.json").read_text()
        self.assertEqual(json.loads(data), result)
        self.assertNotIn(str(self.root), data)
        self.assertNotIn("pid", data)
        with self.assertRaises(FileExistsError):
            desktop.verify(self.root, 123, out, 10, proc=self.proc)
