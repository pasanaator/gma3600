#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Requires libx11-dev, xvfb and xauth. Use isolated X servers for both depths.
set -euo pipefail
if [[ $# -gt 1 || ($# -eq 1 && $1 != --gles) ]]; then
    echo "Usage: $0 [--gles]" >&2
    exit 2
fi
cd "$(dirname "$0")/.."
binary=$(mktemp "${TMPDIR:-/tmp}/sgx545-present-test.XXXXXX")
trap 'rm -f -- "$binary"' EXIT
prefix=${SGX545_X11_PREFIX:-/usr}
export PATH="$prefix/bin:$PATH"
"${HOSTCC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -Itools -I"$prefix/include" tests/sgx545_present_test.c tools/sgx545_present.c \
    -l:libX11.so.6 -o "$binary"
"$binary"
for depth in 24 16; do
    xvfb-run -a -s "-screen 0 640x480x$depth -nolisten tcp" "$binary" "$depth"
done
if [[ ${1:-} == --gles ]]; then
    # Debian libegl-dev, libgles-dev, libgl-dev and the Mesa software renderer.
    gles=${SGX545_GLES_PREFIX:-/usr}
    lib="$gles/lib/x86_64-linux-gnu"
    "${HOSTCC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -fsanitize=undefined \
        -DSGX545_TEST_GLES -DEGL_NO_PLATFORM_SPECIFIC_TYPES -Itools -I"$prefix/include" \
        -isystem "$gles/include" tests/sgx545_present_test.c tools/sgx545_present.c \
        tools/sgx545_gles.c -L"$lib" -l:libGLESv2.so.2 -l:libEGL.so.1 -l:libX11.so.6 -o "$binary"
    xvfb-run -a -s "-screen 0 640x480x24 -nolisten tcp" env \
        LD_LIBRARY_PATH="$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" EGL_PLATFORM=surfaceless \
        LIBGL_ALWAYS_SOFTWARE=1 MESA_SHADER_CACHE_DISABLE=true "$binary" --gles
fi
