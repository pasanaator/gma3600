# One-boot SGX545 desktop and Minecraft test

**Target** is an Intel D2500HN with VGA, PCI `8086:0be1`, SGX545 1.0.13
(profile 10131), Debian 13 amd64 and Linux `6.12.117+deb13-amd64`.
The goal is to use Xfce, see direct PowerVR rendering in full `glxinfo`
and move around a Minecraft world with the game's own SGX jobs completing.
Even about 2 FPS is useful for this test.

**Experimental.** The paired modules, firmware and Mesa have passed build and
host checks. This combination has yet to run on the board. The previous
D2500HN firmware success was with Intel 1.7 services. This desktop uses a
different, open microkernel and a native amd64 Mesa driver to support desktop
OpenGL and GLES2. Leave the Intel initializer, services, i386 libraries and
GL4ES out of this boot. Never switch drivers live.

## Prepare once from the normal desktop

Save work, back up your worlds and keep SSH available in case VGA stops.
Use a trusted local checkout and a private build directory. The modules run
with kernel privileges. A crash or hang may require a power cycle. Don't use
this setup for untrusted clients, suspend or hibernation.

These commands assume Debian's default systemd setup. The console login
needs a local logind session so Xorg can open the display and input devices
as your desktop user. The minimal package list includes `libpam-systemd`
explicitly because APT recommendations are disabled.

Install any missing dependencies. Keep the matching kernel image and headers.
If your mirror has rotated the exact header version, use your existing matching
headers or the corresponding signed Debian archive packages.

```sh
sudo apt update
sudo apt install --no-install-recommends \
  linux-headers-6.12.117+deb13-amd64 build-essential patch git binutils \
  ca-certificates xz-utils python3 python3-mako sqv kmod udev libpam-systemd \
  xinit xauth xserver-xorg-core xserver-xorg-input-libinput \
  xfce4-session xfwm4 xfce4-panel xfdesktop4 xfce4-settings thunar \
  xfce4-terminal dbus-x11 mesa-utils libgl1 libglx0 libegl1 libgles2 \
  libegl-dev libgles-dev libgl-dev \
  libllvm19 libelf1t64 libdrm2 libglvnd0 libx11-6 libx11-xcb1 libxcb1 \
  libxcb-dri3-0 libxcb-present0 libxcb-sync1 libxcb-xfixes0 libxcb-randr0 \
  libxshmfence1 libxxf86vm1 libwayland-client0 libwayland-server0 \
  libexpat1 zlib1g libzstd1
id -nG
```

If your account lacks access to the DRM devices, add it to the relevant
groups with `sudo usermod -aG render,video "$USER"` before rebooting.
This group change is persistent. Use the normal Xorg modesetting driver
with glamor and DRI3. Check for local Xorg settings forcing fbdev, shadow
buffers, disabled acceleration or disabled DRI3 from previous software tests.
The launcher leaves these files alone. In particular, the repository's
older ShadowFB profile disables glamor. If you installed that profile as
`/etc/X11/xorg.conf.d/20-gma3600.conf`, temporarily set it aside before
the test. Only use this command for the identified conflicting file.

```sh
sudo mv -n /etc/X11/xorg.conf.d/20-gma3600.conf /etc/X11/xorg.conf.d/20-gma3600.conf.sgx-backup
```

The build warns about conflicting GMA3600 profiles. At launch the tool also
checks an explicit `kmsdev` against the real PCI display card, which might
have a different number after the driver loads.

Have a **native Linux launcher** and a licensed vanilla **Minecraft Java
Edition 1.7.10** instance ready, using 64-bit Java 8 and 64-bit LWJGL natives.
Use a separate world with no mods. A native Prism Launcher installation is
one option. Flatpak runtimes and launchers that replace the library path can
bypass the private Mesa build. Current Minecraft versions require newer OpenGL.

From the repository on current main, run as your desktop user. The build
requires an internet connection and a new output directory. Keep both paths
free of spaces and colons. Use `--jobs 1` on a memory-constrained machine.

```sh
git pull --ff-only origin main
/usr/bin/python3 -B tools/sgx545_desktop.py build "$HOME/sgx545-desktop"
```

Wait for `Private desktop build prepared`. A failed build leaves logs in the
output directory. Choose a new directory for a retry and use that path
throughout. There is no module installation, initramfs update, system Mesa
replacement or permanent boot entry. The local modules are unsigned. Stop
if the running kernel requires signed modules.

## Boot and run the complete test

At GRUB select the matching kernel, press **e**, remove `nomodeset` if
present and append these options to the `linux` line for this boot only.

```text
module_blacklist=gma500_gfx modprobe.blacklist=gma3600 systemd.unit=multi-user.target drm.debug=0x1e log_buf_len=4M
```

Boot with **Ctrl+X**. Keep the distinction between the two blacklist options.
The kernel must permit an explicit load of the new gma3600 module. A prior
explicit modules-load or initramfs configuration can still claim the GPU.
If the loader reports an existing driver, leave it bound and reboot normally.

Log in **on the board's text console** as your usual user. Use a fresh
login on the active VT. SSH and `su` do not transfer the seat to Xorg.
Return to the repository. Optionally monitor `sudo dmesg -wH` over SSH first. Run the
following together, using sudo only for the module loader.

```sh
sudo /usr/bin/python3 -I tools/sgx545_desktop_load.py "$HOME/sgx545-desktop" &&
  /usr/bin/python3 -B tools/sgx545_desktop.py start "$HOME/sgx545-desktop"
```

The loader checks the PCI device, kernel, module digests and firmware hash.
It temporarily selects the staged firmware under `/run` during probe and
restores the firmware search path. The launcher starts Xorg on the current
VT with private Mesa libraries. It saves full `glxinfo` to
`~/sgx545-desktop/glxinfo.txt` and starts Xfce only for the expected direct
renderer. From **Xfce Terminal** run the full command.

```sh
glxinfo
```

Look for these fields among the visuals and extensions.

```text
direct rendering: Yes
OpenGL renderer string: PowerVR SGX545
OpenGL version string: 2.1 Mesa 26.2.5
```

Open your native launcher from this same terminal so it inherits the session
libraries. For Prism use `prismlauncher &`. Launch 1.7.10 in a small window,
around 640×480, Fast graphics, two chunks, clouds and smooth lighting off,
VSync off. Enter a world, press **F3** and check whether terrain, textures
and the HUD update as you move. A title screen alone is insufficient.

While the world is open, go to the repository in a second Xfce terminal.
Run the verifier and return focus to Minecraft. Move around for at least
ten seconds.

```sh
/usr/bin/python3 -B tools/sgx545_desktop.py verify --output "$HOME/sgx545-desktop"
```

The verifier automatically selects a single Java process with the native
LWJGL library. If it cannot identify one unambiguously, use
`ps -C java -o pid,comm,etime` and add the game's PID immediately after
`verify` in the same command.

The verifier checks direct GLX, the exact Gallium library mapped by Java,
and increases in render time and completed 3D jobs on the same Java DRM
client. It ignores the compositor's work. Completed jobs are **not FPS**.
F3 and the visible world are the checks for presentation and usability.
The report leaves `visible_minecraft_confirmed` false for human confirmation.

After sampling Minecraft, the same command runs two small textured GLES2
draws offscreen through X11 EGL. It checks the renderer, rotated colors,
black border and completed SGX jobs for each draw. These jobs belong to a
separate process and cannot contribute to the Minecraft result. The Java
report survives a subsequent GLES2 failure.

Share the observed FPS and what appeared on screen, plus the latest
`~/sgx545-desktop/game-*/report.json` and `glxinfo.txt`, plus `gles2.json` or the
short `gles2.log` on error. Avoid sharing Java
command lines, launcher logs or account tokens. On failure include the first
error, the available GLX output and relevant lines from these commands.

```sh
sudo dmesg | grep -Ei 'sgx|gma3600|drm|firmware|fault|hang' | tail -160
grep -Ei 'glamor|dri3|aiglx|\(EE\)' "$HOME/.local/share/xorg/Xorg.0.log"
```

## Recovery

Exit the game and log out of Xfce. If you set aside the ShadowFB profile,
restore it before returning to the normal desktop.

```sh
sudo mv -n /etc/X11/xorg.conf.d/20-gma3600.conf.sgx-backup /etc/X11/xorg.conf.d/20-gma3600.conf
```

Reboot normally. If the screen freezes,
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
