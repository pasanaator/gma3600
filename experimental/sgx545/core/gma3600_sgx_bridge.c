// SPDX-License-Identifier: GPL-2.0-only
/* Legacy-wire transport. Live commands require a trusted raw-I/O client. */
#include <linux/capability.h>
#include <linux/security.h>
#include <linux/compat.h>
#include <linux/fs.h>
#include <linux/kref.h>
#include <linux/list.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pid.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include "services_headers.h"
#include "mutex.h"
#include "lock.h"
#include "handle.h"
#include "pvr_bridge.h"
#include "pvr_bridge_km.h"
#include "sgx_bridge.h"
#include "sgxinfo.h"
#include "sgxinfokm.h"
#include "sgxmmu.h"
#include "sgx_bridge_km.h"
#include "power.h"
#include "sgx545_abi.h"
#include "sgx545_render.h"
#include "gma3600_sgx_bridge.h"
#include "gma3600_sgx_boot.h"
#include "gma3600_sgx_live.h"
#include "gma3600_sgx_buffers.h"
#include "gma3600_sgx_mmu.h"
#include "buffer_manager.h"
#include "gma3600_sgx_init.h"
#include "gma3600_sgx_bm.h"

#if !defined(PVR_SECURE_HANDLES)
#error The diagnostic bridge requires DDK secure handles
#endif
#if defined(PDUMP)
#error PDump CONNECT flags need a real implementation before enabling PDUMP
#endif
static_assert(SRV_FLAGS_PERSIST == SGX545_CONNECT_PDUMP_PERSIST);
static_assert(SRV_FLAGS_PDUMP_ACTIVE == SGX545_CONNECT_PDUMP_ACTIVE);
static_assert(PVRSRV_DEVICE_TYPE_UNKNOWN == SGX545_DEVICE_TYPE_UNKNOWN);
static_assert(PVRSRV_DEVICE_TYPE_SGX == SGX545_DEVICE_TYPE);
static_assert(PVRSRV_MEM_CACHE_CONSISTENT == SGX545_DEVICE_COHERENT);
static_assert(PVRSRV_MEM_EDM_PROTECT == SGX545_DEVICE_EDM_PROTECT);
static_assert(PVRSRV_MEM_ZERO == SGX545_DEVICE_ZERO);
static_assert(PVRSRV_BACKINGSTORE_SYSMEM_NONCONTIG == SGX545_SYSMEM_NONCONTIG);
static_assert(PVRSRV_MAX_DEVICES == SGX545_MAX_DEVICES);
static_assert(sizeof(PVRSRV_DEVICE_IDENTIFIER) == sizeof(struct sgx545_device_id));
static_assert(sizeof(PVRSRV_BRIDGE_OUT_CONNECT_SERVICES) == 16);
static_assert(offsetof(PVRSRV_BRIDGE_OUT_CONNECT_SERVICES, hKernelServices) == 8);
static_assert(sizeof(struct sgx545_connect_out) == 12);
static_assert(_IOC_NR(PVRSRV_BRIDGE_CONNECT_SERVICES) == SGX545_CMD_CONNECT);
static_assert(_IOC_NR(PVRSRV_BRIDGE_DISCONNECT_SERVICES) == SGX545_CMD_DISCONNECT);
static_assert(_IOC_NR(PVRSRV_BRIDGE_ENUM_DEVICES) == SGX545_CMD_ENUMERATE);
static_assert(_IOC_NR(PVRSRV_BRIDGE_ACQUIRE_DEVICEINFO) == SGX545_CMD_ACQUIRE);
static_assert(_IOC_NR(PVRSRV_BRIDGE_INITSRV_CONNECT) == SGX545_CMD_INIT_CONNECT);
static_assert(_IOC_NR(PVRSRV_BRIDGE_INITSRV_DISCONNECT) == SGX545_CMD_INIT_DISCONNECT);
static_assert(_IOC_NR(PVRSRV_BRIDGE_SGXINFO_FOR_SRVINIT) == SGX545_CMD_INIT_INFO);
static_assert(PVRSRV_MAX_CLIENT_HEAPS == SGX545_MAX_HEAPS);
static_assert(sizeof(IMG_DEV_PHYADDR) == 4);
static_assert(SGX_MMU_PTE_ADDR_ALIGNSHIFT == 0);
static_assert(sizeof(PVRSRV_HEAP_INFO) == 32);
static_assert(sizeof(struct sgx545_heap32) == 24);
static_assert(sizeof(struct sgx545_init_info_out) == 776);
static_assert(_IOC_NR(PVRSRV_BRIDGE_ALLOC_SHARED_SYS_MEM) == SGX545_CMD_ALLOC_SHARED);
static_assert(_IOC_NR(PVRSRV_BRIDGE_FREE_SHARED_SYS_MEM) == SGX545_CMD_FREE_SHARED);
static_assert(_IOC_NR(PVRSRV_BRIDGE_MHANDLE_TO_MMAP_DATA) == SGX545_CMD_MAP_INFO);
static_assert(SGX545_BUFFER_WC == PVRSRV_HAP_WRITECOMBINE);
static_assert(SGX545_BUFFER_CACHE_MASK == PVRSRV_HAP_CACHETYPE_MASK);
static_assert(SGX545_BUFFER_MULTI == PVRSRV_HAP_MULTI_PROCESS);
static_assert(SGX545_BUFFER_SINGLE == PVRSRV_HAP_SINGLE_PROCESS);
static_assert(_IOC_SIZE(SGX545_IOCTL_INIT_REQUIREMENTS) == sizeof(struct sgx545_init_requirements));
static_assert(_IOC_SIZE(SGX545_IOCTL_INIT_STAGE) == sizeof(struct sgx545_init_stage));
static_assert(_IOC_SIZE(SGX545_IOCTL_INIT_VALIDATE) == sizeof(struct sgx545_init_stage));
static_assert(_IOC_SIZE(SGX545_IOCTL_INIT_CONTROL) == sizeof(struct sgx545_init_control));
static_assert(_IOC_SIZE(SGX545_IOCTL_INIT_CONTENT) == sizeof(struct sgx545_init_content));
static_assert(_IOC_SIZE(SGX545_IOCTL_NATIVE_CYCLE) == sizeof(struct sgx545_native_cycle));
static_assert(_IOC_SIZE(SGX545_IOCTL_NATIVE_RUNTIME) == sizeof(struct sgx545_native_runtime));
static_assert(_IOC_SIZE(SGX545_IOCTL_BM_CHECK) == sizeof(struct sgx545_bm_check));
static_assert(_IOC_SIZE(SGX545_IOCTL_BM_INFO) == sizeof(struct sgx545_bm_info));
static_assert(_IOC_SIZE(SGX545_IOCTL_BOOT_OWNER) == sizeof(struct sgx545_boot_owner));
static_assert(_IOC_SIZE(SGX545_IOCTL_LIVE_BOOT) == sizeof(struct sgx545_live_boot));
static_assert(_IOR('G', 15, __u32) == SGX545_IOCTL_RENDER_READY);

struct gma_sgx_bridge {
	struct miscdevice misc;
	struct kref ref;
	struct mutex lock;
	struct list_head files;
	struct gma_sgx_bridge_stats stats;
	struct gma_sgx_file *init_owner;
	struct gma_sgx_buffers *buffers;
	struct gma_sgx_stage *stage;
	u32 client_contexts;
	wait_queue_head_t event_wait;
	u64 event_sequence;
	u32 next_token;
	bool online, registered, native_bm;
};

/* A pin holds the CPU backing until all native PTEs have been removed. */
struct gma_sgx_device_allocation {
	struct gma_sgx_device_allocation *next;
	struct gma_sgx_mmu_binding binding;
	void *pin;
	BM_HEAP *native_heap;
	void *bm;
	u32 token, flags, alignment;
	u32 registration;
	u32 *fence;
	u32 fence_address, scene_limit;
	bool submitted;
	struct gma_sgx_device_allocation *sync;
};
struct device_visit_context {
	struct gma_sgx_device_allocation *allocation;
	BM_HEAP *heap;
	u32 alignment, tables;
	bool verify, native_bm;
	void *linear;
	u32 bytes;
};

struct gma_sgx_file {
	struct gma_sgx_bridge *bridge;
	struct list_head link;
	struct pid *owner;
	struct sgx545_session session;
	PVRSRV_HANDLE_BASE *handles;
	IMG_HANDLE service_handle, device_handle;
	/* A client and the initializer never share a heap cache or handle base. */
	PVRSRV_PER_PROCESS_DATA client;
	IMG_HANDLE memory_context;
	u32 context_token, client_heap_count;
	bool counted, closed, live_client;
	u32 event_token;
	struct {
		u64 seen;
		u32 token;
	} events[16];
	IMG_HANDLE heap_handles[SGX545_MAX_HEAPS];
	struct sgx545_init_info_out init_info;
	u32 heap_count;
	bool info_ready, info_dirty;
	struct gma_sgx_device_allocation *device_allocations;
	struct gma_sgx_device_allocation *hw_contexts;
};

struct gma_sgx_stage {
	struct gma_sgx_live *live;
	struct sgx545_init2_info32 boot_info;
	u32 boot_pd;
	struct gma_sgx_boot_plan *boot_plan;
	u32 parent_abi;
	bool parent_leased;
	struct gma_sgx_native_init snapshot;
	struct gma_sgx_init_memory memory[SGX545_INIT_MAX_BUFFERS];
	struct sgx545_content_measure content[SGX545_INIT_MAX_BUFFERS];
	struct gma_sgx_device_allocation *allocations;
	struct pid *owner;
	u32 id, count, tokens[SGX545_INIT_MAX_BUFFERS];
	bool dirty;
	void *runtime;
	struct gma_sgx_file *runtime_owner;
};

static void bridge_free(struct kref *ref);

/* No native pointer/handle is exposed. Wire IDs never repeat in this lifetime. */
static int new_token(struct gma_sgx_bridge *b, u32 *token)
{
	if (b->next_token == U32_MAX)
		return -ENOSPC;
	*token = ++b->next_token;
	return 0;
}

/* A client connects on its own descriptor after the initializer has exited.
 * The legacy command streams are trusted raw GPU programs. Never delegate
 * this descriptor to desktop applications or accept direct untrusted jobs. */
static bool render_available(struct gma_sgx_file *f)
{
	struct gma_sgx_bridge *b = f->bridge;
	struct gma_sgx_stage *s = b->stage;
	struct gma_sgx_live *l = s ? s->live : NULL;

	return b->online && b->native_bm && b->stats.native_bindings && gma3600_sgx_render_enabled() &&
		s && s->parent_leased && !s->dirty && s->runtime && s->runtime_owner &&
		s->runtime_owner != f && s->runtime_owner->closed &&
		l && l->runtime == s->runtime && l->sealed && l->attached && !l->io_error &&
		l->boot.state == GMA_SGX_BOOT_READY &&
		l->info.complete && !l->info.error && !l->info.mismatches && !l->job_error &&
		(!f->handles || f->live_client) &&
		capable(CAP_SYS_RAWIO) && !security_locked_down(LOCKDOWN_PCI_ACCESS);
}

/* Backend calls run with bridge->lock and the DDK bridge mutex held. */
static int backend_connect(void *ctx, u32 *token)
{
	struct gma_sgx_file *f = ctx;
	int ret;

	if (f->handles)
		return -EIO;
	f->live_client = render_available(f);
	ret = new_token(f->bridge, token);
	if (ret)
		return ret;
	ret = PVRSRVAllocHandleBase(&f->handles);
	if (ret)
		return ret;
	ret = PVRSRVAllocHandle(f->handles, &f->service_handle, f,
			       PVRSRV_HANDLE_TYPE_PERPROC_DATA, PVRSRV_HANDLE_ALLOC_FLAG_NONE);
	if (ret) {
		if (PVRSRVFreeHandleBase(f->handles))
			f->bridge->stats.errors++;
		else
			f->handles = NULL;
		return ret;
	}
	f->bridge->stats.connections++;
	f->counted = true;
	return 0;
}

static int backend_client_info(void *ctx, struct sgx545_client_info_out *client,
			       struct sgx545_internal_info_out *internal)
{
	struct gma_sgx_file *f = ctx;
	struct gma_sgx_stage *stage = f->bridge->stage;

	if (!f->live_client || !render_available(f))
		return -EACCES;
	client->pid = task_tgid_vnr(current);
	memcpy(client->dev_data, stage->boot_info.dev_data, sizeof(client->dev_data));
	/* InitDevInfo sets bForcePTOff false for this profile. Hybrid has no
	 * legacy flags. This token identifies the sealed host-control allocation
	 * and grants no client mapping or free rights over the firmware page. */
	internal->host_control = stage->boot_info.host_control;
	return 0;
}

static int backend_sgx_misc(void *ctx, struct sgx545_misc32 *info)
{
	struct gma_sgx_file *f = ctx;
	struct gma_sgx_stage *stage = f->bridge->stage;

	if (!f->live_client || !render_available(f))
		return -EACCES;
	switch (info->request) {
	case SGX545_MISC_CLOCK:
		/* The first union word is the nominal timing used during reset. */
		info->clock_hz = SYS_SGX_CLOCK_SPEED;
		break;
	case SGX545_MISC_FIRMWARE:
		/* Only the seven feature words of the sealed GETMISCINFO sample.
		 * No additional kick or exposure of the shared firmware buffer. */
		memcpy(info->features, &stage->live->info.sample.words[1], sizeof(info->features));
		break;
	case SGX545_MISC_DRIVER:
		/* This describes the translated Intel client ABI, not the firmware. */
		info->version = SGX545_DDK_VERSION;
		info->build = SGX545_DDK_BUILD;
		info->options = stage->boot_info.build_options;
		break;
	default:
		return -EOPNOTSUPP;
	}
	return 0;
}

static int backend_enumerate(void *ctx, struct sgx545_enumerate_out *out)
{
	PVRSRV_DEVICE_IDENTIFIER ids[PVRSRV_MAX_DEVICES];
	u32 count, i;
	int ret;

	ret = PVRSRVEnumerateDevicesKM(&count, ids);
	if (ret)
		return ret;
	if (count > SGX545_MAX_DEVICES)
		return -EOVERFLOW;
	out->count = count;
	for (i = 0; i < count; i++) {
		out->devices[i].type = ids[i].eDeviceType;
		out->devices[i].device_class = ids[i].eDeviceClass;
		out->devices[i].index = ids[i].ui32DeviceIndex;
	}
	return 0;
}

static int backend_acquire(void *ctx, u32 index, u32 type, u32 *token)
{
	struct gma_sgx_file *f = ctx;
	IMG_HANDLE device;
	int ret;

	if (!f->handles || f->device_handle || type != PVRSRV_DEVICE_TYPE_SGX)
		return -EINVAL;
	ret = new_token(f->bridge, token);
	if (ret)
		return ret;
	/* UNKNOWN selects by index; selecting by type would ignore a bad index. */
	ret = PVRSRVAcquireDeviceDataKM(index, PVRSRV_DEVICE_TYPE_UNKNOWN, &device);
	if (ret)
		return ret;
	return PVRSRVAllocHandle(f->handles, &f->device_handle, device,
				 PVRSRV_HANDLE_TYPE_DEV_NODE, PVRSRV_HANDLE_ALLOC_FLAG_SHARED);
}

static int backend_release_device(void *ctx)
{
	struct gma_sgx_file *f = ctx;
	int ret = PVRSRVReleaseHandle(f->handles, f->device_handle, PVRSRV_HANDLE_TYPE_DEV_NODE);

	if (!ret)
		f->device_handle = NULL;
	else
		f->bridge->stats.errors++;
	return ret;
}

static int backend_init_connect(void *ctx)
{
	struct gma_sgx_file *f = ctx;
	struct gma_sgx_bridge *b = f->bridge;

	if (!OSProcHasPrivSrvInit())
		return -EPERM;
	if (!f->handles || b->init_owner || b->client_contexts ||
	    PVRSRVGetInitServerState(PVRSRV_INIT_SERVER_RUNNING) ||
	    PVRSRVGetInitServerState(PVRSRV_INIT_SERVER_RAN))
		return PVRSRV_ERROR_SRV_CONNECT_FAILED;
	PVRSRVSetInitServerState(PVRSRV_INIT_SERVER_RUNNING, IMG_TRUE);
	b->init_owner = f;
	b->stats.init_running = 1;
	return 0;
}

static int backend_init_abort(void *ctx, int rollback)
{
	struct gma_sgx_file *f = ctx;
	struct gma_sgx_bridge *b = f->bridge;

	if (b->init_owner != f)
		return PVRSRV_ERROR_SRV_DISCONNECT_FAILED;
	/* No SysFinalise/power/firmware path. A delivered attempt is one-shot. */
	PVRSRVSetInitServerState(PVRSRV_INIT_SERVER_RUNNING, IMG_FALSE);
	if (!rollback) {
		PVRSRVSetInitServerState(PVRSRV_INIT_SERVER_RAN, IMG_TRUE);
		PVRSRVSetInitServerState(PVRSRV_INIT_SERVER_SUCCESSFUL, IMG_FALSE);
		b->stats.init_ran = 1;
	}
	b->stats.init_running = 0;
	b->init_owner = NULL;
	return 0;
}

static int backend_release_init_info(void *ctx)
{
	struct gma_sgx_file *f = ctx;
	unsigned int i;
	int ret, error = 0;

	for (i = 0; i < SGX545_MAX_HEAPS; i++) {
		if (!f->heap_handles[i])
			continue;
		ret = PVRSRVReleaseHandle(f->handles, f->heap_handles[i],
					 PVRSRV_HANDLE_TYPE_DEV_MEM_HEAP);
		if (ret) {
			f->bridge->stats.errors++;
			error = ret;
			continue;
		}
		f->heap_handles[i] = NULL;
		f->heap_count--;
		f->bridge->stats.heap_handles--;
	}
	f->info_ready = false;
	f->info_dirty = !!error;
	if (!error)
		memset(&f->init_info, 0, sizeof(f->init_info));
	return error;
}

static int cache_heaps(struct gma_sgx_file *f, const PVRSRV_HEAP_INFO *heaps, u32 count)
{
	u32 i, j;
	int ret;

	if (count > SGX545_MAX_HEAPS)
		return -EOVERFLOW;
	for (i = 0; i < count; i++) {
		const PVRSRV_HEAP_INFO *heap = &heaps[i];
		struct sgx545_heap32 *wire = &f->init_info.heaps[i];

		wire->id = heap->ui32HeapID;
		if (wire->id == SGX545_UNDEFINED_HEAP)
			continue;
		wire->base = heap->sDevVAddrBase.uiAddr;
		wire->size = heap->ui32HeapByteSize;
		wire->attributes = heap->ui32Attribs;
		wire->tile_stride = heap->ui32XTileStride;
		if (!heap->hDevMemHeap)
			continue;
		for (j = 0; j < i; j++)
			if (heaps[j].ui32HeapID != SGX545_UNDEFINED_HEAP &&
			    heaps[j].hDevMemHeap == heap->hDevMemHeap)
				break;
		if (j < i) {
			wire->handle = f->init_info.heaps[j].handle;
			continue;
		}
		ret = new_token(f->bridge, &wire->handle);
		if (ret)
			return ret;
		ret = PVRSRVAllocHandle(f->handles, &f->heap_handles[i], heap->hDevMemHeap,
					PVRSRV_HANDLE_TYPE_DEV_MEM_HEAP, PVRSRV_HANDLE_ALLOC_FLAG_SHARED);
		if (ret)
			return ret;
		f->heap_count++;
		f->bridge->stats.heap_handles++;
	}
	f->info_ready = true;
	return 0;
}

static int backend_init_info(void *ctx, struct sgx545_init_info_out *out)
{
	struct gma_sgx_file *f = ctx;
	SGX_BRIDGE_INFO_FOR_SRVINIT info = {0};
	IMG_HANDLE device;
	int ret;

	if (f->bridge->init_owner != f)
		return -EACCES;
	if (f->info_dirty)
		return -EIO;
	if (f->info_ready) {
		*out = f->init_info;
		return 0;
	}
	ret = PVRSRVLookupHandle(f->handles, &device, f->device_handle,
				 PVRSRV_HANDLE_TYPE_DEV_NODE);
	if (ret)
		return ret;
	ret = SGXGetInfoForSrvinitKM(device, &info);
	if (ret)
		return ret;
	f->init_info.page_directory = info.sPDDevPAddr.uiAddr;
	ret = cache_heaps(f, info.asHeapInfo, SGX545_MAX_HEAPS);
	if (ret)
		return backend_release_init_info(f) ? -EIO : ret;
	*out = f->init_info;
	return 0;
}

static int backend_destroy_context(void *ctx)
{
	struct gma_sgx_file *f = ctx;

	if (!f->client.hResManContext)
		return -ENOENT;
	if (f->device_allocations || f->hw_contexts)
		return -EBUSY;
	if (backend_release_init_info(f))
		return -EIO;
	/* The only resource registered on this private list is the BM context.
	 * ResMan runs its destructor once, after all wrapped pages are retired. */
	PVRSRVResManDisconnect(f->client.hResManContext, IMG_FALSE);
	memset(&f->client, 0, sizeof(f->client));
	f->memory_context = NULL;
	f->context_token = f->client_heap_count = 0;
	f->bridge->client_contexts--;
	return 0;
}

static int backend_create_context(void *ctx, struct sgx545_context_out *out)
{
	struct gma_sgx_file *f = ctx;
	struct gma_sgx_bridge *b = f->bridge;
	PVRSRV_HEAP_INFO heaps[SGX545_MAX_HEAPS] = {0};
	IMG_BOOL shared[SGX545_MAX_HEAPS] = {0}, created = IMG_FALSE;
	IMG_HANDLE device;
	int ret;

	if (!b->native_bm)
		return -EOPNOTSUPP;
	if ((b->init_owner || b->stage) &&
	    (!f->live_client || !render_available(f) || (b->client_contexts && !f->memory_context)))
		return -EBUSY;
	if (f->info_dirty)
		return -EIO;
	if (!f->client.hResManContext) {
		if (f->info_ready || f->device_allocations)
			return -EBUSY;
		ret = PVRSRVLookupHandle(f->handles, &device, f->device_handle,
					 PVRSRV_HANDLE_TYPE_DEV_NODE);
		if (ret)
			return ret;
		ret = PVRSRVResManConnect(&f->client, &f->client.hResManContext);
		if (ret)
			return ret;
		b->client_contexts++;
		ret = PVRSRVCreateDeviceMemContextKM(device, &f->client, &f->memory_context,
				&f->client_heap_count, heaps, &created, shared);
		if (!ret && (!created || !f->memory_context || !f->client_heap_count))
			ret = -EIO;
		if (!ret)
			ret = cache_heaps(f, heaps, f->client_heap_count);
		if (!ret)
			ret = new_token(b, &f->context_token);
		if (ret)
			return backend_destroy_context(f) ? -EIO : ret;
	}
	out->context = f->context_token;
	out->count = f->client_heap_count;
	memcpy(out->heaps, f->init_info.heaps, sizeof(out->heaps));
	return 0;
}

static int backend_heap_info(void *ctx, struct sgx545_heap_info_out *out)
{
	struct gma_sgx_file *f = ctx;

	if (!f->memory_context || !f->info_ready || f->info_dirty)
		return -EIO;
	out->count = f->client_heap_count;
	memcpy(out->heaps, f->init_info.heaps, sizeof(out->heaps));
	return 0;
}

static struct gma_sgx_device_allocation **device_slot(struct gma_sgx_file *f, u32 token)
{
	struct gma_sgx_device_allocation **slot = &f->device_allocations;

	while (*slot && (*slot)->token != token)
		slot = &(*slot)->next;
	return slot;
}

static int device_visit(void *context, struct page **pages, u32 count)
{
	struct device_visit_context *ctx = context;
	u32 *physical, i;
	int ret;

	if (!count || count > SGX545_BUFFER_MAX_BYTES / 4096)
		return -EINVAL;
	physical = kcalloc(count, sizeof(*physical), GFP_KERNEL);
	if (!physical)
		return -ENOMEM;
	/* CPU page order is essential: a GPU VA must name the same buffer byte. */
	for (i = 0; i < count; i++) {
		if (upper_32_bits(page_to_phys(pages[i]))) {
			kfree(physical);
			return -EOVERFLOW;
		}
		physical[i] = page_to_phys(pages[i]);
	}
	if (ctx->verify && ctx->allocation->bm)
		ret = gma3600_sgx_bm_verify(ctx->allocation->bm, physical, count, &ctx->tables);
	else if (ctx->verify)
		ret = gma3600_sgx_mmu_verify(&ctx->allocation->binding, physical, count, &ctx->tables);
	else if (ctx->native_bm)
		ret = gma3600_sgx_bm_allocate(ctx->heap, physical, count, ctx->linear, ctx->bytes,
			ctx->allocation->flags, ctx->alignment, &ctx->allocation->bm, &ctx->allocation->binding);
	else
		ret = gma3600_sgx_mmu_bind_flags(ctx->heap->pMMUHeap, physical, count,
			ctx->alignment, ctx->allocation->flags & SGX545_DEVICE_MMU_FLAGS, &ctx->allocation->binding);
	kfree(physical);
	return ret;
}

static int device_free_owned(struct gma_sgx_bridge *b, void *owner,
	struct gma_sgx_device_allocation **slot)
{
	struct gma_sgx_device_allocation *allocation = *slot;
	bool native_owned = allocation->bm != NULL;
	int ret;

	if (allocation->binding.failed) ret = -EIO;
	else if (native_owned) ret = gma3600_sgx_bm_release(&allocation->bm);
	else ret = gma3600_sgx_mmu_unbind(&allocation->binding);
	if (ret) {
		b->stats.device_errors++;
		return ret; /* Retain both the RAM pin and the native bookkeeping. */
	}
	if (native_owned) { b->stats.bm_allocations--; b->stats.bm_pages -= allocation->binding.pages; }
	*slot = allocation->next;
	b->stats.device_allocations--;
	b->stats.device_pages -= allocation->binding.bytes / 4096;
	gma_sgx_buffer_unpin(allocation->pin);
	ret = gma_sgx_buffer_free(b->buffers, owner, allocation->token);
	kfree(allocation);
	return ret;
}

static int backend_free_device(void *context, u32 token)
{
	struct gma_sgx_file *f = context;
	struct gma_sgx_device_allocation **slot = device_slot(f, token);
	struct gma_sgx_device_allocation *hw;
	int ret;

	if (!*slot) return -ENOENT;
	/* A split scene may still reference any buffer existing at its last TA.
	 * Newer, unpublished allocations can still be rolled back on EFAULT. */
	for (hw = f->hw_contexts; hw; hw = hw->next)
		if (token <= hw->scene_limit)
			return -EBUSY;
	if ((*slot)->sync) {
		ret = device_free_owned(f->bridge, f, &(*slot)->sync);
		if (ret) {
			f->info_dirty = true;
			return ret;
		}
	}
	ret = device_free_owned(f->bridge, f, slot);
	if (ret) f->info_dirty = true;
	return ret;
}

static int alloc_device_backing(void *context, u32 heap_token, u32 flags, u32 bytes,
	u32 alignment, struct sgx545_alloc_device_out *out)
{
	struct gma_sgx_file *f = context;
	struct gma_sgx_device_allocation *allocation;
	struct device_visit_context visit = {.alignment = alignment, .native_bm = f->bridge->native_bm};
	struct sgx545_alloc_shared_out backing;
	u32 i, token, attrs;
	int ret;

	if ((!f->memory_context && f->bridge->init_owner != f) || !f->info_ready)
		return -EACCES;
	if (f->info_dirty)
		return -EIO;
	for (i = 0; i < SGX545_MAX_HEAPS; i++)
		if (f->init_info.heaps[i].handle && f->init_info.heaps[i].handle == heap_token)
			break;
	if (i == SGX545_MAX_HEAPS || !f->heap_handles[i])
		return -ENOENT;
	/* BM_Alloc inherits heap attributes when no CPU cache override is supplied.
	 * The private backing provider implements only these WC system-memory heaps. */
	attrs = f->init_info.heaps[i].attributes;
	if (f->memory_context && (attrs & SGX545_BUFFER_SINGLE)) {
		if ((attrs | flags) & SGX545_BUFFER_MULTI)
			return -EOPNOTSUPP;
		flags &= ~SGX545_BUFFER_SINGLE;
	} else if (attrs & SGX545_BUFFER_SINGLE) {
		return -EOPNOTSUPP;
	}
	if (!sgx545_device_flags_valid(flags) ||
	    (attrs & SGX545_BUFFER_CACHE_MASK) != SGX545_BUFFER_WC ||
	    (attrs & ~(SGX545_HEAP_FLAGS | SGX545_BUFFER_SINGLE)))
		return -EOPNOTSUPP;
	ret = PVRSRVLookupHandle(f->handles, (void **)&visit.heap, f->heap_handles[i],
		PVRSRV_HANDLE_TYPE_DEV_MEM_HEAP);
	if (ret)
		return -EIO;
	allocation = kzalloc(sizeof(*allocation), GFP_KERNEL);
	if (!allocation)
		return -ENOMEM;
	ret = new_token(f->bridge, &token);
	if (ret)
		goto fail;
	ret = gma_sgx_buffer_alloc(f->bridge->buffers, f, token, SGX545_BUFFER_WC, bytes, &backing);
	if (ret)
		goto fail;
	ret = gma_sgx_buffer_pin(f->bridge->buffers, f, token, &allocation->pin);
	if (ret) {
		gma_sgx_buffer_free(f->bridge->buffers, f, token);
		goto fail;
	}
	allocation->native_heap = visit.heap; allocation->alignment = alignment;
	allocation->token = token;
	allocation->flags = flags | attrs | SGX545_RAM_BACKED;
	if (!(attrs & SGX545_BUFFER_SINGLE))
		allocation->flags |= SGX545_BUFFER_MULTI;
	allocation->next = f->device_allocations;
	f->device_allocations = allocation;
	f->bridge->stats.device_allocations++;
	visit.allocation = allocation;
	ret = gma_sgx_buffer_describe(f->bridge->buffers, f, token, &visit.linear, &visit.bytes);
	if (!ret) ret = gma_sgx_buffer_visit(f->bridge->buffers, f, token, device_visit, &visit);
	if (allocation->bm) {
		f->bridge->stats.bm_allocations++; f->bridge->stats.bm_pages += allocation->binding.pages;
	}
	/* Account only reservations actually obtained, including quarantined ones. */
	f->bridge->stats.device_pages += allocation->binding.bytes / 4096;
	if (ret) {
		if (backend_free_device(f, token))
			return -EIO;
		return ret;
	}
	memset(out, 0, sizeof(*out));
	out->kernel_mem = token;
	out->mem = backing.mem;
	out->mem.device_address = allocation->binding.address;
	out->mem.flags = allocation->flags;
	return 0;
fail:
	kfree(allocation);
	return ret;
}

static int backend_alloc_device(void *context, u32 heap_token, u32 flags, u32 bytes,
	u32 alignment, struct sgx545_alloc_device_out *out)
{
	struct gma_sgx_file *f = context;
	struct gma_sgx_device_allocation *parent, *sync;
	struct sgx545_alloc_device_out counters;
	u32 i, base;
	int ret;

	if (flags & SGX545_DEVICE_NO_SYNC)
		return alloc_device_backing(f, heap_token, flags, bytes, alignment, out);
	if (!f->memory_context)
		return -EOPNOTSUPP;
	for (i = 0; i < f->client_heap_count; i++)
		if (f->init_info.heaps[i].id == HEAP_ID(PVRSRV_DEVICE_TYPE_SGX, SGX_SYNCINFO_HEAP_ID))
			break;
	if (i == f->client_heap_count)
		return -ENOENT;
	/* BM wraps each backing independently. Pair them here so the native
	 * allocator never constructs a hybrid-format sync object. */
	ret = alloc_device_backing(f, heap_token, flags | SGX545_DEVICE_NO_SYNC,
				   bytes, alignment, out);
	if (ret)
		return ret;
	parent = f->device_allocations;
	ret = alloc_device_backing(f, f->init_info.heaps[i].handle,
			SGX545_DEVICE_ACCESS | SGX545_DEVICE_COHERENT |
			SGX545_DEVICE_NO_SYNC | SGX545_DEVICE_ZERO,
			sizeof(struct sgx545_sync_data32), 4096, &counters);
	if (ret) {
		if (backend_free_device(f, out->kernel_mem))
			return -EIO;
		memset(out, 0, sizeof(*out));
		return ret;
	}
	/* Keep the mapping file-owned but remove its independent free handle. */
	sync = f->device_allocations;
	f->device_allocations = sync->next;
	sync->next = NULL;
	parent->sync = sync;
	parent->flags &= ~SGX545_DEVICE_NO_SYNC;
	out->mem.flags = parent->flags;
	base = sync->binding.address;
	out->sync.write_complete_address = base + offsetof(struct sgx545_sync_data32, write_complete);
	out->sync.read_complete_address = base + offsetof(struct sgx545_sync_data32, read_complete);
	out->sync.mapping = counters.mem.mapping;
	out->sync.handle = sync->token;
	return 0;
}

static int backend_unregister_hw(void *ctx, u32 registration, u32 token)
{
	struct gma_sgx_file *f = ctx;
	struct gma_sgx_device_allocation **slot = &f->hw_contexts;
	int ret;

	while (*slot && (*slot)->token != token)
		slot = &(*slot)->next;
	if (!*slot || (*slot)->registration != registration)
		return -ENOENT;
	if ((*slot)->submitted) {
		struct gma_sgx_job clean = {
			.type = registration == SGX545_CMD_REGISTER_RENDER ?
				GMA_SGX_JOB_CLEAN_RENDER : GMA_SGX_JOB_CLEAN_TRANSFER,
			.data = {0, (*slot)->binding.address},
		};

		/* Even a forced close cannot skip firmware retirement. A lost
		 * device or timeout keeps this file and all its mappings pinned. */
		if (!f->live_client || !f->bridge->online || !f->bridge->stage)
			return -EBUSY;
		ret = gma_sgx_live_execute(f->bridge->stage->live, &clean);
		if (ret)
			return ret;
		(*slot)->submitted = false;
		(*slot)->scene_limit = 0;
	}
	ret = device_free_owned(f->bridge, &f->hw_contexts, slot);
	if (ret)
		f->info_dirty = true;
	return ret;
}

/* Reserve two private status words after the context image in the same
 * EDM-protected page. Neither the image nor the words have a CPU mmap token. */
static int backend_register_hw(void *ctx, u32 command, const void *image, u32 bytes,
			       u32 pd_offset, struct sgx545_hw_context_out *out)
{
	struct gma_sgx_file *f = ctx;
	BM_CONTEXT *memory = f->memory_context;
	struct sgx545_alloc_device_out buffer;
	struct gma_sgx_device_allocation **slot, *allocation;
	void *linear;
	u32 size, i, pd;
	int ret;

	if (!memory || !memory->psMMUContext || !memory->psDeviceNode ||
	    !memory->psDeviceNode->pfnMMUGetPDDevPAddr || f->info_dirty)
		return -EIO;
	pd = memory->psDeviceNode->pfnMMUGetPDDevPAddr(memory->psMMUContext).uiAddr;
	if (!pd || (pd & 4095))
		return -EIO;
	for (i = 0; i < f->client_heap_count; i++)
		if (f->init_info.heaps[i].id == HEAP_ID(PVRSRV_DEVICE_TYPE_SGX, SGX_KERNEL_DATA_HEAP_ID))
			break;
	if (i == f->client_heap_count)
		return -ENOENT;
	ret = backend_alloc_device(f, f->init_info.heaps[i].handle, SGX545_INTEL_INIT_FLAGS,
				   bytes + 2 * sizeof(u32), 4096, &buffer);
	if (ret)
		return ret;
	slot = device_slot(f, buffer.kernel_mem);
	allocation = *slot;
	ret = gma_sgx_buffer_describe(f->bridge->buffers, f, buffer.kernel_mem, &linear, &size);
	if (!ret && (!allocation || !linear || size != bytes + 2 * sizeof(u32) ||
		     bytes < sizeof(pd) || (bytes & 3) || pd_offset > bytes - sizeof(pd)))
		ret = -EIO;
	/* Remove the backing from the file's mmap/free namespace before writing
	 * the page directory word. Even a guessed context ID cannot map it. */
	if (!ret)
		ret = gma_sgx_buffers_transfer(f->bridge->buffers, f, &f->hw_contexts,
					       &buffer.kernel_mem, 1);
	if (ret)
		return backend_free_device(f, buffer.kernel_mem) ? -EIO : ret;
	*slot = allocation->next;
	allocation->registration = command;
	allocation->fence = (u32 *)((unsigned char *)linear + bytes);
	allocation->fence_address = allocation->binding.address + bytes;
	allocation->next = f->hw_contexts;
	f->hw_contexts = allocation;
	memcpy(linear, image, bytes);
	memcpy((unsigned char *)linear + pd_offset, &pd, sizeof(pd));
	wmb();
	out->handle = buffer.kernel_mem;
	out->address = allocation->binding.address;
	return 0;
}

static_assert(sizeof(struct sgx545_ta_shared) == 480);
static_assert(sizeof(struct sgx545_transfer_shared) == 220);
#include "gma3600_sgx_render.inc"

static int stage_requirements(struct gma_sgx_file *f, struct sgx545_init_requirements *out)
{
	if (!f->session.services || out->services != f->session.services ||
	    !f->session.device || out->device != f->session.device) return -ENOENT;
	if (f->bridge->init_owner != f || !f->info_ready) return -EACCES;
	gma_sgx_init_requirements(out);
	return 0;
}

static int stage_prepare(struct gma_sgx_file *f, const struct sgx545_init2_in32 *wire,
	struct sgx545_init_stage *message, struct gma_sgx_stage **result)
{
	struct gma_sgx_bridge *b = f->bridge;
	struct gma_sgx_stage *s;
	u32 i;
	int ret;

	*result = NULL;
	if (!f->session.services || message->services != f->session.services ||
	    !f->session.device || message->device != f->session.device || wire->device != f->session.device)
		return -ENOENT;
	if (!OSProcHasPrivSrvInit()) return -EPERM;
	if (b->stage) return -EBUSY;
	if (b->init_owner != f || !f->info_ready || !f->session.initializer) return -EACCES;
	if (f->info_dirty) return -EIO;
	if (message->flags || message->stage || message->buffers || message->pages ||
	    message->request_bytes != sizeof(*wire)) return -EINVAL;
	s = kzalloc(sizeof(*s), GFP_KERNEL);
	if (!s) return -ENOMEM;
	ret = gma_sgx_init_tokens(wire, s->tokens, &s->count);
	if (ret) goto fail;
	for (i = 0; i < s->count; i++) {
		struct gma_sgx_device_allocation *a = *device_slot(f, s->tokens[i]);
		struct device_visit_context visit = {.allocation = a, .verify = true};

		if (!a) { ret = -ENOENT; goto fail; }
		ret = gma_sgx_buffer_visit(b->buffers, f, a->token, device_visit, &visit);
		if (ret) goto fail;
		s->memory[i].token = a->token; s->memory[i].address = a->binding.address;
		s->memory[i].flags = a->flags;
		ret = gma_sgx_buffer_describe(b->buffers, f, a->token,
			&s->memory[i].linear, &s->memory[i].bytes);
		if (ret) goto fail;
		ret = gma_sgx_buffer_measure(b->buffers, f, a->token, &s->content[i]);
		if (ret) goto fail;
	}
	ret = gma_sgx_init_translate(wire, s->memory, s->count, &s->snapshot);
	if (ret) goto fail;
	s->boot_info = wire->info;
	s->boot_pd = f->init_info.page_directory;
	for (i = 0; b->native_bm && i < s->count; i++) {
		struct gma_sgx_device_allocation *a = *device_slot(f, s->tokens[i]);
		ret = gma3600_sgx_bm_info(a->bm, &s->snapshot.memory[i], 1);
		if (ret) goto fail;
	}
	*result = s;
	return 0;
fail:
	kfree(s);
	return ret;
}

static int stage_validate(struct gma_sgx_file *f, const struct sgx545_init2_in32 *wire,
	struct sgx545_init_stage *message)
{
	struct gma_sgx_stage *s;
	u32 i;
	int ret = stage_prepare(f, wire, message, &s);

	if (ret) return ret;
	message->buffers = s->count;
	for (i = 0; i < s->count; i++)
		message->pages += (s->memory[i].bytes + 4095) / 4096;
	kfree(s);
	return 0;
}

static void stage_drop_metadata(struct gma_sgx_bridge *b)
{
	struct gma_sgx_stage *s = b->stage;

	b->stage = NULL;
	b->stats.stages = b->stats.staged_buffers = b->stats.staged_pages = 0;
	put_pid(s->owner);
	if (s->live) kfree(s->live); /* Sealed stages never reach metadata teardown. */
	kfree(s);
	kref_put(&b->ref, bridge_free);
}

static int stage_commit(struct gma_sgx_file *f, struct gma_sgx_stage *s)
{
	struct gma_sgx_bridge *b = f->bridge;
	u32 i;
	int ret;

	ret = new_token(b, &s->id);
	if (ret) return ret;
	ret = gma_sgx_buffers_transfer(b->buffers, f, s, s->tokens, s->count);
	if (ret) return ret;
	/* The bridge mutex prevents owner changes between validation and this move. */
	for (i = 0; i < s->count; i++) {
		struct gma_sgx_device_allocation **slot = device_slot(f, s->tokens[i]), *a = *slot;

		*slot = a->next; a->next = s->allocations; s->allocations = a;
		b->stats.staged_pages += a->binding.pages;
	}
	s->owner = get_pid(f->owner);
	b->stage = s;
	b->stats.stages = 1; b->stats.staged_buffers = s->count;
	kref_get(&b->ref); /* Quarantined cleanup must retain its owning bridge. */
	return 0;
}

static int stage_rollback(struct gma_sgx_file *f)
{
	struct gma_sgx_bridge *b = f->bridge;
	struct gma_sgx_stage *s = b->stage;
	int ret;

	ret = gma_sgx_buffers_transfer(b->buffers, s, f, s->tokens, s->count);
	if (ret) { f->info_dirty = s->dirty = true; b->stats.stage_errors++; return ret; }
	while (s->allocations) {
		struct gma_sgx_device_allocation *a = s->allocations;

		s->allocations = a->next; a->next = f->device_allocations; f->device_allocations = a;
	}
	stage_drop_metadata(b);
	return 0;
}

static int stage_publish(struct gma_sgx_file *f, const struct sgx545_init2_in32 *wire,
	struct sgx545_init_stage *message, int (*publish)(void *, const struct sgx545_init_stage *), void *context)
{
	struct gma_sgx_stage *s;
	int ret = stage_prepare(f, wire, message, &s);

	if (ret) return ret;
	ret = stage_commit(f, s);
	if (ret) { kfree(s); return ret; }
	message->stage = s->id; message->buffers = s->count; message->pages = f->bridge->stats.staged_pages;
	ret = publish(context, message);
	if (ret) {
		if (stage_rollback(f)) return -EIO;
		return ret;
	}
	/* A delivered staging attempt ends ownership but never finalizes hardware. */
	backend_init_abort(f, 0);
	f->session.initializer = 0;
	return 0;
}

static int stage_owner_release(struct gma_sgx_bridge *b)
{
	struct gma_sgx_stage *s = b->stage;
	int ret;
	if (!s || !s->parent_leased) return 0;
	if (s->live && s->live->sealed) return -EBUSY;
	ret = gma3600_sgx_owner_release(s);
	if (ret) { b->stats.owner_errors++; return ret; }
	s->parent_leased = false; s->parent_abi = 0;
	if (s->live) s->live->boot.owned = 0;
	kfree(s->boot_plan); s->boot_plan = NULL;
	b->stats.parent_leases = b->stats.boot_owners = 0;
	return 0;
}

static int stage_runtime_stop(struct gma_sgx_bridge *b)
{
	struct gma_sgx_stage *s = b->stage;
	int ret;

	if (!s) return 0;
	ret = stage_owner_release(b);
	if (ret) return ret;
	if (!s->runtime) return 0;
	ret = gma3600_sgx_native_end(&s->runtime);
	s->runtime_owner = NULL; b->stats.native_bindings = 0;
	if (ret) b->stats.native_errors++;
	return ret;
}

static int stage_abort(struct gma_sgx_bridge *b)
{
	struct gma_sgx_stage *s = b->stage;

	int error;

	if (!s) return 0;
	if (s->live && s->live->sealed) return -EBUSY;
	error = stage_runtime_stop(b);
	if (error) { s->dirty = true; b->stats.stage_errors++; return error; }
	while (s->allocations) {
		struct gma_sgx_device_allocation *a = s->allocations;
		u32 pages = a->binding.pages, before = b->stats.device_allocations;
		int ret = device_free_owned(b, s, &s->allocations);

		if (b->stats.device_allocations != before) {
			b->stats.staged_buffers--; b->stats.staged_pages -= pages;
		}
		if (ret) { s->dirty = true; b->stats.stage_errors++; return ret; }
	}
	stage_drop_metadata(b);
	return 0;
}

static int stage_control(struct gma_sgx_file *f, struct sgx545_init_control *message)
{
	struct gma_sgx_bridge *b = f->bridge;
	struct gma_sgx_stage *s = b->stage;
	u32 i;
	int ret;

	if (message->flags || message->operation > SGX545_STAGE_ABORT) return -EINVAL;
	if (!f->session.services || message->services != f->session.services || !s || message->stage != s->id)
		return -ENOENT;
	if (f->owner != s->owner || !OSProcHasPrivSrvInit()) return -EPERM;
	if (message->operation == SGX545_STAGE_ABORT) {
		ret = stage_abort(b);
		if (ret) return ret;
		message->buffers = message->pages = 0;
		return 0;
	}
	if (s->dirty) return -EIO;
	for (i = 0; i < s->count; i++) {
		struct gma_sgx_device_allocation *a = s->allocations;
		struct device_visit_context visit = {.verify = true};

		while (a && a->token != s->tokens[i]) a = a->next;
		if (!a) return -EIO;
		visit.allocation = a;
		ret = gma_sgx_buffer_visit(b->buffers, s, a->token, device_visit, &visit);
		if (ret) return ret;
		if (b->native_bm) {
			ret = gma3600_sgx_bm_info(a->bm, &s->snapshot.memory[i], 0);
			if (ret) return ret;
		}
	}
	ret = gma_sgx_init_check(&s->snapshot, s->memory, s->count);
	if (ret) return ret;
	message->buffers = b->stats.staged_buffers; message->pages = b->stats.staged_pages;
	return 0;
}

static int stage_content(struct gma_sgx_file *f, struct sgx545_init_content *message)
{
	struct gma_sgx_bridge *b = f->bridge;
	struct gma_sgx_stage *s = b->stage;
	struct sgx545_content_measure measured;
	struct gma_sgx_device_allocation *a;
	struct device_visit_context visit = {.verify = true};
	u32 index = message->index;
	int ret;

	if (message->flags || message->token || message->bytes || message->address || message->memory_flags ||
	    message->baseline_hash || message->current_hash || message->nonzero_bytes || message->padding_nonzero)
		return -EINVAL;
	if (!f->session.services || message->services != f->session.services || !s || message->stage != s->id)
		return -ENOENT;
	if (f->owner != s->owner || !OSProcHasPrivSrvInit()) return -EPERM;
	if (s->dirty) return -EIO;
	if (index >= s->count) return -EINVAL;
	a = s->allocations;
	while (a && a->token != s->tokens[index]) a = a->next;
	if (!a) return -EIO;
	visit.allocation = a;
	ret = gma_sgx_buffer_visit(b->buffers, s, a->token, device_visit, &visit);
	if (ret) return ret;
	ret = gma_sgx_buffer_measure(b->buffers, s, a->token, &measured);
	if (ret) return ret;
	message->token = a->token; message->bytes = s->memory[index].bytes;
	message->address = a->binding.address; message->memory_flags = a->flags;
	message->baseline_hash = s->content[index].hash; message->current_hash = measured.hash;
	message->nonzero_bytes = measured.nonzero; message->padding_nonzero = measured.padding_nonzero;
	if (measured.mapped_vmas) message->flags |= SGX545_CONTENT_MAPPED;
	if (measured.hash != s->content[index].hash || measured.nonzero != s->content[index].nonzero ||
	    measured.padding_nonzero != s->content[index].padding_nonzero) message->flags |= SGX545_CONTENT_CHANGED;
	return 0;
}

static int stage_native_verify(struct gma_sgx_file *f, u32 id)
{
	struct sgx545_init_control control = {.services = f->session.services, .stage = id};
	u32 i;
	int ret = stage_control(f, &control);

	if (ret) return ret;
	for (i = 0; i < control.buffers; i++) {
		struct sgx545_init_content content = {.services = f->session.services, .stage = id, .index = i};
		ret = stage_content(f, &content);
		if (ret) return ret;
		if (content.flags & SGX545_CONTENT_MAPPED) return -EBUSY;
		if (content.flags & SGX545_CONTENT_CHANGED) return -EUCLEAN;
	}
	return 0;
}

struct bm_visit_context {
	struct gma_sgx_stage *stage;
	struct gma_sgx_device_allocation *allocation;
	struct sgx545_bm_check *out;
};

static int bm_visit(void *context, struct page **pages, u32 count)
{
	struct bm_visit_context *visit = context;
	struct gma_sgx_init_memory *m = &visit->stage->memory[visit->out->index];
	u32 *physical, i;
	int ret;

	if (!count || count > 256) return -EINVAL;
	physical = kcalloc(count, sizeof(*physical), GFP_KERNEL);
	if (!physical) return -ENOMEM;
	for (i = 0; i < count; i++) {
		u64 address = page_to_phys(pages[i]);
		if (address > U32_MAX || (address & 4095)) { kfree(physical); return -ERANGE; }
		physical[i] = address;
	}
	ret = gma3600_sgx_bm_cycle(visit->allocation->native_heap, physical, count,
		m->linear, m->bytes, m->flags, visit->out);
	kfree(physical);
	return ret;
}

static int stage_bm_check(struct gma_sgx_file *f, struct sgx545_bm_check *message)
{
	struct gma_sgx_bridge *b = f->bridge;
	struct gma_sgx_stage *s = b->stage;
	struct gma_sgx_device_allocation *a;
	struct bm_visit_context visit = {.stage = s, .out = message};
	int ret;

	if (message->token || message->original_address || message->alias_address || message->bytes || message->pages ||
	    message->memory_flags || message->passes || message->pt_before || message->pt_after) return -EINVAL;
	if (s && s->parent_leased) return -EBUSY;
	if (!f->session.services || message->services != f->session.services) return -ENOENT;
	ret = stage_native_verify(f, message->stage);
	if (ret) return ret;
	if (message->index >= s->count) return -EINVAL;
	a = s->allocations;
	while (a && a->token != s->tokens[message->index]) a = a->next;
	if (!a || !a->native_heap) return -EIO;
	visit.allocation = a;
	ret = gma_sgx_buffer_visit(b->buffers, s, a->token, bm_visit, &visit);
	if (ret == -EUCLEAN) { s->dirty = true; a->binding.failed = 1; }
	if (!ret) ret = stage_native_verify(f, message->stage);
	if (!ret && (!message->alias_address || message->alias_address == a->binding.address ||
		message->passes != 2 || message->pt_before != message->pt_after)) ret = -EIO;
	if (ret) { b->stats.bm_errors++; return ret; }
	message->token = a->token; message->original_address = a->binding.address;
	message->bytes = s->memory[message->index].bytes; message->pages = a->binding.pages;
	message->memory_flags = a->flags; b->stats.bm_checks++;
	return 0;
}

static int stage_bm_info(struct gma_sgx_file *f, struct sgx545_bm_info *message)
{
	struct gma_sgx_bridge *b = f->bridge;
	struct gma_sgx_stage *s = b->stage;
	struct gma_sgx_device_allocation *a;
	int ret;
	if (message->token || message->address || message->bytes || message->pages || message->memory_flags ||
	    message->alignment || message->owned || message->registered || message->attached) return -EINVAL;
	if (!b->native_bm) return -EOPNOTSUPP;
	if (!f->session.services || message->services != f->session.services) return -ENOENT;
	ret = stage_native_verify(f, message->stage);
	if (ret) return ret;
	if (message->index >= s->count) return -EINVAL;
	a = s->allocations;
	while (a && a->token != s->tokens[message->index]) a = a->next;
	if (!a || !a->bm) return -EIO;
	ret = gma3600_sgx_bm_info(a->bm, &s->snapshot.memory[message->index], 0);
	if (ret) return ret;
	message->token = a->token; message->address = a->binding.address;
	message->bytes = s->memory[message->index].bytes; message->pages = a->binding.pages;
	message->memory_flags = a->flags; message->alignment = a->alignment;
	message->owned = message->registered = message->attached = 1;
	return 0;
}

static int stage_native_cycle(struct gma_sgx_file *f, struct sgx545_native_cycle *message)
{
	struct gma_sgx_bridge *b = f->bridge;
	void *node;
	int ret;

	if (message->flags || message->buffers || message->pages || message->ccb_bytes || message->slots ||
	    message->read_offset || message->write_offset || message->bound || message->restored) return -EINVAL;
	if (!f->session.services || message->services != f->session.services || !f->session.device ||
	    message->device != f->session.device || !f->device_handle) return -ENOENT;
	ret = stage_native_verify(f, message->stage);
	if (ret) return ret;
	ret = PVRSRVLookupHandle(f->handles, &node, f->device_handle, PVRSRV_HANDLE_TYPE_DEV_NODE);
	if (ret) return -ENOENT;
	ret = gma3600_sgx_native_cycle(node, &b->stage->snapshot, message);
	if (ret) return ret;
	ret = stage_native_verify(f, message->stage);
	if (ret) return ret;
	message->buffers = b->stats.staged_buffers; message->pages = b->stats.staged_pages;
	return 0;
}

static int stage_runtime(struct gma_sgx_file *f, struct sgx545_native_runtime *message,
	int (*publish)(void *, const struct sgx545_native_runtime *), void *context)
{
	struct gma_sgx_bridge *b = f->bridge;
	struct gma_sgx_stage *s = b->stage;
	struct sgx545_native_cycle *out = &message->state;
	void *node;
	int ret, cleanup;

	if (message->reserved || message->operation > SGX545_NATIVE_UNBIND || out->flags || out->buffers || out->pages ||
	    out->ccb_bytes || out->slots || out->read_offset || out->write_offset || out->bound || out->restored) return -EINVAL;
	if (!s || out->stage != s->id || !f->session.services || out->services != f->session.services ||
	    !f->session.device || out->device != f->session.device || !f->device_handle) return -ENOENT;
	if (f->owner != s->owner || !OSProcHasPrivSrvInit()) return -EPERM;
	if (message->operation == SGX545_NATIVE_BIND) {
		if (s->runtime) return -EBUSY;
		ret = stage_native_verify(f, s->id);
		if (ret) return ret;
		ret = PVRSRVLookupHandle(f->handles, &node, f->device_handle, PVRSRV_HANDLE_TYPE_DEV_NODE);
		if (ret) return -ENOENT;
		ret = gma3600_sgx_native_begin(node, &s->snapshot, &s->runtime, out);
		if (ret) return ret;
		s->runtime_owner = f; b->stats.native_bindings = 1;
		ret = stage_native_verify(f, s->id);
		if (!ret) {
			out->buffers = b->stats.staged_buffers; out->pages = b->stats.staged_pages;
			ret = publish(context, message);
		}
		if (!ret) return 0;
		/* A failed BIND reply must never create an invisible retained lease. */
		cleanup = stage_runtime_stop(b);
		return cleanup ? cleanup : ret;
	}
	if (!s->runtime) return -ENOENT;
	if (s->runtime_owner != f) return -EPERM;
	if (message->operation == SGX545_NATIVE_UNBIND) {
		if (s->parent_leased) return -EBUSY; /* Release the exclusive owner first. */
		ret = stage_runtime_stop(b); /* Even changed data cannot prevent unbind. */
		out->restored = 1;
	} else {
		ret = stage_native_verify(f, s->id);
		if (!ret) ret = gma3600_sgx_native_query(s->runtime, out);
	}
	if (ret) return ret;
	out->buffers = b->stats.staged_buffers; out->pages = b->stats.staged_pages;
	return publish(context, message);
}

static int stage_boot_owner(struct gma_sgx_file *f, struct sgx545_boot_owner *message,
	int (*publish)(void *, const struct sgx545_boot_owner *), void *context)
{
	struct gma_sgx_bridge *b = f->bridge;
	struct gma_sgx_stage *s = b->stage;
	struct gma_sgx_boot_memory memory[GMA_SGX_BOOT_BUFFERS];
	struct sgx545_native_cycle state = {0};
	u32 i;
	int ret, cleanup;
	if (message->operation > SGX545_OWNER_RELEASE || message->parent_abi || message->buffers ||
	    message->pages || message->held || message->verified || message->reserved[0] ||
	    message->reserved[1] || message->reserved[2]) return -EINVAL;
	if (!s || message->stage != s->id || !f->session.services || message->services != f->session.services ||
	    !f->session.device || message->device != f->session.device) return -ENOENT;
	if (f->owner != s->owner || !OSProcHasPrivSrvInit()) return -EPERM;
	if (!s->runtime || s->runtime_owner != f) return -EACCES;
	if (message->operation == SGX545_OWNER_RELEASE) {
		if (!s->parent_leased) return -ENOENT;
		ret = stage_owner_release(b);
		if (ret) return ret;
		return publish(context, message);
	}
	ret = stage_native_verify(f, s->id);
	if (!ret) ret = gma3600_sgx_native_query(s->runtime, &state);
	if (ret) return ret;
	if (message->operation == SGX545_OWNER_ACQUIRE) {
		if (s->parent_leased) return -EALREADY;
		if (!b->native_bm || s->count != GMA_SGX_BOOT_BUFFERS) return -EOPNOTSUPP;
		for (i = 0; i < s->count; i++) memory[i] = (struct gma_sgx_boot_memory){
			s->memory[i].token, s->memory[i].address, s->memory[i].bytes, s->memory[i].flags};
		s->boot_plan = kzalloc(sizeof(*s->boot_plan), GFP_KERNEL);
		if (!s->boot_plan) return -ENOMEM;
		ret = gma_sgx_boot_plan_build(&s->boot_info, memory, s->count, s->boot_plan);
		if (!ret) ret = gma3600_sgx_owner_acquire(s, &s->parent_abi);
		if (ret) { kfree(s->boot_plan); s->boot_plan = NULL; return ret; }
		s->parent_leased = true;
		b->stats.parent_leases = b->stats.boot_owners = 1;
	} else if (!s->parent_leased) return -ENOENT;
	message->held = message->verified = 1; message->parent_abi = s->parent_abi;
	message->buffers = b->stats.staged_buffers; message->pages = b->stats.staged_pages;
	ret = publish(context, message);
	if (ret && message->operation == SGX545_OWNER_ACQUIRE) {
		cleanup = stage_owner_release(b); /* Never leave a hidden lease after EFAULT. */
		return cleanup ? cleanup : ret;
	}
	return ret;
}

static int owner_no_copy(void *unused, const struct sgx545_boot_owner *message)
{
	(void)unused; (void)message;
	return 0;
}
static int live_owner_acquire(void *context)
{
	struct gma_sgx_file *f = context;
	struct sgx545_boot_owner message = {.services=f->session.services, .device=f->session.device,
		.stage=f->bridge->stage->id, .operation=SGX545_OWNER_ACQUIRE};
	return stage_boot_owner(f, &message, owner_no_copy, NULL);
}
static int live_owner_verify(void *context)
{
	struct gma_sgx_file *f = context;
	struct gma_sgx_stage *s = f->bridge->stage;
	struct gma_sgx_device_allocation *a;
	int ret = stage_native_verify(f, s->id);
	if (ret) return ret;
	for (a=s->allocations; a; a=a->next) {
		ret = gma3600_sgx_mmu_root_matches(a->binding.heap, s->boot_pd);
		if (ret) return ret;
	}
	return 0;
}
static int live_owner_release(void *context)
{
	struct gma_sgx_file *f = context;
	return stage_owner_release(f->bridge);
}
static const struct gma_sgx_live_owner_ops live_owner_ops = {
	.acquire=live_owner_acquire, .verify=live_owner_verify, .release=live_owner_release,
};
static int stage_live(struct gma_sgx_file *f, struct sgx545_live_boot *message,
	int (*publish)(void *, const struct sgx545_live_boot *), void *context)
{
	struct gma_sgx_bridge *b = f->bridge;
	struct gma_sgx_stage *s = b->stage;
	struct gma_sgx_boot_memory memory[GMA_SGX_BOOT_BUFFERS];
	u32 i;
	int ret;
	if (message->operation > SGX545_LIVE_QUERY || message->state || message->sealed || message->init_status ||
	    message->writes || message->polls || message->error || message->reset_error || message->bif_status ||
	    message->bif_fault || message->event_status || message->event_status2 || message->reserved) return -EINVAL;
	if (!s || message->stage != s->id || !f->session.services || message->services != f->session.services ||
	    !f->session.device || message->device != f->session.device) return -ENOENT;
	if (f->owner != s->owner || !OSProcHasPrivSrvInit()) return -EPERM;
	if (!s->runtime || s->runtime_owner != f) return -EACCES;
	if (message->operation == SGX545_LIVE_START) {
		if (!gma3600_sgx_firmware_boot_enabled()) return -EOPNOTSUPP;
		if (s->live) return -EALREADY;
		if (s->parent_leased || !b->native_bm || s->count != GMA_SGX_BOOT_BUFFERS) return -EBUSY;
		ret = stage_native_verify(f, s->id);
		if (ret) return ret;
		s->live = kzalloc(sizeof(*s->live), GFP_KERNEL);
		if (!s->live) return -ENOMEM;
		for (i=0;i<s->count;i++) memory[i]=(struct gma_sgx_boot_memory){s->memory[i].token,
			s->memory[i].address,s->memory[i].bytes,s->memory[i].flags};
		ret = gma_sgx_live_start(s->live,&s->boot_info,memory,s->count,&live_owner_ops,f,s,s->runtime);
		if (!ret && gma3600_sgx_firmware_info_enabled()) gma_sgx_live_info(s->live);
	} else if (!s->live) return -ENOENT;
	gma_sgx_live_result(s->live, message);
	b->stats.live = *message;
	b->stats.live_phase = s->live->boot.phase;
	b->stats.info = s->live->info;
	if (message->operation == SGX545_LIVE_START)
		pr_info("gma3600 SGX live boot: state=%u phase=%u sealed=%u init=%08x error=%u reset=%u BIF=%08x fault=%08x; %s\n",
			message->state,b->stats.live_phase,message->sealed,message->init_status,message->error,message->reset_error,
			message->bif_status,message->bif_fault,message->sealed ? "resources retained until reboot" : "no hardware ownership");
	/* A delivered hardware attempt can never be rolled back after EFAULT. */
	return publish(context, message);
}

static int backend_disconnect(void *ctx)
{
	struct gma_sgx_file *f = ctx;
	unsigned int i;
	int ret;

	if (f->live_client && f->memory_context) {
		struct gma_sgx_stage *s = f->bridge->stage;

		if (!f->bridge->online || !s || !s->live || s->live->job_error ||
		    s->live->boot.state != GMA_SGX_BOOT_READY)
			return -EBUSY;
	}
	if (f->bridge->stage && f->bridge->stage->runtime_owner == f) {
		ret = stage_abort(f->bridge);
		if (ret) return ret;
	}
	if (f->bridge->init_owner == f)
		backend_init_abort(f, 0);
	while (f->hw_contexts) {
		ret = backend_unregister_hw(f, f->hw_contexts->registration, f->hw_contexts->token);
		if (ret)
			return ret;
	}
	while (f->device_allocations) {
		ret = backend_free_device(f, f->device_allocations->token);
		if (ret)
			return ret;
	}
	if (f->client.hResManContext) {
		ret = backend_destroy_context(f);
		if (ret)
			return ret;
	}
	gma_sgx_buffers_release_owner(f->bridge->buffers, f);
	if (!f->handles)
		return 0;
	ret = PVRSRVFreeHandleBase(f->handles);
	if (ret) {
		f->bridge->stats.errors++;
		return ret;
	}
	f->handles = NULL;
	f->service_handle = f->device_handle = NULL;
	if (f->event_token) {
		f->event_token = 0;
		for (i = 0; i < ARRAY_SIZE(f->events); i++)
			WRITE_ONCE(f->events[i].token, 0);
		wake_up_interruptible_all(&f->bridge->event_wait);
	}
	if (f->counted)
		f->bridge->stats.connections--;
	f->counted = false;
	f->bridge->stats.heap_handles -= f->heap_count;
	f->heap_count = 0;
	memset(f->heap_handles, 0, sizeof(f->heap_handles));
	memset(&f->init_info, 0, sizeof(f->init_info));
	f->info_ready = f->info_dirty = false;
	return 0;
}

static int backend_alloc_shared(void *ctx, u32 flags, u32 bytes, struct sgx545_alloc_shared_out *out)
{
	struct gma_sgx_file *f = ctx;
	u32 token;
	int ret;

	if (f->bridge->init_owner != f)
		return -EACCES;
	ret = new_token(f->bridge, &token);
	if (ret)
		return ret;
	return gma_sgx_buffer_alloc(f->bridge->buffers, f, token, flags, bytes, out);
}
static int backend_free_shared(void *ctx, u32 token)
{
	struct gma_sgx_file *f = ctx;
	struct gma_sgx_device_allocation *a;

	for (a = f->device_allocations; a; a = a->next)
		if (a->token == token || (a->sync && a->sync->token == token))
			return -EINVAL; /* A CPU-only free must never strand native PTEs. */
	return gma_sgx_buffer_free(f->bridge->buffers, f, token);
}
static int backend_map_info(void *ctx, u32 token, struct sgx545_map_info_out *out)
{
	struct gma_sgx_file *f = ctx;

	return gma_sgx_buffer_map_info(f->bridge->buffers, f, token, out);
}
static int backend_release_map(void *ctx, u32 token, struct sgx545_release_map_out *out)
{
	struct gma_sgx_file *f = ctx;
	return gma_sgx_buffer_release_map(f->bridge->buffers, f, token, out);
}
static int backend_undo_map(void *ctx, u32 token, int release)
{
	struct gma_sgx_file *f = ctx;
	return gma_sgx_buffer_undo_map(f->bridge->buffers, f, token, release);
}

static int bridge_copy_in(void *ctx, void *dst, u64 src, u32 size)
{
	return copy_from_user(dst, u64_to_user_ptr(src), size) ? -EFAULT : 0;
}
static int bridge_copy_out(void *ctx, u64 dst, const void *src, u32 size)
{
	return copy_to_user(u64_to_user_ptr(dst), src, size) ? -EFAULT : 0;
}

static const struct sgx545_bridge_ops bridge_ops = {
	.connect = backend_connect, .enumerate = backend_enumerate,
	.acquire = backend_acquire, .release_device = backend_release_device,
	.disconnect = backend_disconnect,
	.copy_in = bridge_copy_in, .copy_out = bridge_copy_out,
	.init_connect = backend_init_connect, .init_abort = backend_init_abort,
	.init_info = backend_init_info, .release_init_info = backend_release_init_info,
	.alloc_shared = backend_alloc_shared, .free_shared = backend_free_shared, .map_info = backend_map_info,
	.release_map = backend_release_map, .undo_map = backend_undo_map,
	.alloc_device = backend_alloc_device, .free_device = backend_free_device,
	.create_context = backend_create_context, .heap_info = backend_heap_info,
	.destroy_context = backend_destroy_context,
	.register_hw = backend_register_hw, .unregister_hw = backend_unregister_hw,
	.submit = backend_submit,
	.client_info = backend_client_info,
	.sgx_misc = backend_sgx_misc,
};

static void bridge_free(struct kref *ref)
{
	struct gma_sgx_bridge *b = container_of(ref, struct gma_sgx_bridge, ref);

	WARN_ON(!list_empty(&b->files));
	kfree(b);
}

static void bridge_file_free(struct gma_sgx_file *f)
{
	list_del(&f->link);
	put_pid(f->owner);
	kfree(f);
}

static int bridge_open(struct inode *inode, struct file *file)
{
	struct miscdevice *misc = file->private_data;
	struct gma_sgx_bridge *b = container_of(misc, struct gma_sgx_bridge, misc);
	struct gma_sgx_file *f = kzalloc(sizeof(*f), GFP_KERNEL);

	if (!f)
		return -ENOMEM;
	/* misc_open serializes this callback against misc_deregister. */
	mutex_lock(&b->lock);
	if (!b->online) {
		mutex_unlock(&b->lock);
		kfree(f);
		return -ENODEV;
	}
	kref_get(&b->ref);
	f->bridge = b;
	f->owner = get_pid(task_tgid(current));
	list_add(&f->link, &b->files);
	b->stats.files++;
	mutex_unlock(&b->lock);
	file->private_data = f;
	return nonseekable_open(inode, file);
}

static int bridge_release(struct inode *inode, struct file *file)
{
	struct gma_sgx_file *f = file->private_data;
	struct gma_sgx_bridge *b = f->bridge;
	bool freed;

	mutex_lock(&b->lock);
	if (b->online && f->handles) {
		LinuxLockMutexNested(&gPVRSRVLock, PVRSRV_LOCK_CLASS_BRIDGE);
		backend_disconnect(f);
		LinuxUnLockMutex(&gPVRSRVLock);
	}
	b->stats.files--;
	/* Keep failed cleanup owned until bridge_stop can retry it. */
	f->closed = true;
	freed = !f->handles;
	if (freed)
		bridge_file_free(f);
	mutex_unlock(&b->lock);
	if (freed)
		kref_put(&b->ref, bridge_free);
	return 0;
}

struct mmu_visit_context {
	BM_HEAP *heap;
	struct sgx545_mmu_check *check;
};

static int bridge_mmu_visit(void *context, struct page **pages, u32 count)
{
	struct mmu_visit_context *ctx = context;
	u32 physical[4], i, j, swap;

	if (count != 4)
		return -EINVAL;
	for (i = 0; i < count; i++) {
		if (upper_32_bits(page_to_phys(pages[i])))
			return -EOVERFLOW;
		physical[i] = page_to_phys(pages[i]);
	}
	/* Descending pages exercise scatter mapping even on contiguous host RAM. */
	for (i = 0; i < count; i++)
		for (j = i + 1; j < count; j++)
			if (physical[i] < physical[j]) {
				swap = physical[i]; physical[i] = physical[j]; physical[j] = swap;
			}
	return gma3600_sgx_mmu_exercise(ctx->heap->pMMUHeap, physical, count,
		ctx->check->flags, ctx->check);
}

static int bridge_mmu_check(struct gma_sgx_file *f, struct sgx545_mmu_check *check)
{
	struct mmu_visit_context context = {.check = check};
	u32 i;
	int ret;

	if (f->bridge->init_owner != f || !f->info_ready)
		return -EACCES;
	if (f->device_allocations || f->info_dirty)
		return -EBUSY;
	if (!f->session.services || check->services != f->session.services ||
	    !f->session.device || check->device != f->session.device)
		return -ENOENT;
	if (check->flags & ~SGX545_MMU_CROSS_BOUNDARY)
		return -EINVAL;
	for (i = 0; i < SGX545_MAX_HEAPS; i++)
		if (f->init_info.heaps[i].handle && f->init_info.heaps[i].handle == check->heap)
			break;
	if (i == SGX545_MAX_HEAPS || !f->heap_handles[i])
		return -ENOENT;
	ret = PVRSRVLookupHandle(f->handles, (void **)&context.heap, f->heap_handles[i],
		PVRSRV_HANDLE_TYPE_DEV_MEM_HEAP);
	if (ret)
		return -EIO;
	return gma_sgx_buffer_visit(f->bridge->buffers, f, check->buffer, bridge_mmu_visit, &context);
}

static int bridge_device_check(struct gma_sgx_file *f, struct sgx545_device_check *check)
{
	struct device_visit_context context = {.verify = true};
	int ret;

	if (!f->session.services || check->services != f->session.services ||
	    !f->session.device || check->device != f->session.device)
		return -ENOENT;
	context.allocation = *device_slot(f, check->buffer);
	if (!context.allocation)
		return -ENOENT;
	ret = gma_sgx_buffer_visit(f->bridge->buffers, f, check->buffer, device_visit, &context);
	if (!ret) {
		check->address = context.allocation->binding.address;
		check->pages = context.allocation->binding.pages;
		check->page_tables = context.tables;
	}
	return ret;
}

static int stage_copy_result(void *context, const struct sgx545_init_stage *message)
{
	return copy_to_user(context, message, sizeof(*message)) ? -EFAULT : 0;
}

static int runtime_copy_result(void *context, const struct sgx545_native_runtime *message)
{
	return copy_to_user(context, message, sizeof(*message)) ? -EFAULT : 0;
}

static int owner_copy_result(void *context, const struct sgx545_boot_owner *message)
{
	return copy_to_user(context, message, sizeof(*message)) ? -EFAULT : 0;
}
static int live_copy_result(void *context, const struct sgx545_live_boot *message)
{
	return copy_to_user(context, message, sizeof(*message)) ? -EFAULT : 0;
}

static long bridge_init_ioctl(struct gma_sgx_file *f, unsigned int cmd, unsigned long arg)
{
	struct gma_sgx_bridge *b = f->bridge;
	struct sgx545_init2_in32 *wire = NULL;
	union {
		struct sgx545_init_requirements caps;
		struct sgx545_init_stage stage;
		struct sgx545_init_control control;
		struct sgx545_init_content content;
		struct sgx545_native_cycle native;
		struct sgx545_native_runtime runtime;
		struct sgx545_bm_check bm;
		struct sgx545_bm_info bm_info;
		struct sgx545_boot_owner owner;
		struct sgx545_live_boot live;
	} message;
	u32 size = cmd == SGX545_IOCTL_INIT_REQUIREMENTS ? sizeof(message.caps) :
		(cmd == SGX545_IOCTL_INIT_STAGE || cmd == SGX545_IOCTL_INIT_VALIDATE) ? sizeof(message.stage) :
		cmd == SGX545_IOCTL_INIT_CONTENT ? sizeof(message.content) :
		cmd == SGX545_IOCTL_NATIVE_CYCLE ? sizeof(message.native) :
		cmd == SGX545_IOCTL_NATIVE_RUNTIME ? sizeof(message.runtime) :
		cmd == SGX545_IOCTL_BM_CHECK ? sizeof(message.bm) :
		cmd == SGX545_IOCTL_BOOT_OWNER ? sizeof(message.owner) :
		cmd == SGX545_IOCTL_LIVE_BOOT ? sizeof(message.live) :
		cmd == SGX545_IOCTL_BM_INFO ? sizeof(message.bm_info) : sizeof(message.control);
	int ret;

	if (copy_from_user(&message, (void __user *)arg, size)) return -EFAULT;
	if (cmd == SGX545_IOCTL_INIT_STAGE || cmd == SGX545_IOCTL_INIT_VALIDATE) {
		if (message.stage.request_bytes != sizeof(*wire)) return -EINVAL;
		wire = kzalloc(sizeof(*wire), GFP_KERNEL);
		if (!wire) return -ENOMEM;
		if (copy_from_user(wire, u64_to_user_ptr((u64)message.stage.request), sizeof(*wire))) {
			kfree(wire); return -EFAULT;
		}
	}
	mutex_lock(&b->lock);
	if (!b->online) { ret = -ENODEV; goto out; }
	if (b->stage && b->stage->live && b->stage->live->sealed && cmd != SGX545_IOCTL_LIVE_BOOT) {
		ret = -EBUSY; goto out;
	}
	if (b->stats.boot_owners && cmd == SGX545_IOCTL_BM_CHECK) { ret = -EBUSY; goto out; }
	if (b->stats.native_bindings && cmd != SGX545_IOCTL_NATIVE_RUNTIME && cmd != SGX545_IOCTL_INIT_CONTROL &&
	    cmd != SGX545_IOCTL_INIT_CONTENT && cmd != SGX545_IOCTL_BM_CHECK && cmd != SGX545_IOCTL_BM_INFO && cmd != SGX545_IOCTL_BOOT_OWNER && cmd != SGX545_IOCTL_LIVE_BOOT) { ret = -EBUSY; goto out; }
	LinuxLockMutexNested(&gPVRSRVLock, PVRSRV_LOCK_CLASS_BRIDGE);
	if (cmd == SGX545_IOCTL_LIVE_BOOT) ret = stage_live(f, &message.live, live_copy_result, (void __user *)arg);
	else if (cmd == SGX545_IOCTL_BOOT_OWNER) ret = stage_boot_owner(f, &message.owner, owner_copy_result, (void __user *)arg);
	else if (cmd == SGX545_IOCTL_BM_INFO) ret = stage_bm_info(f, &message.bm_info);
	else if (cmd == SGX545_IOCTL_BM_CHECK) ret = stage_bm_check(f, &message.bm);
	else if (cmd == SGX545_IOCTL_NATIVE_RUNTIME)
		ret = stage_runtime(f, &message.runtime, runtime_copy_result, (void __user *)arg);
	else if (cmd == SGX545_IOCTL_INIT_REQUIREMENTS) ret = stage_requirements(f, &message.caps);
	else if (cmd == SGX545_IOCTL_INIT_STAGE)
		ret = stage_publish(f, wire, &message.stage, stage_copy_result, (void __user *)arg);
	else if (cmd == SGX545_IOCTL_INIT_VALIDATE) ret = stage_validate(f, wire, &message.stage);
	else if (cmd == SGX545_IOCTL_INIT_CONTENT) ret = stage_content(f, &message.content);
	else if (cmd == SGX545_IOCTL_NATIVE_CYCLE) ret = stage_native_cycle(f, &message.native);
	else ret = stage_control(f, &message.control);
	/* STAGE copies its result transactionally. QUERY/ABORT own no new resource. */
	if (!ret && cmd != SGX545_IOCTL_INIT_STAGE && cmd != SGX545_IOCTL_NATIVE_RUNTIME && cmd != SGX545_IOCTL_BOOT_OWNER && cmd != SGX545_IOCTL_LIVE_BOOT && copy_to_user((void __user *)arg, &message, size)) ret = -EFAULT;
	LinuxUnLockMutex(&gPVRSRVLock);
out:
	mutex_unlock(&b->lock);
	kfree(wire);
	return ret;
}

static bool bridge_services_blocked(struct gma_sgx_file *f, u32 command)
{
	struct gma_sgx_bridge *b = f->bridge;

	if (b->stage && b->stage->live && b->stage->live->sealed)
		return command == SGX545_CMD_INIT_CONNECT || !render_available(f);
	return b->stats.native_bindings && command != SGX545_CMD_DISCONNECT;
}

/* Called with only b->lock held. The caller owns a file reference across
 * waits. Keep all notification state separate from native DDK handles. */
static int bridge_misc_info(struct gma_sgx_file *f, const struct sgx545_bridge_request *r,
			    const struct sgx545_bridge_ops *ops)
{
	static const char version[] = "1.7.17.862890";
	static const char name[] = "PVRSRV_GLOBAL_EVENTOBJECT";
	struct sgx545_services_misc32 in, out = {0};
	int ret;

	if (r->in_size != sizeof(in) || r->out_size != sizeof(out))
		return -EINVAL;
	ret = ops->copy_in(f, &in, r->param_in, sizeof(in));
	if (ret)
		return ret;
	/* Timer and clock-gate mappings are unavailable. Reject cache actions,
	 * reset requests and memory-statistics operations rather than faking them. */
	if (in.request & ~(3U | SGX545_EVENT_PRESENT | SGX545_VERSION_PRESENT))
		return -EOPNOTSUPP;
	out.request = in.request;
	if (in.request & SGX545_VERSION_PRESENT) {
		out.version[0] = SGX545_DDK_VERSION >> 16;
		out.version[1] = (SGX545_DDK_VERSION >> 8) & 255U;
		out.version[2] = SGX545_DDK_VERSION & 255U;
		out.version[3] = SGX545_DDK_BUILD;
		out.present |= SGX545_VERSION_PRESENT;
		if (in.text) {
			if (in.capacity < sizeof(version))
				return -ENOSPC;
			if ((u64)in.text + sizeof(version) > (1ULL << 32))
				return -EFAULT;
			ret = ops->copy_out(f, in.text, version, sizeof(version));
			if (ret)
				return ret;
			out.text = in.text;
			out.capacity = in.capacity;
		}
	}
	if (in.request & SGX545_EVENT_PRESENT) {
		out.event.token = f->event_token;
		if (!out.event.token) {
			ret = new_token(f->bridge, &out.event.token);
			if (ret)
				return ret;
		}
		memcpy(out.event.name, name, sizeof(name));
		out.present |= SGX545_EVENT_PRESENT;
	}
	ret = ops->copy_out(f, r->param_out, &out, sizeof(out));
	if (!ret && out.event.token)
		f->event_token = out.event.token;
	return ret;
}

static int bridge_event_request(struct gma_sgx_file *f, const struct sgx545_bridge_request *r,
				const struct sgx545_bridge_ops *ops)
{
	struct gma_sgx_bridge *b = f->bridge;
	u32 cmd = r->bridge_id & 255U, in[15], out[2] = {0}, token, size;
	unsigned int i;
	int ret;

	if ((r->bridge_id & ~255U) != SGX545_COMMAND_BASE)
		return -EINVAL;
	if (!f->live_client || !render_available(f))
		return -EACCES;
	if (!f->session.services || r->services != f->session.services)
		return -ENOENT;
	if (cmd == SGX545_CMD_MISC_INFO)
		return bridge_misc_info(f, r, ops);
	if (!f->event_token)
		return -ENOENT;
	switch (cmd) {
	case SGX545_CMD_EVENT_OPEN:
		size = sizeof(struct sgx545_event32);
		if (r->out_size != sizeof(out))
			return -EINVAL;
		break;
	case SGX545_CMD_EVENT_CLOSE:
		size = sizeof(in);
		break;
	case SGX545_CMD_EVENT_WAIT:
		size = 8;
		break;
	default:
		return -EOPNOTSUPP;
	}
	if (r->in_size != size || (r->out_size != 4 && r->out_size != sizeof(out)))
		return -EINVAL;
	ret = ops->copy_in(f, in, r->param_in, size);
	if (ret)
		return ret;
	if (cmd != SGX545_CMD_EVENT_WAIT && in[13] != f->event_token)
		return -ENOENT;
	if (cmd == SGX545_CMD_EVENT_OPEN) {
		for (i = 0; i < ARRAY_SIZE(f->events); i++)
			if (!f->events[i].token)
				break;
		if (i == ARRAY_SIZE(f->events))
			return -ENOSPC;
		ret = new_token(b, &out[0]); /* OPEN places the error last. */
		if (ret)
			return ret;
		ret = ops->copy_out(f, r->param_out, out, sizeof(out));
		if (!ret) {
			f->events[i].seen = b->event_sequence;
			WRITE_ONCE(f->events[i].token, out[0]);
		}
		return ret;
	}
	token = cmd == SGX545_CMD_EVENT_CLOSE ? in[14] : in[1];
	for (i = 0; i < ARRAY_SIZE(f->events); i++)
		if (f->events[i].token == token)
			break;
	if (!token || i == ARRAY_SIZE(f->events))
		return -ENOENT;
	if (cmd == SGX545_CMD_EVENT_CLOSE) {
		ret = ops->copy_out(f, r->param_out, out, r->out_size);
		if (!ret) {
			WRITE_ONCE(f->events[i].token, 0);
			wake_up_interruptible_all(&b->event_wait);
		}
		return ret;
	}
	if (f->events[i].seen == b->event_sequence) {
		u64 seen = b->event_sequence;
		long waited;

		mutex_unlock(&b->lock);
		waited = wait_event_interruptible_timeout(b->event_wait,
			READ_ONCE(b->event_sequence) != seen || !READ_ONCE(b->online) ||
			READ_ONCE(f->events[i].token) != token, msecs_to_jiffies(100));
		mutex_lock(&b->lock);
		if (waited < 0)
			return waited;
		if (!b->online || !render_available(f))
			return -ENODEV;
		if (f->events[i].token != token || f->session.services != r->services)
			return -ENOENT;
		if (b->event_sequence == seen)
			out[0] = SGX545_EVENT_TIMEOUT;
	}
	ret = ops->copy_out(f, r->param_out, out, r->out_size);
	if (!ret && !out[0])
		f->events[i].seen = b->event_sequence;
	return ret;
}

static long bridge_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct gma_sgx_file *f = file->private_data;
	struct gma_sgx_bridge *b = f->bridge;
	struct sgx545_bridge32 wire;
	struct sgx545_bridge_request request;
	int ret;

	if (cmd == SGX545_IOCTL_RENDER_READY) {
		u32 ready;

		if (task_tgid(current) != f->owner)
			return -EPERM;
		mutex_lock(&b->lock);
		ready = render_available(f);
		mutex_unlock(&b->lock);
		return copy_to_user((void __user *)arg, &ready, sizeof(ready)) ? -EFAULT : 0;
	}
	if (cmd != SGX545_IOCTL_SERVICES && cmd != SGX545_IOCTL_SERVICES_ALIAS &&
	    cmd != SGX545_IOCTL_BUFFER_CHECK && cmd != SGX545_IOCTL_MMU_CHECK && cmd != SGX545_IOCTL_DEVICE_CHECK && cmd != SGX545_IOCTL_INIT_REQUIREMENTS &&
	    cmd != SGX545_IOCTL_INIT_STAGE && cmd != SGX545_IOCTL_INIT_CONTROL && cmd != SGX545_IOCTL_INIT_VALIDATE && cmd != SGX545_IOCTL_INIT_CONTENT && cmd != SGX545_IOCTL_NATIVE_CYCLE && cmd != SGX545_IOCTL_NATIVE_RUNTIME && cmd != SGX545_IOCTL_BM_CHECK && cmd != SGX545_IOCTL_BM_INFO && cmd != SGX545_IOCTL_BOOT_OWNER && cmd != SGX545_IOCTL_LIVE_BOOT)
		return -ENOTTY;
	if (task_tgid(current) != f->owner)
		return -EPERM;
	if (cmd == SGX545_IOCTL_INIT_REQUIREMENTS || cmd == SGX545_IOCTL_INIT_STAGE || cmd == SGX545_IOCTL_INIT_CONTROL || cmd == SGX545_IOCTL_INIT_VALIDATE || cmd == SGX545_IOCTL_INIT_CONTENT || cmd == SGX545_IOCTL_NATIVE_CYCLE || cmd == SGX545_IOCTL_NATIVE_RUNTIME || cmd == SGX545_IOCTL_BM_CHECK || cmd == SGX545_IOCTL_BM_INFO || cmd == SGX545_IOCTL_BOOT_OWNER || cmd == SGX545_IOCTL_LIVE_BOOT)
		return bridge_init_ioctl(f, cmd, arg);
	if (cmd == SGX545_IOCTL_DEVICE_CHECK) {
		struct sgx545_device_check check;

		if (copy_from_user(&check, (void __user *)arg, sizeof(check)))
			return -EFAULT;
		mutex_lock(&b->lock);
		if (!b->online) ret = -ENODEV;
		else if (b->stats.native_bindings) ret = -EBUSY;
		else {
			LinuxLockMutexNested(&gPVRSRVLock, PVRSRV_LOCK_CLASS_BRIDGE);
			ret = bridge_device_check(f, &check);
			LinuxUnLockMutex(&gPVRSRVLock);
		}
		mutex_unlock(&b->lock);
		if (!ret && copy_to_user((void __user *)arg, &check, sizeof(check)))
			return -EFAULT;
		return ret;
	}
	if (cmd == SGX545_IOCTL_MMU_CHECK) {
		struct sgx545_mmu_check check;

		if (copy_from_user(&check, (void __user *)arg, sizeof(check)))
			return -EFAULT;
		mutex_lock(&b->lock);
		if (!b->online) ret = -ENODEV;
		else if (b->stats.native_bindings) ret = -EBUSY;
		else {
			LinuxLockMutexNested(&gPVRSRVLock, PVRSRV_LOCK_CLASS_BRIDGE);
			ret = bridge_mmu_check(f, &check);
			LinuxUnLockMutex(&gPVRSRVLock);
		}
		mutex_unlock(&b->lock);
		if (!ret && copy_to_user((void __user *)arg, &check, sizeof(check)))
			return -EFAULT;
		return ret;
	}
	if (cmd == SGX545_IOCTL_BUFFER_CHECK) {
		struct sgx545_buffer_check check;

		if (copy_from_user(&check, (void __user *)arg, sizeof(check)))
			return -EFAULT;
		mutex_lock(&b->lock);
		if (!b->online) ret = -ENODEV;
		else if (b->stats.native_bindings) ret = -EBUSY;
		else if (!f->session.services || check.services != f->session.services) ret = -ENOENT;
		else if (b->init_owner != f) ret = -EACCES;
		else ret = gma_sgx_buffer_check(b->buffers, f, check.handle, check.expected, check.fill);
		mutex_unlock(&b->lock);
		return ret;
	}
	if (copy_from_user(&wire, (void __user *)arg, sizeof(wire)))
		return -EFAULT;
	ret = sgx545_bridge32_decode(&wire, sizeof(wire), &request);
	if (ret)
		return ret;
	mutex_lock(&b->lock);
	if (!b->online) {
		ret = -ENODEV;
	} else if (bridge_services_blocked(f, request.bridge_id & 255)) {
		ret = -EBUSY;
	} else if (request.bridge_id == SGX545_COMMAND(SGX545_CMD_QUERY_BLITS)) {
		ret = bridge_query_blits(f, &request, &bridge_ops);
	} else if (request.bridge_id == SGX545_COMMAND(SGX545_CMD_MISC_INFO) ||
		   request.bridge_id == SGX545_COMMAND(SGX545_CMD_EVENT_OPEN) ||
		   request.bridge_id == SGX545_COMMAND(SGX545_CMD_EVENT_WAIT) ||
		   request.bridge_id == SGX545_COMMAND(SGX545_CMD_EVENT_CLOSE)) {
		ret = bridge_event_request(f, &request, &bridge_ops);
	} else {
		LinuxLockMutexNested(&gPVRSRVLock, PVRSRV_LOCK_CLASS_BRIDGE);
		ret = sgx545_bridge_execute(&f->session, &bridge_ops, f, &request);
		LinuxUnLockMutex(&gPVRSRVLock);
	}
	mutex_unlock(&b->lock);
	return ret;
}

static int bridge_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct gma_sgx_file *f = file->private_data;
	struct gma_sgx_bridge *b = f->bridge;
	int ret;

	if (task_tgid(current) != f->owner)
		return -EPERM;
	/* mmap already holds mmap_lock for writing. An ioctl may hold b->lock
	 * while faulting a userspace reply; waiting here would invert the locks.
	 * Return a retryable error instead of blocking the fault's mmap read lock. */
	if (!mutex_trylock(&b->lock)) return -EAGAIN;
	if (!b->online) ret = -ENODEV;
	else if (b->stats.native_bindings && (!f->live_client || !render_available(f))) ret = -EBUSY;
	else ret = gma_sgx_buffer_mmap(b->buffers, f, vma);
	mutex_unlock(&b->lock);
	return ret;
}

#ifdef CONFIG_COMPAT
static long bridge_compat_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	return bridge_ioctl(file, cmd, (unsigned long)compat_ptr(arg));
}
#endif
static const struct file_operations bridge_fops = {
	.owner = THIS_MODULE, .open = bridge_open, .release = bridge_release,
	.unlocked_ioctl = bridge_ioctl,
	.mmap = bridge_mmap,
#ifdef CONFIG_COMPAT
	.compat_ioctl = bridge_compat_ioctl,
#endif
};

static void bridge_stop(void *data)
{
	struct gma_sgx_bridge *b = data;
	struct gma_sgx_file *f, *next;
	int cleanup;

	/* Do not hold b->lock while taking the misc core's open/deregister lock. */
	if (b->registered) {
		misc_deregister(&b->misc);
		b->registered = false;
	}
	mutex_lock(&b->lock);
	WRITE_ONCE(b->online, false);
	wake_up_interruptible_all(&b->event_wait);
	if (b->stage && b->stage->live) {
		gma_sgx_live_detach(b->stage->live);
		gma_sgx_live_result(b->stage->live, &b->stats.live);
	}
	LinuxLockMutexNested(&gPVRSRVLock, PVRSRV_LOCK_CLASS_BRIDGE);
	list_for_each_entry_safe(f, next, &b->files, link) {
		backend_disconnect(f);
		if (f->handles) {
			/* Retain failed CPU allocations; do not free their owner record. */
			pr_err("gma3600 SGX bridge: retaining failed handle-base cleanup\n");
			continue;
		}
		/* No late file close may call the DDK after common services teardown. */
		memset(&f->session, 0, sizeof(f->session));
		if (f->closed) {
			bridge_file_free(f);
			kref_put(&b->ref, bridge_free);
		}
	}
	cleanup = stage_abort(b); /* Native PTEs disappear before common DDK teardown. */
	LinuxUnLockMutex(&gPVRSRVLock);
	if (cleanup && b->stage && b->stage->parent_leased) {
		pr_err("gma3600 SGX bridge retained: parent lease retirement failed\n");
		mutex_unlock(&b->lock);
		return; /* Keep pool/bridge/stage refs; adapter also blocks common teardown. */
	}
	gma_sgx_buffers_stop(b->buffers);
	pr_info("gma3600 SGX bridge stopped: files=%u connections=%u errors=%u heap_handles=%u init_running=%u init_ran=%u device_allocations=%u device_pages=%u device_errors=%u stages=%u staged_buffers=%u staged_pages=%u stage_errors=%u native_bindings=%u native_errors=%u bm_checks=%u bm_errors=%u bm_allocations=%u bm_pages=%u\n",
		b->stats.files, b->stats.connections, b->stats.errors,
		b->stats.heap_handles, b->stats.init_running, b->stats.init_ran,
		b->stats.device_allocations, b->stats.device_pages, b->stats.device_errors,
		b->stats.stages, b->stats.staged_buffers, b->stats.staged_pages, b->stats.stage_errors, b->stats.native_bindings, b->stats.native_errors, b->stats.bm_checks, b->stats.bm_errors, b->stats.bm_allocations, b->stats.bm_pages);
	mutex_unlock(&b->lock);
	kref_put(&b->ref, bridge_free);
}

int gma3600_sgx_bridge_register(struct device *dev, struct gma_sgx_bridge **result)
{
	struct gma_sgx_bridge *b = kzalloc(sizeof(*b), GFP_KERNEL);
	int ret;

	if (!b)
		return -ENOMEM;
	b->native_bm = gma3600_sgx_native_bm_enabled();
	kref_init(&b->ref);
	mutex_init(&b->lock);
	init_waitqueue_head(&b->event_wait);
	INIT_LIST_HEAD(&b->files);
	b->buffers = gma_sgx_buffers_create();
	if (!b->buffers) {
		kfree(b);
		return -ENOMEM;
	}
	b->misc.minor = MISC_DYNAMIC_MINOR;
	b->misc.name = "gma3600-sgx-bridge";
	b->misc.mode = 0600;
	b->misc.parent = dev;
	b->misc.fops = &bridge_fops;
	ret = devm_add_action_or_reset(dev, bridge_stop, b);
	if (ret)
		return ret;
	b->online = true;
	ret = misc_register(&b->misc);
	if (ret)
		return ret;
	b->registered = true;
	*result = b;
	return 0;
}

void gma3600_sgx_bridge_stats(struct gma_sgx_bridge *b, struct gma_sgx_bridge_stats *stats)
{
	struct gma_sgx_buffer_stats buffers;

	mutex_lock(&b->lock);
	*stats = b->stats;
	if (b->stage && b->stage->live) {
		struct gma_sgx_live *l = b->stage->live;

		stats->issued = l->issued;
		stats->ta_complete = l->ta_complete;
		stats->render_complete = l->render_complete;
		stats->transfer_complete = l->transfer_complete;
		stats->cleanup_complete = l->cleanup_complete;
		stats->job_error = l->job_error;
		stats->live.state = l->boot.state;
		stats->live.bif_status = l->bif_status;
		stats->live.bif_fault = l->bif_fault;
	}
	gma_sgx_buffers_stats(b->buffers, &buffers);
	stats->buffers = buffers.buffers;
	stats->buffer_pages = buffers.pages;
	stats->buffer_maps = buffers.maps;
	stats->buffer_errors = buffers.errors;
	stats->map_leases = buffers.leases;
	mutex_unlock(&b->lock);
}
