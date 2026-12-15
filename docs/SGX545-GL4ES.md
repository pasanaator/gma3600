# Private amd64 GLX frontend

The desktop process uses an amd64 OpenGL implementation. Intel's 1.7 GLES2
libraries are i386. The [build script](../tools/sgx545_gl4es_build.sh) builds
the desktop side from [GL4ES at 806c8089](https://github.com/ptitSeb/gl4es/tree/806c8089e60c2a266588f2580a4a3d90452c7b6d).
The two architectures still need a working proxy between them. The fixed
workload in the i386 development client cannot service arbitrary GL calls.

GL4ES implements a legacy OpenGL 2.1 interface over GLES2. The target is an
older LWJGL 2 application using fixed-function drawing and compatibility
shaders. Modern Minecraft builds requiring core OpenGL 3.2 or newer are
outside this frontend's capabilities. No game has been tested yet.

## Developer build

Use Debian 13 amd64 with Git, GCC, GNU Make, binutils, CMake and the Xlib
development headers and library (`libx11-dev`). The output directory must
be new. Run from the repository root.

```sh
bash tools/sgx545_gl4es_build.sh /path/to/new-build
```

The script verifies the fetched commit, ELF architecture, dependencies
and selected GL/GLX exports. Keep the resulting `lib/` directory private to
the desktop application and preserve `GL4ES-LICENSE`. Do not install it
in a system directory or set a session-wide library path. The file
`link-only.so` outside that directory just supplies the dependency name
at link time. Never deploy it.

## Proxy contract

* The frontend requires a sibling `libsgx545_proxy.so.1` via an explicit
  `$ORIGIN` dependency. GL4ES normally searches system libraries if an
  override fails. Here the linker routes its EGL and GLES library opens
  to the already loaded proxy. Both APIs and `eglGetProcAddress` must resolve
  through that library. An absent dependency prevents initialization.
* The proxy must restrict calls and buffers crossing to the trusted
  renderer. Keep raw GPU commands, driver descriptors and i386 pointers
  out of the application. The loader isolates library selection only.
* GL4ES probes an EGL pbuffer and GLES2 shaders during initialization.
  Support creation and teardown of a temporary 32 × 32 context, followed
  by real window contexts. Expose actual extensions and the GLES driver's
  `glGetString` results. Leave hardware probing enabled. GL4ES prefixes
  the underlying renderer with `GL4ES using`.
* Use normal window mode (`LIBGL_FB=0`). The proxy must connect the X11
  window supplied to `eglCreateWindowSurface` to an offscreen surface in
  the worker. On `eglSwapBuffers` it must present completed pixels to the
  correct window and handle resizes. Require advancing hardware completion
  counters during the workload and reject software renderers.

## Host findings

An isolated Xvfb check used a temporary, separate test directory and an
explicitly software-only Mesa EGL/GLES provider. Both full `glxinfo` and
`glxinfo -B` reported `GL4ES using llvmpipe`. With window mode enabled,
ten X11 captures of a 300 × 300 `glxgears` window produced ten distinct
images. GL4ES's built-in pbuffer presentation mode (`LIBGL_FB=3`) gave a
blank window even though the context query passed. With the proxy absent
the dynamic loader rejected startup, including when both loader overrides
pointed to available system libraries. None of these host checks executed
Intel code or demonstrated SGX545 acceleration.
