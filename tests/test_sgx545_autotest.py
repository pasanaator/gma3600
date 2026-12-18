# SPDX-License-Identifier: GPL-2.0-only
"""Exercise the one-command workflow without package, device or session changes."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch, call

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import sgx545_autotest as auto
import sgx545_desktop as desktop
import sgx545_install as install


GLX = """direct rendering: Yes
OpenGL renderer string: PowerVR SGX545
OpenGL version string: 2.1 Mesa 26.2.5
"""


class InstallTests(unittest.TestCase):
    def test_refuse_desktop_and_root_before_changes(self):
        for uid in (0, 1000):
            with patch("os.geteuid", return_value=uid), patch.dict(os.environ, {"DISPLAY": ":1"}), \
                    patch("sys.argv", ["sgx545"]), patch("subprocess.run") as run, \
                    self.assertRaises(SystemExit) as exc, patch("sys.stderr"):
                install.main()
            self.assertEqual(exc.exception.code, 1)
            run.assert_not_called()

    def test_headers_follow_running_kernel(self):
        release = "6.12.121+deb13-amd64"
        query = subprocess.CompletedProcess([], 1, "", "")
        with patch("os.uname") as uname, patch("subprocess.run", return_value=query), \
                patch.object(install, "PACKAGES", ["git"]), patch.object(Path, "is_file") as prepared:
            uname.return_value.release = release
            self.assertEqual(desktop.kernel_build_dir(), Path("/lib/modules") / release / "build")
            prepared.return_value = False
            self.assertEqual(install.missing_packages(), ["git", f"linux-headers-{release}"])
            prepared.return_value = True
            self.assertEqual(install.missing_packages(), ["git"])

    def test_only_missing_dependencies(self):
        query = subprocess.CompletedProcess([], 1, "x all installed\ny amd64 installed\n"
                                            "z  not-installed\na i386 installed\n", "")
        with patch.object(install, "PACKAGES", ["x", "y", "z", "a", "missing"]), \
                patch.object(Path, "is_file", return_value=True), \
                patch("subprocess.run", return_value=query) as run:
            install.install()
            self.assertEqual(run.call_args_list[1:], [
                call(["sudo", "apt-get", "update"], check=True),
                call(["sudo", "apt-get", "install", "--no-install-recommends",
                      "--no-remove", "-y", "z", "a", "missing"], check=True)])
        with patch.object(install, "missing_packages", return_value=[]), patch("subprocess.run") as run:
            install.install()
            run.assert_not_called()

    def test_no_load_after_build_failure(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(install, "check_console"), \
                patch.object(install, "install"), patch("sys.argv", ["sgx545"]), \
                patch("pathlib.Path.home", return_value=Path(tmp)), patch("sys.stderr"), \
                patch("subprocess.run", side_effect=subprocess.CalledProcessError(1, ["build"])), \
                patch.object(install, "launch") as launch, self.assertRaises(SystemExit):
            install.main()
        launch.assert_not_called()

    def test_temporary_acl_and_automatic_start(self):
        node = Path("/dev/dri/renderD129")
        build = Path("/build")
        for readable in (True, False):
            with patch("subprocess.run") as run, patch("os.access", return_value=readable), \
                    patch.object(desktop, "drm_nodes", return_value=(Path("/dev/dri/card0"), node)), \
                    patch.object(desktop, "start") as start:
                install.launch(build)
            start.assert_called_once_with(build, automatic=True)
            self.assertEqual(run.call_args_list[0].args[0][:3], ["sudo", "/usr/bin/python3", "-I"])
            self.assertEqual(run.call_count, 1 if readable else 2)
            if not readable:
                self.assertEqual(run.call_args.args[0],
                                 ["sudo", "/usr/bin/setfacl", "-m", f"u:{os.getuid()}:rw", node])

    def test_session_runs_monitor_only_after_glx_check(self):
        with tempfile.TemporaryDirectory() as tmp, patch.dict(os.environ, {"DISPLAY": ":1"}), \
                patch("os.geteuid", return_value=1000), patch.object(desktop, "session_environment",
                return_value={}), patch("subprocess.check_output", return_value=GLX) as glx, \
                patch("os.execvpe") as launch:
            root = Path(tmp)
            desktop.session(root, automatic=True)
            args = launch.call_args.args[1]
            self.assertEqual(args[:4], ["dbus-run-session", "--", "/usr/bin/python3", "-B"])
            self.assertEqual(Path(args[-2]).name, "sgx545_autotest.py")
            self.assertEqual(args[-1], str(root))
            launch.reset_mock()
            glx.return_value = GLX.replace("PowerVR SGX545", "llvmpipe")
            with self.assertRaises(ValueError):
                desktop.session(root, automatic=True)
            launch.assert_not_called()


class WatchTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.results = self.root / "results"
        self.results.mkdir()
        self.build = self.root / "build"
        self.build.mkdir()
        (self.build / "glxinfo.txt").write_text(GLX)

    def test_startup_delay_and_multiple_successful_windows(self):
        # Game appears before its GL context exists. Continue past the menu.
        samples = [ValueError("Waiting for context"), {5: (1, 0)}, {5: (20, 2)}, {5: (55, 6)}]
        with patch.object(auto, "find_game", side_effect=[auto.GameCountError(0), 7, 7, 7, 7]), \
                patch.object(auto, "identity", return_value=b"123"), \
                patch.object(auto, "snapshot", side_effect=samples), \
                patch("time.monotonic", side_effect=[0, 10, 20]):
            waits = iter([False] * 4 + [True])
            auto.watch(None, {}, self.results, lambda _: next(waits))
        data = json.loads((self.results / "report.json").read_text())
        self.assertEqual(data["verified_windows"], 2)
        self.assertEqual(data["completed_renders"], 4)
        self.assertFalse(data["visible_minecraft_confirmed"])

    def test_pid_reuse_and_idle_do_not_pass(self):
        with patch.object(auto, "find_game", return_value=7), \
                patch.object(auto, "identity", side_effect=[b"1", b"2", b"2"]), \
                patch.object(auto, "snapshot", side_effect=[{5: (1, 2)}, {5: (5, 6)}, {5: (5, 6)}]), \
                patch("time.monotonic", side_effect=[0, 10, 20]):
            waits = iter([False, False, True])
            auto.watch(None, {}, self.results, lambda _: next(waits))
        self.assertFalse((self.results / "report.json").exists())

    def test_gles_failure_still_monitors_and_reports_no_private_files(self):
        (self.results / "launcher.log").write_text("private")
        (self.results / "monitor.log").write_text("private")
        with patch.object(auto, "mesa_environment", return_value={"LD_LIBRARY_PATH": "/private"}), \
                patch("subprocess.check_output", return_value=GLX), \
                patch.object(auto, "verify_gles", side_effect=ValueError("no SGX jobs")), \
                patch.object(auto, "find_game", side_effect=auto.GameCountError(0)) as search:
            auto.run(self.build, self.results, lambda _: True)
        search.assert_called_once()
        with tarfile.open(self.root / "sgx545-results.tar.gz") as report:
            self.assertEqual(set(report.getnames()),
                             {"gles2.json", "status.txt", "glxinfo.txt", "glxinfo-B.txt"})
            self.assertFalse(json.load(report.extractfile("gles2.json"))["pixel_checks_passed"])
