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
	b->published = 0;
	b->job_active = IMG_FALSE;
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

_Static_assert(SGXMKIF_CMD_TA == 0 && SGXMKIF_CMD_TRANSFER == 1 && SGXMKIF_CMD_CLEANUP == 5,
	       "Intel firmware entry indices");
_Static_assert(sizeof(PVRSRV_SGX_KERNEL_CCB) == 256 * sizeof(SGXMKIF_COMMAND), "256 slot CCB");

/* One serialized producer. Only the low eight bits are shared with the
 * firmware. The full sequence keeps a stale poll from matching a reused slot.
 * Callers must also track the actual job fence: consumption alone does not
 * mean that the GPU has finished accessing a command's referenced pages. */
static int native_queue_consumed(struct gma_sgx_native_runtime_state *b, __u64 sequence)
{
	PVRSRV_SGXDEV_INFO *d = b->dev;
	IMG_UINT32 read, write, kicker, next = sequence & 255U;

	if (!b->hardware_owned || b->published != sequence)
		return -EINVAL;
	OSMemoryBarrier();
	read = d->psKernelCCBCtl->ui32ReadOffset;
	write = d->psKernelCCBCtl->ui32WriteOffset;
	kicker = *d->pui32KernelCCBEventKicker;
	OSMemoryBarrier();
	if (write != next || kicker != next)
		return -EPROTO;
	if (read == next)
		return 0;
	return sequence && read == ((next - 1) & 255U) ? -EAGAIN : -EPROTO;
}

/* Entry addresses are pinned to the validated Intel 20120717 firmware.
 * Never use a services client's command header as a service or cache mask.
 * The one-shot identity query must precede all client traffic. */
static int native_queue_prepare(struct gma_sgx_native_runtime_state *b, SGXMKIF_CMD_TYPE type,
				SGXMKIF_COMMAND *packet)
{
	PVRSRV_SGXDEV_INFO *d = b->dev;
	IMG_UINT32 entry;
	int ret;

	if (!b->hardware_owned || !d->pvRegsBaseKM ||
	    d->psSGXHostCtl->ui32InitStatus != PVRSRV_USSE_EDM_INIT_COMPLETE)
		return -EINVAL;
	switch (type) {
	case SGXMKIF_CMD_TA: entry = 0x11d; break;
	case SGXMKIF_CMD_TRANSFER: entry = 0x103; break;
	case SGXMKIF_CMD_CLEANUP: entry = 0x13a; break;
	case SGXMKIF_CMD_GETMISCINFO: entry = 0x173; break;
	default: return -EOPNOTSUPP;
	}
	if (d->aui32HostKickAddr[type] != entry)
		return -EPROTO;
	if (b->job_active || (type == SGXMKIF_CMD_GETMISCINFO) != (b->published == 0))
		return -EBUSY;
	if (b->published == ~(__u64)0)
		return -EOVERFLOW;
	ret = native_queue_consumed(b, b->published);
	if (ret)
		return ret;
	if (d->ui32CacheControl & ~(SGXMKIF_CC_INVAL_BIF_PT | SGXMKIF_CC_INVAL_BIF_PD |
			(b->published ? SGXMKIF_CC_INVAL_DATA | SGXMKIF_CC_INVAL_BIF_SL : 0)))
		return -EOPNOTSUPP;
	OSMemSet(packet, 0, sizeof(*packet));
	packet->ui32ServiceAddress = entry;
	packet->ui32CacheControl = d->ui32CacheControl;
	return 0;
}

/* The caller holds both bridge locks continuously from prepare through
 * publication. All fallible validation precedes this commit point. */
static __u32 native_queue_publish(struct gma_sgx_native_runtime_state *b, const SGXMKIF_COMMAND *packet)
{
	PVRSRV_SGXDEV_INFO *d = b->dev;
	IMG_UINT32 slot = b->published & 255U, next = (slot + 1U) & 255U;

	memcpy(&d->psKernelCCB->asCommands[slot], packet, sizeof(*packet));
	d->ui32CacheControl = 0;
	d->psSGXHostCtl->ui32InterruptClearFlags |=
		PVRSRV_USSE_EDM_INTERRUPT_IDLE | PVRSRV_USSE_EDM_INTERRUPT_ACTIVE_POWER;
	OSMemoryBarrier();
	d->psKernelCCBCtl->ui32WriteOffset = next;
	*d->pui32KernelCCBEventKicker = next;
	OSMemoryBarrier();
	b->published++;
#if defined(FIX_HW_BRN_26620) && defined(SGX_FEATURE_SYSTEM_CACHE) && !defined(SGX_BYPASS_SYSTEM_CACHE)
	return EUR_CR_EVENT_KICK2;
#else
	return EUR_CR_EVENT_KICK;
#endif
}

_Static_assert(offsetof(SGXMKIF_HOST_CTL, ui32CleanupStatus) == 8, "Intel cleanup word");
_Static_assert(PVRSRV_CLEANUPCMD_RC == 2 && PVRSRV_CLEANUPCMD_TC == 3 &&
	       PVRSRV_USSE_EDM_CLEANUPCMD_COMPLETE == 1, "Intel cleanup ABI");

int gma3600_sgx_native_job_begin(void *runtime, struct gma_sgx_job *job, __u32 *kick)
{
	struct gma_sgx_native_runtime_state *b = runtime;
	SGXMKIF_CMD_TYPE type;
	SGXMKIF_COMMAND packet;
	int ret;

	if (!b || !job || !kick || job->sequence || !job->data[1])
		return -EINVAL;
	switch (job->type) {
	case GMA_SGX_JOB_TA: type = SGXMKIF_CMD_TA; break;
	case GMA_SGX_JOB_TRANSFER: type = SGXMKIF_CMD_TRANSFER; break;
	case GMA_SGX_JOB_CLEAN_RENDER:
	case GMA_SGX_JOB_CLEAN_TRANSFER: type = SGXMKIF_CMD_CLEANUP; break;
	default: return -EINVAL;
	}
	ret = native_queue_prepare(b, type, &packet);
	if (ret)
		return ret;
	if (type == SGXMKIF_CMD_CLEANUP) {
		if (job->commit || job->fence_count || job->fence ||
		    b->dev->psSGXHostCtl->ui32CleanupStatus)
			return -EPROTO;
		packet.ui32Data[0] = job->type == GMA_SGX_JOB_CLEAN_RENDER ?
			PVRSRV_CLEANUPCMD_RC : PVRSRV_CLEANUPCMD_TC;
		packet.ui32Data[1] = job->data[1];
	} else {
		if (!job->commit || !job->fence || !job->fence_count ||
		    job->fence_count > (type == SGXMKIF_CMD_TA ? 2U : 1U))
			return -EINVAL;
		if (type == SGXMKIF_CMD_TA)
			memcpy(packet.ui32Data, job->data, sizeof(job->data));
		else
			packet.ui32Data[1] = job->data[1];
		ret = job->commit(job->plan);
		if (ret)
			return ret;
	}
	*kick = native_queue_publish(b, &packet);
	job->sequence = b->published;
	b->job_active = IMG_TRUE;
	return 0;
}

int gma3600_sgx_native_job_poll(void *runtime, const struct gma_sgx_job *job)
{
	struct gma_sgx_native_runtime_state *b = runtime;
	IMG_UINT32 value, i;
	int ret;

	if (!b || !job || !b->job_active || job->sequence < 2)
		return -EINVAL;
	ret = native_queue_consumed(b, job->sequence);
	if (ret)
		return ret;
	if (job->type == GMA_SGX_JOB_CLEAN_RENDER || job->type == GMA_SGX_JOB_CLEAN_TRANSFER) {
		value = b->dev->psSGXHostCtl->ui32CleanupStatus;
		if (!value)
			return -EAGAIN;
		/* The Intel 1.7 firmware has only COMPLETE, no hybrid busy/done bits. */
		if (value != PVRSRV_USSE_EDM_CLEANUPCMD_COMPLETE)
			return -EPROTO;
		b->dev->psSGXHostCtl->ui32CleanupStatus = 0;
		b->dev->ui32CacheControl |= SGXMKIF_CC_INVAL_DATA;
#if defined(SGX_FEATURE_SYSTEM_CACHE)
		b->dev->ui32CacheControl |= SGXMKIF_CC_INVAL_BIF_SL;
#endif
	} else {
		if (!job->fence || !job->fence_count || job->fence_count > 2)
			return -EINVAL;
		for (i = 0; i < job->fence_count; i++) {
			value = job->fence[i];
			if (!value)
				return -EAGAIN;
			if (value != 1)
				return -EPROTO;
		}
	}
	OSMemoryBarrier();
	b->job_active = IMG_FALSE;
	return 0;
}

int gma3600_sgx_native_info_begin(void *runtime, __u32 *kick, __u32 command[8])
{
	struct gma_sgx_native_runtime_state *b = runtime;
	PVRSRV_KERNEL_MEM_INFO *mem;
	PVRSRV_SGX_MISCINFO_INFO *misc;
	SGXMKIF_COMMAND request;
	int ret;

	if (!b || !b->hardware_owned || !kick || !command) return -EINVAL;
	mem = b->dev->psKernelSGXMiscMemInfo;
	if (!mem || !mem->pvLinAddrKM || mem->uAllocSize < sizeof(*misc) || !mem->sDevVAddr.uiAddr)
		return -EINVAL;
	ret = native_queue_prepare(b, SGXMKIF_CMD_GETMISCINFO, &request);
	if (ret)
		return ret;
	misc = mem->pvLinAddrKM;
	OSMemSet(misc, 0, sizeof(*misc));
	misc->ui32MiscInfoFlags = PVRSRV_USSE_MISCINFO_GET_STRUCT_SIZES;
	request.ui32Data[1] = mem->sDevVAddr.uiAddr;
	OSMemCopy(command, &request, sizeof(request));
	*kick = native_queue_publish(b, &request);
	return 0;
}
int gma3600_sgx_native_info_sample(void *runtime, struct gma_sgx_info_sample *out)
{
	struct gma_sgx_native_runtime_state *b = runtime;
	PVRSRV_SGXDEV_INFO *d;
	volatile IMG_UINT32 *words;
	unsigned int i;
	if (!b || !b->hardware_owned || b->published != 1 || !out) return -EINVAL;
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
