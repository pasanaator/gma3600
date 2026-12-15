# SPDX-License-Identifier: GPL-2.0-only
"""Build a private ELF32 libdrm and exercise the client using simulated syscalls."""
import errno
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class RenderTransportTests(unittest.TestCase):
    def test_private_elf(self):
        with tempfile.TemporaryDirectory() as directory:
            dest = Path(directory) / "lib"
            subprocess.run(["bash", str(ROOT / "tools/sgx545_render_transport_build.sh"), str(dest)], check=True)
            library = dest / "libdrm.so.2"
            header = library.read_bytes()[:20]
            self.assertEqual(header[:6], b"\x7fELF\x01\x01")
            self.assertEqual(header[16:20], b"\x03\0\x03\0")
            dynamic = subprocess.check_output(["readelf", "-d", library], text=True)
            self.assertIn("[libdrm.so.2]", dynamic)
            self.assertNotIn("NEEDED", dynamic)
            self.assertNotIn("TEXTREL", dynamic)
            exported = subprocess.check_output(["nm", "-D", "--defined-only", library], text=True)
            self.assertEqual({line.split()[-1] for line in exported.splitlines()},
                             {"drmOpen", "drmClose", "drmCommandNone", "drmCommandWrite",
                              "drmCommandWriteRead", "drmDropMaster", "gma3600_sgx_render_kicks"})

    def test_i386_syscalls(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "fixture"
            subprocess.run([os.environ.get("CC", "cc"), "-m32", "-O2", "-Wall", "-Wextra", "-Werror",
                            "-ffreestanding", "-fno-builtin", "-nostdlib", "-fno-stack-protector",
                            "-static", "-fno-pie", "-no-pie", "-I", ROOT / "experimental/sgx545/abi",
                            ROOT / "tests/sgx545_render_transport_test.c", "-o", binary], check=True)
            qemu = shutil.which("qemu-i386")
            try:
                subprocess.run(([qemu] if qemu else []) + [binary], check=True, timeout=10)
            except OSError as error:
                if not qemu and error.errno == errno.ENOEXEC:
                    self.skipTest("Runner requires IA32 emulation or qemu-i386")
                raise
