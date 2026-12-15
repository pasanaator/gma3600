// SPDX-License-Identifier: GPL-2.0-only
/* Compile-only against actual pinned public DDK headers, in real -m32 mode. */
#include "pvr_bridge.h"
#include "sgx_bridge.h"
#include "sgxconfig.h"
#define SGX545_FREESTANDING
#include "sgx545_abi.h"

_Static_assert(sizeof(void *) == 4, "genuine i386 compilation");
_Static_assert(PVRSRV_DEVICE_TYPE_UNKNOWN == SGX545_DEVICE_TYPE_UNKNOWN, "index selector");
_Static_assert(PVRSRV_DEVICE_TYPE_SGX == SGX545_DEVICE_TYPE, "SGX device type");
_Static_assert(PVRSRV_MEM_CACHE_CONSISTENT == SGX545_DEVICE_COHERENT, "coherent GPU PTE flag");
_Static_assert(PVRSRV_MEM_EDM_PROTECT == SGX545_DEVICE_EDM_PROTECT, "EDM protected GPU PTE flag");
_Static_assert(PVRSRV_MEM_ZERO == SGX545_DEVICE_ZERO, "zeroed allocation flag");
_Static_assert(PVRSRV_HAP_CACHETYPE_MASK == SGX545_BUFFER_CACHE_MASK, "CPU cache flag mask");
_Static_assert(PVRSRV_HAP_MULTI_PROCESS == SGX545_BUFFER_MULTI, "multi-process heap mapping attribute");
_Static_assert(PVRSRV_HAP_SINGLE_PROCESS == SGX545_BUFFER_SINGLE, "single-process heap mapping attribute");
_Static_assert(PVRSRV_BRIDGE_CREATE_DEVMEMCONTEXT == SGX545_COMMAND(SGX545_CMD_CREATE_CONTEXT), "create context");
_Static_assert(PVRSRV_BRIDGE_SGX_GETCLIENTINFO == SGX545_COMMAND(SGX545_CMD_CLIENT_INFO), "client info");
_Static_assert(PVRSRV_BRIDGE_SGX_RELEASECLIENTINFO == SGX545_COMMAND(SGX545_CMD_RELEASE_CLIENT), "release client");
_Static_assert(PVRSRV_BRIDGE_SGX_GETINTERNALDEVINFO == SGX545_COMMAND(SGX545_CMD_INTERNAL_INFO), "internal info");
_Static_assert(PVRSRV_BRIDGE_SGX_2DQUERYBLTSCOMPLETE == SGX545_COMMAND(SGX545_CMD_QUERY_BLITS), "blit query");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_2DQUERYBLTSCOMPLETE) == 16, "blit query size");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_2DQUERYBLTSCOMPLETE, hKernSyncInfo) == 8, "query sync");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_2DQUERYBLTSCOMPLETE, bWaitForComplete) == 12, "query wait");
_Static_assert(PVRSRV_ERROR_CMD_NOT_PROCESSED == SGX545_CMD_NOT_PROCESSED, "pending command");
_Static_assert(PVRSRV_BRIDGE_GET_MISC_INFO == SGX545_COMMAND(SGX545_CMD_MISC_INFO), "services misc");
_Static_assert(PVRSRV_BRIDGE_EVENT_OBJECT_OPEN == SGX545_COMMAND(SGX545_CMD_EVENT_OPEN), "open event");
_Static_assert(PVRSRV_BRIDGE_EVENT_OBJECT_WAIT == SGX545_COMMAND(SGX545_CMD_EVENT_WAIT), "wait event");
_Static_assert(PVRSRV_BRIDGE_EVENT_OBJECT_CLOSE == SGX545_COMMAND(SGX545_CMD_EVENT_CLOSE), "close event");
_Static_assert(PVRSRV_ERROR_TIMEOUT == SGX545_EVENT_TIMEOUT, "timeout code");
_Static_assert(PVRSRV_MISC_INFO_GLOBALEVENTOBJECT_PRESENT == SGX545_EVENT_PRESENT, "event flag");
_Static_assert(PVRSRV_MISC_INFO_DDKVERSION_PRESENT == SGX545_VERSION_PRESENT, "version flag");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_GET_MISC_INFO) == sizeof(struct sgx545_services_misc32), "misc request");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_GET_MISC_INFO) == sizeof(struct sgx545_services_misc32), "misc response");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_GET_MISC_INFO, sMiscInfo) == 4, "misc result");
_Static_assert(__builtin_offsetof(PVRSRV_MISC_INFO, pszMemoryStr) == 32, "version string");
_Static_assert(__builtin_offsetof(PVRSRV_MISC_INFO, sGlobalEventObject) == 40, "event object");
_Static_assert(__builtin_offsetof(PVRSRV_MISC_INFO, aui32DDKVersion) == 100, "version vector");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_EVENT_OBJECT_OPEN) == 56, "event open payload");
_Static_assert(__builtin_offsetof(PVRSRV_EVENTOBJECT, hOSEventKM) == 52, "event handle");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_EVENT_OBJECT_OPEN) == 8, "event open result");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_EVENT_OBJECT_OPEN, eError) == 4, "event open error");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_EVENT_OBJECT_WAIT) == 8, "event wait payload");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_EVENT_OBJECT_CLOSE) == 60, "event close payload");
_Static_assert(PVRSRV_BRIDGE_SGX_GETMISCINFO == SGX545_COMMAND(SGX545_CMD_SGX_MISC), "SGX misc command");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_SGXGETMISCINFO) == 12, "SGX query");
#ifdef SGX545_ORIGINAL_INTEL
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_SGXGETMISCINFO, psMiscInfo) == 8, "nested query");
#else
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_SGXGETMISCINFO, hMiscInfo) == 8, "nested query");
#endif
_Static_assert(sizeof(PVRSRV_BRIDGE_RETURN) == 8, "status and pointer");
_Static_assert(sizeof(SGX_MISC_INFO) == sizeof(struct sgx545_misc32), "SGX misc");
_Static_assert(__builtin_offsetof(SGX_MISC_INFO, uData) == 8, "feature offset");
_Static_assert(sizeof(PVRSRV_SGX_MISCINFO_FEATURES) == 28, "seven feature words");
_Static_assert(SGX_MISC_INFO_REQUEST_CLOCKSPEED == SGX545_MISC_CLOCK, "clock selector");
_Static_assert(SGX_MISC_INFO_REQUEST_SGXREV == SGX545_MISC_FIRMWARE, "firmware selector");
_Static_assert(SGX_MISC_INFO_REQUEST_DRIVER_SGXREV == SGX545_MISC_DRIVER, "client ABI selector");
#ifdef SGX545_ORIGINAL_INTEL
#include "pvrversion.h"
_Static_assert(((PVRVERSION_MAJ << 16) | (PVRVERSION_MIN << 8) | PVRVERSION_BRANCH) ==
               SGX545_DDK_VERSION && PVRVERSION_BUILD == SGX545_DDK_BUILD, "Intel client ABI");
#endif
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_GETCLIENTINFO) == 8, "client query");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_GETINTERNALDEVINFO) == 8, "internal query");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_GETCLIENTINFO) == sizeof(struct sgx545_client_info_out), "client reply");
_Static_assert(__builtin_offsetof(SGX_CLIENT_INFO, ui32ProcessID) == 0, "client PID");
_Static_assert(__builtin_offsetof(SGX_CLIENT_INFO, asDevData) == 144, "client device data");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_GETCLIENTINFO, eError) == 240, "client result");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_GETINTERNALDEVINFO) == sizeof(struct sgx545_internal_info_out), "internal reply");
_Static_assert(__builtin_offsetof(SGX_INTERNAL_DEVINFO, hHostCtlKernelMemInfoHandle) == 4, "host control");
_Static_assert(__builtin_offsetof(SGX_INTERNAL_DEVINFO, bForcePTOff) == 8, "page table flag");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_GETINTERNALDEVINFO, eError) == 12, "internal result");
#ifdef SGX545_ORIGINAL_INTEL
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_RELEASECLIENTINFO) == 248, "Intel client release");
#else
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_RELEASECLIENTINFO) == 8, "hybrid client release");
#endif
_Static_assert(PVRSRV_BRIDGE_DESTROY_DEVMEMCONTEXT == SGX545_COMMAND(SGX545_CMD_DESTROY_CONTEXT), "destroy context");
_Static_assert(PVRSRV_BRIDGE_GET_DEVMEM_HEAPINFO == SGX545_COMMAND(SGX545_CMD_HEAP_INFO), "client heap info");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_CREATE_DEVMEMCONTEXT) == 8, "context create payload");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_DESTROY_DEVMEMCONTEXT) == 12, "context destroy payload");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_GET_DEVMEM_HEAPINFO) == 12, "heap query payload");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_CREATE_DEVMEMCONTEXT) == sizeof(struct sgx545_context_out), "context reply");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_CREATE_DEVMEMCONTEXT, hDevMemContext) == 4, "context token");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_CREATE_DEVMEMCONTEXT, sHeapInfo) == 12, "context heaps");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_GET_DEVMEM_HEAPINFO) == sizeof(struct sgx545_heap_info_out), "heap reply");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_GET_DEVMEM_HEAPINFO, sHeapInfo) == 8, "client heaps");
_Static_assert(PVRSRV_BRIDGE_SGX_REGISTER_HW_RENDER_CONTEXT == SGX545_COMMAND(SGX545_CMD_REGISTER_RENDER), "register render");
_Static_assert(PVRSRV_BRIDGE_SGX_REGISTER_HW_TRANSFER_CONTEXT == SGX545_COMMAND(SGX545_CMD_REGISTER_TRANSFER), "register transfer");
_Static_assert(PVRSRV_BRIDGE_SGX_UNREGISTER_HW_RENDER_CONTEXT == SGX545_COMMAND(SGX545_CMD_UNREGISTER_RENDER), "unregister render");
_Static_assert(PVRSRV_BRIDGE_SGX_UNREGISTER_HW_TRANSFER_CONTEXT == SGX545_COMMAND(SGX545_CMD_UNREGISTER_TRANSFER), "unregister transfer");
#define CHECK_CONTEXT(kind, name) \
	_Static_assert(sizeof(PVRSRV_BRIDGE_IN_SGX_REGISTER_HW_##kind##_CONTEXT) == 24, "register size"); \
	_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_SGX_REGISTER_HW_##kind##_CONTEXT, pHW##name##ContextCpuVAddr) == 8, "context source"); \
	_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_SGX_REGISTER_HW_##kind##_CONTEXT, ui32HW##name##ContextSize) == 12, "image length"); \
	_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_SGX_REGISTER_HW_##kind##_CONTEXT, ui32OffsetToPDDevPAddr) == 16, "PD field"); \
	_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_SGX_REGISTER_HW_##kind##_CONTEXT, hDevMemContext) == 20, "context owner"); \
	_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_SGX_REGISTER_HW_##kind##_CONTEXT) == sizeof(struct sgx545_hw_context_out), "register reply"); \
	_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_SGX_REGISTER_HW_##kind##_CONTEXT, hHW##name##Context) == 4, "HW token"); \
	_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_SGX_REGISTER_HW_##kind##_CONTEXT, sHW##name##ContextDevVAddr) == 8, "HW VA"); \
	_Static_assert(sizeof(PVRSRV_BRIDGE_IN_SGX_UNREGISTER_HW_##kind##_CONTEXT) == 16, "unregister size"); \
	_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_SGX_UNREGISTER_HW_##kind##_CONTEXT, hDevCookie) == 8, "unregister device"); \
	_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_SGX_UNREGISTER_HW_##kind##_CONTEXT, hHW##name##Context) == 12, "unregister token")
CHECK_CONTEXT(RENDER, Render);
CHECK_CONTEXT(TRANSFER, Transfer);
#undef CHECK_CONTEXT
_Static_assert(PVRSRV_MEM_READ == SGX545_DEVICE_READ, "GPU read access flag");
_Static_assert(PVRSRV_MEM_WRITE == SGX545_DEVICE_WRITE, "GPU write access flag");
_Static_assert(PVRSRV_MEM_NO_SYNCOBJ == SGX545_DEVICE_NO_SYNC, "no sync object flag");
_Static_assert(SRV_FLAGS_PERSIST == SGX545_CONNECT_PDUMP_PERSIST, "PDump persistence flag");
_Static_assert(SRV_FLAGS_PDUMP_ACTIVE == SGX545_CONNECT_PDUMP_ACTIVE, "PDump active flag");
_Static_assert(sizeof(PVRSRV_BRIDGE_PACKAGE) == sizeof(struct sgx545_bridge32), "envelope");
#ifdef SGX545_ORIGINAL_INTEL
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_CONNECT_SERVICES) == 8, "original Intel CONNECT size");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_ENUMDEVICE) == sizeof(struct sgx545_intel_enumerate_out32), "original Intel enumeration reply");
_Static_assert(sizeof(PVRSRV_DEVICE_IDENTIFIER) == sizeof(struct sgx545_intel_device_id32), "original Intel device identifier");
_Static_assert(__builtin_offsetof(PVRSRV_DEVICE_IDENTIFIER, pszPDumpDevName) == 12, "original Intel PDump device slot");
_Static_assert(__builtin_offsetof(PVRSRV_DEVICE_IDENTIFIER, pszPDumpRegName) == 16, "original Intel PDump register slot");
#else
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_CONNECT_SERVICES) == 12, "compatibility CONNECT size");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_ENUMDEVICE) == sizeof(struct sgx545_enumerate_out), "compatibility enumeration reply");
_Static_assert(sizeof(PVRSRV_DEVICE_IDENTIFIER) == sizeof(struct sgx545_device_id), "compatibility device identifier");
#endif
_Static_assert(PVRSRV_MAX_DEVICES == SGX545_MAX_DEVICES, "enumeration device count");
_Static_assert(__builtin_offsetof(PVRSRV_DEVICE_IDENTIFIER, eDeviceType) == 0, "identifier type");
_Static_assert(__builtin_offsetof(PVRSRV_DEVICE_IDENTIFIER, eDeviceClass) == 4, "identifier class");
_Static_assert(__builtin_offsetof(PVRSRV_DEVICE_IDENTIFIER, ui32DeviceIndex) == 8, "identifier index");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_ENUMDEVICE, asDeviceIdentifier) == 8, "enumeration array");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_CONNECT_SERVICES) == 8, "connect request");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_ACQUIRE_DEVICEINFO) == 12, "acquire request");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_ACQUIRE_DEVICEINFO, uiDevIndex) == 4, "acquire index field");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_ACQUIRE_DEVICEINFO, eDeviceType) == 8, "acquire type field");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_ACQUIRE_DEVICEINFO) == sizeof(struct sgx545_handle_out), "acquire reply");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_CONNECT_SERVICES, hKernelServices) == 4, "CONNECT alignment");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_INITSRV_DISCONNECT) == 8, "abort request");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_SGXINFO_FOR_SRVINIT) == 8, "init info request");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_SGXINFO_FOR_SRVINIT) == sizeof(struct sgx545_init_info_out), "init info reply");
_Static_assert(sizeof(PVRSRV_HEAP_INFO) == sizeof(struct sgx545_heap32), "heap layout");
_Static_assert(PVRSRV_MAX_CLIENT_HEAPS == SGX545_MAX_HEAPS, "heap count");
#define FIELD(ddk, wire) _Static_assert(__builtin_offsetof(PVRSRV_HEAP_INFO, ddk) == \
    __builtin_offsetof(struct sgx545_heap32, wire), "heap field " #ddk)
FIELD(ui32HeapID, id);
FIELD(hDevMemHeap, handle);
FIELD(sDevVAddrBase, base);
FIELD(ui32HeapByteSize, size);
FIELD(ui32Attribs, attributes);
FIELD(ui32XTileStride, tile_stride);
_Static_assert(PVRSRV_BRIDGE_INITSRV_CONNECT == SGX545_COMMAND(SGX545_CMD_INIT_CONNECT), "init connect command");
_Static_assert(PVRSRV_BRIDGE_INITSRV_DISCONNECT == SGX545_COMMAND(SGX545_CMD_INIT_DISCONNECT), "init disconnect command");
_Static_assert(PVRSRV_BRIDGE_SGXINFO_FOR_SRVINIT == SGX545_COMMAND(SGX545_CMD_INIT_INFO), "init info command");
_Static_assert(SGX_SHARED_3DPARAMETERS_HEAP_SIZE == 0, "per-context profile disables shared PB");
_Static_assert(SGX_PERCONTEXT_3DPARAMETERS_HEAP_SIZE > 0, "per-context PB remains active");
_Static_assert(sizeof(PVRSRV_CLIENT_MEM_INFO) == sizeof(struct sgx545_client_mem32), "client memory record");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_ALLOC_SHARED_SYS_MEM) == sizeof(struct sgx545_alloc_shared_out), "shared allocation reply");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_ALLOC_SHARED_SYS_MEM) == 12, "shared allocation request");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_FREE_SHARED_SYS_MEM) == 56, "shared free request");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_FREE_SHARED_SYS_MEM) == 4, "shared free reply");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_MHANDLE_TO_MMAP_DATA) == sizeof(struct sgx545_map_info_out), "map metadata reply");
_Static_assert(PVRSRV_BRIDGE_RELEASE_MMAP_DATA == SGX545_COMMAND(SGX545_CMD_RELEASE_MAP), "release mmap command");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_RELEASE_MMAP_DATA) == 8, "release mmap request");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_RELEASE_MMAP_DATA) == sizeof(struct sgx545_release_map_out), "release mmap reply");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_RELEASE_MMAP_DATA, bMUnmap) == 4, "release mmap unmap field");
#ifdef SGX545_ORIGINAL_INTEL
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_RELEASE_MMAP_DATA, ui32UserVAddr) == 8, "release mmap address field");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_RELEASE_MMAP_DATA, ui32RealByteSize) == 12, "release mmap size field");
#else
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_RELEASE_MMAP_DATA, uiUserVAddr) == 8, "release mmap address field");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_RELEASE_MMAP_DATA, uiRealByteSize) == 12, "release mmap size field");
#endif
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_MHANDLE_TO_MMAP_DATA) == 8, "map metadata request");
_Static_assert(PVRSRV_BRIDGE_ALLOC_SHARED_SYS_MEM == SGX545_COMMAND(SGX545_CMD_ALLOC_SHARED), "shared alloc command");
_Static_assert(PVRSRV_BRIDGE_FREE_SHARED_SYS_MEM == SGX545_COMMAND(SGX545_CMD_FREE_SHARED), "shared free command");
_Static_assert(PVRSRV_BRIDGE_MHANDLE_TO_MMAP_DATA == SGX545_COMMAND(SGX545_CMD_MAP_INFO), "map metadata command");
#define MEM_FIELD(ddk, wire) _Static_assert(__builtin_offsetof(PVRSRV_CLIENT_MEM_INFO, ddk) == \
    __builtin_offsetof(struct sgx545_client_mem32, wire), "memory field " #ddk)
MEM_FIELD(pvLinAddr, linear);
MEM_FIELD(pvLinAddrKM, kernel_linear);
MEM_FIELD(sDevVAddr, device_address);
MEM_FIELD(sCpuPAddr, physical_address);
MEM_FIELD(ui32Flags, flags);
MEM_FIELD(ui32ClientFlags, client_flags);
MEM_FIELD(uAllocSize, alloc_size);
MEM_FIELD(psClientSyncInfo, sync_info);
MEM_FIELD(hMappingInfo, mapping);
MEM_FIELD(hKernelMemInfo, kernel_mem);
MEM_FIELD(hResItem, resource);
MEM_FIELD(psNext, next);

_Static_assert(sizeof(PVRSRV_BRIDGE_IN_ALLOCDEVICEMEM) == 24, "device allocation request");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_ALLOCDEVICEMEM) == sizeof(struct sgx545_alloc_device_out), "device allocation reply");
#ifdef SGX545_ORIGINAL_INTEL
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_FREEDEVICEMEM) == 60, "original Intel device free request");
_Static_assert(sizeof(PVRSRV_BRIDGE_RETURN) == 8, "original Intel device free reply");
#else
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_FREEDEVICEMEM) == 12, "compatibility device free request");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_FREEDEVICEMEM) == 4, "device free reply");
#endif
_Static_assert(PVRSRV_BRIDGE_ALLOC_DEVICEMEM == SGX545_COMMAND(SGX545_CMD_ALLOC_DEVICE), "device alloc command");
_Static_assert(PVRSRV_BRIDGE_FREE_DEVICEMEM == SGX545_COMMAND(SGX545_CMD_FREE_DEVICE), "device free command");
_Static_assert((PVRSRV_MEM_READ | PVRSRV_MEM_WRITE | PVRSRV_MEM_NO_SYNCOBJ | PVRSRV_HAP_WRITECOMBINE) == SGX545_DEVICE_FLAGS, "device flags");
_Static_assert(PVRSRV_MEM_RAM_BACKED_ALLOCATION == SGX545_RAM_BACKED, "RAM backed flag");

_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_ALLOCDEVICEMEM, hDevCookie) == 4, "device cookie offset");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_ALLOCDEVICEMEM, hDevMemHeap) == 8, "device heap offset");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_ALLOCDEVICEMEM, ui32Attribs) == 12, "device flags offset");
#ifdef SGX545_ORIGINAL_INTEL
#define uSize ui32Size
#define uAlignment ui32Alignment
#endif
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_ALLOCDEVICEMEM, uSize) == 16, "device size offset");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_ALLOCDEVICEMEM, uAlignment) == 20, "device alignment offset");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_ALLOCDEVICEMEM, psKernelMemInfo) == __builtin_offsetof(struct sgx545_alloc_device_out, kernel_mem), "device token offset");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_ALLOCDEVICEMEM, sClientMemInfo) == __builtin_offsetof(struct sgx545_alloc_device_out, mem), "device client offset");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_OUT_ALLOCDEVICEMEM, sClientSyncInfo) == __builtin_offsetof(struct sgx545_alloc_device_out, sync), "device sync offset");
_Static_assert(sizeof(PVRSRV_CLIENT_SYNC_INFO) == sizeof(struct sgx545_sync_info32), "sync reply");
#define SYNC_FIELD(ddk, wire) _Static_assert(__builtin_offsetof(PVRSRV_CLIENT_SYNC_INFO, ddk) == \
    __builtin_offsetof(struct sgx545_sync_info32, wire), "sync field " #ddk)
SYNC_FIELD(psSyncData, linear);
SYNC_FIELD(sWriteOpsCompleteDevVAddr, write_complete_address);
SYNC_FIELD(sReadOpsCompleteDevVAddr, read_complete_address);
SYNC_FIELD(hMappingInfo, mapping);
SYNC_FIELD(hKernelSyncInfo, handle);
#undef SYNC_FIELD
#define COUNTER_FIELD(ddk, wire) _Static_assert(__builtin_offsetof(PVRSRV_SYNC_DATA, ddk) == \
    __builtin_offsetof(struct sgx545_sync_data32, wire), "counter " #ddk)
COUNTER_FIELD(ui32WriteOpsPending, write_pending);
COUNTER_FIELD(ui32WriteOpsComplete, write_complete);
COUNTER_FIELD(ui32ReadOpsPending, read_pending);
COUNTER_FIELD(ui32ReadOpsComplete, read_complete);
#ifdef SGX545_ORIGINAL_INTEL
_Static_assert(sizeof(PVRSRV_SYNC_DATA) == sizeof(struct sgx545_sync_data32), "Intel counters");
COUNTER_FIELD(ui32LastOpDumpVal, last_dump);
COUNTER_FIELD(ui32LastReadOpDumpVal, last_read_dump);
#endif
#undef COUNTER_FIELD

/* Intel's verified 20120717 release enables HWPERF and recovery. */
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_SGXDEVINITPART2) == 2068, "Intel i386 initializer request");
_Static_assert(sizeof(PVRSRV_BRIDGE_OUT_SGXDEVINITPART2) == 8, "Intel i386 initializer reply");
_Static_assert(sizeof(SGX_BRIDGE_INIT_INFO) == 2060, "Intel i386 initializer body");
_Static_assert(__builtin_offsetof(PVRSRV_BRIDGE_IN_SGXDEVINITPART2, sInitInfo) == 8, "initializer body offset");
_Static_assert(__builtin_offsetof(SGX_BRIDGE_INIT_INFO, sScripts) == 68, "initializer scripts offset");
_Static_assert(__builtin_offsetof(SGX_BRIDGE_INIT_INFO, ui32ClientBuildOptions) == 1796, "initializer options offset");
_Static_assert(__builtin_offsetof(SGX_BRIDGE_INIT_INFO, sSGXStructSizes) == 1800, "initializer sizes offset");
_Static_assert(__builtin_offsetof(SGX_BRIDGE_INIT_INFO, asInitMemHandles) == 1988, "initializer handles offset");
_Static_assert(sizeof(SGX_INIT_COMMAND) == 12 && sizeof(SGX_INIT_SCRIPTS) == 1728, "Intel script layout");
_Static_assert(SGX_INIT_OP_WRITE_HW_REG == 1 && SGX_INIT_OP_HALT == 2, "Intel script opcodes");

_Static_assert(sizeof(struct sgx545_init2_in32) == sizeof(PVRSRV_BRIDGE_IN_SGXDEVINITPART2), "project initializer wire request");
_Static_assert(sizeof(struct sgx545_init2_out32) == sizeof(PVRSRV_BRIDGE_OUT_SGXDEVINITPART2), "project initializer wire reply");
#define INIT_FIELD(ddk, wire) _Static_assert(__builtin_offsetof(SGX_BRIDGE_INIT_INFO, ddk) == \
    __builtin_offsetof(struct sgx545_init2_info32, wire), "initializer field " #ddk)
INIT_FIELD(hKernelCCBMemInfo, ccb);
INIT_FIELD(hKernelSGXHostCtlMemInfo, host_control);
INIT_FIELD(hKernelSGXMiscMemInfo, misc);
INIT_FIELD(aui32HostKickAddr, host_kick);
INIT_FIELD(sScripts, scripts);
INIT_FIELD(ui32ClientBuildOptions, build_options);
INIT_FIELD(sSGXStructSizes, struct_sizes);
INIT_FIELD(hKernelHWPerfCBMemInfo, hwperf);
INIT_FIELD(hKernelTASigBufferMemInfo, ta_signature);
INIT_FIELD(hKernel3DSigBufferMemInfo, signature_3d);
INIT_FIELD(ui32EDMTaskReg0, edm_task);
INIT_FIELD(ui32ClkGateCtl, clock_control);
INIT_FIELD(ui32ClkGateStatusReg, clock_status_reg);
INIT_FIELD(ui32ClkGateStatusMask, clock_status_mask);
INIT_FIELD(ui32CacheControl, cache_control);
INIT_FIELD(asInitDevData, dev_data);
INIT_FIELD(asInitMemHandles, mem_handles);

/* Used by the one fixed firmware GETMISCINFO diagnostic, under both the
 * original Intel and compatibility headers. No proprietary code is executed. */
_Static_assert(sizeof(PVRSRV_SGX_MISCINFO_INFO) == 84, "firmware reply bytes");
_Static_assert(sizeof(PVRSRV_SGX_MISCINFO_FEATURES) == 28, "seven feature words");
_Static_assert(__builtin_offsetof(PVRSRV_SGX_MISCINFO_INFO, sSGXFeatures) == 4, "feature reply offset");
_Static_assert(__builtin_offsetof(PVRSRV_SGX_MISCINFO_INFO, sSGXStructSizes) == 32, "size reply offset");
_Static_assert(sizeof(SGX_MISCINFO_STRUCT_SIZES) == 52, "13 firmware size words");
_Static_assert(sizeof(SGXMKIF_COMMAND) == 32 && __builtin_offsetof(SGXMKIF_COMMAND, ui32Data[1]) == 12, "fixed packet encoding");
_Static_assert(SGXMKIF_CMD_GETMISCINFO == 6, "fixed diagnostic handler slot");

_Static_assert(__builtin_offsetof(SGXMKIF_HOST_CTL, ui32InterruptClearFlags) == 36, "fixed diagnostic host acknowledgement offset");

#include "sgx545_render.h"
_Static_assert(PVRSRV_BRIDGE_SGX_DOKICK == SGX545_COMMAND(SGX545_CMD_KICK), "TA command");
_Static_assert(PVRSRV_BRIDGE_SGX_SUBMITTRANSFER == SGX545_COMMAND(SGX545_CMD_TRANSFER), "transfer command");
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_SUBMITTRANSFER) == sizeof(struct sgx545_transfer32), "transfer input");
#define RENDER_FIELD(type, ddk, ours, field) _Static_assert(__builtin_offsetof(type, ddk) == \
	__builtin_offsetof(struct ours, field), #type "." #ddk)
#define KICK(ddk, field) RENDER_FIELD(PVRSRV_BRIDGE_IN_DOKICK, sCCBKick.ddk, sgx545_kick32, field)
KICK(sCommand.ui32Data, data);
KICK(hCCBKernelMemInfo, ccb);
KICK(ui32NumDstSyncObjects, dst_count);
KICK(hKernelHWSyncListMemInfo, dst_list);
KICK(asTAStatusUpdate, ta);
KICK(as3DStatusUpdate, d3);
KICK(bFirstKickOrResume, first);
KICK(bLastInScene, last);
KICK(ui32CCBOffset, offset);
KICK(ahSrcKernelSyncInfo, src);
KICK(bTADependency, dependency);
KICK(hTA3DSyncInfo, ta3d_sync);
KICK(hTASyncInfo, ta_sync);
KICK(h3DSyncInfo, d3_sync);
KICK(hDevMemContext, context);
#define TRANSFER(ddk, field) RENDER_FIELD(PVRSRV_BRIDGE_IN_SUBMITTRANSFER, sKick.ddk, sgx545_transfer32, field)
TRANSFER(hCCBMemInfo, ccb);
TRANSFER(ui32SharedCmdCCBOffset, offset);
TRANSFER(sHWTransferContextDevVAddr, hw_address);
TRANSFER(hTASyncInfo, ta_sync);
TRANSFER(h3DSyncInfo, d3_sync);
TRANSFER(ahSrcSyncInfo, src);
TRANSFER(ahDstSyncInfo, dst);
TRANSFER(ui32Flags, tq_flags);
TRANSFER(hDevMemContext, context);
#ifdef SGX545_ORIGINAL_INTEL
_Static_assert(sizeof(PVRSRV_BRIDGE_IN_DOKICK) == sizeof(struct sgx545_kick32), "Intel TA input");
KICK(pahDstSyncHandles, dst_pointer);
_Static_assert(sizeof(SGXMKIF_CMDTA_SHARED) == sizeof(struct sgx545_ta_shared), "TA shared");
_Static_assert(sizeof(SGXMKIF_TRANSFERCMD_SHARED) == sizeof(struct sgx545_transfer_shared), "transfer shared");
_Static_assert(sizeof(PVRSRV_DEVICE_SYNC_OBJECT) == sizeof(struct sgx545_device_sync), "device sync");
RENDER_FIELD(SGXMKIF_CMDTA_SHARED, ui32TATQSyncWriteOpsPendingVal, sgx545_ta_shared, ta_sync);
RENDER_FIELD(SGXMKIF_CMDTA_SHARED, asSrcSyncs, sgx545_ta_shared, src);
RENDER_FIELD(SGXMKIF_CMDTA_SHARED, sTA3DDependency, sgx545_ta_shared, dependency);
RENDER_FIELD(SGXMKIF_CMDTA_SHARED, sCtlTAStatusInfo, sgx545_ta_shared, ta);
RENDER_FIELD(SGXMKIF_CMDTA_SHARED, sCtl3DStatusInfo, sgx545_ta_shared, d3);
RENDER_FIELD(SGXMKIF_TRANSFERCMD_SHARED, asSrcSyncs, sgx545_transfer_shared, src);
RENDER_FIELD(SGXMKIF_TRANSFERCMD_SHARED, asDstSyncs, sgx545_transfer_shared, dst);
RENDER_FIELD(SGXMKIF_TRANSFERCMD_SHARED, ui32TASyncWriteOpsPendingVal, sgx545_transfer_shared, ta_sync);
RENDER_FIELD(SGXMKIF_TRANSFERCMD_SHARED, sCtlStatusInfo, sgx545_transfer_shared, status);
RENDER_FIELD(SGXMKIF_HWDEVICE_SYNC_LIST, asSyncData, sgx545_dst_list, dst);
RENDER_FIELD(PVRSRV_DEVICE_SYNC_OBJECT, sReadOpsCompleteDevVAddr, sgx545_device_sync, read_address);
RENDER_FIELD(PVRSRV_DEVICE_SYNC_OBJECT, sWriteOpsCompleteDevVAddr, sgx545_device_sync, write_address);
RENDER_FIELD(SGX_INTERNEL_STATUS_UPDATE, hKernelMemInfo, sgx545_update32, memory);
RENDER_FIELD(CTL_STATUS, sStatusDevAddr, sgx545_status32, address);
#endif
#undef TRANSFER
#undef KICK
#undef RENDER_FIELD
