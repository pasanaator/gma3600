#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run the project-owned loader selftest, or capture Intel initializer requests.

Real capture is restricted to the user's supported Intel board with fresh,
services. Hardware access requires both --firmware-boot and firmware_boot=1.
This helper never loads modules; a sealed live attempt requires a reboot.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys

ARTIFACTS = {"sgx545-initializer", "lib/libdrm.so.2", "lib/libsrv_init.so", "lib/libsrv_um.so",
             "lib/libsgx545_initializer_fixture.so"}
ARTIFACTS.update("sysroot/lib/i386-linux-gnu/" + name for name in
                 ("ld-2.15.so", "libc.so.6", "libdl.so.2", "libpthread.so.0", "librt.so.1"))


def verify_bundle(bundle):
    manifest = json.loads((bundle / "bundle.json").read_text())
    hashes = manifest["artifact_sha256"]
    if manifest.get("transport_version") != "0.11.0":
        raise ValueError("Rebuild the initializer bundle with the current helper; transport 0.11.0 is required")
    if manifest.get("schema") != 1 or set(hashes) != ARTIFACTS:
        raise ValueError("Unknown/incomplete initializer bundle")
    for name, expected in hashes.items():
        if hashlib.sha256((bundle / name).read_bytes()).hexdigest() != expected:
            raise ValueError("Bundle artifact changed: " + name)
    return manifest


def services_status(sysroot=Path("/sys")):
    files = list((sysroot / "bus/auxiliary/devices").glob("gma3600.sgx.*/services"))
    if len(files) != 1:
        raise ValueError("Expected one loaded SGX services child")
    text = files[0].read_text().strip()
    return {item.split("=", 1)[0]: item.split("=", 1)[1] for item in text.split()}


def check_capture_target(sysroot=Path("/sys"), architecture=None, uid=None, firmware_boot=False, firmware_info=False):
    if (platform.machine() if architecture is None else architecture) != "x86_64":
        raise ValueError("Real capture requires Debian amd64 on the Intel Atom")
    if (os.geteuid() if uid is None else uid) != 0:
        raise ValueError("Capture needs sudo for the existing privileged initializer bridge")
    pci = sysroot / "bus/pci/devices/0000:00:02.0"
    if (pci / "vendor").read_text().strip() != "0x8086" or (pci / "device").read_text().strip() != "0x0be1":
        raise ValueError("Real initializer execution is restricted to the verified Intel GMA3600")
    if (pci / "driver").resolve().name != "gma3600":
        raise ValueError("PCI display parent must be gma3600")
    host = (sysroot / "module/gma3600/version").read_text().strip()
    child = (sysroot / "module/gma3600_sgx_services/version").read_text().strip()
    if host != "1.0.4-sgx-host3" or child not in ("0.20.0", "0.21.0", "0.22.0", "0.23.0"):
        raise ValueError("Capture requires host3 and services 0.20.0, 0.21.0, 0.22.0 or 0.23.0")
    if firmware_boot:
        flag = sysroot / "module/gma3600_sgx_services/parameters/firmware_boot"
        if flag.read_text().strip() not in ("Y", "1"):
            raise ValueError("Live boot requires loading the services child with firmware_boot=1")
    if firmware_boot:
        flag = sysroot / "module/gma3600_sgx_services/parameters/firmware_info"
        armed = flag.read_text().strip() in ("Y", "1")
        if armed != firmware_info:
            raise ValueError("--firmware-info must match the loaded firmware_info=1 parameter")
    status = services_status(sysroot)
    if firmware_boot and any(status.get(key) != "0" for key in ("live_state", "live_sealed")):
        raise ValueError("Live boot requires a fresh child; a sealed attempt requires reboot")
    required = {"state": "prepared", "devices": "1", "gpu_execution": "disabled", "bridge": "enabled", "allocator": "native_bm",
                "pages_live": "4", "blocked_hw_accesses": "0", "init_ran": "0", "host_abi": "3", "boot_owners": "0", "parent_leases": "0", "owner_errors": "0"}
    required.update({key: "0" for key in ("files", "connections", "bridge_errors", "heap_handles", "init_running",
                    "buffers", "buffer_pages", "buffer_maps", "buffer_errors", "map_leases", "device_allocations", "device_pages",
                    "device_errors", "stages", "staged_buffers", "staged_pages", "stage_errors", "native_bindings", "native_errors", "bm_errors", "bm_allocations", "bm_pages")})
    if any(status.get(key) != value for key, value in required.items()):
        raise ValueError("Services must use native_bm=1 and be fresh, idle and prepare-only; unload/reload the child after any initializer test")
    return {"parent_version": host, "services_version": child, "status": status}


def clean_status(status, require_owner=False):
    expected = {"state": "prepared", "gpu_execution": "disabled", "blocked_hw_accesses": "0", "pages_live": "4", "allocator": "native_bm"}
    expected.update({key: "0" for key in ("files", "connections", "bridge_errors", "heap_handles", "init_running",
                    "buffers", "buffer_pages", "buffer_maps", "buffer_errors", "map_leases", "device_allocations", "device_pages",
                    "device_errors", "stages", "staged_buffers", "staged_pages", "stage_errors", "native_bindings", "native_errors", "bm_errors", "bm_allocations", "bm_pages")})
    if require_owner:
        expected.update({"host_abi": "3", "boot_owners": "0", "parent_leases": "0", "owner_errors": "0"})
    return all(status.get(key) == value for key, value in expected.items())


def live_boot_status(stderr, after):
    """Use saved result plus independent sysfs ownership; never infer boot from exit code."""
    matches = re.findall(r"^LIVE_BOOT state=(\d+) sealed=([01]) init_status=([0-9a-f]{8}) writes=(\d+) polls=(\d+) "
                         r"error=(\d+) reset_error=(\d+) bif_status=([0-9a-f]{8}) bif_fault=([0-9a-f]{8}) "
                         r"event_status=([0-9a-f]{8}) event_status2=([0-9a-f]{8})$", stderr, re.M)
    keys = ("state", "sealed", "init_status", "writes", "polls", "error", "reset_error", "bif_status", "bif_fault", "event_status", "event_status2")
    result = dict(zip(keys, (int(v, 16 if i in (2, 7, 8, 9, 10) else 10) for i, v in enumerate(matches[0])))) if len(matches) == 1 else {}
    retained = after.get("live_sealed") == "1" or bool(result and result["sealed"])
    expected = {"state": "prepared", "gpu_execution": "experimental", "files": "0", "connections": "1", "init_running": "0",
                "native_bindings": "1", "stages": "1", "staged_buffers": "15", "staged_pages": "36", "buffers": "15", "buffer_pages": "36",
                "buffer_maps": "0", "map_leases": "0", "device_allocations": "15", "device_pages": "36", "bm_allocations": "15", "bm_pages": "36",
                "boot_owners": "1", "parent_leases": "1", "blocked_hw_accesses": "0"}
    expected.update({key: "0" for key in ("bridge_errors", "buffer_errors", "device_errors", "stage_errors", "native_errors", "bm_errors", "owner_errors")})
    ownership_ok = retained and all(after.get(k) == v for k, v in expected.items())
    agrees = bool(result and all(after.get(k) == value for k, value in {
        "live_state": str(result["state"]), "live_error": str(result["error"]), "live_status": "%08x" % result["init_status"],
        "live_bif": "%08x" % result["bif_status"], "live_fault": "%08x" % result["bif_fault"]}.items()))
    complete = bool(ownership_ok and agrees and result["sealed"] == 1 and result["state"] == 2 and
                    result["init_status"] & 1 and not result["error"] and not result["reset_error"] and not result["bif_status"] & 0xffff)
    outcome = ("firmware_init_complete_resources_retained" if complete else "firmware_boot_failed_resources_retained" if retained
               else "firmware_boot_failed_before_seal" if result and not result["sealed"] else "firmware_boot_result_unknown")
    phases = ("validate", "acquire", "verify", "clocks", "part1", "reset", "part2", "publish", "kick", "poll")
    phase = after.get("live_phase", "")
    phase_name = phases[int(phase)] if phase.isdecimal() and int(phase) < len(phases) else "unavailable"
    return {"phase": phase_name, "result": result or None, "resources_retained": retained, "retained_ownership_verified": ownership_ok,
            "result_matches_sysfs": agrees, "init_complete": complete, "reboot_required": retained or not result, "outcome": outcome}


def firmware_info_status(sysroot=Path("/sys")):
    files = list((sysroot / "bus/auxiliary/devices").glob("gma3600.sgx.*/firmware_info"))
    if len(files) != 1:
        raise ValueError("Expected one cached firmware_info snapshot")
    return dict(item.split("=", 1) for item in files[0].read_text().split())


def firmware_info_report(snapshot, stderr, live):
    """Interpret the original 84-byte reply without substituting host build IDs."""
    try:
        out = {k: int(snapshot[k], 16 if k in ("mismatches", "kick", "core_id", "core_revision") else 10)
               for k in ("attempted", "issued", "complete", "polls", "error", "mismatches", "kick", "read", "write", "kicker", "core_id", "core_revision")}
        for key, count in (("raw",21), ("expected",13), ("command",8)):
            if not re.fullmatch(r"[0-9a-f]{8}(?:,[0-9a-f]{8}){" + str(count-1) + r"}", snapshot[key]):
                raise ValueError("Malformed " + key)
            out[key] = [int(v,16) for v in snapshot[key].split(",")]
        raw = out["raw"]
        structs = re.findall(r"^STRUCT index=(\d+) supplied=(\d+) required=\d+$", stderr, re.M)
        vector = [int(n) for _, n in structs]
        vector_ok = len(structs)==13 and [int(i) for i,_ in structs]==list(range(13)) and vector==out["expected"]==raw[8:]
        misc = re.findall(r"^OWNED index=5 handle=[0-9a-f]+ address=([0-9a-f]+) ", stderr, re.M)
        options = re.findall(r"^INIT2 reserved=[0-9a-f]+ device=[0-9a-f]+ build_options=([0-9a-f]+)$", stderr, re.M)
        packet = out["command"]
        packet_ok = len(misc)==1 and packet[0]==0x173 and not packet[1]&~3 and packet[3]==int(misc[0],16) and not any(packet[i] for i in (2,4,5,6,7))
        ddk_ok = raw[3:5] == [0x10711, 862890]
        identity_ok = (raw[1] == out["core_revision"] == 0x0001000d
                       and raw[2] == out["core_id"] == 0x01150000
                       and ddk_ok and raw[6] in (0, raw[1])
                       and len(options) == 1 and raw[7] == int(options[0], 16) == 0x60218)
        out["features"] = dict(zip(("core_revision","core_id","ddk_version_raw","ddk_build_raw","software_core_id","software_core_revision","build_options"),raw[1:8]))
        out["structure_sizes_match_initializer"] = vector_ok
        out["identity_matches"] = bool(identity_ok)
        out["software_core_id_encoding"] = "Raw firmware enum; numeric mapping is not defined by the public kernel headers"
        out["packet_verified"] = bool(packet_ok)
        out["verified"] = bool(live and live["init_complete"] and out["attempted"]==out["issued"]==out["complete"]==1 and
                               out["read"]==out["write"]==out["kicker"]==1 and raw[0] in (1,3) and 0<out["polls"]<=10000 and
                               out["kick"] in (0xac8,0xae8) and not out["error"] and not out["mismatches"] and vector_ok and identity_ok and packet_ok)
        out["ddk_build_identity"] = "Firmware reports Intel 1.7.17 build 862890" if ddk_ok else "Firmware version/build mismatch"
        out["software_revision_supplied"] = bool(raw[6])
        return out
    except (KeyError, TypeError, ValueError) as error:
        return {"verified":False, "status_error":str(error), "snapshot":snapshot}


def startup_inputs(stderr):
    """Capture a reviewable boot input set, not permission to execute it.

    Register offsets being in the SGX window proves neither register semantics
    nor safe values. A live executor must enforce its own reviewed policy.
    """
    scripts = {}
    complete = True
    for name, limit in (("part1", 64), ("part2", 64), ("deinit", 16)):
        entries = re.findall(r"^SCRIPT_WRITE name=" + name + r" index=(\d+) offset=([0-9a-f]{8}) value=([0-9a-f]{8})$", stderr, re.M)
        writes = [{"index": int(i), "offset": int(offset, 16), "value": int(value, 16)} for i, offset, value in entries]
        summaries = re.findall(r"^SCRIPT name=" + name + r" writes=(\d+) halt=1$", stderr, re.M)
        valid = len(summaries) == 1 and int(summaries[0]) == len(writes) < limit
        valid = valid and all(w["index"] == i and w["offset"] < 0x4000 and not w["offset"] & 3 for i, w in enumerate(writes))
        scripts[name] = {"writes": writes, "terminated_and_complete": valid}
        complete = complete and valid
    control = re.findall(r"^BOOT_CONTROL task0=([0-9a-f]{8}) task1=([0-9a-f]{8}) clock0=([0-9a-f]{8}) clock1=([0-9a-f]{8}) "
                         r"status_reg=([0-9a-f]{8}) status_mask=([0-9a-f]{8}) cache=([0-9a-f]{8})$", stderr, re.M)
    controls = dict(zip(("task0", "task1", "clock0", "clock1", "status_reg", "status_mask", "cache"),
                        (int(v, 16) for v in control[0]))) if len(control) == 1 else {}
    vectors = {}
    for label, count in (("KICK", 11), ("DATA", 24)):
        matches = re.findall(r"^BOOT_" + label + r" index=(\d+) value=([0-9a-f]{8})$", stderr, re.M)
        vectors[label.lower()] = [int(value, 16) for _, value in matches]
        complete = complete and len(matches) == count and all(int(index) == i for i, (index, _) in enumerate(matches))
    complete = complete and bool(controls) and controls["status_reg"] < 0x4000 and not controls["status_reg"] & 3
    payload = {"scripts": scripts, "control": controls, **vectors}
    digest = hashlib.sha256(json.dumps(payload, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
    return {**payload, "complete": bool(complete), "sha256": digest, "register_policy_reviewed": False,
            "hardware_execution_tested": False}


def handoff_status(stderr):
    matches = re.findall(r"^HANDOFF validated=([01]) staged=([01]) queried=([01]) aborted=([01]) "
                         r"buffers=(\d+) pages=(\d+) errno=(\d+) gpu_execution=disabled$", stderr, re.M)
    if not matches:
        return None
    values = list(map(int, matches[-1]))
    status = dict(zip(("validated", "staged", "queried", "aborted", "buffers", "pages", "errno"), values))
    status["cpu_cycle_passed"] = values[:4] == [1, 1, 1, 1] and values[6] == 0 and 9 <= values[4] <= 27 and values[5] >= values[4]
    return status


def boot_owner_status(stderr, handoff):
    matches = re.findall(r"^BOOT_OWNER acquired=([01]) queried=([01]) released=([01]) parent_abi=(\d+) "
                         r"buffers=(\d+) pages=(\d+) errno=(\d+) gpu_execution=disabled$", stderr, re.M)
    if len(matches) != 1:
        return {"verified": False}
    values = list(map(int, matches[0]))
    result = dict(zip(("acquired", "queried", "released", "parent_abi", "buffers", "pages", "errno"), values))
    result["verified"] = bool(handoff and handoff["cpu_cycle_passed"] and values[:4] == [1, 1, 1, 3] and not values[6]
                              and values[4] == handoff["buffers"] and values[5] == handoff["pages"])
    return result


def first_failed_request(stderr):
    """Describe the first compatibility failure, excluding later cleanup calls."""
    current = None
    for line in stderr.splitlines():
        match = re.fullmatch(r"BRIDGE command=(\d+) in=(\d+) out=(\d+)", line)
        if match:
            current = dict(zip(("command", "input_bytes", "output_bytes"), map(int, match.groups())))
            continue
        if current is None:
            continue
        if current["command"] == 99 and line.startswith("LIVE_BOOT "):
            failure = re.search(r" error=(\d+)", line)
            return {**current, "errno": int(failure[1]), "phase": "firmware_boot"} if failure and int(failure[1]) else None
        owner_error = re.fullmatch(r"BOOT_OWNER .* errno=(\d+) gpu_execution=disabled", line)
        if owner_error and int(owner_error[1]):
            return {**current, "errno": int(owner_error[1]), "phase": "boot_owner"}
        match = re.fullmatch(r"ALLOC heap=([0-9a-f]+) flags=([0-9a-f]+) bytes=(\d+) alignment=(\d+)", line)
        if match and current["command"] == 6:
            current.update(heap_handle=int(match[1], 16), flags=int(match[2], 16),
                           bytes=int(match[3]), alignment=int(match[4]))
        match = re.fullmatch(r"RESULT command=(\d+) (errno|payload_error)=(\d+)", line)
        if match and int(match[1]) == current["command"] and int(match[3]):
            return {**current, match[2]: int(match[3])}
        if line == "BLOCK bridge command=" + str(current["command"]):
            return {**current, "unsupported": True}
        if current["command"] == 99 and re.fullmatch(r"NATIVE errno=\d+", line):
            return {**current, "errno": int(line.split("=")[1]), "phase": "native_cpu_cycle"}
        if current["command"] == 99 and line.startswith(("BM_SUMMARY ", "OWNED_SUMMARY ")):
            failure = re.search(r"errno=(\d+)", line)
            if failure and int(failure[1]):
                return {**current, "errno": int(failure[1]), "phase": "native_ownership" if line.startswith("OWNED_") else "native_bm"}
        if current["command"] == 99 and line.startswith("RUNTIME "):
            runtime = native_runtime_status(line, None)
            if runtime.get("errno"):
                return {**current, "errno": runtime["errno"], "phase": "native_runtime"}
        if current["command"] == 99 and line.startswith("HANDOFF "):
            handoff = handoff_status(line)
            if handoff and handoff["errno"]:
                return {**current, "errno": handoff["errno"], "phase": "cpu_handoff"}
    return None


def content_status(stderr, handoff):
    rows = []
    for match in re.finditer(r"^CONTENT index=(\d+) handle=([0-9a-f]+) bytes=(\d+) address=([0-9a-f]+) memory_flags=([0-9a-f]+) "
                             r"baseline=([0-9a-f]+) current=([0-9a-f]+) nonzero=(\d+) padding_nonzero=(\d+) changed=(\d+) mapped=([01])$", stderr, re.M):
        values = [int(value, 16 if i in (1, 3, 4, 5, 6) else 10) for i, value in enumerate(match.groups())]
        rows.append(dict(zip(("index", "handle", "bytes", "address", "memory_flags", "baseline_hash", "current_hash",
                              "nonzero_bytes", "padding_nonzero", "changed", "mapped"), values)))
    summaries = re.findall(r"^CONTENT_SUMMARY checked=(\d+) buffers=(\d+) bytes=(\d+) nonzero_bytes=(\d+) populated=(\d+) changed=(\d+) errno=(\d+) mapped=(\d+)$", stderr, re.M)
    if not summaries:
        return {"buffers": rows, "summary": None, "verified": False}
    summary = dict(zip(("checked", "buffers", "bytes", "nonzero_bytes", "populated", "changed", "errno", "mapped"), map(int, summaries[-1])))
    verified = bool(handoff and handoff["cpu_cycle_passed"] and not summary["errno"] and not summary["changed"] and
                    summary["checked"] == summary["buffers"] == handoff["buffers"] == len(rows) and
                    [r["index"] for r in rows] == list(range(len(rows))) and
                    len({r["handle"] for r in rows}) == len(rows) and
                    sum(r["bytes"] for r in rows) == summary["bytes"] and
                    sum(r["nonzero_bytes"] for r in rows) == summary["nonzero_bytes"] and
                    sum(r["nonzero_bytes"] != 0 for r in rows) == summary["populated"] and
                    sum(r["mapped"] for r in rows) == summary["mapped"] and
                    all(not r["changed"] and r["baseline_hash"] == r["current_hash"] and
                        0 <= r["nonzero_bytes"] <= r["bytes"] for r in rows))
    return {"buffers": rows, "summary": summary, "verified": verified, "checksum": "FNV-1a-32; change detection only"}


def native_cycle_status(stderr, handoff):
    matches = re.findall(r"^NATIVE bound=([01]) restored=([01]) ccb_bytes=(\d+) slots=(\d+) read=(\d+) write=(\d+) "
                         r"roundtrip=([01]) buffers=(\d+) pages=(\d+) gpu_execution=disabled$", stderr, re.M)
    status = dict(zip(("bound", "restored", "ccb_bytes", "slots", "read_offset", "write_offset", "roundtrip", "buffers", "pages"),
                      map(int, matches[-1]))) if matches else {}
    status["verified"] = bool(len(matches) == 1 and handoff and handoff["cpu_cycle_passed"] and
                              status["bound"] == status["restored"] == status["roundtrip"] == 1 and
                              status["ccb_bytes"] == 8192 and status["slots"] == 256 and
                              0 <= status["read_offset"] == status["write_offset"] < status["slots"] and
                              status["buffers"] == handoff["buffers"] and status["pages"] == handoff["pages"] and
                              not re.search(r"^NATIVE errno=", stderr, re.M))
    return status


def native_runtime_status(stderr, handoff):
    matches = re.findall(r"^RUNTIME bound=([01]) queried=([01]) unbound=([01]) buffers=(\d+) pages=(\d+) errno=(\d+) gpu_execution=disabled$", stderr, re.M)
    status = dict(zip(("bound", "queried", "unbound", "buffers", "pages", "errno"), map(int, matches[-1]))) if matches else {}
    status["verified"] = bool(len(matches) == 1 and handoff and handoff["cpu_cycle_passed"] and
                              status["bound"] == status["queried"] == status["unbound"] == 1 and not status["errno"] and
                              status["buffers"] == handoff["buffers"] and status["pages"] == handoff["pages"])
    return status


def bm_status(stderr, handoff, contents):
    rows = []
    for match in re.finditer(r"^BM index=(\d+) handle=([0-9a-f]+) original=([0-9a-f]+) alias=([0-9a-f]+) bytes=(\d+) pages=(\d+) memory_flags=([0-9a-f]+) passes=(\d+) pt_before=(\d+) pt_after=(\d+)$", stderr, re.M):
        rows.append(dict(zip(("index", "handle", "original_address", "alias_address", "bytes", "pages", "memory_flags", "passes", "pt_before", "pt_after"),
                             (int(v, 16 if i in (1, 2, 3, 6) else 10) for i, v in enumerate(match.groups())))))
    summaries = re.findall(r"^BM_SUMMARY checked=(\d+) buffers=(\d+) pages=(\d+) errno=(\d+) gpu_execution=disabled$", stderr, re.M)
    summary = dict(zip(("checked", "buffers", "pages", "errno"), map(int, summaries[-1]))) if summaries else None
    valid = bool(len(summaries) == 1 and handoff and handoff["cpu_cycle_passed"] and contents["verified"] and
                 not summary["errno"] and summary["checked"] == summary["buffers"] == handoff["buffers"] == len(rows) and
                 summary["pages"] == handoff["pages"] == sum(r["pages"] for r in rows) and
                 [r["index"] for r in rows] == list(range(len(rows))))
    if valid:
        for row, content in zip(rows, contents["buffers"]):
            valid = bool(valid and row["handle"] == content["handle"] and
                         row["original_address"] == content["address"] and row["bytes"] == content["bytes"] and
                         row["memory_flags"] == content["memory_flags"] and row["pages"] == (row["bytes"] + 4095) // 4096 and
                         row["passes"] == 2 and row["pt_before"] == row["pt_after"] and
                         row["alias_address"] != row["original_address"] and row["alias_address"] > 0 and
                         not (row["alias_address"] & 4095))
    return {"buffers": rows, "summary": summary, "verified": bool(valid)}


def ownership_status(stderr, handoff, contents):
    rows = []
    for match in re.finditer(r"^OWNED index=(\d+) handle=([0-9a-f]+) address=([0-9a-f]+) bytes=(\d+) pages=(\d+) memory_flags=([0-9a-f]+) alignment=(\d+) owned=(\d+) registered=(\d+) attached=(\d+)$", stderr, re.M):
        rows.append(dict(zip(("index", "handle", "address", "bytes", "pages", "memory_flags", "alignment", "owned", "registered", "attached"),
                             (int(v, 16 if i in (1, 2, 5) else 10) for i, v in enumerate(match.groups())))))
    summaries = re.findall(r"^OWNED_SUMMARY checked=(\d+) buffers=(\d+) pages=(\d+) errno=(\d+) allocator=native_bm$", stderr, re.M)
    summary = dict(zip(("checked", "buffers", "pages", "errno"), map(int, summaries[-1]))) if summaries else None
    valid = bool(len(summaries) == 1 and handoff and handoff["cpu_cycle_passed"] and contents["verified"] and
                 not summary["errno"] and summary["checked"] == summary["buffers"] == handoff["buffers"] == len(rows) and
                 summary["pages"] == handoff["pages"] == sum(r["pages"] for r in rows) and
                 [r["index"] for r in rows] == list(range(len(rows))))
    if valid:
        for row, content in zip(rows, contents["buffers"]):
            alignment = row["alignment"]
            valid = bool(valid and row["handle"] == content["handle"] and row["address"] == content["address"] and
                         row["bytes"] == content["bytes"] and row["memory_flags"] == content["memory_flags"] and
                         row["pages"] == (row["bytes"] + 4095) // 4096 and 4096 <= alignment <= 1048576 and
                         not (alignment & (alignment - 1)) and not (row["address"] & (alignment - 1)) and
                         row["owned"] == row["registered"] == row["attached"] == 1)
    return {"buffers": rows, "summary": summary, "verified": bool(valid)}


def mapping_release_status(stderr, contents):
    releases = []
    for match in re.finditer(r"^MAP_RELEASE handle=([0-9a-f]+) unmap=([01]) address=([0-9a-f]+) bytes=(\d+)$", stderr, re.M):
        releases.append(dict(zip(("handle", "unmap", "address", "bytes"),
                                 (int(value, 16 if i in (0, 2) else 10) for i, value in enumerate(match.groups())))))
    rows = contents["buffers"]
    tokens = {row["handle"] for row in rows}
    verified = bool(contents["verified"] and contents["summary"]["mapped"] == 0 and len(releases) == len(rows) and
                    {r["handle"] for r in releases} == tokens and
                    all(r["unmap"] == 1 and r["address"] and r["bytes"] > 0 and
                        not (r["address"] & 4095) and not (r["bytes"] & 4095) for r in releases))
    if verified:
        sizes = {row["handle"]: (row["bytes"] + 4095) & ~4095 for row in rows}
        verified = all(release["bytes"] == sizes[release["handle"]] for release in releases)
    return {"releases": releases, "all_staged_cpu_mappings_released": verified}


def command(bundle, selftest=False, qemu=None):
    loader = bundle / "sysroot/lib/i386-linux-gnu/ld-2.15.so"
    libraries = str(bundle / "lib") + ":" + str(loader.parent)
    args = [str(loader), "--library-path", libraries, str(bundle / "sgx545-initializer")]
    if selftest:
        args.append("--selftest")
    return ([str(qemu)] if qemu else []) + args


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bundle", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--selftest", action="store_true", help="only project-owned fixture; no driver/hardware needed")
    mode.add_argument("--capture", action="store_true", help="invoke the unmodified Intel initializer on the verified Atom")
    parser.add_argument("--firmware-boot", action="store_true", help="one polling-only hardware boot; sealed resources remain until reboot")
    parser.add_argument("--firmware-info", action="store_true", help="after boot, issue one fixed firmware identity/size query; needs firmware_info=1")
    parser.add_argument("--report", type=Path, help="new JSON file, required for capture")
    parser.add_argument("--qemu", type=Path, help="i386 emulator for the open-source selftest only")
    args = parser.parse_args()
    try:
        if args.firmware_info and not args.firmware_boot:
            raise ValueError("--firmware-info requires --capture --firmware-boot")
        if args.firmware_boot and not args.capture:
            raise ValueError("--firmware-boot requires --capture")
        bundle = args.bundle.resolve(strict=True)
        manifest = verify_bundle(bundle)
        before = None
        report_stream = None
        if args.capture:
            if args.qemu:
                raise ValueError("Real capture must run natively on the Intel hardware")
            if not args.report or args.report.exists():
                raise ValueError("Capture needs --report pointing to a new JSON file")
            before = check_capture_target(firmware_boot=True, firmware_info=args.firmware_info) if args.firmware_boot else check_capture_target()
            # Establish a writable, exclusive report before calling proprietary
            # code. Even an interrupted helper leaves a pending-capture record.
            report_stream = args.report.open("x")
            report_stream.write(json.dumps({"schema": 1, "outcome": "capture_pending", "firmware_boot_requested": args.firmware_boot, "firmware_info_requested":args.firmware_info, "before": before}) + "\n")
            report_stream.flush()
        # Ignore external loader overrides and desktop configuration. These
        # private libraries are never added to the system linker configuration.
        environment = {"PATH": "/usr/bin:/bin", "HOME": str(bundle / "empty-home"), "LANG": "C", "LC_ALL": "C"}
        if args.firmware_boot:
            environment["GMA3600_SGX_FIRMWARE_BOOT"] = "1"
        try:
            result = subprocess.run(command(bundle, args.selftest, args.qemu), cwd=bundle, env=environment,
                                    capture_output=True, text=True, timeout=25, errors="replace")
            code, stdout, stderr = result.returncode, result.stdout, result.stderr
        except subprocess.TimeoutExpired as error:
            code = None
            stdout = (error.stdout or b"").decode(errors="replace")
            stderr = (error.stderr or b"").decode(errors="replace")
        print(stdout, end="")
        print(stderr, end="", file=sys.stderr)
        if args.selftest:
            if code != 0:
                raise ValueError("Open-source loader fixture failed (no proprietary initializer was called)")
            print("PASS: private i386 loader, project-owned fixture and limited libdrm transport")
            return 0
        try:
            after = services_status()
            cleanup_ok = clean_status(after, require_owner=True)
        except (OSError, ValueError) as error:
            after, cleanup_ok = {"status_error": str(error)}, False
        outcome = "initializer_returned_failure_with_clean_resources" if code == 3 and cleanup_ok else "inspect_report"
        handoff = handoff_status(stderr)
        contents = content_status(stderr, handoff)
        mappings = mapping_release_status(stderr, contents)
        native = native_cycle_status(stderr, handoff)
        runtime = native_runtime_status(stderr, handoff)
        bm = bm_status(stderr, handoff, contents)
        ownership = ownership_status(stderr, handoff, contents)
        startup = startup_inputs(stderr)
        owner = boot_owner_status(stderr, handoff)
        if outcome != "inspect_report" and handoff and handoff["cpu_cycle_passed"]:
            outcome = "native_allocator_verified_with_clean_resources" if mappings["all_staged_cpu_mappings_released"] and native["verified"] and runtime["verified"] and bm["verified"] and ownership["verified"] else "inspect_report"
        if contents["summary"] and not contents["verified"]:
            outcome = "inspect_report"
        if handoff and handoff["cpu_cycle_passed"] and not startup["complete"]:
            outcome = "inspect_report"
        if outcome == "native_allocator_verified_with_clean_resources":
            outcome = "boot_owner_verified_with_clean_resources" if owner["verified"] else "inspect_report"
        live = live_boot_status(stderr, after) if args.firmware_boot else None
        if live:
            outcome = live["outcome"]
        info = None
        if args.firmware_info:
            try:
                info = firmware_info_report(firmware_info_status(),stderr,live)
            except (OSError,ValueError) as error:
                info = {"verified":False,"status_error":str(error)}
            if info["verified"]:
                outcome = "firmware_info_verified_resources_retained"
            elif live and live["resources_retained"] and info.get("attempted"):
                outcome = "firmware_info_failed_resources_retained"
            elif live and live["init_complete"]:
                outcome = "firmware_info_result_unknown_resources_retained"
        report = {"schema": 1, "firmware_info_requested":args.firmware_info, "firmware_info":info, "outcome": outcome, "firmware_boot_requested": args.firmware_boot, "firmware_boot": live, "initializer_process_exit": code, "before": before,
                  "transport_version": manifest["transport_version"],
                  "handoff": handoff,
                  "contents": contents,
                  "mapping_releases": mappings, "native_cycle": native, "native_runtime": runtime, "native_bm": bm, "native_ownership": ownership,
                  "startup_inputs": startup,
                  "boot_owner": owner,
                  "first_failed_request": first_failed_request(stderr),
                  "after": after, "resources_clean": cleanup_ok, "stdout": stdout, "stderr": stderr,
                  "bridge_commands": [int(n) for n in re.findall(r"^BRIDGE command=(\d+)", stderr, re.M)],
                  "bundle_artifact_sha256": manifest["artifact_sha256"],
                  "scope": "Fixed polling-only firmware identity/size query; no rendering" if args.firmware_info else "First polling-only firmware boot; no render submission or acceleration" if args.firmware_boot else "Unmodified Intel initializer and userspace services; private libdrm transport; GPU execution disabled"}
        report_stream.seek(0)
        report_stream.write(json.dumps(report, indent=2) + "\n")
        report_stream.truncate()
        report_stream.close()
        print("Initializer diagnostic report:", args.report)
        if live:
            print("Firmware boot outcome:", outcome)
            print("Saved kernel result:", live["result"])
            print("Firmware boot phase:", live["phase"])
            if info:
                print("Firmware identity/size query verified:",info["verified"])
                print("Firmware reply:",info.get("features",info))
            print("Retained ownership verified:", live["retained_ownership_verified"])
            if live["reboot_required"]:
                print("Keep SSH connected to collect this report, sysfs and dmesg, then reboot. Do not unload or retry the child.")
            print("This does not enable 3D acceleration. The legacy initializer failure is intentional after the private boot attempt.")
            return 0 if (info["verified"] if info is not None else live["init_complete"]) else 1
        if startup["complete"]:
            print("Ordered firmware register scripts and boot controls captured for review:", startup["sha256"])
        if outcome == "boot_owner_verified_with_clean_resources":
            print("Exclusive stage/parent lease acquired, queried and released:", owner)
            print("Original allocations retain native BM/OS ownership and snapshot handles:", ownership["summary"])
            print("Native BM aliases, getters, PTE attributes, VA reuse and retirement verified:", bm["summary"])
            print("Retained native binding, query, content checks and unbind verified:", runtime)
            print("Native CPU bind, CCB write/readback/restore and unbind verified:", native)
            print("CPU buffer contents, staging, PTE query and abort verified:", contents["summary"])
            print("Legacy CPU mappings released; staged RAM and GPU PTEs remained valid.")
            print("The Intel initializer is deliberately returned a failure after that diagnostic cycle.")
        elif not cleanup_ok:
            print("Driver resources did not return to idle; inspect the report's after counters:", after)
        elif handoff and handoff["cpu_cycle_passed"] and not owner["verified"]:
            print("Stage/parent ownership verification incomplete:", owner)
        elif handoff and handoff["cpu_cycle_passed"] and not startup["complete"]:
            print("Firmware startup input trace incomplete; inspect startup_inputs and rebuild the capture bundle.")
        elif ownership["summary"] and not ownership["verified"]:
            print("Original native BM ownership verification incomplete:", ownership["summary"])
        elif bm["summary"] and not bm["verified"]:
            print("Native BM verification incomplete:", bm["summary"])
        elif "bound" in runtime and not runtime["verified"]:
            print("Retained native binding cycle incomplete:", runtime)
            if report["first_failed_request"]:
                print("First compatibility failure:", json.dumps(report["first_failed_request"], sort_keys=True))
        elif contents["verified"] and not mappings["all_staged_cpu_mappings_released"]:
            print("CPU mapping release audit incomplete: released records=", len(mappings["releases"]),
                  "staged buffers=", len(contents["buffers"]), "remaining mapped=", contents["summary"]["mapped"])
        elif contents["summary"]:
            print("Buffer content audit incomplete or changed:", contents["summary"])
        elif report["first_failed_request"]:
            print("First compatibility failure:", json.dumps(report["first_failed_request"], sort_keys=True))
        print("GPU execution remains disabled.")
        return 0 if outcome != "inspect_report" else 1
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        parser.exit(1, str(error) + "\n")


if __name__ == "__main__":
    sys.exit(main())
