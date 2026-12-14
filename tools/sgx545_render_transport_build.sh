#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ $# != 1 || -e "$1" || -L "$1" ]]; then
    echo "Usage: bash tools/sgx545_render_transport_build.sh new-output-directory" >&2
    exit 2
fi
mkdir "$1"
"${CC:-cc}" -m32 -std=c11 -O2 -Wall -Wextra -Werror -ffreestanding \
    -fno-builtin -fno-stack-protector -fPIC -fvisibility=hidden -nostdlib -shared \
    -Wl,-z,noexecstack,-z,defs,-z,relro,-z,now,-Bsymbolic-functions,-soname,libdrm.so.2 \
    -Iexperimental/sgx545/abi tools/sgx545_render_transport.c -o "$1/libdrm.so.2"
