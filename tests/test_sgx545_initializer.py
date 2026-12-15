# SPDX-License-Identifier: GPL-2.0-only
import hashlib
import importlib.util
import contextlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]


def load(name):
    spec = importlib.util.spec_from_file_location(name, ROOT / "tools" / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


builder = load("sgx545_initializer_build")
runner = load("sgx545_initializer_run")


def content_trace():
    lines = ["RUNTIME bound=1 queried=1 unbound=1 buffers=11 pages=11 errno=0 gpu_execution=disabled", "NATIVE bound=1 restored=1 ccb_bytes=8192 slots=256 read=0 write=0 roundtrip=1 buffers=11 pages=11 gpu_execution=disabled", "HANDOFF validated=1 staged=1 queried=1 aborted=1 buffers=11 pages=11 errno=0 gpu_execution=disabled"]
    lines.append("BOOT_OWNER acquired=1 queried=1 released=1 parent_abi=3 buffers=11 pages=11 errno=0 gpu_execution=disabled")
    lines.append("OWNED_SUMMARY checked=11 buffers=11 pages=11 errno=0 allocator=native_bm")
    lines.append("BM_SUMMARY checked=11 buffers=11 pages=11 errno=0 gpu_execution=disabled")
    for i in range(11):
        lines.append(f"OWNED index={i} handle={0x100+i:08x} address={0xf2000000+i*4096:08x} bytes=4 pages=1 memory_flags=0202420b alignment=4096 owned=1 registered=1 attached=1")
        lines.append(f"BM index={i} handle={0x100+i:08x} original={0xf2000000+i*4096:08x} alias={0xf3000000+i*4096:08x} bytes=4 pages=1 memory_flags=0202420b passes=2 pt_before=1 pt_after=1")
        lines.append(f"CONTENT index={i} handle={0x100+i:08x} bytes=4 address={0xf2000000+i*4096:08x} memory_flags=0202420b "
                     "baseline=12345678 current=12345678 nonzero=1 padding_nonzero=0 changed=0 mapped=0")
        lines.append(f"MAP_RELEASE handle={0x100+i:08x} unmap=1 address={0x70000000+i*4096:08x} bytes=4096")
    lines.append("CONTENT_SUMMARY checked=11 buffers=11 bytes=44 nonzero_bytes=11 populated=11 changed=0 errno=0 mapped=0")
    return "\n".join(lines) + "\n" + startup_trace()


def startup_trace():
    lines = []
    for name in ("part1", "part2", "deinit"):
        lines += [f"SCRIPT_WRITE name={name} index=0 offset=00000100 value=12345678",
                  f"SCRIPT name={name} writes=1 halt=1"]
    lines += ["BOOT_CONTROL task0=00000001 task1=00000002 clock0=00000003 clock1=00000004 status_reg=00000100 status_mask=00000001 cache=00000000"]
    for name, count in (("KICK", 11), ("DATA", 24)):
        lines += [f"BOOT_{name} index={i} value={i:08x}" for i in range(count)]
    return "\n".join(lines) + "\n"


class InitializerTests(unittest.TestCase):
    def test_parent_owner_requires_acquire_query_release_and_matching_handoff(self):
        trace = content_trace()
        handoff = runner.handoff_status(trace)
        self.assertTrue(runner.boot_owner_status(trace, handoff)["verified"])
        for old, new in (("released=1", "released=0"), ("parent_abi=3", "parent_abi=2"),
                         ("parent_abi=3 buffers=11", "parent_abi=3 buffers=12"),
                         ("pages=11 errno=0 gpu_execution=disabled", "pages=11 errno=5 gpu_execution=disabled")):
            self.assertFalse(runner.boot_owner_status(trace.replace(old, new), handoff)["verified"])
        self.assertFalse(runner.boot_owner_status("", handoff)["verified"])
        self.assertFalse(runner.boot_owner_status(trace + trace, handoff)["verified"])
        self.assertEqual(runner.first_failed_request("BRIDGE command=99 in=2068 out=8\nBOOT_OWNER acquired=0 queried=0 released=0 parent_abi=3 buffers=15 pages=36 errno=95 gpu_execution=disabled\n")["phase"], "boot_owner")
    def test_startup_script_audit_captures_order_values_and_requires_complete_input(self):
        trace = startup_trace()
        result = runner.startup_inputs(trace)
        self.assertTrue(result["complete"])
        self.assertFalse(result["register_policy_reviewed"])
        self.assertFalse(result["hardware_execution_tested"])
        self.assertEqual(result["scripts"]["part1"]["writes"], [{"index": 0, "offset": 256, "value": 0x12345678}])
        self.assertEqual(result["kick"], list(range(11)))
        self.assertNotEqual(result["sha256"], runner.startup_inputs(trace.replace("value=12345678", "value=12345679"))["sha256"])
        for changed in (trace.replace("BOOT_KICK index=0 value=00000000\n", ""),
                        trace.replace("offset=00000100", "offset=00000101"),
                        trace.replace("offset=00000100", "offset=00004000"),
                        trace.replace("SCRIPT name=part1 writes=1 halt=1", "SCRIPT name=part1 writes=2 halt=1"),
                        trace.replace("SCRIPT name=part1 writes=1 halt=1", "SCRIPT name=part1 writes=1 halt=0"),
                        trace.replace("BOOT_DATA index=1 ", "BOOT_DATA index=0 "),
                        trace + "SCRIPT name=part1 writes=1 halt=1\n",
                        trace.replace("BOOT_CONTROL", "MISSING_CONTROL")):
            self.assertFalse(runner.startup_inputs(changed)["complete"])
        self.assertFalse(runner.startup_inputs("")["complete"])

    def test_pinned_package_validation_rejects_tampering_and_length(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "fixture.deb"
            path.write_bytes(b"fixture")
            metadata = {"filename": path.name, "size": 7, "sha256": hashlib.sha256(b"fixture").hexdigest()}
            builder.verify(path, metadata)
            self.assertEqual(builder.obtain(path.parent, metadata, True), path)
            path.write_bytes(b"changed")
            with self.assertRaises(ValueError):
                builder.obtain(path.parent, metadata, True)
            path.unlink()
            with self.assertRaisesRegex(ValueError, "Missing cached"):
                builder.obtain(path.parent, metadata, True)

    def test_existing_output_preserved_before_download(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            (folder / "user-file").write_text("keep")
            with self.assertRaisesRegex(ValueError, "new directory"):
                builder.build(folder, folder / "no-cache", "no-compiler", True)
            self.assertEqual((folder / "user-file").read_text(), "keep")
            self.assertFalse((folder / "no-cache").exists())

    def test_runtime_and_intel_artifact_hashes_are_checked(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            manifest = {"schema": 1, "transport_version": "0.11.0", "artifact_sha256": {}}
            for name in runner.ARTIFACTS:
                file = folder / name
                file.parent.mkdir(parents=True, exist_ok=True)
                file.write_bytes(b"test fixture")
                manifest["artifact_sha256"][name] = hashlib.sha256(file.read_bytes()).hexdigest()
            (folder / "bundle.json").write_text(json.dumps(manifest))
            runner.verify_bundle(folder)
            (folder / "bundle.json").write_text(json.dumps({**manifest, "transport_version": "0.1.0"}))
            with self.assertRaisesRegex(ValueError, "Rebuild.*0.11.0"):
                runner.verify_bundle(folder)
            (folder / "bundle.json").write_text(json.dumps(manifest))
            (folder / "sysroot/lib/i386-linux-gnu/libc.so.6").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "artifact changed"):
                runner.verify_bundle(folder)

    def target(self, root):
        for file, value in {
            "bus/pci/devices/0000:00:02.0/vendor": "0x8086",
            "bus/pci/devices/0000:00:02.0/device": "0x0be1",
            "module/gma3600/version": "1.0.4-sgx-host3",
            "module/gma3600_sgx_services/version": "0.20.0",
            "module/gma3600_sgx_services/parameters/firmware_info":"N",
        }.items():
            p = root / file
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(value + "\n")
        driver = root / "bus/pci/drivers/gma3600"
        driver.mkdir(parents=True)
        (root / "bus/pci/devices/0000:00:02.0/driver").symlink_to(driver)
        status = {"state": "prepared", "devices": "1", "gpu_execution": "disabled", "bridge": "enabled", "pages_live": "4", "allocator": "native_bm", "host_abi": "3", "boot_owners": "0", "parent_leases": "0", "owner_errors": "0"}
        status.update({key: "0" for key in ("blocked_hw_accesses", "init_ran", "files", "connections", "bridge_errors",
            "heap_handles", "init_running", "buffers", "buffer_pages", "buffer_maps", "buffer_errors", "map_leases",
            "device_allocations", "device_pages", "device_errors", "stages", "staged_buffers", "staged_pages", "stage_errors", "native_bindings", "native_errors", "bm_errors", "bm_allocations", "bm_pages")})
        p = root / "bus/auxiliary/devices/gma3600.sgx.0/services"
        p.parent.mkdir(parents=True)
        return p, status

    def write_status(self, path, status):
        path.write_text(" ".join(key + "=" + value for key, value in status.items()) + "\n")

    def test_capture_requires_fresh_prepare_only_services(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path, status = self.target(root)
            self.write_status(path, status)
            self.assertEqual(runner.check_capture_target(root, "x86_64", 0)["services_version"], "0.20.0")
            for version in ("0.21.0", "0.22.0", "0.23.0"):
                (root / "module/gma3600_sgx_services/version").write_text(version + "\n")
                self.assertEqual(runner.check_capture_target(root, "x86_64", 0)["services_version"], version)
            for key, value in (("init_ran", "1"), ("gpu_execution", "enabled"), ("pages_live", "24"),
                               ("buffer_maps", "1"), ("stage_errors", "1"), ("blocked_hw_accesses", "1"),
                               ("allocator", "mmu"), ("bm_allocations", "1"), ("bm_pages", "1"),
                               ("boot_owners", "1"), ("parent_leases", "1"), ("owner_errors", "1")):
                self.write_status(path, {**status, key: value})
                with self.assertRaisesRegex(ValueError, "fresh, idle"):
                    runner.check_capture_target(root, "x86_64", 0)
            self.write_status(path, status)
            self.assertTrue(runner.clean_status({**status, "init_ran": "1"}))
            self.assertFalse(runner.clean_status({**status, "stages": "1"}))
            self.assertFalse(runner.clean_status({}))

    def test_live_requires_both_flags_and_fresh_unsealed_child(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path, status = self.target(root)
            status.update(live_state="0", live_sealed="0")
            self.write_status(path, status)
            flag = root / "module/gma3600_sgx_services/parameters/firmware_boot"
            flag.parent.mkdir(parents=True, exist_ok=True)
            flag.write_text("N")
            # CPU capture can never be armed by an inherited environment variable.
            runner.check_capture_target(root, "x86_64", 0)
            with self.assertRaisesRegex(ValueError, "firmware_boot=1"):
                runner.check_capture_target(root, "x86_64", 0, firmware_boot=True)
            flag.write_text("Y")
            runner.check_capture_target(root, "x86_64", 0, firmware_boot=True)
            self.write_status(path, {**status, "live_sealed": "1"})
            with self.assertRaisesRegex(ValueError, "reboot"):
                runner.check_capture_target(root, "x86_64", 0, firmware_boot=True)

    def test_live_result_requires_kernel_completion_fault_free_and_retained_ownership(self):
        status = {"state": "prepared", "gpu_execution": "experimental", "files": "0", "connections": "1", "init_running": "0",
                  "native_bindings": "1", "stages": "1", "staged_buffers": "15", "staged_pages": "36", "buffers": "15", "buffer_pages": "36",
                  "buffer_maps": "0", "map_leases": "0", "device_allocations": "15", "device_pages": "36", "bm_allocations": "15", "bm_pages": "36",
                  "boot_owners": "1", "parent_leases": "1", "blocked_hw_accesses": "0", "live_sealed": "1",
                  "live_phase": "9", "live_state": "2", "live_error": "0", "live_status": "00000001", "live_bif": "00000000", "live_fault": "00000000"}
        status.update({k: "0" for k in ("bridge_errors", "buffer_errors", "device_errors", "stage_errors", "native_errors", "bm_errors", "owner_errors")})
        trace = "LIVE_BOOT state=2 sealed=1 init_status=00000001 writes=45 polls=1 error=0 reset_error=0 bif_status=00000000 bif_fault=00000000 event_status=00000000 event_status2=00000000"
        result = runner.live_boot_status(trace, status)
        self.assertTrue(result["init_complete"] and result["resources_retained"] and result["reboot_required"])
        self.assertEqual(result["phase"], "poll")
        self.assertFalse(runner.clean_status(status, require_owner=True))
        for key, value in (("live_status", "00000000"), ("live_error", "110"), ("live_bif", "00000001"), ("native_bindings", "0"), ("parent_leases", "0")):
            result = runner.live_boot_status(trace, {**status, key:value})
            self.assertFalse(result["init_complete"])
            self.assertTrue(result["reboot_required"])
        result = runner.live_boot_status(trace, {"status_error":"device detached"})
        self.assertTrue(result["resources_retained"] and result["reboot_required"])
        self.assertFalse(result["init_complete"])
        result = runner.live_boot_status("", status) # lost copyout/timeout still retains
        self.assertTrue(result["resources_retained"] and result["reboot_required"])
        self.assertFalse(result["init_complete"])
        self.assertEqual(runner.live_boot_status("", {})["outcome"], "firmware_boot_result_unknown")

    def test_firmware_info_requires_matching_module_opt_in(self):
        with tempfile.TemporaryDirectory() as directory:
            root=Path(directory);path,status=self.target(root)
            status.update(live_state="0",live_sealed="0");self.write_status(path,status)
            boot=root/"module/gma3600_sgx_services/parameters/firmware_boot"
            boot.write_text("Y")
            with self.assertRaisesRegex(ValueError,"firmware_info=1"):
                runner.check_capture_target(root,"x86_64",0,True,True)
            flag=boot.with_name("firmware_info");flag.write_text("Y")
            runner.check_capture_target(root,"x86_64",0,True,True)
            with self.assertRaisesRegex(ValueError,"--firmware-info"):
                runner.check_capture_target(root,"x86_64",0,True,False)

    def test_firmware_info_checks_fresh_reply_packet_identity_and_all_sizes(self):
        sizes=[688,480,1224,220,208,60,68,492,56,80,180,68,32]
        raw=[3,0x1000d,0x1150000,0x10711,862890,0x80,0x1000d,0x60218]+sizes
        packet=[0x173,3,0,0xf4006000,0,0,0,0]
        csv=lambda words:",".join("%08x"%v for v in words)
        snapshot={k:"1" for k in ("attempted","issued","complete","polls","read","write","kicker")}
        snapshot.update(error="0",mismatches="00000000",kick="00000ae8",core_id="01150000",core_revision="0001000d",
                        raw=csv(raw),expected=csv(sizes),command=csv(packet))
        trace="INIT2 reserved=00000000 device=00000002 build_options=00060218\nOWNED index=5 handle=0000000b address=f4006000 bytes=84\n"
        trace+="\n".join("STRUCT index=%d supplied=%d required=0"%(i,v) for i,v in enumerate(sizes))
        live={"init_complete":True}
        result=runner.firmware_info_report(snapshot,trace,live)
        self.assertTrue(result["verified"])
        self.assertEqual(result["features"]["software_core_id"],0x80) # preserve enum without guessing its numeric mapping
        self.assertEqual(result["features"]["ddk_build_raw"],862890)
        self.assertTrue(result["software_revision_supplied"])
        changed=raw.copy(); changed[6]=0
        skipped=runner.firmware_info_report({**snapshot,"raw":csv(changed)},trace,live)
        self.assertTrue(skipped["verified"])
        self.assertFalse(skipped["software_revision_supplied"])
        changed=raw.copy(); changed[3:5]=[0,0]
        missing=runner.firmware_info_report({**snapshot,"raw":csv(changed)},trace,live)
        self.assertFalse(missing["verified"])
        self.assertEqual(missing["features"]["ddk_build_raw"],0)
        changed=raw.copy(); changed[7]^=1
        self.assertFalse(runner.firmware_info_report({**snapshot,"raw":csv(changed)},
                                                     trace.replace("60218","60219"),live)["verified"])
        for key,value in (("complete","0"),("read","0"),("kicker","2"),("issued","0"),("error","110"),("mismatches","00000100"),("kick","00000900")):
            self.assertFalse(runner.firmware_info_report({**snapshot,key:value},trace,live)["verified"])
        for i in (1,2,3,4,6,7,*range(8,21)):
            changed=raw.copy();changed[i]^=1
            self.assertFalse(runner.firmware_info_report({**snapshot,"raw":csv(changed)},trace,live)["verified"])
        changed=packet.copy();changed[3]+=4096
        self.assertFalse(runner.firmware_info_report({**snapshot,"command":csv(changed)},trace,live)["verified"])
        self.assertFalse(runner.firmware_info_report(snapshot,trace,{"init_complete":False})["verified"])
        self.assertFalse(runner.firmware_info_report({},trace,live)["verified"])

    def test_capture_rejects_wrong_architecture_privilege_hardware_or_version(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path, status = self.target(root)
            self.write_status(path, status)
            for architecture, uid in (("aarch64", 0), ("x86_64", 1000)):
                with self.assertRaises(ValueError):
                    runner.check_capture_target(root, architecture, uid)
            device = root / "bus/pci/devices/0000:00:02.0/device"
            device.write_text("0x1234\n")
            with self.assertRaisesRegex(ValueError, "verified Intel"):
                runner.check_capture_target(root, "x86_64", 0)
            device.write_text("0x0be1\n")
            (root / "module/gma3600_sgx_services/version").write_text("0.11.0\n")
            with self.assertRaisesRegex(ValueError, "services 0.20.0"):
                runner.check_capture_target(root, "x86_64", 0)

    def test_selftest_command_explicitly_selects_project_owned_fixture(self):
        bundle = Path("/bundle")
        selftest = runner.command(bundle, True, Path("/qemu-i386"))
        self.assertEqual(selftest[0], "/qemu-i386")
        self.assertEqual(selftest[-1], "--selftest")
        capture = runner.command(bundle)
        self.assertEqual(capture[0], "/bundle/sysroot/lib/i386-linux-gnu/ld-2.15.so")
        self.assertNotIn("--selftest", capture)
        self.assertEqual(capture[2], "/bundle/lib:/bundle/sysroot/lib/i386-linux-gnu")

    def test_handoff_report_requires_complete_cpu_cycle(self):
        line = "HANDOFF validated=1 staged=1 queried=1 aborted=1 buffers=11 pages=11 errno=0 gpu_execution=disabled\n"
        self.assertTrue(runner.handoff_status(line)["cpu_cycle_passed"])
        self.assertIsNone(runner.handoff_status("BRIDGE command=6 in=24 out=76\n"))
        for old, new in (("queried=1", "queried=0"), ("aborted=1", "aborted=0"),
                         ("errno=0", "errno=5"), ("buffers=11", "buffers=8"),
                         ("pages=11", "pages=1")):
            self.assertFalse(runner.handoff_status(line.replace(old, new))["cpu_cycle_passed"])
        failed = line.replace("errno=0", "errno=5")
        self.assertFalse(runner.handoff_status(line + failed)["cpu_cycle_passed"])

    def test_first_failure_preserves_observed_allocation_and_ignores_cleanup(self):
        trace = ("BRIDGE command=6 in=24 out=76\n"
                 "ALLOC heap=00000004 flags=0002004f bytes=8328 alignment=32\n"
                 "RESULT command=6 payload_error=0\n"
                 "BRIDGE command=6 in=24 out=76\n"
                 "ALLOC heap=00000003 flags=00000009 bytes=53096 alignment=8\n"
                 "RESULT command=6 errno=95\n"
                 "BRIDGE command=68 in=8 out=8\nRESULT command=68 payload_error=129\n")
        self.assertEqual(runner.first_failed_request(trace), {
            "command": 6, "input_bytes": 24, "output_bytes": 76,
            "heap_handle": 3, "flags": 9, "bytes": 53096, "alignment": 8, "errno": 95})
        self.assertIsNone(runner.first_failed_request("BRIDGE command=6 in=24 out=76\nRESULT command=6 payload_error=0\n"))
        self.assertEqual(runner.first_failed_request("BRIDGE command=27 in=8 out=16\nBLOCK bridge command=27\n")["unsupported"], True)
        handoff = "BRIDGE command=99 in=2068 out=8\nHANDOFF validated=0 staged=0 queried=0 aborted=0 buffers=0 pages=0 errno=71 gpu_execution=disabled\n"
        self.assertEqual(runner.first_failed_request(handoff)["phase"], "cpu_handoff")
        self.assertIsNone(runner.first_failed_request(handoff.replace("errno=71", "errno=0")))

    def test_content_report_requires_all_buffers_stable_and_consistent(self):
        trace = content_trace()
        handoff = runner.handoff_status(trace)
        result = runner.content_status(trace, handoff)
        self.assertTrue(result["verified"])
        self.assertEqual(len(result["buffers"]), 11)
        self.assertEqual(result["summary"]["nonzero_bytes"], 11)
        for old, new in (("current=12345678", "current=12345679"), ("changed=0", "changed=1"),
                         ("handle=00000101", "handle=00000100"), ("bytes=44", "bytes=45"),
                         ("nonzero=1", "nonzero=5"), ("errno=0", "errno=5")):
            content_trace_only = "\n".join(line for line in trace.splitlines() if not line.startswith(("BM", "OWNED")))
            changed = content_trace_only.replace(old, new, 1) if old != "errno=0" else content_trace_only.replace("changed=0 errno=0 mapped=0", "changed=0 errno=5 mapped=0")
            self.assertFalse(runner.content_status(changed, runner.handoff_status(changed))["verified"])
        partial = "\n".join(line for line in trace.splitlines() if not line.startswith("CONTENT index=10 "))
        self.assertFalse(runner.content_status(partial, handoff)["verified"])
        self.assertFalse(runner.content_status("", handoff)["verified"])

    def test_native_cycle_requires_restored_empty_ring_and_matching_stage(self):
        trace = content_trace()
        handoff = runner.handoff_status(trace)
        self.assertTrue(runner.native_cycle_status(trace, handoff)["verified"])
        for old, new in (("bound=1", "bound=0"), ("restored=1", "restored=0"), ("slots=256", "slots=128"),
                         ("read=0 write=0", "read=0 write=1"), ("read=0 write=0", "read=256 write=256"),
                         ("roundtrip=1", "roundtrip=0"), ("ccb_bytes=8192", "ccb_bytes=32"),
                         ("buffers=11 pages=11", "buffers=10 pages=11")):
            self.assertFalse(runner.native_cycle_status(next(line for line in trace.splitlines() if line.startswith("NATIVE ")).replace(old, new, 1), handoff)["verified"])
        self.assertFalse(runner.native_cycle_status("", handoff)["verified"])
        self.assertFalse(runner.native_cycle_status(trace + trace, handoff)["verified"])
        self.assertFalse(runner.native_cycle_status(trace + "NATIVE errno=5\n", handoff)["verified"])
        failure = runner.first_failed_request("BRIDGE command=99 in=2068 out=8\nNATIVE errno=5\n")
        self.assertEqual(failure["phase"], "native_cpu_cycle")
        self.assertEqual(failure["errno"], 5)

    def test_native_runtime_requires_retention_query_and_cleanup(self):
        trace = content_trace(); handoff = runner.handoff_status(trace)
        self.assertTrue(runner.native_runtime_status(trace, handoff)["verified"])
        for old, new in (("bound=1", "bound=0"), ("queried=1", "queried=0"), ("unbound=1", "unbound=0"),
                         ("buffers=11", "buffers=10"), ("pages=11", "pages=39"), ("errno=0", "errno=5")):
            self.assertFalse(runner.native_runtime_status(trace.replace(old, new, 1), handoff)["verified"])
        self.assertFalse(runner.native_runtime_status("", handoff)["verified"])
        self.assertFalse(runner.native_runtime_status(trace + trace, handoff)["verified"])
        self.assertEqual(runner.first_failed_request("BRIDGE command=99 in=2068 out=8\nRUNTIME bound=1 queried=0 unbound=1 buffers=11 pages=11 errno=5 gpu_execution=disabled\n")["phase"], "native_runtime")

    def test_native_bm_requires_matching_buffers_reuse_and_retirement(self):
        trace = content_trace(); handoff = runner.handoff_status(trace)
        contents = runner.content_status(trace, handoff)
        self.assertTrue(runner.bm_status(trace, handoff, contents)["verified"])
        bm_lines = "\n".join(line for line in trace.splitlines() if line.startswith("BM"))
        for old, new in (("alias=f3000000", "alias=f2000000"), ("alias=f3000000", "alias=f3000001"),
                         ("passes=2", "passes=1"), ("pt_after=1", "pt_after=2"), ("bytes=4", "bytes=8"),
                         ("pages=1 ", "pages=2 "), ("handle=00000100", "handle=00000101"), ("errno=0", "errno=5")):
            self.assertFalse(runner.bm_status(bm_lines.replace(old, new, 1), handoff, contents)["verified"])
        self.assertFalse(runner.bm_status("", handoff, contents)["verified"])
        self.assertFalse(runner.bm_status(bm_lines + "\n" + bm_lines, handoff, contents)["verified"])
        self.assertEqual(runner.first_failed_request("BRIDGE command=99 in=2068 out=8\nBM_SUMMARY checked=3 buffers=11 pages=3 errno=5 gpu_execution=disabled\n")["phase"], "native_bm")

    def test_native_original_ownership_requires_handles_alignment_and_matching_content(self):
        trace = content_trace(); handoff = runner.handoff_status(trace)
        contents = runner.content_status(trace, handoff)
        self.assertTrue(runner.ownership_status(trace, handoff, contents)["verified"])
        owned = "\n".join(line for line in trace.splitlines() if line.startswith("OWNED"))
        for old, new in (("owned=1", "owned=0"), ("registered=1", "registered=0"), ("attached=1", "attached=0"),
                         ("alignment=4096", "alignment=8192"), ("address=f2000000", "address=f3000000"),
                         ("bytes=4", "bytes=8"), ("handle=00000100", "handle=00000101"), ("errno=0", "errno=5")):
            # Pick index 1 for alignment, whose GPU address is not 8192-aligned.
            changed = owned.replace("alignment=4096", "alignment=8192", 2) if old == "alignment=4096" else owned.replace(old, new, 1)
            self.assertFalse(runner.ownership_status(changed, handoff, contents)["verified"])
        self.assertFalse(runner.ownership_status("", handoff, contents)["verified"])
        self.assertFalse(runner.ownership_status(owned + "\n" + owned, handoff, contents)["verified"])
        failure = runner.first_failed_request("BRIDGE command=99 in=2068 out=8\nOWNED_SUMMARY checked=3 buffers=11 pages=3 errno=5 allocator=native_bm\n")
        self.assertEqual(failure["phase"], "native_ownership")

    def test_mapping_release_requires_kernel_observed_unmapped_buffers(self):
        trace = content_trace()
        contents = runner.content_status(trace, runner.handoff_status(trace))
        self.assertTrue(runner.mapping_release_status(trace, contents)["all_staged_cpu_mappings_released"])
        for old, new in (("unmap=1", "unmap=0"), ("address=70000000", "address=70000001"),
                         ("bytes=4096", "bytes=8192"), ("MAP_RELEASE handle=00000101", "MAP_RELEASE handle=00000100")):
            self.assertFalse(runner.mapping_release_status(trace.replace(old, new, 1), contents)["all_staged_cpu_mappings_released"])
        mapped = trace.replace("changed=0 mapped=0", "changed=0 mapped=1", 1).replace("errno=0 mapped=0", "errno=0 mapped=1")
        updated = runner.content_status(mapped, runner.handoff_status(mapped))
        self.assertTrue(updated["verified"])
        self.assertFalse(runner.mapping_release_status(mapped, updated)["all_staged_cpu_mappings_released"])
        missing = "\n".join(line for line in trace.splitlines() if not line.startswith("MAP_RELEASE "))
        self.assertFalse(runner.mapping_release_status(missing, contents)["all_staged_cpu_mappings_released"])

    def test_capture_reserves_report_before_execution_and_records_timeout(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            status_path, status = self.target(folder / "sys")
            report = folder / "report.json"
            argv = ["run", "--bundle", str(folder), "--capture", "--report", str(report)]
            manifest = {"transport_version": "0.11.0", "artifact_sha256": {"fixture": "mock"}}
            def child(*args, **kwargs):
                self.assertEqual(json.loads(report.read_text())["outcome"], "capture_pending")
                self.assertNotIn("LD_PRELOAD", kwargs["env"])
                return runner.subprocess.CompletedProcess(args[0], 3, "", "BRIDGE command=6 in=24 out=76\n")
            with patch.object(runner, "verify_bundle", return_value=manifest), \
                 patch.object(runner, "check_capture_target", return_value={"status": status}), \
                 patch.object(runner, "services_status", return_value={**status, "init_ran": "1"}), \
                 patch.object(runner.sys, "argv", argv), \
                 patch.object(runner.subprocess, "run", side_effect=child) as run, \
                 contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(runner.main(), 0)
                result = json.loads(report.read_text())
                self.assertEqual(result["bridge_commands"], [6])
                self.assertTrue(result["resources_clean"])
                self.assertIsNone(result["handoff"])
                run.reset_mock()
                with self.assertRaises(SystemExit):
                    runner.main()  # Existing reports must never be overwritten.
                run.assert_not_called()
                argv[-1] = str(folder / "handoff.json")
                run.side_effect = None
                run.return_value = runner.subprocess.CompletedProcess([], 3, "", content_trace())
                self.assertEqual(runner.main(), 0)
                result = json.loads(Path(argv[-1]).read_text())
                self.assertEqual(result["outcome"], "boot_owner_verified_with_clean_resources")
                self.assertTrue(result["handoff"]["cpu_cycle_passed"])
                self.assertTrue(result["contents"]["verified"])
                self.assertTrue(result["mapping_releases"]["all_staged_cpu_mappings_released"])
                self.assertTrue(result["native_cycle"]["verified"])
                argv[-1] = str(folder / "missing-native.json")
                run.return_value = runner.subprocess.CompletedProcess([], 3, "", "\n".join(
                    line for line in content_trace().splitlines() if not line.startswith("NATIVE ")))
                self.assertEqual(runner.main(), 1)
                self.assertEqual(json.loads(Path(argv[-1]).read_text())["outcome"], "inspect_report")
                argv[-1] = str(folder / "missing-runtime.json")
                run.return_value = runner.subprocess.CompletedProcess([], 3, "", "\n".join(
                    line for line in content_trace().splitlines() if not line.startswith("RUNTIME ")))
                self.assertEqual(runner.main(), 1)
                self.assertEqual(json.loads(Path(argv[-1]).read_text())["outcome"], "inspect_report")
                run.return_value = runner.subprocess.CompletedProcess([], 3, "", content_trace())
                argv[-1] = str(folder / "missing-bm.json")
                run.return_value = runner.subprocess.CompletedProcess([], 3, "", "\n".join(
                    line for line in content_trace().splitlines() if not line.startswith("BM")))
                self.assertEqual(runner.main(), 1)
                self.assertEqual(json.loads(Path(argv[-1]).read_text())["outcome"], "inspect_report")
                run.return_value = runner.subprocess.CompletedProcess([], 3, "", content_trace())
                argv[-1] = str(folder / "missing-ownership.json")
                run.return_value = runner.subprocess.CompletedProcess([], 3, "", "\n".join(
                    line for line in content_trace().splitlines() if not line.startswith("OWNED")))
                self.assertEqual(runner.main(), 1)
                self.assertEqual(json.loads(Path(argv[-1]).read_text())["outcome"], "inspect_report")
                run.return_value = runner.subprocess.CompletedProcess([], 3, "", content_trace())
                argv[-1] = str(folder / "dirty-handoff.json")
                with patch.object(runner, "services_status", return_value={**status, "stages": "1"}):
                    self.assertEqual(runner.main(), 1)
                self.assertEqual(json.loads(Path(argv[-1]).read_text())["outcome"], "inspect_report")
                argv[-1] = str(folder / "timeout.json")
                run.side_effect = runner.subprocess.TimeoutExpired("fixture", 25, output=b"partial", stderr=b"stopped")
                self.assertEqual(runner.main(), 1)
                result = json.loads(Path(argv[-1]).read_text())
                self.assertEqual(result["outcome"], "inspect_report")
                self.assertIsNone(result["initializer_process_exit"])
                self.assertEqual(result["stdout"], "partial")


if __name__ == "__main__":
    unittest.main()
