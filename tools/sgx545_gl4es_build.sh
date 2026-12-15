#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Private amd64 GLX frontend. Never install this as a system libGL.
set -euo pipefail
export LC_ALL=C

pin=806c8089e60c2a266588f2580a4a3d90452c7b6d
if [[ $# != 1 || -e "$1" || -L "$1" ]]; then
    echo "Usage: $0 new-build-directory" >&2
    exit 2
fi
mkdir -m 700 -- "$1"
cd -- "$1"
mkdir lib
git init -q upstream
git -C upstream fetch --depth=1 https://github.com/ptitSeb/gl4es.git "$pin"
git -C upstream checkout --quiet --detach "$pin"
test "$(git -C upstream rev-parse HEAD)" = "$pin"

# Force the loader to require the private proxy next to libGL.so.1 before
# executing constructors. This link-only placeholder is never deployed.
cc=${CC:-cc}
"$cc" -m64 -shared -fPIC -nostdlib -Wl,-soname,'$ORIGIN/libsgx545_proxy.so.1' \
    -x c /dev/null -o link-only.so

# In this pinned X11/no-GBM build only the GL4ES EGL and GLES loaders
# reference dlopen. Route both to the same already-loaded sibling. Even
# setting LIBGL_GLES or LIBGL_EGL cannot enable the upstream fallback.
cat > private-loader.c <<'EOF'
#define _GNU_SOURCE
#include <dlfcn.h>
extern void *__real_dlopen(const char *, int);
__attribute__((visibility("hidden")))
void *__wrap_dlopen(const char *filename, int flags)
{
    (void)filename;
    (void)flags;
    return __real_dlopen("$ORIGIN/libsgx545_proxy.so.1", RTLD_LOCAL | RTLD_NOW | RTLD_NOLOAD);
}
EOF
"$cc" -m64 -fPIC -Wall -Wextra -Werror -c private-loader.c -o private-loader.o
cmake -S upstream -B build -DCMAKE_BUILD_TYPE=Release -DDEFAULT_ES=2 \
    -DNOX11=OFF -DGBM=OFF -DGLX_STUBS=OFF -DCMAKE_SKIP_RPATH=ON \
    -DCMAKE_SHARED_LINKER_FLAGS="-Wl,-z,now,-z,defs,--wrap=dlopen \"$PWD/private-loader.o\" -Wl,--no-as-needed \"$PWD/link-only.so\" -Wl,--as-needed"
cmake --build build --parallel "${JOBS:-4}" --target GL
library=upstream/lib/libGL.so.1
readelf -d "$library" > dynamic.txt
readelf -h "$library" > header.txt
nm -D --defined-only "$library" > exports.txt
grep -q 'Advanced Micro Devices X86-64' header.txt
grep -Fq '[libGL.so.1]' dynamic.txt
grep -Fq '[$ORIGIN/libsgx545_proxy.so.1]' dynamic.txt
if grep -Eq 'NEEDED.*\[(libEGL|libGL|libdrm|link-only)' dynamic.txt; then
    echo "Unexpected graphics dependencies" >&2
    exit 1
fi
for name in glGetString glXChooseVisual glXGetProcAddressARB glXCreateContext \
            glXMakeCurrent glXSwapBuffers glXChooseFBConfig glDrawElements \
            glVertexPointer glNewList glCallList glBindTexture glCreateShader \
            glXGetCurrentContext glXGetConfig glXGetVisualFromFBConfig glXQueryVersion \
            glXGetProcAddress glXDestroyContext glXQueryExtensionsString; do
    grep -q " $name$" exports.txt || { echo "Missing export $name" >&2; exit 1; }
done
install -m 0644 "$library" lib/libGL.so.1
ln -s libGL.so.1 lib/libGL.so
cp upstream/LICENSE lib/GL4ES-LICENSE
echo "Built private GL4ES $pin at $PWD/lib. Requires sibling libsgx545_proxy.so.1."
