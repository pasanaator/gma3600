/* SPDX-License-Identifier: GPL-2.0-only */
/* Included beside the audited CPU binder, not through legacy part 2/power.
 * No ISR, power device, recovery timer or render submission is registered. */
#include "sysinfo.h"
#include "sgxmmu.h"
#include "gma3600_sgx_live_native.h"
#if !defined(SGX545) || defined(SGX_FEATURE_MP) || !defined(SGX_FEATURE_MULTIPLE_MEM_CONTEXTS)
#error First live provider requires the pinned non-MP SGX545 multiple-context profile
#endif
_Static_assert(SGX_MMU_PDE_ADDR_ALIGNSHIFT == 0, "first live trial uses the pinned 32-bit physical MMU profile");
_Static_assert(EUR_CR_SOFT_RESET == 0x80 && EUR_CR_BIF_INT_STAT == 0xc04 && EUR_CR_BIF_FAULT == 0xc08, "live register policy");
_Static_assert(EUR_CR_BIF_DIR_LIST_BASE0 == 0xc84 && EUR_CR_BIF_DIR_LIST_BASE1 == 0xc38 && SGX_BIF_DIR_LIST_INDEX_EDM == 15, "live directory policy");
_Static_assert(EUR_CR_EVENT_STATUS == 0x12c && EUR_CR_EVENT_STATUS2 == 0x118 && EUR_CR_BIF_INT_STAT_FAULT_REQ_MASK == 0xffff, "live diagnostics policy");

int gma3600_sgx_native_live_prepare(void *runtime, void *registers, struct gma_sgx_live_roots *roots)
{
	struct gma_sgx_native_runtime_state *b = runtime;
	struct sgx545_native_cycle state = {0};
	PVRSRV_SGXDEV_INFO *d;
	int ret = gma3600_sgx_native_query(runtime, &state);
	if (ret) return ret;
#if SGX_CORE_REV != 10131
	return -EOPNOTSUPP; /* Secondary build profile is not the first hardware trial. */
#endif
	d = b->dev;
	if (!roots || !registers || (d->pvRegsBaseKM && d->pvRegsBaseKM != registers) ||
	    state.read_offset || state.write_offset ||
	    !d->sKernelPDDevPAddr.uiAddr || !d->sBIFResetPDDevPAddr.uiAddr ||
	    !d->sBIFResetPTDevPAddr.uiAddr || !d->sBIFResetPageDevPAddr.uiAddr ||
	    !d->pui32BIFResetPD || !d->pui32BIFResetPT) return -EINVAL;
	if ((d->sKernelPDDevPAddr.uiAddr | d->sBIFResetPDDevPAddr.uiAddr |
	     d->sBIFResetPTDevPAddr.uiAddr | d->sBIFResetPageDevPAddr.uiAddr) & 4095) return -EINVAL;
	/* Part 1 leaves the native register pointer NULL. Legacy part 2 normally
	 * assigns it, but that entry point stays blocked. Borrow only the base
	 * supplied by the held parent lease; this neither maps nor accesses MMIO.
	 * Include it in binding integrity checks. Pre-seal unbind restores the
	 * saved device image (and NULL pointer); sealing forbids that teardown.
	 */
	d->pvRegsBaseKM = registers;
	b->expected.pvRegsBaseKM = registers;
	/* Pinned Cedarview platform timing. SGXWaitClocks needs this before reset;
	 * changing the CPU copy does not program a frequency or enable a timer. */
	d->ui32CoreClockSpeed = SYS_SGX_CLOCK_SPEED;
	d->ui32uKernelTimerClock = SYS_SGX_CLOCK_SPEED / SYS_SGX_PDS_TIMER_FREQ;
	b->expected.ui32CoreClockSpeed = d->ui32CoreClockSpeed;
	b->expected.ui32uKernelTimerClock = d->ui32uKernelTimerClock;
	roots->kernel_pd = d->sKernelPDDevPAddr.uiAddr >> SGX_MMU_PDE_ADDR_ALIGNSHIFT;
	roots->reset_pd = d->sBIFResetPDDevPAddr.uiAddr;
	roots->edm_dir = SGX_BIF_DIR_LIST_INDEX_EDM == 0 ? EUR_CR_BIF_DIR_LIST_BASE0 :
		EUR_CR_BIF_DIR_LIST_BASE1 + 4 * (SGX_BIF_DIR_LIST_INDEX_EDM - 1);
	roots->bank = SGX_BIF_DIR_LIST_INDEX_EDM << EUR_CR_BIF_BANK0_INDEX_EDM_SHIFT;
#if defined(FIX_HW_BRN_23410)
	roots->bank |= SGX_BIF_DIR_LIST_INDEX_EDM << EUR_CR_BIF_BANK0_INDEX_TA_SHIFT;
#endif
#if defined(SGX_FEATURE_36BIT_MMU)
	roots->mmu36 = 1;
#else
	roots->mmu36 = 0;
#endif
	return 0;
}

int gma3600_sgx_native_live_arm(void *runtime)
{
	struct gma_sgx_native_runtime_state *b = runtime;
	struct sgx545_native_cycle state = {0};
	PVRSRV_SGXDEV_INFO *d;
	int ret = gma3600_sgx_native_query(runtime, &state);
	if (ret) return ret;
	if (state.read_offset || state.write_offset || !b->dev->ui32CoreClockSpeed) return -EINVAL;
	d = b->dev;
	b->hardware_owned = 1; /* Never restore/free this binding after sealing. */
	OSMemSet(d->psKernelCCB, 0, sizeof(*d->psKernelCCB));
	OSMemSet(d->psKernelCCBCtl, 0, sizeof(*d->psKernelCCBCtl));
	*d->pui32KernelCCBEventKicker = 0;
	d->psSGXHostCtl->ui32PowerStatus = PVRSRV_USSE_EDM_POWMAN_NO_WORK;
	d->psSGXHostCtl->ui32ActivePowManSampleRate = 0; /* No asynchronous power requests. */
	d->psSGXHostCtl->ui32HWRecoverySampleRate = SYS_SGX_PDS_TIMER_FREQ / SYS_SGX_HWRECOVERY_TIMEOUT_FREQ;
	d->psSGXHostCtl->ui32uKernelTimerClock = d->ui32uKernelTimerClock;
	d->psSGXHostCtl->ui32InitStatus = 0;
	OSMemoryBarrier();
	return 0;
}

int gma3600_sgx_native_live_reset(void *runtime, __u32 *pvr_error)
{
	struct gma_sgx_native_runtime_state *b = runtime;
	PVRSRV_ERROR error;
	if (!b || !b->hardware_owned || !pvr_error) return -EINVAL;
	/* The actual native reset is bounded by patch 0013 and the MMIO gate. */
	error = SGXReset(b->dev, IMG_TRUE, 0);
	*pvr_error = error;
	return error == PVRSRV_OK ? 0 : -ETIMEDOUT;
}
int gma3600_sgx_native_live_publish(void *runtime)
{
	struct gma_sgx_native_runtime_state *b = runtime;
	if (!b || !b->hardware_owned) return -EINVAL;
	b->dev->psSGXHostCtl->ui32HostClock = OSClockus();
	b->dev->psSGXHostCtl->ui32InitStatus = 0;
	OSMemoryBarrier();
	return 0;
}
int gma3600_sgx_native_live_status(void *runtime, __u32 *status)
{
	struct gma_sgx_native_runtime_state *b = runtime;
	if (!b || !b->hardware_owned || !status) return -EINVAL;
	OSMemoryBarrier();
	*status = b->dev->psSGXHostCtl->ui32InitStatus;
	return 0;
}

#include "gma3600_sgx_firmware_info.h"
_Static_assert((__u32)SGX_BUILD_OPTION_MASK == 0xffc5fc86U, "fixed diagnostic build option mask");
_Static_assert(offsetof(SGXMKIF_HOST_CTL, ui32InterruptClearFlags) == 36, "diagnostic host ack offset");
_Static_assert(EUR_CR_CORE_ID == 0x1c && EUR_CR_CORE_REVISION == 0x20, "diagnostic identity offsets");
_Static_assert(sizeof(PVRSRV_SGX_MISCINFO_INFO) == 84, "original Intel misc reply");
_Static_assert(offsetof(PVRSRV_SGX_MISCINFO_INFO, sSGXFeatures) == 4, "features offset");
_Static_assert(sizeof(PVRSRV_SGX_MISCINFO_FEATURES) == 28, "no debug/padding variant");
_Static_assert(offsetof(PVRSRV_SGX_MISCINFO_INFO, sSGXStructSizes) == 32, "size vector offset");
_Static_assert(sizeof(SGX_MISCINFO_STRUCT_SIZES) == 52 && sizeof(SGXMKIF_COMMAND) == 32, "original Intel command and sizes");
_Static_assert(offsetof(SGXMKIF_COMMAND, ui32Data[1]) == 12 && SGXMKIF_CMD_GETMISCINFO == 6, "fixed request encoding");
_Static_assert(EUR_CR_EVENT_KICK == 0xac8 && EUR_CR_EVENT_KICK2 == 0xae8, "fixed queue kick offsets");

int gma3600_sgx_native_info_begin(void *runtime, __u32 *kick, __u32 command[8])
{
	struct gma_sgx_native_runtime_state *b = runtime;
	PVRSRV_SGXDEV_INFO *d;
	PVRSRV_KERNEL_MEM_INFO *mem;
	PVRSRV_SGX_MISCINFO_INFO *misc;
	SGXMKIF_COMMAND request = {0};
	if (!b || !b->hardware_owned || !kick || !command) return -EINVAL;
	d = b->dev; mem = d->psKernelSGXMiscMemInfo;
	if (!d->pvRegsBaseKM || !mem || !mem->pvLinAddrKM || mem->uAllocSize < sizeof(*misc) ||
	    !mem->sDevVAddr.uiAddr || d->aui32HostKickAddr[SGXMKIF_CMD_GETMISCINFO] != 0x173 ||
	    d->psSGXHostCtl->ui32InitStatus != PVRSRV_USSE_EDM_INIT_COMPLETE) return -EINVAL;
	OSMemoryBarrier();
	/* One fresh command after boot, never a general queue or a retry. */
	if (d->psKernelCCBCtl->ui32ReadOffset || d->psKernelCCBCtl->ui32WriteOffset ||
	    *d->pui32KernelCCBEventKicker) return -EBUSY;
	/* Only the directory/table invalidates used by the existing pinned heaps.
	 * Other cache requests require scheduler/errata paths outside this trial. */
	if (d->ui32CacheControl & ~(SGXMKIF_CC_INVAL_BIF_PT | SGXMKIF_CC_INVAL_BIF_PD)) return -EOPNOTSUPP;
	misc = mem->pvLinAddrKM;
	OSMemSet(misc, 0, sizeof(*misc));
	misc->ui32MiscInfoFlags = PVRSRV_USSE_MISCINFO_GET_STRUCT_SIZES;
	request.ui32ServiceAddress = d->aui32HostKickAddr[SGXMKIF_CMD_GETMISCINFO];
	request.ui32CacheControl = d->ui32CacheControl;
	request.ui32Data[1] = mem->sDevVAddr.uiAddr;
	OSMemCopy(&d->psKernelCCB->asCommands[0], &request, sizeof(request));
	OSMemCopy(command, &request, sizeof(request));
	d->ui32CacheControl = 0;
	d->psSGXHostCtl->ui32InterruptClearFlags |= PVRSRV_USSE_EDM_INTERRUPT_IDLE | PVRSRV_USSE_EDM_INTERRUPT_ACTIVE_POWER;
	OSMemoryBarrier(); /* Publish the fully initialized packet before its index. */
	d->psKernelCCBCtl->ui32WriteOffset = 1;
	*d->pui32KernelCCBEventKicker = 1;
	OSMemoryBarrier();
#if defined(FIX_HW_BRN_26620) && defined(SGX_FEATURE_SYSTEM_CACHE) && !defined(SGX_BYPASS_SYSTEM_CACHE)
	*kick = EUR_CR_EVENT_KICK2;
#else
	*kick = EUR_CR_EVENT_KICK;
#endif
	return 0;
}
int gma3600_sgx_native_info_sample(void *runtime, struct gma_sgx_info_sample *out)
{
	struct gma_sgx_native_runtime_state *b = runtime;
	PVRSRV_SGXDEV_INFO *d;
	volatile IMG_UINT32 *words;
	unsigned int i;
	if (!b || !b->hardware_owned || !out) return -EINVAL;
	d = b->dev;
	words = d->psKernelSGXMiscMemInfo->pvLinAddrKM;
	OSMemoryBarrier();
	for (i=0; i<GMA_SGX_INFO_WORDS; i++) out->words[i] = words[i];
	out->read = d->psKernelCCBCtl->ui32ReadOffset;
	out->write = d->psKernelCCBCtl->ui32WriteOffset;
	out->kicker = *d->pui32KernelCCBEventKicker;
	OSMemoryBarrier();
	if (out->read > 1 || out->write != 1 || out->kicker != 1 || (out->words[0] & ~3U)) return -EPROTO;
	/* A sample taken before READY may contain an in-progress reply. The next
	 * poll rereads it; completed data is copied only after observing READY. */
	if (!(out->words[0] & PVRSRV_USSE_MISCINFO_READY) || out->read != 1) return -EAGAIN;
	OSMemoryBarrier();
	for (i=0; i<GMA_SGX_INFO_WORDS; i++) out->words[i] = words[i];
	return (out->words[0] & 1U) && !(out->words[0] & ~3U) ? 0 : -EPROTO;
}
