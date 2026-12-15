# SPDX-License-Identifier: GPL-2.0-only
"""Offline verification of the signed Mesa and open firmware inputs."""
import ctypes
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import sgx545_mesa as mesa


class MesaArchiveTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("sqv"), "Requires the Debian 13 signature verifier")
    def test_signed_metadata(self):
        packages = mesa.packages()
        self.assertEqual(set(packages), {"mesa-sgx", "sgx545-firmware"})
        self.assertEqual(packages["mesa-sgx"]["sha256"],
                         "53372445a1eb5d55077aeef1606a6fb2905a3f655b4f254368cb7a0a681e905f")
        self.assertEqual(packages["sgx545-firmware"]["sha256"],
                         "800aca5ff1cb9263df29e8e22bbf4ed13b7b9e9221bde964ebbc36c3b0dd2fed")
        with patch.object(mesa, "FINGERPRINT", "0" * 40):
            with self.assertRaisesRegex(ValueError, "signing key"):
                mesa.packages()

    @unittest.skipUnless(shutil.which("sqv"), "Requires the Debian 13 signature verifier")
    def test_changed_index(self):
        with tempfile.TemporaryDirectory() as tmp:
            index = Path(tmp) / "index"
            shutil.copytree(mesa.INDEX, index)
            packages = index / "Packages.json"
            packages.write_text(packages.read_text().replace("sgx0.2.4", "sgx0.2.5"))
            with self.assertRaisesRegex(ValueError, "Packages size or SHA256"):
                mesa.packages(index)

    def test_cache_integrity(self):
        with tempfile.TemporaryDirectory() as tmp, patch("urllib.request.urlopen") as network:
            cache = Path(tmp)
            package = dict(filename="mesa.deb", size=3, sha256=hashlib.sha256(b"abc").hexdigest())
            with self.assertRaisesRegex(ValueError, "Missing cached"):
                mesa.obtain(cache, package, offline=True)
            file = cache / package["filename"]
            file.write_bytes(b"abc")
            self.assertEqual(mesa.obtain(cache, package, offline=True), b"abc")
            file.write_bytes(b"cab")
            with self.assertRaisesRegex(ValueError, "SHA256"):
                mesa.obtain(cache, package, offline=False)
            network.assert_not_called()

    def test_preserve_existing_output(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(mesa, "obtain") as obtain:
            with self.assertRaisesRegex(ValueError, "new private output"):
                mesa.stage(Path(tmp), Path(tmp))
            obtain.assert_not_called()

    def test_display_alias_forwards_extension_table(self):
        with tempfile.TemporaryDirectory() as tmp:
            lib = Path(tmp)
            dri = lib / "dri"
            dri.mkdir()
            # A local fixture replaces the packaged DRIL library in this test.
            source = b"static const void *table[1];" \
                     b"const void **__driDriverGetExtensions_gma500(void){return table;}"
            subprocess.run(["cc", "-m64", "-fPIC", "-shared", "-x", "c", "-",
                            "-o", dri / "libdril_dri.so"], input=source, check=True)
            mesa.build_display_entry(lib)
            entry = ctypes.CDLL(str(dri / "gma3600_dri.so"))
            def extensions(driver):
                call = getattr(entry, "__driDriverGetExtensions_" + driver)
                call.restype = ctypes.c_void_p
                return call()
            self.assertTrue(extensions("gma500"))
            self.assertEqual(extensions("gma500"), extensions("gma3600"))
            with self.assertRaisesRegex(ValueError, "existing gma3600"):
                mesa.build_display_entry(lib)
