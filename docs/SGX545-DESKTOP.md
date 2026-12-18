# One-command SGX545 desktop, GLES2 and Minecraft test

**Run once for the full GLES2 test.** On the D2500HN, start from the
[test console](#boot-the-test-console) and run this as your normal user in
the existing GMA3600 checkout.

```sh
git pull --ff-only origin main && ./sgx545
```

If you already have current main, just run **`./sgx545`**. Enter your sudo
password when prompted. The command installs missing Debian packages, builds
both modules and firmware, checks the signed Mesa packages, loads the driver
for this boot and starts Xfce. All graphics checks run automatically.
Wait for the five offscreen FPS results before opening applications. You
can log out after the GLES2 test or open Minecraft in the same session.

**Experimental.** This targets Debian 13 amd64 on an Intel D2500HN with
VGA, PCI `8086:0be1` and SGX545 1.0.13 (10131). The reference kernel is
`6.12.117+deb13-amd64`. Other kernel versions trigger a warning and the
installer continues. Leave the Intel 1.7 initializer, its i386 libraries
and GL4ES out of this open firmware and Mesa session.

## Hardware result

The D2500HN tester reported a visible accelerated Xfce desktop and Minecraft
at **4–6 FPS** with Fast graphics and two chunks. The board produced the
following evidence in one session.

- GLX reported direct, accelerated PowerVR SGX545 rendering with OpenGL 2.1,
  GLSL 1.20 and Mesa 26.2.5.
- Both GLES2 pixel readbacks passed. Each draw completed one SGX render job.
- The monitor verified 18 intervals for the Java client. The last interval
  had 189 completed 3D jobs over 10.094 seconds. Multiple jobs can contribute
  to one frame. The FPS above comes from the tester.

The same run had a flickering cursor and desktop details, plus Minecraft
error 1280 (`GL_INVALID_ENUM`). The original results do not identify the
offending call. The private Xorg session now uses a software cursor and
disables page flips while keeping glamor and direct SGX rendering enabled.
These display changes may cost performance and still need hardware
confirmation. They do not change the OpenGL error state.

## GLES2 performance

The default fast profile targets CPU wake delays and desktop overhead.
Its effect on D2500HN frame rates is still unmeasured.

- The render driver reuses the write-combined linear mapping for single-page
  kernel allocations, following [upstream's mapping change](https://github.com/The1TrueJoe/powervr_sgx/commit/87245d5efeff01fb92799eda8f6d2bd0ad10936b).
  The GLES2 texture test also drops a redundant wait before pixel readback.
- The driver requests a 15 µs CPU wake latency during GPU activity and
  releases it after 100 ms of inactivity. This targets [Cedarview C2
  delays](https://github.com/The1TrueJoe/powervr_sgx/blob/ec4f94e7770d099fea65b79c906449dc98f112b5/docs/INSTALL.md#stutter-in-games-the-cpus-c2-idle-state)
  and can increase power use and temperature.
- Xorg uses three SGX frame slots to save memory. GLES2 clients and games
  retain the upstream default of six. The test starts xfwm4 with
  [compositing disabled](https://github.com/The1TrueJoe/powervr_sgx/issues/5#issuecomment-7187535473)
  and uses a separate session cache. Mesa defaults to swap interval zero
  where supported. Applications can request VSync. Tearing is possible.

Use `./sgx545 --compat` from a fresh test boot for the usual Xfce, swap
interval, Xorg queue and CPU latency settings. Both profiles include the
mapping change and the same GLES2 workload.

The test uses the pinned [upstream sgx_perfmicro](https://github.com/The1TrueJoe/powervr_sgx/blob/ec4f94e7770d099fea65b79c906449dc98f112b5/mesa/tests/perf/sgx_perfmicro.c)
with a 720×480 EGL pbuffer. Each case warms up, then runs for two seconds
with a clear and one synchronous pixel read per frame.

| Case | Work per frame |
| --- | --- |
| `fill` | Eight opaque fullscreen quads |
| `fill-blend` | Eight alpha-blended fullscreen quads |
| `tex` | Eight fullscreen quads sampling a 256×256 texture |
| `verts` | 32,258 indexed triangles in one draw |
| `rows` | The same mesh in 127 draws with color changes |

Each case checks a final pixel and GL errors outside the timer. The monitor
requires the private SGX545 renderer, increasing engine time and at least as
many completed renders as timed frames on the benchmark's DRM clients.
`perfmicro.json` records frames divided by elapsed time as offscreen FPS.
Compare the same case across runs. Presentation and Minecraft have separate
costs. A failed benchmark leaves the texture check and game monitor intact.

## Boot the test console

The GPU must be unclaimed before the test starts. The command will stop if
another graphics driver is bound. It never unbinds a live display, changes
GRUB or sets up automatic login. Save your work, keep SSH available and
avoid suspend. A hang may require a power cycle.

1. In GRUB, select your Debian amd64 kernel, press **e**, remove `nomodeset`
   if present and append the following to the `linux` line for this boot only.

   ```text
   module_blacklist=gma500_gfx modprobe.blacklist=gma3600 systemd.unit=multi-user.target
   ```

2. Press **Ctrl+X**, log in on the board's text console and run the command
   above in your checkout. The default Debian systemd login gives Xorg
   local seat access. Run from the active VT, outside SSH and any existing
   desktop. Use the regular user account that owns the Minecraft instance.

The two blacklist options differ deliberately. Explicit loading of the
test module must remain possible. A previous modules-load or initramfs
configuration may still claim the hardware. Never force it off a running GPU.

## What to do in Xfce

The **SGX545 desktop test** window shows the GLX summary and progress.
You can close the window and the checks continue. Running `glxinfo -B`
yourself is optional. Look for these lines.

```text
direct rendering: Yes
OpenGL renderer string: PowerVR SGX545
OpenGL version string: 2.1 Mesa 26.2.5
```

After the GLES2 test, optionally open your native launcher and play vanilla
**Minecraft Java Edition 1.7.10** with 64-bit Java 8 and 64-bit LWJGL 2
natives. The installer leaves Minecraft, Java, credentials and worlds to
your launcher. Native Prism Launcher is one option. Flatpak runtimes and
launchers that replace the library path may bypass the test Mesa libraries.

Enter a world and move around for **at least 20 seconds**. Check that the
terrain, textures and HUD visibly update. Press **F3** to read FPS. Try a
640×480 window, Fast graphics, two chunks, clouds and smooth lighting off,
VSync off. Keep the same settings, window size and scene when comparing FPS.

## Automatic checks and results

- The launcher saves full `glxinfo` and requires direct PowerVR SGX545 GLX
  before starting Xfce. Software rendering stops the launch.
- A separate EGL client draws two rotated textures, checks pixels and
  requires completed 3D jobs for each draw. A GLES2 error is recorded
  independently so the Minecraft checks can still run.
- The monitor looks for one native LWJGL Java process under your account.
  Leave only one such game open. It retries while the game starts and
  samples throughout the session, including after the title screen.
  Each successful interval requires the private Gallium library and an
  increase in both render time and completed 3D jobs for the same Java
  DRM client. Compositor and GLES2 activity cannot satisfy this check.
- For error 1280, `./sgx545 --diagnostics` enables Mesa logging to separate
  temporary files in `/tmp`. The monitor checks only the Mesa log held
  open by the detected Java process after confirming the SGX client and
  private Gallium mapping. When it sees error 1280, it saves up to 32
  distinct call names and enum combinations in `gl-errors.json`. Raw Mesa
  logs stay local and may remain in `/tmp` after logout. If the game reports
  1280, keep it open for another 10 seconds so the monitor can sample it.
  A missing file means no matching error was captured. A launcher may
  clear the debug settings, or a call may occur between samples.

The window prints the path to **`~/sgx545-desktop/run-*/sgx545-results.tar.gz`**.
Each run gets a new directory. The archive contains full and brief GLX output,
GLES2 results, monitor status and the latest archived game sample, if available.
During play, `results/report.json` updates after each successful 10-second
sample. The archive refreshes on status changes, after six more successful
samples and at logout. It excludes launcher logs, command lines,
screenshots and environment variables. Nothing is uploaded.

Share that archive, your observed F3 FPS and whether you saw a usable desktop
and a moving world. GPU jobs are not a frame count. A menu can generate jobs
too. The automated field `visible_minecraft_confirmed` stays false because
only the tester can confirm what appeared on the screen.

## Setup details and troubleshooting

Use a trusted checkout, internet access, Python 3, Git and sudo. Keep the
checkout and home paths free of spaces, colons and shell wildcards.
The default build uses two jobs. Use `./sgx545 --jobs 1` for limited RAM.
The local modules are unsigned. Stop if your boot policy requires signatures.
The installer uses the running kernel's build tree at
`/lib/modules/$(uname -r)/build` and requests `linux-headers-$(uname -r)`
from APT if the headers are missing. Both modules must match the running
kernel. Missing prerequisites or incompatible kernel APIs can still prevent
a build or load.

APT installs missing dependencies persistently with removals disabled.
The installer uses sudo for packages, the verified module load and, if
needed, an access control entry for your user on the SGX render node for
this boot. It leaves groups, system Mesa and module installation directories
alone. The loader restores the firmware search path after probe.

The launcher creates a private Xorg layout and configuration directory for
each run. It selects the modesetting driver on PCI `0:2:0` and finds the
display card through the SGX render node's PCI parent. On a board with
`card0` for display and `card1` for SGX, only `card0` drives the screen.
Mesa still uses the SGX render node. This prevents Xorg from claiming
the same display through both modesetting and fbdev.

The test session skips local profiles under `/etc/X11`, including custom
input settings. Debian's system profiles in `/usr/share/X11/xorg.conf.d`
still apply. No files need to be moved or changed.

If startup stops before there is an archive, check the first error and
`build/xorg-*/Xorg.log` under the printed run directory. Look for
`ServerLayout "SGX545 Desktop"` and `Device "GMA3600 KMS"`. The log may
include your kernel command line and local paths. Review it before sharing.
The same run may also contain `build/glxinfo.txt` or `build/build.log`.
For a running session the text window log is in `results/monitor.log`.
Relevant system messages can be collected over SSH.

```sh
sudo dmesg | grep -Ei 'sgx|gma3600|drm|firmware|fault|hang' | tail -160
```

## Recovery

Exit the game, log out of Xfce and reboot normally. If the screen freezes,
use SSH to collect the log and run `sudo systemctl reboot`. If the system
is unresponsive, use the board's reset as a last resort. Boot the previous
working entry without the temporary options. Never unload, unbind or reload
the graphics stack in this boot. The private libraries affect only processes
that inherited this session's environment.

## What is in this build

The repository supplies the VGA/KMS parent, two-way PRIME buffer sharing
and interrupt routing. The `1.0.4-sgx-open2` parent can also display an
already-shared linear buffer from its SGX child. Only active and pending
planes reserve display GTT space for imported buffers. The exporter keeps
ownership of the pages and their CPU mappings.

The open render driver and microkernel come from
[powervr_sgx at ec4f94e](https://github.com/The1TrueJoe/powervr_sgx/tree/ec4f94e7770d099fea65b79c906449dc98f112b5)
with [local Linux 6.12 patches](../experimental/sgx545/open/patches).
The build assembles and checks the 1.0.13 image using Mesa 26.2.5 sources.
It verifies the [signed release metadata](../research/sgx545/mesa-0.2.4)
for the private v0.2.4 Mesa package and adds a GMA3600 display entry for
Xorg. Mesa selects the render node. No environment variable overrides the
renderer string or GL version. The generic firmware in the extracted
release package stays unused.
