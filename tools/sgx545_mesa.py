#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Stage Debian 13 amd64 Mesa and open firmware for the powervr_sgx render child.

No system installation, package scripts, module loading or GPU access. The signed
index is archived with the project so subsequent apt updates cannot change the
inputs. Requires Debian 13 sqv, dpkg-deb, cc, nm, and optionally ldd.
"""
import argparse
from email.parser import Parser
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import urllib.error
import urllib.parse
import urllib.request

INDEX = Path(__file__).resolve().parents[1] / "research/sgx545/mesa-0.2.4"
FINGERPRINT = "5C26DC64CAEC63910424E220E0DD2B7AD794C167"
ARCHIVE = "https://telaak.dev/powervr_sgx/"
RELEASE = "https://github.com/The1TrueJoe/powervr_sgx/releases/download/v0.2.4/"
WANTED = {"mesa-sgx": ("26.2.5+sgx0.2.4", "amd64"), "sgx545-firmware": ("0.2.4", "all")}
LIBRARIES = {
    "libGLX_mesa.so.0": "__glx_Main",
    "libEGL_mesa.so.0": "__egl_Main",
    "libgbm.so.1": "gbm_create_device",
    "dri/sgx_dri.so": "__driDriverGetExtensions_sgx",
    "dri/gma500_dri.so": "__driDriverGetExtensions_gma500",
    "dri/gma3600_dri.so": "__driDriverGetExtensions_gma3600",
}


def check(data, size, digest, name):
    if len(data) != size or hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"{name} size or SHA256 mismatch")


def packages(index=INDEX):
    """Authenticate the fixed release with its upstream OpenPGP certificate."""
    with tempfile.TemporaryDirectory() as tmp:
        release = Path(tmp) / "Release"
        signer = subprocess.check_output(
            ["sqv", "--keyring", index / "powervr-sgx.asc", "--output", release,
             "--cleartext", index / "InRelease"], text=True).strip()
        if signer != FINGERPRINT:
            raise ValueError("Unexpected release signing key")
        fields = Parser().parsestr(release.read_text())
    if fields["Suite"] != "trixie" or fields["Origin"] != "powervr_sgx":
        raise ValueError("Unexpected archive suite or origin")
    [(digest, size, _)] = [line.split() for line in fields["SHA256"].splitlines()
                           if line.endswith(" main/binary-amd64/Packages")]
    # Preserve the signed index's exact newlines, including its final blank line.
    raw = "".join(json.loads((index / "Packages.json").read_text())).encode()
    check(raw, int(size), digest, "Packages")
    result = {}
    for entry in raw.decode().strip().split("\n\n"):
        p = Parser().parsestr(entry)
        name = p["Package"]
        if name not in WANTED:
            continue
        version, arch = WANTED[name]
        filename = f"{name}_{version}_{arch}.deb"
        if (p["Version"], p["Architecture"]) != (version, arch) or name in result or (
                p["Filename"] != f"pool/main/{name[0]}/{name}/{filename}"):
            raise ValueError(f"Unexpected package metadata for {name}")
        result[name] = dict(filename=filename, path=p["Filename"], size=int(p["Size"]),
                            sha256=p["SHA256"], dependencies=p["Depends"])
    if result.keys() != WANTED.keys():
        raise ValueError("Missing SGX release package")
    return result


def obtain(cache, package, offline):
    target = cache / package["filename"]
    if target.exists():
        with target.open("rb") as file:
            data = file.read(package["size"] + 1)
        check(data, package["size"], package["sha256"], target.name)
        return data
    if offline:
        raise ValueError(f"Missing cached package {target}")
    # The apt pool may rotate. The release asset is pinned to the same signed digest.
    for url in [ARCHIVE + package["path"], RELEASE + urllib.parse.quote(target.name)]:
        try:
            request = urllib.request.Request(url, headers={"User-Agent": "gma3600/sgx545_mesa.py"})
            with urllib.request.urlopen(request, timeout=60) as response:
                data = response.read(package["size"] + 1)
        except urllib.error.HTTPError as error:
            if error.code == 404 and url.startswith(ARCHIVE):
                continue
            raise
        check(data, package["size"], package["sha256"], target.name)
        with target.open("xb") as file:
            file.write(data)
        return data
    raise ValueError("Missing release asset")


def build_display_entry(lib):
    dri = lib / "dri"
    dest = dri / "gma3600_dri.so"
    if dest.exists() or dest.is_symlink():
        raise ValueError("Unexpected existing gma3600 DRI entry")
    subprocess.run(["cc", "-m64", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fPIC",
                    "-shared", "-Wl,-z,defs,-z,now,-z,relro,-z,noexecstack,-rpath,$ORIGIN",
                    Path(__file__).with_name("sgx545_gma3600_dri.c"),
                    "-L" + str(dri), "-l:libdril_dri.so", "-o", dest], check=True)


def validate(lib, check_host):
    for name, symbol in LIBRARIES.items():
        path = lib / name
        if not path.resolve(strict=True).is_relative_to(lib):
            raise ValueError(f"Non-private library {name}")
        with path.open("rb") as f:
            header = f.read(20)
        if header[:6] != b"\x7fELF\x02\x01" or header[16:20] != b"\x03\x00\x3e\x00":
            raise ValueError(f"Expected an amd64 shared library for {name}")
        exports = subprocess.check_output(["nm", "-D", "--defined-only", path], text=True)
        if not any(row.split()[-1] == symbol for row in exports.splitlines() if row.strip()):
            raise ValueError(f"Missing {symbol} in {name}")
        if check_host:
            deps = subprocess.check_output(["ldd", "-r", path], stderr=subprocess.STDOUT,
                                           env={"PATH": "/usr/bin:/bin", "LC_ALL": "C",
                                                "LD_LIBRARY_PATH": str(lib)}, text=True)
            if "not found" in deps or "undefined symbol" in deps:
                raise ValueError(f"Unsatisfied Debian dependencies for {name}\n{deps}")
            if name == "dri/gma3600_dri.so" and (
                    f"libdril_dri.so => {lib}/dri/libdril_dri.so " not in deps):
                raise ValueError("Display entry did not resolve private DRIL")
            if name in ("libGLX_mesa.so.0", "libEGL_mesa.so.0") and (
                    f"libgallium-26.2.5.so => {lib}/libgallium-26.2.5.so " not in deps):
                raise ValueError(f"{name} did not resolve private Gallium")


def stage(out, cache, offline=False, check_host=False):
    if out.exists() or out.is_symlink() or ":" in str(out) or any(c.isspace() for c in str(out)):
        raise ValueError("Use a new private output path without spaces or colons")
    metadata = packages()
    cache.mkdir(parents=True, mode=0o700, exist_ok=True)
    inputs = [obtain(cache, info, offline) for info in metadata.values()]
    out.mkdir(parents=True, mode=0o700)
    # Extract the bytes we checked, even if a cached .deb is replaced later.
    for data in inputs:
        subprocess.run(["dpkg-deb", "--extract", "-", out], input=data, check=True)
    out.chmod(0o700)  # dpkg-deb also restores the archive root mode.
    lib = out / "opt/sgx/lib"
    build_display_entry(lib)
    validate(lib, check_host)
    firmware = out / "lib/firmware/powervr_sgx/sgx545_ukernel.bin"
    check(firmware.read_bytes(), 14648,
          "bf7c536a39601373b3043bca32e4685556bcd7ae03927f590346132a31be1307", firmware.name)
    # The package's /etc file points to /opt/sgx. Keep GLVND's vendor lookup local.
    icd = {"file_format_version": "1.0.0", "ICD": {"library_path": str(lib / "libEGL_mesa.so.0")}}
    (out / "egl.json").write_text(json.dumps(icd, indent=2) + "\n")
    report = {"signer": FINGERPRINT, "packages": metadata, "host_link_checked": check_host,
              "firmware_scope": "Upstream release, generic SGX545 core revision",
              "firmware": str(firmware), "library_directory": str(lib),
              "hardware_validated": False, "installed": False}
    (out / "mesa-report.json").write_text(json.dumps(report, indent=2) + "\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--cache", type=Path, default=Path.home() / ".cache/gma3600/mesa-0.2.4")
    parser.add_argument("--offline", action="store_true")
    parser.add_argument("--check-host", action="store_true", help="Check amd64 library resolution with ldd -r")
    args = parser.parse_args()
    try:
        stage(args.output.parent.resolve() / args.output.name, args.cache.resolve(), args.offline, args.check_host)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, str(error) + "\n")
    print("Verified private SGX Mesa and open firmware:", args.output.resolve())
    print("No system changes. Hardware rendering has not been tested.")


if __name__ == "__main__":
    main()
