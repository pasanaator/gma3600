#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Late-load the two open desktop modules for this boot only. Run on the D2500HN."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

REFERENCE_KERNEL = "6.12.117+deb13-amd64"
FW = Path("powervr_sgx/sgx545_ukernel.bin")
FW_HASH = "7d3204ac0d1dc05d915129509ee6480569b9ae685cc8c2c3105990e50a22b59d"
PCI = Path("bus/pci/devices/0000:00:02.0")
SEARCH = Path("module/firmware_class/parameters/path")
PREREQUISITES = ("drm_kms_helper", "drm_ttm_helper", "i2c-algo-bit", "drm_gpuvm",
                 "gpu-sched", "drm_exec", "drm_shmem_helper")


def read(path):
    return path.read_text().strip()


def warn_kernel(release):
    if release != REFERENCE_KERNEL:
        print(f"Warning: kernel {release} differs from the reference {REFERENCE_KERNEL}. "
              "Continuing with unverified kernel compatibility.", file=sys.stderr)


def preflight(root, release, machine):
    if machine != "x86_64":
        raise ValueError("Boot a Debian amd64 kernel")
    warn_kernel(release)
    pci = root / PCI
    if (read(pci / "vendor"), read(pci / "device")) != ("0x8086", "0x0be1"):
        raise ValueError("Expected GMA3600 at PCI 00:02.0")
    if (pci / "driver").is_symlink() or any((root / "module" / name).exists()
            for name in ("gma500_gfx", "gma3600", "gma3600_sgx_services", "powervr_sgx")):
        raise ValueError("Existing graphics driver detected. Reboot with the temporary boot options")
    if (root / SEARCH).read_bytes() != b"\n":
        raise ValueError("A custom firmware path is already active. Left it unchanged")


def stage_files(build, target, release):
    # Hash the same bytes that will be loaded. The local kernel builds must
    # come from the user's trusted checkout. The report alone is not a signature.
    report = json.loads((build / "build-report.json").read_text())
    if report["kernel"] != release:
        raise ValueError(f"Modules built for {report['kernel']}. Rebuild for kernel {release}")
    if (report["status"], report["profile"], report["core_rev"]) != ("passed", 10131, "0001000d"):
        raise ValueError("Wrong or incomplete module build")
    for folder, name in (("host", "gma3600"), ("render", "powervr_sgx")):
        data = (build / folder / (name + ".ko")).read_bytes()
        if hashlib.sha256(data).hexdigest() != report["modules"][name]:
            raise ValueError(f"Module changed since build: {name}")
        (target / (name + ".ko")).write_bytes(data)
    image = (build / "firmware/lib/firmware" / FW).read_bytes()
    if hashlib.sha256(image).hexdigest() != FW_HASH:
        raise ValueError("Unexpected Cedarview microkernel")
    (target / FW).parent.mkdir()
    (target / FW).write_bytes(image)


def load(root, target, run, *, fast=False):
    pci = root / PCI
    run(["modprobe", "-a", *PREREQUISITES])
    run(["insmod", target / "gma3600.ko", "refclk=27000", "sgx_open=1"])
    if (pci / "driver").resolve(strict=True).name != "gma3600":
        raise ValueError("GMA3600 did not take ownership")
    children = list(pci.glob("gma3600.sgx_open.*"))
    if len(children) != 1 or (children[0] / "driver").is_symlink():
        raise ValueError("Expected one unbound SGX545 1.0.13 companion")
    path = root / SEARCH
    if path.read_bytes() != b"\n":
        raise ValueError("Firmware path changed before load")
    try:
        # The SGX module requests its image synchronously at probe. Only the
        # root-owned temporary directory is exposed to the firmware loader.
        path.write_text(str(target))
        if read(path) != str(target):
            raise ValueError("Cannot select the private firmware directory")
        # Cedarview C2 has a 20 us exit latency and can delay game timers.
        # Upstream releases the QoS request 100 ms after GPU work ends.
        options = ["cpu_latency_us=15"] if fast else []
        run(["insmod", target / "powervr_sgx.ko", *options])
    finally:
        # param_set_copystring stores a newline literally, making the
        # firmware loader search / first. Clear the first byte instead.
        path.write_bytes(b"\0")
        if path.read_bytes() != b"\n":
            raise ValueError("Could not clear the private firmware path")
    run(["udevadm", "settle", "--timeout=15"])
    nodes = list((children[0] / "drm").glob("renderD*"))
    if len(nodes) != 1 or not (children[0] / "driver").is_symlink():
        raise ValueError("No matching render node after open firmware startup")
    return nodes[0].name


def main():
    if (len(sys.argv) < 2 or sys.argv[2:] not in ([], ["--fast"])
            or not sys.flags.isolated or os.geteuid() != 0):
        sys.exit("Use sudo /usr/bin/python3 -I tools/sgx545_desktop_load.py BUILD [--fast]")
    os.environ.clear()
    os.environ["PATH"] = "/usr/sbin:/usr/bin:/sbin:/bin"
    root = Path("/sys")
    try:
        kernel = os.uname()
        preflight(root, kernel.release, kernel.machine)
        with tempfile.TemporaryDirectory(dir="/run", prefix="sgx545-") as tmp:
            stage_files(Path(sys.argv[1]), Path(tmp), kernel.release)
            node = load(root, Path(tmp), lambda args: subprocess.run(args, check=True),
                        fast=len(sys.argv) == 3)
        print("Open SGX545 render node:", "/dev/dri/" + node)
    except (OSError, ValueError, KeyError, subprocess.CalledProcessError) as error:
        sys.exit(f"Desktop startup stopped ({error}). Do not unbind or unload. Reboot normally.")


if __name__ == "__main__":
    main()
