# Signed SGX Mesa inputs for Debian 13 amd64

The files here reproduce the signed package selection for the optional
open `powervr_sgx` child. The [upstream v0.2.4 release](https://github.com/The1TrueJoe/powervr_sgx/releases/tag/v0.2.4)
points to `56317ab9f26e60a8b6c17a1a29b2c3fffad783ea`. Its Git tree IDs for
`mesa`, `drm/powervr_sgx` and `ukernel` match those at the source pin
`ec4f94e7770d099fea65b79c906449dc98f112b5`.

The following public verification inputs come from
[the upstream Debian archive](https://telaak.dev/powervr_sgx/).

* `powervr-sgx.asc` is the ASCII-armored export of `powervr-sgx.gpg`.
  Its signing fingerprint matches the [pinned instructions](https://github.com/The1TrueJoe/powervr_sgx/blob/ec4f94e7770d099fea65b79c906449dc98f112b5/docs/INSTALL.md).
* `InRelease` is the original cleartext-signed `dists/trixie/InRelease`.
* `Packages.json` contains the exact lines of
  `dists/trixie/main/binary-amd64/Packages`, including line endings.
  Concatenating the strings restores the signed index byte for byte.

## Private development build

Install Debian's `sqv`, `dpkg`, `gcc`, `binutils` and `python3` if absent.
The optional `--check-host` also requires the Mesa runtime dependencies listed
in the signed index. Run from the repository root with a new output directory.

```sh
python3 tools/sgx545_mesa.py --check-host --output "$HOME/sgx-mesa"
```

The helper verifies the signature, index, packages and library exports. It
extracts only Mesa and the release firmware into the output tree. No system
GLVND or loader configuration changes. Repeat with `--offline` and another
output directory to use the verified cache. The release firmware has a
generic core revision in its header. The separate source build produces the
D2500HN-specific header. The payloads match.

Mesa's [DRIL entry points](https://github.com/The1TrueJoe/powervr_sgx/blob/ec4f94e7770d099fea65b79c906449dc98f112b5/mesa/patches/0004-kmsro-dril-sgx-render-only.patch)
provide one extension table for the KMS display drivers. The helper builds
a `gma3600_dri.so` entry for Xorg that forwards to the packaged Cedarview
entry. Mesa's kmsro loader pairs the display with its auxiliary render node.
Leave `MESA_LOADER_DRIVER_OVERRIDE` unset so the render device can select
its own driver. The local `egl.json` points to the exact output path and
must be regenerated if the directory moves.

Host library checks prove symbol and dependency resolution. They cannot
verify the GPU or exclude software rendering. The signed package also
contains a software renderer.
