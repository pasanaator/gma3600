# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the one-boot desktop path without touching the host GPU or sysfs."""
import hashlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import sgx545_desktop as desktop
import sgx545_desktop_load as loader


class LoaderTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.pci = self.root / loader.PCI
        self.pci.mkdir(parents=True)
        (self.pci / "vendor").write_text("0x8086\n")
        (self.pci / "device").write_text("0x0be1\n")
        self.search = self.root / loader.SEARCH
        self.search.parent.mkdir(parents=True)
        self.search.write_text("\n")
        # Model the kernel's C string setter and newline-terminated getter.
        write = Path.write_bytes

        def sysfs_write(path, data):
            if path == self.search:
                self.assertEqual(data, b"\0")
                return write(path, b"\n")
            return write(path, data)

        self.enterContext(patch.object(Path, "write_bytes", sysfs_write))
        self.stage = self.root / "stage"
        self.stage.mkdir()
        self.child = self.pci / "gma3600.sgx_open.0"

    def check(self, kernel=loader.REFERENCE_KERNEL, arch="x86_64"):
        loader.preflight(self.root, kernel, arch)

    def test_other_kernel_releases_only_warn(self):
        with patch("sys.stderr", new_callable=io.StringIO) as stderr:
            self.check()
            self.assertEqual(stderr.getvalue(), "")
        for release in ("6.12.116+deb13-amd64", "6.12.121+deb13-amd64"):
            with patch("sys.stderr", new_callable=io.StringIO) as stderr:
                self.check(kernel=release)
                self.assertIn("Warning", stderr.getvalue())
                self.assertIn(release, stderr.getvalue())
                self.assertIn(loader.REFERENCE_KERNEL, stderr.getvalue())

    def test_require_exact_board_and_architecture(self):
        with self.assertRaises(ValueError):
            self.check(arch="i386")
        (self.pci / "device").write_text("0x0be2")
        with self.assertRaises(ValueError):
            self.check()

    def test_leave_claimed_device_and_firmware_path_alone(self):
        (self.pci / "driver").symlink_to("existing")
        with self.assertRaisesRegex(ValueError, "Existing"):
            self.check()
        (self.pci / "driver").unlink()
        self.search.write_text("\n\n")
        with self.assertRaisesRegex(ValueError, "custom firmware"):
            self.check()
        self.search.write_text("/opt/firmware")
        with self.assertRaisesRegex(ValueError, "custom firmware"):
            self.check()
        self.assertEqual(self.search.read_text(), "/opt/firmware")

    def insmod(self, args):
        if args[0] == "insmod" and args[1].name == "gma3600.ko":
            self.assertIn("sgx_open=1", args)
            host = self.root / "gma3600"
            host.mkdir()
            (self.pci / "driver").symlink_to(host)
            self.child.mkdir()
        elif args[0] == "insmod":
            self.assertEqual(args[1].name, "powervr_sgx.ko")
            self.assertEqual(self.search.read_text(), str(self.stage))
            (self.child / "driver").symlink_to(self.root)
            (self.child / "drm/renderD129").mkdir(parents=True)
        else:
            self.assertIn(args[0], ("modprobe", "udevadm"))
            self.assertEqual(self.search.read_text(), "\n")

    def test_find_child_render_node_and_restore_search(self):
        self.assertEqual(loader.load(self.root, self.stage, self.insmod), "renderD129")
        self.assertEqual(self.search.read_text(), "\n")

    def test_fast_loader_scopes_cpu_latency_to_sgx(self):
        calls = []

        def run(args):
            calls.append(args)
            self.insmod(args)

        loader.load(self.root, self.stage, run, fast=True)
        self.assertEqual([cmd for cmd in calls if "cpu_latency_us=15" in cmd],
                         [["insmod", self.stage / "powervr_sgx.ko", "cpu_latency_us=15"]])

    def test_restore_search_even_on_probe_error(self):
        def fail(args):
            if args[0] == "insmod" and args[1].name == "powervr_sgx.ko":
                self.assertEqual(self.search.read_text(), str(self.stage))
                raise subprocess.CalledProcessError(1, args)
            self.insmod(args)
        with self.assertRaises(subprocess.CalledProcessError):
            loader.load(self.root, self.stage, fail)
        self.assertEqual(self.search.read_text(), "\n")

    def test_stage_only_original_bytes(self):
        report = dict(status="passed", kernel="6.12.121+deb13-amd64", profile=10131,
                      core_rev="0001000d", modules={})
        for folder, name in (("host", "gma3600"), ("render", "powervr_sgx")):
            (self.root / folder).mkdir()
            module = self.root / folder / (name + ".ko")
            module.write_bytes(name.encode())
            report["modules"][name] = hashlib.sha256(name.encode()).hexdigest()
        (self.root / "build-report.json").write_text(json.dumps(report))
        fw = self.root / "firmware/lib/firmware" / loader.FW
        fw.parent.mkdir(parents=True)
        fw.write_bytes(b"fixture")
        with self.assertRaisesRegex(ValueError, "Rebuild for kernel"):
            loader.stage_files(self.root, self.stage, loader.REFERENCE_KERNEL)
        self.assertFalse(list(self.stage.iterdir()))
        with self.assertRaisesRegex(ValueError, "microkernel"):
            loader.stage_files(self.root, self.stage, report["kernel"])
        with patch.object(loader, "FW_HASH", hashlib.sha256(b"fixture").hexdigest()):
            loader.stage_files(self.root, self.stage, report["kernel"])
        self.assertEqual((self.stage / loader.FW).read_bytes(), b"fixture")
        module.write_bytes(b"different")
        with self.assertRaisesRegex(ValueError, "Module changed"):
            loader.stage_files(self.root, self.stage, report["kernel"])

    def test_session_never_launches_on_software(self):
        with patch.dict(os.environ, {"DISPLAY": ":1", "LIBGL_ALWAYS_SOFTWARE": "1",
                                     "MESA_GL_VERSION_OVERRIDE": "4.6", "LD_PRELOAD": "bad"}), \
                patch.object(desktop, "mesa_environment", return_value={"LD_LIBRARY_PATH": "/private"}), \
                patch("os.geteuid", return_value=1000), patch("os.execvpe") as launch, \
                patch("subprocess.check_output", return_value="OpenGL renderer string: llvmpipe\n"):
            env = desktop.session_environment(self.root)
            self.assertFalse({"LIBGL_ALWAYS_SOFTWARE", "MESA_GL_VERSION_OVERRIDE", "LD_PRELOAD"} & env.keys())
            with self.assertRaisesRegex(ValueError, "Direct PowerVR"):
                desktop.session(self.root)
            self.assertIn("llvmpipe", (self.root / "glxinfo.txt").read_text())
            launch.assert_not_called()

    def test_refuse_privileged_or_nested_start(self):
        with patch("os.geteuid", return_value=0), self.assertRaises(ValueError):
            desktop.start(self.root)
        with patch.dict(os.environ, {"DISPLAY": ":1"}), self.assertRaises(ValueError):
            desktop.start(self.root)

    def test_xorg_only_selects_parent_display(self):
        # The D2500HN exposes both a PCI KMS card and an auxiliary DRM card.
        # Exercise the reported ordering and a boot with shifted minor numbers.
        for parent, child in ((0, 1), (2, 0)):
            with self.subTest(parent=parent), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                pci = root / loader.PCI
                (pci / "drm" / f"card{parent}").mkdir(parents=True)
                sgx = pci / "gma3600.sgx_open.0"
                (sgx / "drm" / f"card{child}").mkdir(parents=True)
                (sgx / "drm/renderD128").mkdir()
                (root / sgx.name).symlink_to(sgx)
                with patch.object(Path, "is_char_device", return_value=True), \
                        patch.object(Path, "is_symlink", return_value=False):
                    card, render = desktop.drm_nodes(root)
                self.assertEqual(card, Path(f"/dev/dri/card{parent}"))
                self.assertEqual(render, Path("/dev/dri/renderD128"))
                options = desktop.xorg_options(root, card)
                config = Path(options[options.index("-config") + 1])
                fragments = Path(options[options.index("-configdir") + 1])
                log = Path(options[options.index("-logfile") + 1])
                for path in (config, fragments, log):
                    self.assertTrue(path.is_relative_to(root))
                layout = config.read_text()
                self.assertIn('Screen 0 "GMA3600 Screen"', layout)
                self.assertIn('Device "GMA3600 KMS"', layout)
                self.assertIn('Option "AutoAddGPU" "false"', layout)
                self.assertIn('Option "AutoBindGPU" "false"', layout)
                device = (fragments / "20-gma3600.conf").read_text()
                self.assertIn('Identifier "GMA3600 KMS"', device)
                self.assertIn('Driver "modesetting"', device)
                self.assertIn('BusID "PCI:0:2:0"', device)
                self.assertIn(f'Option "kmsdev" "{card}"', device)
                self.assertIn('Option "AccelMethod" "glamor"', device)
                self.assertIn('Option "SWcursor" "true"', device)
                self.assertIn('Option "PageFlip" "false"', device)
                self.assertNotIn(f"/dev/dri/card{child}", device)
                self.assertNotIn(str(render), device)

    def test_start_passes_private_config_to_xorg(self):
        nodes = Path("/dev/dri/card0"), Path("/dev/dri/renderD128")
        with patch.dict(os.environ, {"DISPLAY": "", "WAYLAND_DISPLAY": ""}), \
                patch("os.geteuid", return_value=1000), patch("os.isatty", return_value=True), \
                patch("os.ttyname", return_value="/dev/tty1"), patch("shutil.which", return_value=True), \
                patch("os.access", return_value=True), patch("os.stat") as stat, \
                patch.object(desktop, "drm_nodes", return_value=nodes), \
                patch.object(desktop, "session_environment", return_value={}), \
                patch("os.execvpe") as launch:
            stat.return_value.st_mode = 0o755
            desktop.start(self.root, automatic=True, fast=True, diagnostics=True)
        self.assertEqual(launch.call_args.args[2]["SGX_SLOTS"], "3")
        args = launch.call_args.args[1]
        client, server = args[:args.index("--")], args[args.index("--") + 1:]
        self.assertIn("--automatic", client)
        self.assertIn("--fast", client)
        self.assertIn("--diagnostics", client)
        self.assertEqual(server[:4], ["/usr/lib/xorg/Xorg", ":0", "vt1", "-keeptty"])
        self.assertTrue(Path(server[server.index("-config") + 1]).is_file())
        self.assertTrue(Path(server[server.index("-configdir") + 1]).is_dir())
        self.assertIn("-logfile", server)
        with self.assertRaises(ValueError):
            desktop.xorg_options(self.root, nodes[1])

    def test_match_display_to_auxiliary_render_node(self):
        child = self.child / "drm/renderD128"
        child.mkdir(parents=True)
        link = self.root / self.child.name
        link.symlink_to(self.child)
        (self.pci / "drm/card1").mkdir(parents=True)
        (self.pci / "drm/card1-VGA-1").mkdir()
        render = link / "drm/renderD128"
        self.assertEqual(desktop.display_card(render), Path("/dev/dri/card1"))
        (self.pci / "drm/card2").mkdir()
        with self.assertRaisesRegex(ValueError, "KMS card"):
            desktop.display_card(render)
