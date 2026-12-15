# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the display GEM export hooks with simulated DRM and MM helpers."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from sgx545_source_test import extract_function


class DisplayPrimeTest(unittest.TestCase):
    def test_export_and_partial_faults(self):
        root = Path(__file__).resolve().parents[1]
        source = (root / "kernel/gma3600/gma3600_gem.c").read_text()
        callbacks = source.split("static const struct drm_gem_object_funcs gma3600_gem_funcs = {")[1].split("};")[0]
        self.assertIn(".export = gma3600_gem_prime_export,", callbacks)
        self.assertIn(".get_sg_table = gma3600_gem_get_sg_table,", callbacks)
        code = "".join(extract_function(source, signature) for signature in (
            "static vm_fault_t gma3600_gem_fault(",
            "static struct dma_buf *gma3600_gem_prime_export(",
            "static struct sg_table *gma3600_gem_get_sg_table(",
        ))
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            (output / "gem_prime_functions.inc").write_text(code)
            binary = output / "prime"
            subprocess.run([os.environ.get("HOSTCC", "cc"), "-std=gnu11", "-Wall",
                            "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", output, root / "tests/gem_prime_test.c", "-o", binary], check=True)
            subprocess.run([binary], check=True)

    def test_import_scanout_and_flip_lifetime(self):
        root = Path(__file__).resolve().parents[1]
        source = (root / "kernel/gma3600/gma3600_prime.c").read_text()
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            # Compile every callback together, substituting only Linux and DRM headers.
            (output / "prime_import.inc").write_text(
                "\n".join(line for line in source.splitlines() if not line.startswith("#include")))
            binary = output / "import"
            subprocess.run([os.environ.get("HOSTCC", "cc"), "-std=gnu11", "-Wall",
                            "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", output, root / "tests/sgx545_prime_import_test.c",
                            "-o", binary], check=True)
            subprocess.run([binary], check=True)
