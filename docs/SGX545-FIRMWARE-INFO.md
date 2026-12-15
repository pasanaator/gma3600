# Fixed SGX545 firmware identity and size query

Versions: **host3 / services 0.20.0 / private transport 0.11.0**.
The [Atom firmware boot](../research/sgx545/d2500hn-firmware-boot.json) passed:
`INIT_COMPLETE`, two polls, no reset error and no BIF fault requests. Retained
resources and the legacy initializer's failure return were expected. The user
did not check the VGA desktop during that test.

This checkpoint adds one fixed diagnostic after boot. It remains untested on
hardware. It does not enable rendering, a general submit API, IRQ handling,
legacy power callbacks, recovery timers or accelerated EGL.

## Request and ownership

Load with `firmware_boot=1 firmware_info=1`, then use both `--firmware-boot` and
`--firmware-info` in the capture runner. The runner checks the module parameter
matches its requested mode before invoking the initializer. Both parameters
remain off by default. With `firmware_info=0`, boot-only operation remains.

After a successful sealed boot the kernel publishes exactly one zero-initialized
32-byte `GETMISCINFO` command in the existing CCB. It uses the validated original
handler address (`host_kick[6]=0x173`) and the retained misc buffer's own GPU VA.
The request asks for the structure-size vector. Userspace supplies no command,
new GPU address or CPU pointer. The kernel acknowledges only idle/APM host flags,
orders the packet before its write index, advances the original event kicker,
and issues the appropriate one-shot queue kick. The actual DDK compile-time
errata select EVENT_KICK or EVENT_KICK2; this is separate from the startup kick.
Only the existing table/directory cache-invalidate flags are accepted.

The kernel polls for both a fresh READY reply and CCB read-index consumption,
with a separate 500 ms deadline and 10,000-poll cap. Unexpected flags, indices,
faults, lost hardware, a timeout or incompatibility cause containment and retained
ownership. As with the boot trial, a deadline cannot interrupt a stuck bus
transaction. There is no retry or unseal API. All original pages/PTEs, page
directory/reset pages, native binding, modules and parent lease remain pinned
until reboot, on success or failure.

## Interpreting the reply

The original Intel layout is 84 bytes: flags, seven feature words, 13 sizes.
Compile-only assertions check the original Intel and compatibility headers.
The packet format and host-control acknowledgement offset are also checked.

The cached `firmware_info` sysfs file records the complete raw reply, original
size vector, fixed packet, hardware ID/revision, kick offset, CCB offsets,
completion, error and mismatch mask. Reading it performs no MMIO or queue work.
The runner independently checks the packet, trace metadata, identities, exact
build options, all 13 sizes and sealed ownership before reporting
`firmware_info_verified_resources_retained`.

The current check follows Intel 20120717 `SGXDevInitCompatCheck` and
`SGXGetMiscInfoUkernel` in `services4/srvkm/devices/sgx/sgxinit.c`.
The host clears the feature record before the kick. Firmware must supply
DDK version `0x10711`, build `862890` and the initializer's exact build
options `0x60218`. The host supplies version and build only for the separate
`DRIVER_SGXREV` request. The cached raw reply is preserved on mismatch.
The package hashes provide independent evidence of the input artifacts.

Hardware revision and ID must match both the registers and the D2500HN
values `0x0001000d` and `0x01150000`. Intel permits firmware to omit the
software revision by setting it to zero. Any supplied software revision
must match the hardware revision. The software core ID remains a raw enum.

Mismatch bits 0 through 4 record hardware revision, hardware ID, DDK
version or build, software revision and build options respectively.
Bits 8 through 20 record individual size mismatches. A completed reply
with any mismatch blocks submission. Positive `error` values are Linux
errno numbers. Matching layouts still require i386-to-native translation.

## Atom procedure

**Reboot after the previous sealed 0.19.1 test before loading this child.** Do not
rmmod or force removal of that owner. Keep SSH available and watch whether VGA
stays responsive during the new test. Build from the repository:

```sh
git pull --ff-only
bash tests/run.sh
sgx_build="$HOME/Desktop/gma3600-sgx-info20-$(date +%Y%m%d-%H%M%S)"
python3 tools/sgx545_hybrid_build.py \
  --kdir "/lib/modules/$(uname -r)/build" \
  --source "$HOME/.cache/gma3600/openpvrsgx" \
  --sgx-rev 10131 --output "$sgx_build"
```

Reuse the existing private 0.11.0 initializer bundle; no rebuild is required:

```sh
init_build="$HOME/Desktop/gma3600-sgx-live19-20261127-182135-initializer"
```

Reuse your working host3 display parent if already loaded. If the baseline boot
has no gma3600 loaded, use the host output from this build as before:

```sh
if [ ! -d /sys/module/gma3600 ]; then
  sudo modprobe -a drm_kms_helper drm_ttm_helper drm_display_helper i2c_algo_bit
  sudo insmod "$sgx_build/host/gma3600.ko" refclk=27000 sgx_host=1
fi
cat /sys/module/gma3600/version
sudo insmod "$sgx_build/core/gma3600_sgx_services.ko" \
  prepare=1 bridge=1 native_bm=1 firmware_boot=1 firmware_info=1
cat /sys/module/gma3600_sgx_services/version
```

Expect `1.0.4-sgx-host3` and `0.20.0`. Stop on a load failure or wrong version.
Do not load the identification probe or another services child alongside it.
Run one attempt and save the cached diagnostics:

```sh
sudo python3 tools/sgx545_initializer_run.py \
  --bundle "$init_build" --capture --firmware-boot --firmware-info \
  --report "$init_build/firmware-info-report-0200.json"
cat /sys/bus/auxiliary/devices/gma3600.sgx.*/services \
  | tee "$init_build/services-after-0200.txt"
cat /sys/bus/auxiliary/devices/gma3600.sgx.*/firmware_info \
  | tee "$init_build/firmware-info-after-0200.txt"
sudo dmesg > "$init_build/kernel-after-0200.log"
```

Send the four files and describe VGA/desktop responsiveness, then reboot.
Do not unload or retry after this hardware attempt, even if the reply is lost
or reports failure. The private path still does not advertise complete legacy
initialization success, so its legacy return is not the query's verdict.

Software validation is recorded in
[firmware-info-6.12-build.json](../research/sgx545/firmware-info-6.12-build.json).
No proprietary code or kernel module is executed in the cloud.
