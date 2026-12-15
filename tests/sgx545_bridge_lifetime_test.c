// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sgx545_abi.h"
#include "sgx545_render.h"
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define READ_ONCE(v) (v)
#define WRITE_ONCE(v,x) ((v) = (x))
#define SYS_SGX_CLOCK_SPEED 400000000U
#define CAP_SYS_RAWIO 17
#define LOCKDOWN_PCI_ACCESS 4
static bool rawio, lockdown, render_enabled;
static bool capable(int cap) { assert(cap == CAP_SYS_RAWIO); return rawio; }
static bool security_locked_down(int reason) { assert(reason == LOCKDOWN_PCI_ACCESS); return lockdown; }
static bool gma3600_sgx_render_enabled(void) { return render_enabled; }
#include "gma3600_sgx_boot.h"
#include "gma3600_sgx_live.h"
#include "gma3600_sgx_mmu.h"

typedef uint32_t u32;
typedef uint64_t u64;
typedef void *IMG_HANDLE;
typedef struct { unsigned count; void *data[64]; int type[64]; } PVRSRV_HANDLE_BASE;
struct gma_sgx_bridge_stats { u32 files, connections, errors, heap_handles, init_running, init_ran, stages, staged_buffers, staged_pages, stage_errors, device_allocations, device_pages, device_errors, native_bindings, native_errors, bm_checks, bm_errors, bm_allocations, bm_pages, boot_owners, parent_leases, owner_errors; struct sgx545_live_boot live; u32 live_phase; struct gma_sgx_firmware_info info; };
struct mock_buffer { void *owner; u32 token, bytes, pins; struct gma_sgx_mmu_binding *binding; struct sgx545_content_measure content; };
struct gma_sgx_buffers { struct mock_buffer slots[32]; };
static struct mock_buffer *visiting_buffer;
static int fail_bind, fail_unbind, live_bindings;
int gma3600_sgx_mmu_bind_flags(void *heap, const __u32 *physical, __u32 count,
    __u32 alignment, __u32 flags, struct gma_sgx_mmu_binding *binding)
{
    const u32 cpu_order[] = {0x1000, 0x9000, 0x3000, 0x7000};
    assert(visiting_buffer && visiting_buffer->pins == 1 && count == 4);
    assert(!memcmp(physical, cpu_order, sizeof(cpu_order)));
    if (fail_bind) { fail_bind--; return -ENOMEM; }
    *binding = (struct gma_sgx_mmu_binding){heap, 0xf4000000 + 0x10000 * live_bindings, count * 4096, count, 1, 0, flags};
    assert(!(binding->address & (alignment - 1)));
    visiting_buffer->binding = binding; live_bindings++;
    return 0;
}
int gma3600_sgx_mmu_root_matches(void *heap, __u32 physical)
{ assert(heap && physical == 0x100000); return 0; }
int gma3600_sgx_mmu_verify(struct gma_sgx_mmu_binding *binding, const __u32 *physical,
    __u32 count, __u32 *tables)
{ assert(binding->live && count == 4); *tables = 1; return 0; }
int gma3600_sgx_mmu_unbind(struct gma_sgx_mmu_binding *binding)
{
    if (binding->failed) return -EIO;
    if (fail_unbind) { fail_unbind--; return -EIO; }
    if (binding->live) { assert(live_bindings > 0); live_bindings--; binding->live = 0; }
    return 0;
}
typedef struct { u32 uiAddr; } IMG_DEV_PHYADDR;
typedef struct {
    u32 ui32HeapID;
    IMG_HANDLE hDevMemHeap;
    IMG_DEV_PHYADDR sDevVAddrBase;
    u32 ui32HeapByteSize, ui32Attribs, ui32XTileStride;
} PVRSRV_HEAP_INFO;
typedef struct { IMG_DEV_PHYADDR sPDDevPAddr; PVRSRV_HEAP_INFO asHeapInfo[32]; } SGX_BRIDGE_INFO_FOR_SRVINIT;
enum {PVRSRV_INIT_SERVER_RUNNING, PVRSRV_INIT_SERVER_RAN, PVRSRV_INIT_SERVER_SUCCESSFUL};
#define IMG_TRUE 1
#define IMG_FALSE 0
#define PVRSRV_ERROR_SRV_CONNECT_FAILED 31
#define PVRSRV_ERROR_SRV_DISCONNECT_FAILED 32
static bool init_state[3], privileged = true;
static bool OSProcHasPrivSrvInit(void) { return privileged; }
static bool PVRSRVGetInitServerState(unsigned which) { return init_state[which]; }
static int PVRSRVSetInitServerState(unsigned which, bool state) { init_state[which] = state; return 0; }
static SGX_BRIDGE_INFO_FOR_SRVINIT native_info;
static int fake_device, fake_heap, fake_heap2, info_calls;
static int SGXGetInfoForSrvinitKM(void *device, SGX_BRIDGE_INFO_FOR_SRVINIT *info)
{ assert(device == &fake_device); *info = native_info; info_calls++; return 0; }
typedef struct { void *pMMUHeap; } BM_HEAP;
typedef int IMG_BOOL;
typedef struct { IMG_DEV_PHYADDR (*pfnMMUGetPDDevPAddr)(void *); } PVRSRV_DEVICE_NODE;
typedef struct { void *psMMUContext; PVRSRV_DEVICE_NODE *psDeviceNode; } BM_CONTEXT;
typedef struct { void *hResManContext; BM_HEAP heap; BM_CONTEXT memory; } PVRSRV_PER_PROCESS_DATA;
#define HEAP_ID(device, heap) (((device) << 24) | (heap))
#define PVRSRV_DEVICE_TYPE_SGX 7U
#define SGX_KERNEL_DATA_HEAP_ID 3U
#define SGX_SYNCINFO_HEAP_ID 8U
#define wmb() ((void)0)
static IMG_DEV_PHYADDR client_pd(void *mmu)
{
    assert(mmu);
    return (IMG_DEV_PHYADDR){0x30a000};
}
static PVRSRV_DEVICE_NODE client_node = {client_pd};
static BM_HEAP data_heap = {&fake_heap};
static BM_HEAP sync_heap = {&fake_heap2};
static int fail_sync_backing;
static unsigned contexts;
static int fail_context;
static int PVRSRVResManConnect(void *client, void **resources)
{
    assert(!*resources);
    *resources = client;
    contexts++;
    return 0;
}
static void PVRSRVResManDisconnect(void *resources, int kernel)
{
    assert(resources && contexts && !kernel);
    contexts--;
}
static int PVRSRVCreateDeviceMemContextKM(void *device, PVRSRV_PER_PROCESS_DATA *client,
    void **context, u32 *count, PVRSRV_HEAP_INFO *heaps, int *created, int *shared)
{
    assert(device == &fake_device && client->hResManContext == client);
    if (fail_context) return 18;
    client->heap.pMMUHeap = client;
    client->memory = (BM_CONTEXT){client, &client_node};
    *context = &client->memory;
    *created = 1;
    *count = 4;
    heaps[0] = (PVRSRV_HEAP_INFO){1, &client->heap, {0x4000000}, 0x2000000,
        (SGX545_HEAP_FLAGS & ~SGX545_BUFFER_MULTI) | SGX545_BUFFER_SINGLE, 0};
    heaps[1] = (PVRSRV_HEAP_INFO){0x07000003, &data_heap, {0xf4000000}, 0x1000000, SGX545_HEAP_FLAGS, 0};
    shared[1] = 1;
    heaps[2] = (PVRSRV_HEAP_INFO){3, NULL, {0xd2000000}, 0, SGX545_HEAP_FLAGS, 0};
    heaps[3] = (PVRSRV_HEAP_INFO){0x07000008, &sync_heap, {0xf5000000}, 0x100000, SGX545_HEAP_FLAGS, 0};
    shared[3] = 1;
    return 0;
}
struct page { uint64_t physical; };
static struct page mmu_pages[4] = {{0x1000}, {0x9000}, {0x3000}, {0x7000}};
static struct page *mmu_page_list[4] = {&mmu_pages[0], &mmu_pages[1], &mmu_pages[2], &mmu_pages[3]};
#define page_to_phys(page) ((page)->physical)
#define upper_32_bits(value) ((value) >> 32)
static void *mmu_buffer_owner;
static unsigned mmu_page_count = 4, mmu_calls;
static int gma_sgx_buffer_visit(struct gma_sgx_buffers *p, void *owner, u32 token,
    int (*visit)(void *, struct page **, u32), void *context)
{
    assert(p);
    unsigned i;
    int ret;
    if (owner == mmu_buffer_owner && token == 999)
        return visit(context, mmu_page_list, mmu_page_count);
    for (i = 0; i < 32; i++) if (p->slots[i].owner == owner && p->slots[i].token == token) {
        visiting_buffer = &p->slots[i];
        ret = visit(context, mmu_page_list, mmu_page_count);
        visiting_buffer = NULL;
        return ret;
    }
    return -ENOENT;
}
int gma3600_sgx_mmu_exercise(void *heap, const __u32 *physical, __u32 count,
    __u32 flags, struct sgx545_mmu_check *out)
{
    const u32 sorted[] = {0x9000, 0x7000, 0x3000, 0x1000};
    assert(heap == &fake_device && count == 4 && flags <= 1);
    assert(!memcmp(physical, sorted, sizeof(sorted)));
    mmu_calls++; out->checked_pages = 4; return 0;
}
struct gma_sgx_init_memory { u32 token, address, bytes, flags; void *linear; };
struct gma_sgx_native_init { struct gma_sgx_init_memory memory[27]; u32 count; };
static void gma_sgx_init_requirements(struct sgx545_init_requirements *out)
{ unsigned i; for (i = 0; i < 9; i++) out->minimum_bytes[i] = 4; }
static int gma_sgx_init_translate(const struct sgx545_init2_in32 *wire,
    const struct gma_sgx_init_memory *memory, u32 count, struct gma_sgx_native_init *out)
{ memcpy(out->memory, memory, count * sizeof(*memory)); out->count = count; return 0; }
static int gma_sgx_init_check(const struct gma_sgx_native_init *out,
    const struct gma_sgx_init_memory *memory, u32 count)
{ assert(out->count == count); return memcmp(out->memory, memory, count * sizeof(*memory)) ? -EIO : 0; }
static int fail_bm;
static int gma3600_sgx_bm_cycle(void *heap, const __u32 *physical, __u32 count,
    void *linear, __u32 bytes, __u32 flags, struct sgx545_bm_check *out)
{
    assert(heap && linear && bytes == 16384 && count == 4 && visiting_buffer && visiting_buffer->pins);
    assert(physical[0] == 0x1000 && physical[1] == 0x9000 && physical[2] == 0x3000 && physical[3] == 0x7000);
    if (fail_bm) { int ret = fail_bm; fail_bm = 0; return ret; }
    out->passes = 2; out->alias_address = 0xf5800000; out->pt_before = out->pt_after = 1; return 0;
}
static bool use_native_bm;
static unsigned bm_live;
static bool gma3600_sgx_native_bm_enabled(void) { return use_native_bm; }
struct mock_bm_owner { struct gma_sgx_mmu_binding *binding; };
static int gma3600_sgx_bm_allocate(void *heap, const __u32 *physical, __u32 count,
    void *linear, __u32 bytes, __u32 flags, __u32 alignment, void **owner, struct gma_sgx_mmu_binding *binding)
{
    BM_HEAP *native_heap = heap;
    struct mock_bm_owner *o;
    int ret;
    assert(!*owner && linear && bytes && use_native_bm);
    if (native_heap == &sync_heap && fail_sync_backing)
        return -ENOMEM;
    ret = gma3600_sgx_mmu_bind_flags(native_heap->pMMUHeap, physical, count, alignment, flags & SGX545_DEVICE_MMU_FLAGS, binding);
    if (ret) return ret;
    o = calloc(1, sizeof(*o)); assert(o); o->binding = binding; *owner = o; bm_live++; return 0;
}
static int gma3600_sgx_bm_verify(void *owner, const __u32 *physical, __u32 count, __u32 *tables)
{ struct mock_bm_owner *o = owner; assert(o && bm_live); return gma3600_sgx_mmu_verify(o->binding, physical, count, tables); }
static int gma3600_sgx_bm_info(void *owner, void *memory, int attach)
{ assert(owner && memory && bm_live); return 0; }
static int gma3600_sgx_bm_release(void **owner)
{
    struct mock_bm_owner *o = *owner;
    int ret;
    assert(o && bm_live); ret = gma3600_sgx_mmu_unbind(o->binding);
    if (ret) return ret;
    free(o); *owner = NULL; bm_live--; return 0;
}
static unsigned native_calls;
static int fail_native;
static int gma3600_sgx_native_cycle(void *device, struct gma_sgx_native_init *snapshot, struct sgx545_native_cycle *out)
{
    assert(device == &fake_device && (snapshot->count == 9 || snapshot->count == 15)); native_calls++;
    if (fail_native) return fail_native;
    out->bound = out->restored = 1; out->flags = SGX545_NATIVE_CCB_ROUNDTRIP;
    out->ccb_bytes = 8192; out->slots = 256;
    return 0;
}
static unsigned native_live, native_stops;
static void *lease_identity;
static int fail_lease_acquire, fail_lease_release;
static bool firmware_enabled, firmware_info_enabled;
static bool fail_cleanup, fail_completion;
int gma_sgx_live_execute(struct gma_sgx_live *l, struct gma_sgx_job *job)
{
    assert(l->sealed && l->info.complete && job->data[1]);
    if (job->commit) {
        int ret = job->commit(job->plan);
        if (ret) return ret;
        assert(!job->fence[0] && !job->fence[1]);
        assert(job->fence_count == 1 || (job->fence_count == 2 && job->type == GMA_SGX_JOB_TA));
        job->sequence = ++l->issued + 1;
        if (fail_completion) return l->job_error = -ETIMEDOUT;
        job->fence[0] = 1;
        if (job->fence_count == 2) job->fence[1] = 1;
    } else {
        assert(job->type == GMA_SGX_JOB_CLEAN_RENDER || job->type == GMA_SGX_JOB_CLEAN_TRANSFER);
        if (fail_cleanup) return -EBUSY;
        l->cleanup_complete++;
    }
    return 0;
}
static unsigned firmware_query_calls;
static bool gma3600_sgx_firmware_info_enabled(void) { return firmware_info_enabled; }
int gma_sgx_live_info(struct gma_sgx_live *l) { assert(l->sealed && l->boot.state==GMA_SGX_BOOT_READY);firmware_query_calls++;l->info.attempted=l->info.issued=l->info.complete=1;return 0; }
static bool gma3600_sgx_firmware_boot_enabled(void) { return firmware_enabled; }
int gma_sgx_live_start(struct gma_sgx_live *l, const struct sgx545_init2_info32 *info,
    const struct gma_sgx_boot_memory *memory, unsigned count,
    const struct gma_sgx_live_owner_ops *ops, void *owner, void *identity, void *runtime)
{
    (void)info;(void)memory;assert(count==15 && runtime==&fake_device);
    l->owner_ops=ops;l->owner=owner;l->identity=identity;l->runtime=runtime;l->attached=1;
    assert(!ops->acquire(owner) && !ops->verify(owner));
    l->boot.phase=GMA_SGX_BOOT_RESET;
    l->boot.owned=l->sealed=1;l->boot.state=firmware_info_enabled ? GMA_SGX_BOOT_READY : GMA_SGX_BOOT_QUARANTINED;l->boot.error=firmware_info_enabled ? 0 : -ETIMEDOUT;
    return l->boot.error;
}
void gma_sgx_live_result(struct gma_sgx_live *l, struct sgx545_live_boot *out)
{ out->state=l->boot.state;out->sealed=l->sealed;out->error=-l->boot.error; }
void gma_sgx_live_detach(struct gma_sgx_live *l)
{ l->attached=0;l->boot.state=GMA_SGX_BOOT_QUARANTINED; }
static int gma3600_sgx_owner_acquire(void *identity, u32 *abi)
{ assert(native_live && !lease_identity); if (fail_lease_acquire) return -EIO; lease_identity = identity; *abi = 3; return 0; }
static int gma3600_sgx_owner_release(void *identity)
{ assert(native_live && lease_identity == identity); if (fail_lease_release) return -EIO; lease_identity = NULL; return 0; }
/* Outer policy seam; actual captured policy is tested in sgx545_boot_test. */
int gma_sgx_boot_plan_build(const struct sgx545_init2_info32 *info,
    const struct gma_sgx_boot_memory *memory, u32 count, struct gma_sgx_boot_plan *out)
{ assert(count == 15 && info->ccb == memory[0].token); memset(out, 0, sizeof(*out)); return 0; }
static int fail_native_end;
static int gma3600_sgx_native_begin(void *device, struct gma_sgx_native_init *snapshot,
    void **runtime, struct sgx545_native_cycle *out)
{
    assert(!*runtime && !native_live);
    int ret = gma3600_sgx_native_cycle(device, snapshot, out);
    if (ret) return ret;
    out->restored = 0; *runtime = &fake_device; native_live = 1;
    return 0;
}
static int gma3600_sgx_native_query(void *runtime, struct sgx545_native_cycle *out)
{
    assert(runtime == &fake_device && native_live && live_bindings >= 9);
    out->bound = 1; out->restored = 0; out->flags = SGX545_NATIVE_CCB_ROUNDTRIP;
    out->ccb_bytes = 8192; out->slots = 256; return 0;
}
static int gma3600_sgx_native_end(void **runtime)
{
    assert(!lease_identity); /* Parent owner retires before native binding. */
    assert(*runtime == &fake_device && native_live && live_bindings >= 9);
    *runtime = NULL; native_live = 0; native_stops++;
    if (fail_native_end) { fail_native_end = 0; return -EUCLEAN; }
    return 0;
}
struct list_head { struct list_head *next, *prev; };
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))
#define INIT_LIST_HEAD(h) ((h)->next = (h)->prev = (h))
static bool list_empty(struct list_head *h) { return h->next == h; }
static void list_add(struct list_head *n, struct list_head *h)
{ n->next = h->next; n->prev = h; h->next->prev = n; h->next = n; }
static void list_del(struct list_head *n)
{ n->prev->next = n->next; n->next->prev = n->prev; }
#define list_for_each_entry_safe(pos, next_pos, head, member) \
    for (struct list_head *it = (head)->next, *nt = it->next; \
         it != (head) && ((pos) = container_of(it, __typeof__(*(pos)), member), \
         (next_pos) = nt == (head) ? NULL : container_of(nt, __typeof__(*(pos)), member), \
         (void)(next_pos), 1); it = nt, nt = it->next)
struct mutex { int locked; };
static void mutex_init(struct mutex *m) { m->locked = 0; }
static void mutex_lock(struct mutex *m) { assert(!m->locked); m->locked = 1; }
static int mutex_trylock(struct mutex *m) { if (m->locked) return 0; m->locked = 1; return 1; }
static void mutex_unlock(struct mutex *m) { assert(m->locked); m->locked = 0; }
typedef unsigned wait_queue_head_t;
#define init_waitqueue_head(q) (*(q)=0)
#define wake_up_interruptible_all(q) ((*(q))++)
#define msecs_to_jiffies(ms) (ms)
static struct mutex gPVRSRVLock;
static unsigned wait_action;
#define wait_event_interruptible_timeout(queue,condition,timeout) ({ \
    assert(!b->lock.locked && !gPVRSRVLock.locked && (timeout)==100); \
    assert(!(condition)); \
    if (wait_action==1) b->event_sequence++; \
    if (wait_action==2) f->events[i].token=0; \
    if (wait_action==3) b->online=false; \
    wait_action==4 ? -EINTR : !!(condition); \
})
#define PVRSRV_LOCK_CLASS_BRIDGE 1
static void LinuxLockMutexNested(struct mutex *m, int cls) { mutex_lock(m); }
static void LinuxUnLockMutex(struct mutex *m) { mutex_unlock(m); }
struct kref { unsigned refs; };
static void kref_init(struct kref *r) { r->refs = 1; }
static void kref_get(struct kref *r) { assert(r->refs); r->refs++; }
static void kref_put(struct kref *r, void (*free_)(struct kref *))
{ assert(r->refs); if (!--r->refs) free_(r); }
struct pid { unsigned refs; };
static struct pid current_pid;
#define current (&current_pid)
#define task_tgid(task) (task)
#define task_tgid_vnr(task) 4321
static struct pid *get_pid(struct pid *p) { p->refs++; return p; }
static void put_pid(struct pid *p) { assert(p->refs); p->refs--; }
struct inode { int unused; };
struct file { void *private_data; };
struct device { void (*action)(void *); void *data; };
struct miscdevice {
    int minor, mode;
    const char *name;
    struct device *parent;
    const void *fops;
};
static int bridge_fops, allocations, fail_alloc, fail_misc, fail_devm;
static int fail_handle, fail_free, freed_bases, misc_live, ddk_alive = 1;
static int handle_calls, fail_handle_at, fail_heap_release;
static void *watched_bridge;
#define GFP_KERNEL 0
#define U32_MAX UINT32_MAX
#define MISC_DYNAMIC_MINOR 255
#define WARN_ON(value) assert(!(value))
#define pr_info(...) ((void)0)
#define pr_err(...) ((void)0)
static void *kzalloc(size_t size, int flags)
{
    void *p;
    if (fail_alloc) { fail_alloc = 0; return NULL; }
    p = calloc(1, size);
    assert(p);
    allocations++;
    return p;
}
static void *kcalloc(size_t n, size_t size, int flags) { return kzalloc(n * size, flags); }
static void kfree(void *p);
static struct gma_sgx_buffers *gma_sgx_buffers_create(void)
{ return kzalloc(sizeof(struct gma_sgx_buffers), 0); }
struct vm_area_struct { int unused; };
static int gma_sgx_buffer_mmap(struct gma_sgx_buffers *p, void *owner, struct vm_area_struct *vma)
{ assert(p && owner && vma); return 0; }
static int gma_sgx_buffer_alloc(struct gma_sgx_buffers *p, void *owner, u32 token, u32 flags,
    u32 bytes, struct sgx545_alloc_shared_out *out)
{
    unsigned i;
    for (i = 0; i < 32; i++) if (!p->slots[i].owner) break;
    if (i == 32) return -ENOSPC;
    p->slots[i] = (struct mock_buffer){.owner = owner, .token = token, .bytes = bytes};
    memset(out, 0, sizeof(*out));
    out->kernel_mem = out->mem.kernel_mem = out->mem.mapping = token;
    out->mem.alloc_size = bytes; out->mem.flags = flags | SGX545_BUFFER_MULTI;
    return 0;
}
static int gma_sgx_buffer_pin(struct gma_sgx_buffers *p, void *owner, u32 token, void **pin)
{
    unsigned i;
    for (i = 0; i < 32; i++) if (p->slots[i].owner == owner && p->slots[i].token == token) {
        p->slots[i].pins++; *pin = &p->slots[i]; return 0;
    }
    return -ENOENT;
}
static void gma_sgx_buffer_unpin(void *pin)
{
    struct mock_buffer *buffer = pin;
    assert(buffer->pins == 1 && (!buffer->binding || !buffer->binding->live));
    buffer->pins--;
}
static int gma_sgx_buffer_free(struct gma_sgx_buffers *p, void *owner, u32 token)
{
    unsigned i;
    for (i = 0; i < 32; i++) if (p->slots[i].owner == owner && p->slots[i].token == token) {
        assert(!p->slots[i].pins);
        memset(&p->slots[i], 0, sizeof(p->slots[i])); return 0;
    }
    return -ENOENT;
}
static void gma_sgx_buffers_release_owner(struct gma_sgx_buffers *p, void *owner)
{
    unsigned i;
    assert(p && owner);
    for (i = 0; i < 32; i++) if (p->slots[i].owner == owner) {
        assert(!p->slots[i].pins);
        memset(&p->slots[i], 0, sizeof(p->slots[i]));
    }
}
static void gma_sgx_buffers_stop(struct gma_sgx_buffers *p)
{
    unsigned i;
    for (i = 0; i < 32; i++) if (p->slots[i].pins) return; /* quarantined backing retains pool */
    kfree(p);
}
static int fail_transfer;
static int gma_sgx_buffer_measure(struct gma_sgx_buffers *p, void *owner, u32 token,
    struct sgx545_content_measure *out)
{
    unsigned i;
    for (i = 0; i < 32; i++) if (p->slots[i].owner == owner && p->slots[i].token == token) {
        *out = p->slots[i].content; return 0;
    }
    return -ENOENT;
}
static _Alignas(4) unsigned char hw_backing[32][1024];
static int gma_sgx_buffer_describe(struct gma_sgx_buffers *p, void *owner, u32 token,
    void **linear, u32 *bytes)
{
    unsigned i;
    for (i = 0; i < 32; i++) if (p->slots[i].owner == owner && p->slots[i].token == token) {
        *linear = (void *)(uintptr_t)(0x100000000ULL + token * 0x10000ULL);
        if (p->slots[i].bytes <= sizeof(hw_backing[i]))
            *linear = hw_backing[i];
        *bytes = p->slots[i].bytes; return 0;
    }
    return -ENOENT;
}
static int gma_sgx_buffers_transfer(struct gma_sgx_buffers *p, void *from, void *to, const u32 *tokens, u32 count)
{
    unsigned i, j;
    if (fail_transfer) { fail_transfer--; return -EIO; }
    for (i = 0; i < count; i++) {
        for (j = 0; j < 32; j++) if (p->slots[j].owner == from && p->slots[j].token == tokens[i]) break;
        assert(j < 32 && p->slots[j].pins == 1); p->slots[j].owner = to;
    }
    return 0;
}
static int nonseekable_open(struct inode *inode, struct file *file) { return 0; }
static int misc_register(struct miscdevice *m)
{ if (fail_misc) return -ENOMEM; assert(!misc_live); misc_live = 1; return 0; }
static void misc_deregister(struct miscdevice *m) { assert(misc_live); misc_live = 0; }
static int devm_add_action_or_reset(struct device *d, void (*action)(void *), void *p)
{
    if (fail_devm) { action(p); return -ENOMEM; }
    d->action = action; d->data = p;
    return 0;
}
#define PVRSRV_HANDLE_TYPE_PERPROC_DATA 1
#define PVRSRV_HANDLE_TYPE_DEV_NODE 2
#define PVRSRV_HANDLE_TYPE_DEV_MEM_HEAP 3
#define PVRSRV_HANDLE_ALLOC_FLAG_NONE 0
#define PVRSRV_HANDLE_ALLOC_FLAG_SHARED 1
static int PVRSRVAllocHandleBase(PVRSRV_HANDLE_BASE **base)
{ assert(ddk_alive); *base = kzalloc(sizeof(**base), 0); return *base ? 0 : 12; }
static int PVRSRVAllocHandle(PVRSRV_HANDLE_BASE *base, IMG_HANDLE *handle,
                            void *data, int type, int flags)
{
    unsigned i;
    assert(ddk_alive && base);
    handle_calls++;
    if (fail_handle || handle_calls == fail_handle_at) return 17;
    for (i = 0; i < 64; i++) if (!base->data[i]) break;
    assert(i < 64); base->count++; base->data[i] = data; base->type[i] = type;
    *handle = (void *)(uintptr_t)(i + 1); return 0;
}
static int PVRSRVLookupHandle(PVRSRV_HANDLE_BASE *base, void **data, void *handle, int type)
{
    uintptr_t n = (uintptr_t)handle;
    assert(ddk_alive && base);
    if (!n || n > 64 || !base->data[n - 1] || base->type[n - 1] != type) return 22;
    *data = base->data[n - 1]; return 0;
}
static int PVRSRVReleaseHandle(PVRSRV_HANDLE_BASE *base, void *handle, int type)
{
    void *data;
    uintptr_t n = (uintptr_t)handle;
    if (fail_heap_release) { fail_heap_release--; return 23; }
    assert(!PVRSRVLookupHandle(base, &data, handle, type));
    base->data[n - 1] = NULL; base->count--; return 0;
}
static int PVRSRVFreeHandleBase(PVRSRV_HANDLE_BASE *base)
{
    assert(ddk_alive && base);
    if (fail_free) { fail_free--; return 19; }
    freed_bases++; kfree(base); return 0;
}

#include "bridge_functions.inc"
static u64 simulated_ns;
static unsigned poll_action;
static struct sgx545_sync_data32 *poll_counter;
static struct gma_sgx_file *poll_owner;
static struct gma_sgx_device_allocation *poll_sync;
static u64 ktime_get_ns(void) { return simulated_ns; }
#define dma_rmb() ((void)0)
static int msleep_interruptible(unsigned ms)
{
    assert(ms==1 && !poll_owner->bridge->lock.locked && !gPVRSRVLock.locked);
    simulated_ns+=1000000;
    switch (poll_action) {
    case 1:
        poll_counter->read_complete=poll_counter->read_pending++;
        poll_counter->write_complete=poll_counter->write_pending++;
        break;
    case 2: return 1;
    case 3: poll_sync->binding.live=0; break;
    default: break;
    }
    return 0;
}
#include "gma3600_sgx_render.inc"

static void kfree(void *p)
{
    assert(p && allocations > 0);
    if (p == watched_bridge) {
        assert(!((struct gma_sgx_bridge *)p)->lock.locked);
        watched_bridge = NULL;
    }
    allocations--; free(p);
}
static struct gma_sgx_bridge *start(struct device *dev)
{
    struct gma_sgx_bridge *b = NULL;
    memset(init_state, 0, sizeof(init_state));
    assert(!gma3600_sgx_bridge_register(dev, &b) && b);
    watched_bridge = b;
    assert(b->misc.mode == 0600 && misc_live);
    return b;
}
static struct gma_sgx_file *open_(struct gma_sgx_bridge *b, struct file *file)
{
    file->private_data = &b->misc;
    assert(!bridge_open(NULL, file));
    return file->private_data;
}
static void stop(struct device *dev)
{ dev->action(dev->data); dev->action = NULL; dev->data = NULL; }
static void empty(void)
{ assert(!allocations && !current_pid.refs && !misc_live && !watched_bridge && !bm_live && !contexts); }

static void attach_device(struct gma_sgx_file *f)
{
    assert(!PVRSRVAllocHandle(f->handles, &f->device_handle, &fake_device,
                             PVRSRV_HANDLE_TYPE_DEV_NODE, PVRSRV_HANDLE_ALLOC_FLAG_SHARED));
}
static unsigned char client_image[SGX545_TRANSFER_CONTEXT_BYTES];
static int client_copy_in(void *ctx, void *dst, __u64 src, u32 bytes)
{
    if (src == 0x4000) {
        assert(bytes <= sizeof(client_image));
        memcpy(dst, client_image, bytes);
        return 0;
    }
    if (src == 0x5000) return -EFAULT;
    if (src == 0x6000) { memset(dst,0,bytes); return 0; }
    memcpy(dst, (void *)(uintptr_t)src, bytes);
    return 0;
}
static struct sgx545_alloc_device_out sync_reply;
static int client_copy_out(void *ctx, __u64 dst, const void *src, u32 bytes)
{
    if (!dst || dst == 0x6000) return -EFAULT;
    if (dst == 0x8000) {
        assert(bytes==sizeof("1.7.17.862890"));
        assert(!memcmp(src,"1.7.17.862890",bytes));
        return 0;
    }
    if (dst == 0x4000) {
        assert(bytes == sizeof(struct sgx545_misc32));
        memcpy(client_image, src, bytes);
        return 0;
    }
    if (dst == 0x7000) {
        assert(bytes == sizeof(sync_reply));
        memcpy(&sync_reply, src, bytes);
        return 0;
    }
    memcpy((void *)(uintptr_t)dst, src, bytes);
    return 0;
}
static int client_submit(void *ctx, u32 command, const struct sgx545_submission *input)
{
    struct gma_sgx_file *f = ctx;
    u32 context = command == SGX545_CMD_KICK ? input->kick.context : input->transfer.context;
    assert(context && context == f->session.context);
    return backend_submit(ctx, command, input);
}
static int client_request(struct gma_sgx_file *f, u32 cmd, const u32 *input, u32 bytes,
                          void *output, u32 reply_bytes)
{
    const struct sgx545_bridge_ops ops = {
        .copy_in = client_copy_in, .copy_out = client_copy_out,
        .create_context = backend_create_context, .destroy_context = backend_destroy_context,
        .heap_info = backend_heap_info, .alloc_device = backend_alloc_device,
        .free_device = backend_free_device, .init_connect = backend_init_connect,
        .register_hw = backend_register_hw, .unregister_hw = backend_unregister_hw,
        .submit = client_submit,
        .client_info = backend_client_info, .sgx_misc = backend_sgx_misc,
    };
    struct sgx545_bridge_request r = {
        .param_in = (uintptr_t)input, .param_out = (uintptr_t)output,
        .in_size = bytes, .out_size = reply_bytes,
        .bridge_id = SGX545_COMMAND(cmd), .services = f->session.services,
    };
    return sgx545_bridge_execute(&f->session, &ops, f, &r);
}
static void client_hw_images(struct gma_sgx_file *f, struct gma_sgx_file *other)
{
    struct sgx545_hw_context_out render, transfer;
    u32 in[6] = {0, f->session.device, 0x4000, 68, 65, f->session.context};
    u32 release[4] = {0, 1, f->session.device, 0};
    u32 destroy[3] = {0, f->session.device, f->session.context};
    u32 reply[2], size, pd;
    void *linear;

    memset(client_image, 0xa5, sizeof(client_image));
    assert(client_request(f, 103, in, 24, &render, 12) == -EINVAL);
    in[4] = 5; /* The Intel bridge permits an unaligned PD slot. */
    assert(client_request(f, 109, in, 24, &render, 12) == -EINVAL);
    in[2] = 0xffffffc0;
    assert(client_request(f, 103, in, 24, &render, 12) == -EFAULT);
    in[2] = 0x5000;
    assert(client_request(f, 103, in, 24, &render, 12) == -EFAULT);
    in[2] = 0x4000;
    fail_transfer = 1;
    assert(client_request(f, 103, in, 24, &render, 12) == -EIO && !bm_live);
    assert(client_request(f, 103, in, 24, NULL, 12) == -EFAULT && !bm_live);
    assert(!client_request(f, 103, in, 24, &render, 12) && render.address && render.handle);
    assert(!gma_sgx_buffer_describe(f->bridge->buffers, &f->hw_contexts, render.handle, &linear, &size));
    memcpy(&pd, (unsigned char *)linear + 5, sizeof(pd));
    assert(size == 76 && pd == 0x30a000 && !memcmp(linear, client_image, 5));
    assert(!memcmp((unsigned char *)linear + 9, client_image + 9, 59));
    assert(gma_sgx_buffer_describe(f->bridge->buffers, f, render.handle, &linear, &size) == -ENOENT);
    assert(backend_free_device(f, render.handle) == -ENOENT);
    in[3] = 180;
    in[4] = 176;
    assert(!client_request(f, 109, in, 24, &transfer, 12) && bm_live == 2);
    assert(transfer.handle != render.handle && transfer.address != render.address);
    assert(client_request(f, 4, destroy, 12, reply, 8) == -EBUSY);
    release[3] = render.handle;
    assert(client_request(f, 110, release, 16, reply, 8) == -ENOENT);
    release[2] = other->session.device;
    assert(client_request(other, 105, release, 16, reply, 8) == -ENOENT);
    release[2] = f->session.device;
    assert(!client_request(f, 105, release, 16, reply, 8) && bm_live == 1);
    assert(client_request(f, 105, release, 16, reply, 8) == -ENOENT);
    release[3] = transfer.handle;
    assert(!client_request(f, 110, release, 16, reply, 4) && !bm_live);
}
static void client_sync_lifetime(struct gma_sgx_file *f, struct gma_sgx_file *other, u32 heap)
{
    u32 in[] = {0, f->session.device, heap, SGX545_DEVICE_ACCESS, 16384, 4096};
    u32 reply[2], size;
    void *linear;
    struct gma_sgx_device_allocation *sync;

    assert(client_request(f, 6, in, 24, (void *)0xfffffff0, 76) == -EFAULT && !bm_live);
    fail_sync_backing = 1;
    assert(client_request(f, 6, in, 24, (void *)0x7000, 76) == -ENOMEM);
    assert(!bm_live && !f->device_allocations && !f->bridge->stats.device_allocations);
    fail_sync_backing = 0;
    assert(client_request(f, 6, in, 24, (void *)0x6000, 76) == -EFAULT && !bm_live);
    assert(!client_request(f, 6, in, 24, (void *)0x7000, 76) && bm_live == 2);
    sync = f->device_allocations->sync;
    assert(sync && sync->native_heap == &sync_heap && !sync->next && !f->device_allocations->next);
    assert(sync->binding.memory_flags == (SGX545_DEVICE_ACCESS | SGX545_DEVICE_COHERENT));
    assert(!sync_reply.error && sync_reply.mem.sync_info == 0x7038 && !sync_reply.sync.linear);
    assert(!(sync_reply.mem.flags & SGX545_DEVICE_NO_SYNC));
    assert(sync_reply.sync.write_complete_address == sync->binding.address + 4);
    assert(sync_reply.sync.read_complete_address == sync->binding.address + 12);
    assert(sync_reply.sync.mapping == sync->token && sync_reply.sync.handle == sync->token);
    assert(sync->token != sync_reply.kernel_mem);
    assert(!gma_sgx_buffer_describe(f->bridge->buffers, f, sync->token, &linear, &size) && size == 24);
    assert(gma_sgx_buffer_describe(f->bridge->buffers, other, sync->token, &linear, &size) == -ENOENT);
    assert(backend_free_shared(f, sync->token) == -EINVAL);
    in[2] = sync->token;
    assert(client_request(f, 7, in, 12, reply, 8) == -ENOENT && bm_live == 2);
    in[2] = sync_reply.kernel_mem;
    assert(!client_request(f, 7, in, 12, reply, 8) && !bm_live);
    assert(gma_sgx_buffer_describe(f->bridge->buffers, f, sync_reply.sync.mapping, &linear, &size) == -ENOENT);
}
static void client_submissions(struct gma_sgx_file *f, struct gma_sgx_file *other, u32 heap)
{
    struct sgx545_hw_context_out render, transfer;
    struct sgx545_alloc_device_out ccb, target;
    struct sgx545_submission request = {0};
    struct sgx545_kick32 *k = &request.kick;
    struct sgx545_transfer32 *t = &request.transfer;
    struct gma_sgx_render_plan plan = {0};
    struct sgx545_sync_data32 *counter;
    struct sgx545_transfer_shared *shared;
    void *linear;
    u32 bytes, reply[2] = {123, 123}, dst[2];
    u32 reg[] = {0, f->session.device, 0x4000, 68, 0, f->session.context};
    u32 release[] = {0, 0, f->session.device, 0};

    assert(!client_request(f, 103, reg, 24, &render, 12));
    reg[3] = 180;
    assert(!client_request(f, 109, reg, 24, &transfer, 12));
    assert(!backend_alloc_device(f, heap, SGX545_DEVICE_ACCESS, 1024, 4096, &ccb));
    assert(!backend_alloc_device(f, heap, SGX545_DEVICE_ACCESS, 104, 4096, &target));
    assert(!gma_sgx_buffer_describe(f->bridge->buffers, f, ccb.kernel_mem, &linear, &bytes));
    assert(bytes == 1024);
    memset(linear, 0, bytes);
    shared = linear;
    assert(!gma_sgx_buffer_describe(f->bridge->buffers, f, ccb.sync.handle, &linear, &bytes));
    counter = linear;
    *counter = (struct sgx545_sync_data32){.read_pending = UINT32_MAX, .write_pending = 10};

    k->device = f->session.device;
    k->context = f->session.context;
    k->data[1] = render.address;
    k->ccb = ccb.kernel_mem;
    k->offset = 1024 - sizeof(plan.ta);
    k->first = k->last = 1;
    k->ta_count = k->d3_count = 1;
    k->ta[0] = (struct sgx545_update32){{target.mem.device_address + 100, 42}, target.kernel_mem};
    k->d3[0] = (struct sgx545_update32){{target.mem.device_address, 17}, target.kernel_mem};
    k->src_count = 1;
    k->src[0] = k->ta_sync = k->ta3d_sync = ccb.sync.handle;
    k->dependency = 1;
    k->dst_count = 2;
    k->dst_pointer = 0x4000;
    k->dst_list = target.kernel_mem;
    dst[0] = request.dst[0] = ccb.sync.handle;
    dst[1] = request.dst[1] = 0;
    memcpy(client_image, dst, sizeof(dst));
#define SEND_TA() client_request(f, 86, (const u32 *)k, 564, reply, 4)
    assert(sizeof(*k) == 564 && sizeof(plan.ta) == 480);
    assert(client_request(f, 86, (const u32 *)k, 576, reply, 4) == -EINVAL);
    assert(SEND_TA() == -EOPNOTSUPP && reply[0] == 123);
    assert(!render_prepare(f, 86, &request, &plan));
    assert(plan.data[1] == render.address && plan.count == 1 && plan.list);
    assert(plan.ta.dependency.write_pending == 10 && plan.ta.ta_sync.write_pending == 11);
    assert(plan.ta.ta_sync.read_pending == UINT32_MAX && plan.ta.src[0].read_pending == 0);
    assert(plan.ta.src[0].read_address == ccb.sync.read_complete_address);
    assert(plan.ta.ta[0].value == 42 && plan.ta.d3[0].value == 17);
    assert(plan.destinations.count == 2 && !plan.destinations.dst[1].write_address);
    assert(plan.destinations.dst[0].write_address == ccb.sync.write_complete_address);
    assert(plan.destinations.dst[0].read_pending == 1 && plan.destinations.dst[0].write_pending == 11);
    assert(plan.pending[0].write_after == 12 && plan.pending[0].read_after == 1);
    k->ta[0].status.address += 4;
    assert(SEND_TA() == -ENOENT);
    k->ta[0].status.address -= 4;
    k->ta[0].memory = ccb.kernel_mem;
    assert(SEND_TA() == -ENOENT);
    k->ta[0].memory = target.kernel_mem;
    k->offset += 4;
    assert(SEND_TA() == -EINVAL);
    k->offset = 0xfffffffc;
    assert(SEND_TA() == -EINVAL);
    k->offset = 0;
    k->dst_pointer = 0xfffffffc;
    assert(SEND_TA() == -EFAULT);
    k->dst_pointer = 0x5000;
    assert(SEND_TA() == -EFAULT);
    k->dst_pointer = 0x4000;
    k->dst_count = 17;
    assert(SEND_TA() == -EINVAL);
    k->dst_count = 7; /* needs 120 bytes, allocation has only 104 */
    assert(SEND_TA() == -EINVAL);
    k->dst_count = 2;
    k->src_count = 9;
    assert(SEND_TA() == -EINVAL);
    k->src_count = 1;
    k->ta_count = 33;
    assert(SEND_TA() == -EINVAL);
    k->ta_count = 1;
    k->d3_count = 5;
    assert(SEND_TA() == -EINVAL);
    k->d3_count = 1;
    dst[1] = ccb.kernel_mem;
    memcpy(client_image, dst, sizeof(dst));
    assert(SEND_TA() == -ENOENT);
    k->data[1] = transfer.address;
    assert(SEND_TA() == -ENOENT);
    k->data[1] = render.address;
    k->device = other->session.device;
    k->context = other->session.context;
    assert(client_request(other, 86, (const u32 *)k, 564, reply, 4) == -ENOENT);
#undef SEND_TA
    assert(!memcmp(shared, (unsigned char[1024]){0}, 1024));
    memset(&request, 0, sizeof(request));
    memset(&plan, 0, sizeof(plan));
    t->device = f->session.device;
    t->context = f->session.context;
    t->ccb = ccb.kernel_mem;
    t->hw_address = transfer.address;
    t->src_count = t->dst_count = 2;
    t->ta_sync = t->src[0] = t->src[1] = t->dst[0] = t->dst[1] = ccb.sync.handle;
    shared->status_count = 1;
    shared->status[0] = (struct sgx545_status32){target.mem.device_address, 11};
#define SEND_TRANSFER() client_request(f, 96, (const u32 *)t, 88, reply, 8)
    assert(sizeof(*t) == 88 && sizeof(plan.transfer) == 220);
    assert(SEND_TRANSFER() == -EOPNOTSUPP && reply[0] == 123);
    assert(!render_prepare(f, 96, &request, &plan));
    assert(plan.data[1] == transfer.address && plan.transfer.status[0].value == 11);
    assert(plan.transfer.src_count == 1 && plan.transfer.dst_count == 1);
    assert(plan.transfer.src[0].read_pending == UINT32_MAX && plan.transfer.dst[0].read_pending == UINT32_MAX);
    assert(plan.transfer.src[0].write_pending == 11 && plan.transfer.dst[0].write_pending == 11);
    assert(plan.pending[0].write_after == 12 && plan.pending[0].read_after == 0);
    t->dst[1] = target.sync.handle;
    assert(SEND_TRANSFER() == -E2BIG);
    t->dst_count = 6;
    assert(SEND_TRANSFER() == -EINVAL);
    t->dst_count = 1;
    shared->status_count = 5;
    assert(SEND_TRANSFER() == -EINVAL);
    shared->status_count = 1;
    shared->status[0].address = 0x40000000;
    assert(SEND_TRANSFER() == -ENOENT);
    shared->status[0].address = target.mem.device_address;
    t->src[1] = ccb.kernel_mem;
    assert(SEND_TRANSFER() == -ENOENT);
    assert(!shared->src_count && !shared->dst_count);
    assert(counter->read_pending == UINT32_MAX && counter->write_pending == 10);
    assert(!backend_free_device(f, ccb.kernel_mem));
    assert(SEND_TRANSFER() == -ENOENT);
    assert(!backend_free_device(f, target.kernel_mem));
    release[3] = transfer.handle;
    assert(!client_request(f, 110, release, 16, reply, 4));
    release[3] = render.handle;
    assert(!client_request(f, 105, release, 16, reply, 4) && !bm_live);
#undef SEND_TRANSFER
}
static void client_sgx_misc(struct gma_sgx_file *f, struct gma_sgx_file *other)
{
    struct gma_sgx_stage *stage = f->bridge->stage;
    struct gma_sgx_firmware_info *fw = &stage->live->info;
    struct sgx545_misc32 info;
    u32 in[3] = {0, f->session.device, 0x4000}, reply[2] = {42,42};
    const u32 sample[] = {3,0x1000d,0x1150000,0,0,0x80,0x1000d,0x60218,768};
    u32 request;
    memcpy(fw->sample.words,sample,sizeof(sample));
    stage->boot_info.build_options=0x60218;
    assert(client_request(other,97,in,12,reply,8)==-ENOENT);
    assert(client_request(f,97,in,8,reply,8)==-EINVAL);
    assert(client_request(f,97,in,12,reply,12)==-EINVAL);
    for (request=0;request<=3;request++) {
        memset(client_image,0xff,sizeof(client_image));
        memcpy(client_image,&request,4);
        if (request==3) {
            assert(client_request(f,97,in,12,reply,8)==-EOPNOTSUPP);
            break;
        }
        assert(!client_request(f,97,in,12,reply,8) && !reply[0] && !reply[1]);
        memcpy(&info,client_image,sizeof(info));
        assert(info.request==request && !info.padding && client_image[sizeof(info)]==0xff);
        if (request==0)
            assert(!memcmp(info.features,(u32[7]){400000000},28));
        if (request==1)
            assert(!memcmp(info.features,sample+1,28));
        if (request==2)
            assert(!memcmp(info.features,(u32[7]){0,0,0x10711,862890,0,0,0x60218},28));
    }
    memset(client_image,0,sizeof(client_image));
    fw->mismatches=1;
    assert(client_request(f,97,in,12,reply,4)==-EACCES);
    fw->mismatches=0;
    assert(client_request(f,97,in,12,NULL,4)==-EFAULT);
    in[2]=0xffffffe0U;
    assert(client_request(f,97,in,12,reply,4)==-EFAULT);
    in[2]=0;
    assert(client_request(f,97,in,12,reply,4)==-EFAULT);
    in[2]=0x5000;
    assert(client_request(f,97,in,12,reply,4)==-EFAULT);
    in[2]=0x6000;
    assert(client_request(f,97,in,12,reply,4)==-EFAULT);
    assert(!memcmp(fw->sample.words,sample,sizeof(sample)));
}
static int event_request(struct gma_sgx_file *f, u32 cmd, const void *input, u32 bytes,
                         void *output, u32 reply_bytes)
{
    const struct sgx545_bridge_ops ops = {.copy_in=client_copy_in, .copy_out=client_copy_out};
    struct sgx545_bridge_request r = {
        .param_in=(uintptr_t)input, .param_out=(uintptr_t)output,
        .in_size=bytes, .out_size=reply_bytes,
        .bridge_id=SGX545_COMMAND(cmd), .services=f->session.services,
    };
    int ret;
    mutex_lock(&f->bridge->lock);
    if (cmd==92)
        ret=bridge_query_blits(f,&r,&ops);
    else
        ret=bridge_event_request(f,&r,&ops);
    mutex_unlock(&f->bridge->lock);
    return ret;
}
static u32 client_events(struct gma_sgx_file *f, struct gma_sgx_file *other)
{
    struct sgx545_services_misc32 in, out;
    u32 reply[2]={42,42}, close[15]={0}, wait[2]={0}, handles[16];
    unsigned i;
    memset(&in,0xff,sizeof(in));
    in.request=0x80000000U;
    assert(event_request(f,38,&in,140,&out,140)==-EOPNOTSUPP);
    in.request=32;
    assert(event_request(f,38,&in,140,&out,140)==-EOPNOTSUPP);
    in.request=27;
    assert(event_request(f,38,&in,140,&out,140)==-EFAULT);
    in.text=0x8000;
    in.capacity=5;
    assert(event_request(f,38,&in,140,&out,140)==-ENOSPC);
    in.capacity=256;
    assert(event_request(f,38,&in,136,&out,140)==-EINVAL);
    assert(event_request(f,38,&in,140,NULL,140)==-EFAULT && !f->event_token);
    assert(!event_request(f,38,&in,140,&out,140));
    assert(!out.flags_or_error && out.present==24 && out.request==27 && out.text==0x8000);
    assert(!memcmp(out.version,(u32[4]){1,7,17,862890},16));
    assert(!memcmp(out.timer,(u32[4]){0},16) && !out.connection && !out.cache[2]);
    assert(out.event.token && !strcmp(out.event.name,"PVRSRV_GLOBAL_EVENTOBJECT"));
    close[13]=out.event.token;
    assert(!event_request(other,38,&in,140,&out,140) && out.event.token!=close[13]);
    assert(event_request(f,70,&out.event,56,reply,8)==-ENOENT);
    assert(!event_request(f,38,&in,140,&out,140) && out.event.token==close[13]);
    assert(event_request(f,70,&out.event,56,NULL,8)==-EFAULT);
    assert(event_request(f,70,&out.event,56,reply,4)==-EINVAL);
    for (i=0;i<16;i++) {
        assert(!event_request(f,70,&out.event,56,reply,8) && reply[0] && !reply[1]);
        handles[i]=reply[0];
    }
    assert(event_request(f,70,&out.event,56,reply,8)==-ENOSPC);
    wait[1]=handles[0];
    assert(event_request(other,69,wait,8,reply,8)==-ENOENT);
    assert(!event_request(f,69,wait,8,reply,8) && reply[0]==9 && !reply[1]);
    wait_action=4;
    assert(event_request(f,69,wait,8,reply,8)==-EINTR);
    wait_action=1;
    assert(!event_request(f,69,wait,8,reply,8) && !reply[0]);
    wait_action=0;
    assert(!event_request(f,69,wait,8,reply,8) && reply[0]==9);
    wait[1]=handles[1];
    assert(event_request(f,69,wait,8,NULL,8)==-EFAULT);
    assert(!event_request(f,69,wait,8,reply,4) && !reply[0]);
    wait_action=3;
    assert(event_request(f,69,wait,8,reply,8)==-ENODEV);
    f->bridge->online=true;
    wait_action=2;
    assert(event_request(f,69,wait,8,reply,8)==-ENOENT);
    wait_action=0;
    for (i=2;i<16;i++) {
        close[14]=handles[i];
        assert(event_request(f,71,close,60,NULL,8)==-EFAULT);
        assert(!event_request(f,71,close,60,reply,8) && !reply[0]);
        assert(event_request(f,71,close,60,reply,8)==-ENOENT);
    }
    return handles[0];
}
static void client_blits(struct gma_sgx_file *f, struct gma_sgx_file *other,
                         const struct sgx545_alloc_device_out *ccb,
                         struct sgx545_sync_data32 *data)
{
    u32 in[4]={0,f->session.device,ccb->sync.handle,0}, reply[2]={42,42};
    struct gma_sgx_device_allocation **slot=device_slot(f,ccb->kernel_mem);
    assert(*slot && (*slot)->sync);
    poll_counter=data;
    poll_owner=f;
    assert(event_request(other,92,in,16,reply,8)==-ENOENT);
    assert(event_request(f,92,in,12,reply,8)==-EINVAL);
    assert(event_request(f,92,in,16,reply,12)==-EINVAL);
    assert(event_request(f,92,in,16,NULL,8)==-EFAULT);
    assert(!event_request(f,92,in,16,reply,8) && !reply[0] && !reply[1]);
    in[2]=ccb->kernel_mem;
    assert(event_request(f,92,in,16,reply,8)==-ENOENT);
    in[2]=ccb->sync.handle;
    data->write_complete=UINT32_MAX;
    assert(!event_request(f,92,in,16,reply,4) && reply[0]==15);
    data->write_complete=0;
    data->write_pending=UINT32_MAX;
    assert(!event_request(f,92,in,16,reply,4) && !reply[0]);
    data->read_pending=1;
    assert(!event_request(f,92,in,16,reply,8) && reply[0]==15);
    in[3]=2;
    assert(event_request(f,92,in,16,reply,8)==-EINVAL);
    in[3]=1;
    simulated_ns=0;
    assert(!event_request(f,92,in,16,reply,8) && reply[0]==9 && simulated_ns==500000000);
    poll_action=2;
    assert(event_request(f,92,in,16,reply,8)==-EINTR);
    poll_action=3;
    poll_sync=(*slot)->sync;
    assert(event_request(f,92,in,16,reply,8)==-ENOENT);
    poll_sync->binding.live=1;
    poll_sync=NULL;
    poll_action=1;
    assert(!event_request(f,92,in,16,reply,8) && !reply[0]);
    assert(data->read_pending==2 && data->read_complete==1);
    poll_action=0;
    poll_owner=NULL;
    poll_counter=NULL;
    memset(data,0,sizeof(*data));
}
static void client_live_submission(void)
{
    struct device dev = {0};
    struct file file, second;
    struct gma_sgx_bridge *b;
    struct gma_sgx_file *f, *other, initializer = {0};
    struct gma_sgx_live live = {.sealed=1, .attached=1, .runtime=&fake_device};
    struct gma_sgx_stage stage = {.live=&live, .runtime=&fake_device, .parent_leased=true,
                                  .runtime_owner=&initializer};
    struct sgx545_context_out ctx, other_ctx;
    struct sgx545_hw_context_out render, transfer;
    struct sgx545_alloc_device_out ccb, target;
    struct sgx545_submission request = {0};
    struct sgx545_kick32 *k = &request.kick;
    struct sgx545_transfer32 *t = &request.transfer;
    struct gma_sgx_render_plan plan = {0};
    struct sgx545_ta_shared *ta;
    struct sgx545_transfer_shared *copy;
    struct sgx545_sync_data32 *counter;
    u32 reg[] = {0,0,0x4000,68,4,0}, reply[2]={42,42}, bytes, *dst;
    void *linear;
    struct vm_area_struct vma;

    use_native_bm = true;
    b = start(&dev);
    f = open_(b,&file);
    other = open_(b,&second);
    initializer.bridge = b;
    b->stage = &stage;
    b->init_owner = &initializer;
    b->stats.native_bindings = 1;
    live.boot.state = GMA_SGX_BOOT_READY;
    assert(!render_available(f));
    render_enabled = rawio = true;
    live.info.complete = 1;
    assert(!render_available(f)); /* initializer has not exited */
    initializer.closed = true;
    assert(render_available(f));
    assert(!bridge_services_blocked(f, SGX545_CMD_CONNECT));
    assert(bridge_services_blocked(f, SGX545_CMD_INIT_CONNECT));
    assert(bridge_services_blocked(&initializer, SGX545_CMD_DISCONNECT));
    assert(!render_available(&((struct gma_sgx_file){.bridge=b,.handles=(void *)1})));
    rawio = false; assert(!render_available(f)); rawio = true;
    lockdown = true; assert(!render_available(f)); lockdown = false;
    live.info.complete = 0; assert(!render_available(f)); live.info.complete = 1;
    live.info.mismatches = 1; assert(!render_available(f)); live.info.mismatches = 0;
    assert(!backend_connect(f,&f->session.services) && f->live_client);
    assert(!backend_connect(other,&other->session.services) && other->live_client);
    attach_device(f); attach_device(other);
    assert(!new_token(b,&f->session.device) && !new_token(b,&other->session.device));
    reg[1]=f->session.device;
    client_sgx_misc(f,other);
    u32 wait[2]={0,client_events(f,other)};
    {
        u32 release[62] = {0, f->session.device};
        struct sgx545_client_info_out info;
        struct sgx545_internal_info_out internal;
        stage.boot_info.dev_data[11]=0x940;
        stage.boot_info.host_control=998;
        assert(client_request(f,83,reg,8,NULL,244)==-EFAULT && !f->session.client_refs);
        assert(client_request(f,83,reg,8,&info,240)==-EINVAL);
        assert(!client_request(f,83,reg,8,&info,244) && f->session.client_refs==1);
        assert(info.pid==4321 && !info.process && !info.error && info.dev_data[11]==0x940);
        assert(!memcmp(info.misc,(u32[34]){0},136));
        assert(!client_request(f,85,reg,8,&internal,16) && internal.host_control==998 && !internal.error);
        assert(backend_free_device(f,998)==-ENOENT);
        memset(&release[2],0xff,240);
        assert(client_request(other,84,release,248,reply,8)==-ENOENT);
        assert(client_request(f,84,release,244,reply,8)==-EINVAL);
        assert(!client_request(f,84,release,248,reply,8) && !f->session.client_refs);
        assert(client_request(f,84,release,8,reply,8)==-ENOENT);
    }
    assert(!client_request(f,3,reg,8,&ctx,sizeof(ctx)) && ctx.context);
    assert(backend_create_context(other,&other_ctx)==-EBUSY);
    assert(!bridge_mmap(&file,&vma));
    rawio=false; assert(bridge_mmap(&file,&vma)==-EBUSY); rawio=true;
    assert(client_request(f,103,reg,24,&render,12)==-ENOENT);
    reg[5]=ctx.context;
    assert(!client_request(f,103,reg,24,&render,12));
    reg[3]=180;
    assert(!client_request(f,109,reg,24,&transfer,12));
    assert(!backend_alloc_device(f,ctx.heaps[0].handle,SGX545_DEVICE_ACCESS,1024,4096,&ccb));
    assert(!backend_alloc_device(f,ctx.heaps[0].handle,SGX545_DEVICE_FLAGS,24,4096,&target));
    assert(!gma_sgx_buffer_describe(b->buffers,f,ccb.kernel_mem,&linear,&bytes));
    memset(linear,0,bytes);
    ta=linear;
    copy=(void *)((unsigned char *)linear+512);
    assert(!gma_sgx_buffer_describe(b->buffers,f,ccb.sync.handle,&linear,&bytes));
    memset(linear,0,bytes);
    counter=linear;
    client_blits(f,other,&ccb,counter);
    assert(!gma_sgx_buffer_describe(b->buffers,f,target.kernel_mem,&linear,&bytes));
    dst=linear; dst[0]=0x1000;
    k->device=f->session.device; k->context=ctx.context; k->data[1]=render.address;
    k->ccb=ccb.kernel_mem; k->first=1;
    k->src_count=1; k->src[0]=ccb.sync.handle;
    k->dst_count=1; k->dst_pointer=0x4000; k->dst_list=target.kernel_mem;
    request.dst[0]=ccb.sync.handle;
    memcpy(client_image,request.dst,4);
    assert(!render_prepare(f,86,&request,&plan));
    counter->write_pending=1;
    assert(render_commit(&plan)==-EAGAIN && !counter->read_pending && !ta->control);
    counter->write_pending=0;
    k->context=ctx.context+1;
    assert(client_request(f,86,(const u32 *)k,564,reply,4)==-ENOENT && !live.issued);
    k->context=0;
    assert(!client_request(f,86,(const u32 *)k,564,reply,4) && !reply[0]);
    assert(!k->context); /* Only the private copy is normalized. */
    k->context=ctx.context;
    assert(!event_request(f,69,wait,8,reply,8) && !reply[0]);
    assert(!event_request(f,69,wait,8,reply,8) && reply[0]==9);
    assert(live.issued==1 && ta->control==1 && ta->ta_count==1 && !ta->d3_count);
    assert(ta->ta[0].address==render.address+68 && ta->ta[0].value==1);
    assert(counter->read_pending==1 && counter->write_pending==1);
    assert(dst[0]==0x1000 && dst[1]==1 && dst[2]==1 && dst[5]==ccb.sync.write_complete_address);
    assert(backend_free_device(f,ccb.kernel_mem)==-EBUSY);
    assert(backend_free_device(f,target.kernel_mem)==-EBUSY);
    k->first=0; k->last=1; k->src_count=0; k->dst_count=0;
    k->ta_count=32;
    for(unsigned i=0;i<32;i++)
        k->ta[i]=(struct sgx545_update32){{target.mem.device_address,99},target.kernel_mem};
    assert(client_request(f,86,(const u32 *)k,564,reply,4)==-ENOSPC && live.issued==1);
    k->ta_count=1;
    assert(!client_request(f,86,(const u32 *)k,564,reply,4) && live.issued==2);
    assert(ta->ta_count==2 && ta->d3_count==1 && ta->ta[0].value==99);
    assert(ta->ta[1].address==render.address+68 && ta->d3[0].address==render.address+72);
    assert(!backend_free_device(f,target.kernel_mem));
    memset(&request,0,sizeof(request));
    t->device=f->session.device; t->context=ctx.context;
    t->ccb=ccb.kernel_mem; t->offset=512; t->hw_address=transfer.address;
    t->src_count=1; t->src[0]=ccb.sync.handle;
    t->context=ctx.context+1;
    assert(client_request(f,96,(const u32 *)t,88,reply,4)==-ENOENT && live.issued==2);
    t->context=0;
    assert(!client_request(f,96,(const u32 *)t,88,reply,4) && live.issued==3);
    assert(!t->context);
    assert(copy->src_count==1 && copy->status_count==1 && counter->read_pending==2);
    assert(copy->status[0].address==transfer.address+180 && copy->status[0].value==1);
    fail_cleanup=true;
    assert(backend_unregister_hw(f,109,transfer.handle)==-EBUSY && bm_live==4);
    fail_cleanup=false;
    assert(!backend_unregister_hw(f,109,transfer.handle) && bm_live==3);
    assert(live.cleanup_complete==1);
    memset(&request,0,sizeof(request));
    k->device=f->session.device; k->context=ctx.context; k->data[1]=render.address;
    k->ccb=ccb.kernel_mem; k->first=k->last=1;
    assert(!event_request(f,69,wait,8,reply,8) && !reply[0]);
    u64 before=b->event_sequence;
    fail_completion=true;
    assert(client_request(f,86,(const u32 *)k,564,reply,4)==-ETIMEDOUT && live.job_error);
    assert(b->event_sequence==before);
    assert(!render_available(f) && backend_disconnect(f)==-EBUSY && bm_live==3);
    /* Fixture-only reset so ASan can account for the retained memory. */
    fail_completion=false; live.job_error=0;
    assert(!bridge_release(NULL,&file) && !bm_live && live.cleanup_complete==2);
    assert(!bridge_release(NULL,&second));
    b->stage=NULL; b->init_owner=NULL; b->stats.native_bindings=0;
    stop(&dev);
    empty();
    use_native_bm=rawio=render_enabled=false;
}
static void client_context_lifetime(void)
{
    struct device dev = {0};
    struct file file, second;
    struct gma_sgx_bridge *b;
    struct gma_sgx_file *f, *other;
    struct sgx545_context_out first, again;
    struct sgx545_heap_info_out heaps;
    struct sgx545_alloc_device_out allocation;
    u32 in[6] = {0}, reply[2];

    use_native_bm = true;
    b = start(&dev);
    f = open_(b, &file);
    other = open_(b, &second);
    assert(!backend_connect(f, &f->session.services));
    assert(!backend_connect(other, &other->session.services));
    attach_device(f);
    attach_device(other);
    assert(!new_token(b, &f->session.device));
    assert(!new_token(b, &other->session.device));
    assert(client_request(f, 3, in, 8, &first, 780) == -ENOENT);
    in[1] = f->session.device;
    assert(client_request(f, 3, in, 8, &first, 776) == -EINVAL);
    assert(client_request(f, 3, in, 12, &first, 780) == -EINVAL);
    fail_context = 1;
    assert(!client_request(f, 3, in, 8, &first, 780) && first.error == 18);
    fail_context = 0;
    fail_handle_at = handle_calls + 2;
    assert(!client_request(f, 3, in, 8, &first, 780) && first.error == 17);
    fail_handle_at = 0;
    assert(!contexts && !b->client_contexts && !b->stats.heap_handles);
    assert(client_request(f, 3, in, 8, NULL, 780) == -EFAULT && !contexts);
    assert(!client_request(f, 3, in, 8, &first, 780) && !first.error);
    assert(first.context && first.count == 4 && !first.heaps[2].handle && !first.heaps[4].id);
    assert(f->session.context_refs == 1 && contexts == 1 && b->stats.heap_handles == 3);
    assert(client_request(f, 3, in, 8, NULL, 780) == -EFAULT && f->session.context_refs == 1);
    assert(!client_request(f, 3, in, 8, &again, 780) && !memcmp(&first, &again, 780));
    assert(f->session.context_refs == 2 && contexts == 1);
    assert(client_request(f, 67, in, 4, reply, 8) == -EBUSY);
    assert(backend_init_connect(other) == PVRSRV_ERROR_SRV_CONNECT_FAILED);
    in[2] = first.context;
    assert(!client_request(f, 5, in, 12, &heaps, 776) && heaps.count == 4);
    assert(!memcmp(first.heaps, heaps.heaps, sizeof(heaps.heaps)));
    assert(!client_request(f, 4, in, 12, reply, 4) && f->session.context_refs == 1);
    in[1] = other->session.device;
    assert(!client_request(other, 3, in, 8, &again, 780) && contexts == 2);
    assert(again.context != first.context && again.heaps[0].handle != first.heaps[0].handle);
    client_hw_images(f, other);
    client_sync_lifetime(f, other, first.heaps[0].handle);
    client_submissions(f, other, first.heaps[0].handle);
    assert(client_request(other, 5, in, 12, &heaps, 776) == -ENOENT);
    assert(client_request(other, 4, in, 12, reply, 8) == -ENOENT);
    in[2] = first.heaps[0].handle;
    in[3] = SGX545_DEVICE_FLAGS | SGX545_BUFFER_SINGLE;
    in[4] = 16384;
    in[5] = 4096;
    assert(client_request(other, 6, in, 24, &allocation, 76) == -ENOENT);
    in[1] = f->session.device;
    assert(!client_request(f, 6, in, 24, &allocation, 76) && !allocation.error);
    assert((allocation.mem.flags & SGX545_BUFFER_SINGLE) && !(allocation.mem.flags & SGX545_BUFFER_MULTI));
    in[2] = first.context;
    assert(client_request(f, 4, in, 12, reply, 8) == -EBUSY && bm_live == 1);
    in[2] = allocation.kernel_mem;
    assert(!client_request(f, 7, in, 12, reply, 8) && !bm_live);
    in[2] = first.context;
    fail_heap_release = 1;
    assert(client_request(f, 4, in, 12, reply, 8) == -EIO && contexts == 2);
    assert(client_request(f, 5, in, 12, &heaps, 776) == -EIO);
    assert(client_request(f, 4, in, 12, NULL, 8) == -EFAULT && contexts == 1);
    assert(!f->session.context && !f->session.context_refs);
    assert(!client_request(f, 3, in, 8, &again, 780) && again.context != first.context);
    assert(client_request(f, 4, in, 12, reply, 8) == -ENOENT);
    in[2] = again.heaps[0].handle;
    in[3] &= ~SGX545_DEVICE_NO_SYNC;
    assert(!client_request(f, 6, in, 24, (void *)0x7000, 76) && bm_live == 2);
    u32 registration[] = {0, f->session.device, 0x4000, 68, 64, again.context};
    struct sgx545_hw_context_out handle;
    assert(!client_request(f, 103, registration, 24, &handle, 12) && bm_live == 3);
    assert(!bridge_release(NULL, &file) && !bm_live && contexts == 1);
    stop(&dev);
    assert(!contexts && !b->client_contexts && !b->stats.heap_handles);
    assert(!bridge_release(NULL, &second));
    empty();
    use_native_bm = false;
}
static void initializer_lifetime(void)
{
    struct device dev = {0};
    struct gma_sgx_bridge *b;
    struct file file, second;
    struct gma_sgx_file *f, *other;
    struct sgx545_init_info_out out, again;
    u32 token;
    unsigned i, old_token;
    int calls;

    memset(&native_info, 0, sizeof(native_info));
    native_info.sPDDevPAddr.uiAddr = 0x100000;
    for (i = 0; i < 32; i++) native_info.asHeapInfo[i].ui32HeapID = UINT32_MAX;
    native_info.asHeapInfo[0] = (PVRSRV_HEAP_INFO){1, &fake_heap, {0x4000000}, 0x2000000, 3, 0};
    native_info.asHeapInfo[1] = (PVRSRV_HEAP_INFO){2, NULL, {0x6000000}, 0x1000000, 1, 0};
    native_info.asHeapInfo[2] = (PVRSRV_HEAP_INFO){3, &fake_heap, {0x7000000}, 0x1000000, 3, 0};
    native_info.asHeapInfo[3] = (PVRSRV_HEAP_INFO){4, &fake_heap2, {0x8000000}, 0x1000000, 3, 4096};
    native_info.asHeapInfo[4] = (PVRSRV_HEAP_INFO){0x07000009, NULL, {0xd2000000}, 0, 0x02024200, 0};

    b = start(&dev); f = open_(b, &file); other = open_(b, &second);
    assert(!backend_connect(f, &token) && !backend_connect(other, &token));
    privileged = false;
    assert(backend_init_connect(f) == -EPERM && !b->init_owner);
    privileged = true;
    assert(!backend_init_connect(f) && init_state[PVRSRV_INIT_SERVER_RUNNING]);
    assert(backend_init_connect(other) == PVRSRV_ERROR_SRV_CONNECT_FAILED);
    assert(backend_init_abort(other, 0) == PVRSRV_ERROR_SRV_DISCONNECT_FAILED && b->init_owner == f);
    assert(!backend_init_abort(f, 1) && !b->init_owner && !init_state[PVRSRV_INIT_SERVER_RAN]);
    assert(!backend_init_connect(f));
    assert(backend_init_info(f, &out) == 22); /* no acquired device handle */
    attach_device(f);

    fail_handle_at = handle_calls + 2;
    memset(&out, 0, sizeof(out));
    assert(backend_init_info(f, &out) == 17 && !out.page_directory);
    assert(!f->info_dirty && !f->heap_count && !b->stats.heap_handles && f->handles->count == 2);
    fail_handle_at = 0;
    assert(!backend_init_info(f, &out) && out.page_directory == 0x100000);
    assert(out.heaps[0].handle && out.heaps[0].handle == out.heaps[2].handle);
    assert(out.heaps[3].handle && out.heaps[3].handle != out.heaps[0].handle);
    assert(!out.heaps[1].handle && out.heaps[1].size == 0x1000000);
    assert(out.heaps[3].tile_stride == 4096);
    assert(out.heaps[4].id == 0x07000009 && out.heaps[4].base == 0xd2000000);
    assert(!out.heaps[4].size && !out.heaps[4].handle && out.heaps[4].attributes == 0x02024200);
    for (i = 5; i < 32; i++) {
        assert(out.heaps[i].id == UINT32_MAX && !out.heaps[i].handle && !out.heaps[i].base);
    }
    assert(f->heap_count == 2 && b->stats.heap_handles == 2 && f->handles->count == 4);
    calls = info_calls; old_token = b->next_token;
    assert(!backend_init_info(f, &again) && !memcmp(&out, &again, sizeof(out)));
    assert(info_calls == calls && b->next_token == old_token);
    assert(!backend_release_init_info(f) && !f->heap_count && !b->stats.heap_handles);

    assert(!backend_init_info(f, &out));
    fail_heap_release = 1;
    assert(backend_release_init_info(f) == 23 && f->info_dirty && f->heap_count == 1);
    assert(backend_init_info(f, &out) == -EIO);
    assert(!backend_release_init_info(f) && !f->info_dirty && !b->stats.heap_handles);
    fail_handle_at = handle_calls + 2; fail_heap_release = 1;
    assert(backend_init_info(f, &out) == -EIO && f->info_dirty && f->heap_count == 1);
    fail_handle_at = 0;
    assert(!backend_release_init_info(f));
    assert(!backend_init_info(f, &out));
    assert(!backend_init_abort(f, 0));
    assert(!b->stats.init_running && b->stats.init_ran && !init_state[PVRSRV_INIT_SERVER_SUCCESSFUL]);
    assert(backend_init_info(f, &out) == -EACCES);
    assert(backend_init_connect(other) == PVRSRV_ERROR_SRV_CONNECT_FAILED);
    assert(!bridge_release(NULL, &file) && !b->stats.heap_handles);
    assert(!bridge_release(NULL, &second));
    stop(&dev); empty();

    /* An owner that closes without an explicit abort cannot strand RUNNING. */
    b = start(&dev); f = open_(b, &file);
    assert(!backend_connect(f, &token)); attach_device(f);
    assert(!backend_init_connect(f) && !backend_init_info(f, &out));
    assert(!bridge_release(NULL, &file));
    assert(!b->stats.init_running && b->stats.init_ran && !b->stats.heap_handles);
    stop(&dev); empty();

    b = start(&dev); f = open_(b, &file);
    assert(!backend_connect(f, &token)); attach_device(f);
    assert(!backend_init_connect(f) && !backend_init_info(f, &out));
    stop(&dev);
    assert(!b->stats.heap_handles && !b->stats.init_running && !f->handles);
    ddk_alive = 0;
    assert(!bridge_release(NULL, &file));
    ddk_alive = 1; empty();
}
static void mmu_bridge_validation(void)
{
    struct device dev = {0};
    struct gma_sgx_bridge *b = start(&dev);
    struct file file;
    struct gma_sgx_file *f = open_(b, &file);
    struct sgx545_mmu_check check = {.services = 1, .device = 2, .heap = 100, .buffer = 999};
    BM_HEAP heap = {.pMMUHeap = &fake_device};
    u32 token;

    assert(!backend_connect(f, &token));
    f->session.services = 1; f->session.device = 2;
    assert(bridge_mmu_check(f, &check) == -EACCES);
    assert(!backend_init_connect(f));
    f->info_ready = true; f->init_info.page_directory=0x100000; mmu_buffer_owner = f;
    f->init_info.heaps[0].handle = 100;
        f->init_info.heaps[0].attributes = SGX545_HEAP_FLAGS;
    assert(!PVRSRVAllocHandle(f->handles, &f->heap_handles[0], &heap,
        PVRSRV_HANDLE_TYPE_DEV_MEM_HEAP, PVRSRV_HANDLE_ALLOC_FLAG_SHARED));
    check.services++;
    assert(bridge_mmu_check(f, &check) == -ENOENT);
    check.services--; check.device++;
    assert(bridge_mmu_check(f, &check) == -ENOENT);
    check.device--; check.heap++;
    assert(bridge_mmu_check(f, &check) == -ENOENT);
    check.heap--; check.flags = 2;
    assert(bridge_mmu_check(f, &check) == -EINVAL);
    check.flags = 0; check.buffer++;
    assert(bridge_mmu_check(f, &check) == -ENOENT);
    check.buffer--; mmu_page_count = 3;
    assert(bridge_mmu_check(f, &check) == -EINVAL);
    mmu_page_count = 4; mmu_pages[0].physical = 1ULL << 32;
    assert(bridge_mmu_check(f, &check) == -EOVERFLOW);
    mmu_pages[0].physical = 0x1000;
    assert(!mmu_calls);
    assert(!bridge_mmu_check(f, &check) && check.checked_pages == 4 && mmu_calls == 1);
    assert(!bridge_release(NULL, &file)); stop(&dev); empty();
}

static void device_allocation_lifetime(void)
{
    struct device dev = {0};
    struct gma_sgx_bridge *b;
    struct file file, second;
    struct gma_sgx_file *f, *other;
    struct sgx545_alloc_device_out a, c;
    struct sgx545_device_check check = {.services = 1, .device = 2};
    BM_HEAP heap = {.pMMUHeap = &fake_device};
    u32 token, first;
    unsigned mode;
    for (mode = 0; mode < 4; mode++) {
        b = start(&dev); f = open_(b, &file); other = open_(b, &second);
        assert(!backend_connect(f, &token) && !backend_connect(other, &token));
        f->session.services = 1; f->session.device = 2;
        assert(backend_alloc_device(f, 100, SGX545_DEVICE_FLAGS, 16384, 4096, &a) == -EACCES);
        assert(!backend_init_connect(f)); f->info_ready = true; f->init_info.page_directory=0x100000;
        f->init_info.heaps[0].handle = 100;
        f->init_info.heaps[0].attributes = SGX545_HEAP_FLAGS;
        assert(!PVRSRVAllocHandle(f->handles, &f->heap_handles[0], &heap,
            PVRSRV_HANDLE_TYPE_DEV_MEM_HEAP, PVRSRV_HANDLE_ALLOC_FLAG_SHARED));
        assert(backend_alloc_device(f, 101, SGX545_DEVICE_FLAGS, 16384, 4096, &a) == -ENOENT);
        f->init_info.heaps[0].attributes = (SGX545_HEAP_FLAGS & ~SGX545_BUFFER_WC) | 0x1000;
        assert(backend_alloc_device(f, 100, SGX545_INTEL_INIT_FLAGS, 16384, 4096, &a) == -EOPNOTSUPP);
        f->init_info.heaps[0].attributes = SGX545_HEAP_FLAGS;
        fail_bind = 1;
        assert(backend_alloc_device(f, 100, SGX545_DEVICE_FLAGS, 16384, 4096, &a) == -ENOMEM);
        assert(!b->stats.device_allocations && !b->stats.device_pages);
        fail_alloc = 1;
        assert(backend_alloc_device(f, 100, SGX545_DEVICE_FLAGS, 16384, 4096, &a) == -ENOMEM);
        assert(!backend_alloc_device(f, 100, SGX545_DEVICE_FLAGS, 16384, 4096, &a)); first = a.kernel_mem;
        assert(a.mem.device_address == 0xf4000000 && b->stats.device_pages == 4);
        assert(!backend_alloc_device(f, 100, SGX545_INTEL_INIT_FLAGS | SGX545_BUFFER_MULTI, 16384, 4096, &c));
        assert(c.mem.flags == (SGX545_INTEL_INIT_FLAGS | SGX545_HEAP_FLAGS));
        assert(f->device_allocations->binding.memory_flags == (SGX545_INTEL_INIT_FLAGS & SGX545_DEVICE_MMU_FLAGS));
        assert(b->stats.device_allocations == 2 && b->stats.device_pages == 8 && live_bindings == 2);
        check.buffer = first;
        assert(!bridge_device_check(f, &check) && check.pages == 4 && check.address == a.mem.device_address);
        check.device++;
        assert(bridge_device_check(f, &check) == -ENOENT); check.device--;
        assert(backend_free_device(other, first) == -ENOENT);
        assert(backend_free_device(other, c.kernel_mem) == -ENOENT); /* explicit MULTI never grants ownership */
        assert(backend_free_shared(f, first) == -EINVAL);
        if (!mode) {
            assert(!backend_free_device(f, first) && b->stats.device_allocations == 1);
            assert(backend_free_device(f, first) == -ENOENT);
            check.buffer = c.kernel_mem;
            assert(!bridge_device_check(f, &check));
            assert(!backend_disconnect(f) && !live_bindings);
        } else if (mode == 1) {
            fail_unbind = 1;
            assert(backend_free_device(f, first) == -EIO);
            assert(b->stats.device_allocations == 2 && b->stats.device_pages == 8 && live_bindings == 2);
            assert(f->info_dirty && b->stats.device_errors == 1);
            assert(backend_alloc_device(f, 100, SGX545_DEVICE_FLAGS, 16384, 4096, &a) == -EIO);
        } else if (mode == 2) {
            stop(&dev); ddk_alive = 0;
            assert(!f->handles && !live_bindings && !b->stats.device_allocations);
        } else {
            assert(!backend_init_abort(f, 0));
            assert(!backend_free_device(f, first)); /* free after abort */
        }
        assert(!bridge_release(NULL, &file) && !live_bindings);
        assert(!bridge_release(NULL, &second));
        ddk_alive = 1;
        if (dev.action) stop(&dev);
        empty();
    }
}

static int publish_stage(void *context, const struct sgx545_init_stage *message)
{ assert(message->stage && message->buffers == 9 && message->pages == 36); return context ? -EFAULT : 0; }
static int publish_runtime(void *context, const struct sgx545_native_runtime *message)
{ assert((message->state.buffers == 9 || message->state.buffers == 15) && message->state.pages == message->state.buffers * 4); return context ? -EFAULT : 0; }
static void initializer_stage_lifetime(void)
{
    unsigned mode, i;
    for (mode = 0; mode < 10; mode++) {
        struct device dev = {0};
        struct gma_sgx_bridge *b = start(&dev);
        struct file first, second;
        struct gma_sgx_file *f = open_(b, &first), *controller = open_(b, &second);
        struct sgx545_init2_in32 wire = {.device = 2};
        struct sgx545_init_stage message = {.services = 1, .device = 2, .request_bytes = sizeof(wire)};
        struct sgx545_init_control control = {0};
        struct sgx545_alloc_device_out allocation;
        struct sgx545_init_requirements caps = {.services = 1, .device = 2};
        BM_HEAP heap = {.pMMUHeap = &fake_device};
        u32 token, tokens[9];
        struct gma_sgx_stage *candidate = NULL;
        struct pid foreign = {0};
        assert(!backend_connect(f, &token));
        assert(!backend_connect(controller, &token)); controller->session.services = token;
        f->session.services = 1; f->session.device = 2;
        assert(stage_requirements(f, &caps) == -EACCES);
        assert(!backend_init_connect(f)); f->info_ready = true; f->init_info.page_directory=0x100000; f->session.initializer = 1;
        assert(!stage_requirements(f, &caps));
        f->init_info.heaps[0].handle = 100;
        f->init_info.heaps[0].attributes = SGX545_HEAP_FLAGS;
        assert(!PVRSRVAllocHandle(f->handles, &f->heap_handles[0], &heap,
            PVRSRV_HANDLE_TYPE_DEV_MEM_HEAP, PVRSRV_HANDLE_ALLOC_FLAG_SHARED));
        for (i = 0; i < 9; i++) {
            u32 flags = i & 1 ? SGX545_INTEL_INIT_FLAGS : SGX545_DEVICE_FLAGS;
            flags = (flags & ~SGX545_DEVICE_ACCESS) | (i % 3 + 1);
            assert(!backend_alloc_device(f, 100, flags, 16384, 4096, &allocation));
            tokens[i] = allocation.kernel_mem;
        }
        wire.info.ccb = tokens[0]; wire.info.ccb_control = tokens[1]; wire.info.event_kicker = tokens[2];
        wire.info.host_control = tokens[3]; wire.info.ta3d_control = tokens[4]; wire.info.misc = tokens[5];
        wire.info.hwperf = tokens[6]; wire.info.ta_signature = tokens[7]; wire.info.signature_3d = tokens[8];
        wire.info.ccb ^= 0x40000000;
        assert(stage_prepare(f, &wire, &message, &candidate) == -ENOENT && !candidate);
        wire.info.ccb ^= 0x40000000;
        {
            struct sgx545_init_stage check = message;
            u32 before = b->next_token;
            assert(!stage_validate(f, &wire, &check));
            assert(!check.stage && check.buffers == 9 && check.pages == 36);
            assert(b->next_token == before && !b->stage && !b->stats.stages);
            assert(b->init_owner == f && f->session.initializer && !b->stats.init_ran);
            assert(b->stats.device_allocations == 9 && live_bindings == 9);
            assert(stage_validate(controller, &wire, &message) == -ENOENT);
            check = message; check.flags = 1;
            assert(stage_validate(f, &wire, &check) == -EINVAL);
            assert(*device_slot(f, tokens[0])); /* ownership stays with the creator */
            b->next_token = U32_MAX; check = message;
            assert(!stage_validate(f, &wire, &check) && b->next_token == U32_MAX);
            b->next_token = before;
        }
        fail_alloc = 1;
        assert(stage_prepare(f, &wire, &message, &candidate) == -ENOMEM && !candidate);
        fail_transfer = 1;
        assert(stage_publish(f, &wire, &message, publish_stage, NULL) == -EIO && !b->stage);
        assert(stage_publish(f, &wire, &message, publish_stage, &dev) == -EFAULT);
        assert(!b->stage && !b->stats.stages && b->stats.device_allocations == 9);
        assert(b->init_owner == f && f->session.initializer && !b->stats.init_ran);
        message.stage = message.buffers = message.pages = 0;
        assert(!stage_publish(f, &wire, &message, publish_stage, NULL));
        assert(b->stage && b->stats.stages == 1 && !f->device_allocations);
        assert(b->stage->memory[1].flags == ((SGX545_INTEL_INIT_FLAGS & ~SGX545_DEVICE_ACCESS) |
            SGX545_DEVICE_WRITE | SGX545_HEAP_FLAGS));
        assert(!b->init_owner && !f->session.initializer && b->stats.init_ran);
        assert(stage_prepare(f, &wire, &message, &candidate) == -EBUSY);
        assert(backend_free_device(f, tokens[0]) == -ENOENT);
        control.services = controller->session.services; control.stage = message.stage;
        controller->owner = &foreign;
        assert(stage_control(controller, &control) == -EPERM); controller->owner = &current_pid;
        assert(!stage_control(controller, &control) && control.buffers == 9 && control.pages == 36);
        attach_device(controller); controller->session.device = 1000;
        {
            struct sgx545_native_cycle native = {.services = controller->session.services, .stage = message.stage, .device = 1000};
            struct mock_buffer *backing = b->stage->allocations->pin;
            unsigned before_calls = native_calls;
            backing->content.mapped_vmas = 1;
            assert(stage_native_cycle(controller, &native) == -EBUSY && native_calls == before_calls);
            backing->content.mapped_vmas = 0; backing->content.hash ^= 1;
            assert(stage_native_cycle(controller, &native) == -EUCLEAN && native_calls == before_calls);
            backing->content.hash ^= 1;
            fail_native = -ENOMEM;
            assert(stage_native_cycle(controller, &native) == -ENOMEM && !b->stage->dirty);
            fail_native = 0;
            assert(!stage_native_cycle(controller, &native) && native.bound && native.restored && native.buffers == 9 && native.pages == 36);
        }
        {
            struct sgx545_init_content content = {.services = controller->session.services, .stage = message.stage};
            struct mock_buffer *backing = b->stage->allocations->pin;
            u32 index;
            assert(!stage_content(controller, &content) && !content.flags && content.token == tokens[0]);
            content = (struct sgx545_init_content){.services = controller->session.services, .stage = message.stage};
            controller->owner = &foreign;
            assert(stage_content(controller, &content) == -EPERM); controller->owner = &current_pid;
            content.index = 9;
            assert(stage_content(controller, &content) == -EINVAL);
            for (index = 0; index < 9 && tokens[index] != backing->token; index++) {}
            assert(index < 9);
            content.index = index; backing->content.hash ^= 1;
            assert(!stage_content(controller, &content) && content.flags == SGX545_CONTENT_CHANGED);
            assert(content.baseline_hash != content.current_hash && !b->stage->dirty);
            backing->content.hash ^= 1;
            content = (struct sgx545_init_content){.services = controller->session.services, .stage = message.stage, .index = index};
            assert(!stage_content(controller, &content) && !content.flags);
            content = (struct sgx545_init_content){.services = controller->session.services, .stage = message.stage, .index = index};
            backing->content.padding_nonzero = 1;
            assert(!stage_content(controller, &content) && content.flags == SGX545_CONTENT_CHANGED &&
                content.baseline_hash == content.current_hash); /* padding is measured separately */
            backing->content.padding_nonzero = 0;
        }
        assert(!bridge_release(NULL, &first) && live_bindings == 9);
        assert(!stage_control(controller, &control)); /* creator and native handles gone */
        if (mode >= 5) {
            struct sgx545_native_runtime runtime = {.state = {.services = controller->session.services,
                .stage = message.stage, .device = controller->session.device}};
            struct sgx545_native_runtime clean = runtime;
            unsigned before_stops = native_stops;
            struct file third;
            struct gma_sgx_file *sibling = open_(b, &third);
            u32 sibling_token;
            struct vm_area_struct blocked_vma = {0};
            assert(!backend_connect(sibling, &sibling_token)); sibling->session.services = sibling_token;
            attach_device(sibling); sibling->session.device = 2000;
            assert(stage_runtime(controller, &runtime, publish_runtime, &dev) == -EFAULT);
            assert(!native_live && !b->stats.native_bindings && b->stage && live_bindings == 9);
            runtime = clean;
            assert(!stage_runtime(controller, &runtime, publish_runtime, NULL) && native_live && b->stats.native_bindings == 1);
            assert(bridge_mmap(&second, &blocked_vma) == -EBUSY);
            runtime = clean; runtime.operation = SGX545_NATIVE_QUERY;
            runtime.state.services = sibling->session.services; runtime.state.device = sibling->session.device;
            assert(stage_runtime(sibling, &runtime, publish_runtime, NULL) == -EPERM);
            assert(!bridge_release(NULL, &third) && native_live && b->stats.native_bindings == 1);
            {
                struct sgx545_bm_check check = {.services = controller->session.services, .stage = message.stage};
                struct sgx545_bm_check prefix = check;
                struct gma_sgx_device_allocation *a = b->stage->allocations;
                check.services++; assert(stage_bm_check(controller, &check) == -ENOENT);
                check = prefix; check.index = 9; assert(stage_bm_check(controller, &check) == -EINVAL);
                check = prefix; check.token = 1; assert(stage_bm_check(controller, &check) == -EINVAL);
                check = prefix; controller->owner = &foreign;
                assert(stage_bm_check(controller, &check) == -EPERM); controller->owner = &current_pid;
                for (i = 0; i < 9; i++) {
                    check = prefix; check.index = i;
                    assert(!stage_bm_check(controller, &check) && check.passes == 2 && check.pages == 4);
                    assert(check.token == tokens[i] && check.original_address != check.alias_address);
                }
                assert(b->stats.bm_checks == 9);
                if (use_native_bm) {
                    struct sgx545_bm_info info = {.services = controller->session.services, .stage = message.stage};
                    assert(b->stats.bm_allocations == 9 && b->stats.bm_pages == 36);
                    assert(!stage_bm_info(controller, &info) && info.owned && info.registered && info.attached);
                    assert(info.token == tokens[0] && info.alignment == 4096 && info.pages == 4);
                }
                check = prefix; fail_bm = -ENOMEM;
                assert(stage_bm_check(controller, &check) == -ENOMEM && !b->stage->dirty && native_live);
                assert(b->stats.bm_errors == 1);
                if (mode == 9) {
                    while (a->token != tokens[0]) a = a->next;
                    check = prefix; fail_bm = -EUCLEAN;
                    assert(stage_bm_check(controller, &check) == -EUCLEAN && b->stage->dirty && a->binding.failed);
                    assert(b->stats.bm_errors == 2 && live_bindings == 9 && native_live);
                    /* Test-only recovery: production quarantines the pinned RAM. */
                    a->binding.failed = 0; b->stage->dirty = false;
                }
            }
            runtime = clean;
            assert(stage_runtime(controller, &runtime, publish_runtime, NULL) == -EBUSY);
            runtime.operation = SGX545_NATIVE_QUERY;
            assert(!stage_runtime(controller, &runtime, publish_runtime, NULL) && runtime.state.bound && !runtime.state.restored);
            runtime = clean; runtime.operation = SGX545_NATIVE_QUERY;
            controller->owner = &foreign;
            assert(stage_runtime(controller, &runtime, publish_runtime, NULL) == -EPERM); controller->owner = &current_pid;
            if (mode == 5) {
                runtime = clean; runtime.operation = SGX545_NATIVE_UNBIND;
                assert(stage_runtime(controller, &runtime, publish_runtime, &dev) == -EFAULT);
                assert(runtime.state.restored && !runtime.state.bound && !native_live && live_bindings == 9);
                runtime = clean; runtime.operation = SGX545_NATIVE_QUERY;
                assert(stage_runtime(controller, &runtime, publish_runtime, NULL) == -ENOENT);
                control.operation = SGX545_STAGE_ABORT; assert(!stage_control(controller, &control));
                assert(!bridge_release(NULL, &second)); stop(&dev);
            } else if (mode == 6) {
                assert(!bridge_release(NULL, &second) && !b->stage && !native_live && !live_bindings);
                stop(&dev);
            } else if (mode == 7) {
                stop(&dev); ddk_alive = 0;
                assert(!b->stage && !native_live && !live_bindings);
                assert(!bridge_release(NULL, &second)); ddk_alive = 1;
            } else {
                control.operation = SGX545_STAGE_ABORT;
                if (mode == 8) fail_unbind = 1; else fail_native_end = 1;
                assert(stage_control(controller, &control) == (mode == 8 ? -EIO : -EUCLEAN));
                assert(b->stats.native_errors == (mode == 9));
                assert(!native_live && !b->stats.native_bindings && b->stage && live_bindings == 9);
                assert(!stage_control(controller, &control));
                assert(!native_live && !live_bindings && !b->stage);
                assert(!bridge_release(NULL, &second)); stop(&dev);
            }
            assert(native_stops == before_stops + 2);
            empty(); continue;
        }
        if (mode == 0 || mode == 1) {
            control.operation = SGX545_STAGE_ABORT;
            if (mode == 1) {
                fail_unbind = 1;
                assert(stage_control(controller, &control) == -EIO && live_bindings == 9);
                assert(b->stats.stages == 1 && b->stats.stage_errors == 1 && b->stage->dirty);
                control.operation = SGX545_STAGE_QUERY;
                assert(stage_control(controller, &control) == -EIO);
                control.operation = SGX545_STAGE_ABORT;
            }
            assert(!stage_control(controller, &control) && !live_bindings && !b->stage);
            assert(stage_control(controller, &control) == -ENOENT);
            assert(!bridge_release(NULL, &second)); stop(&dev);
        } else if (mode == 2) {
            assert(!bridge_release(NULL, &second));
            assert(b->stage && b->stats.files == 0 && live_bindings == 9);
            stop(&dev); assert(!live_bindings);
        } else if (mode == 4) {
            struct gma_sgx_buffers *pool = b->buffers;
            assert(!bridge_release(NULL, &second)); fail_unbind = 1;
            stop(&dev); ddk_alive = 0;
            assert(!b->online && b->stage && b->stage->dirty && b->ref.refs == 1);
            assert(live_bindings == 9 && current_pid.refs == 1);
            /* Test-only recovery of intentionally quarantined CPU metadata.
             * Production never retries native cleanup after DDK teardown. */
            ddk_alive = 1; kref_get(&b->ref);
            assert(!stage_abort(b) && !live_bindings);
            gma_sgx_buffers_stop(pool); kref_put(&b->ref, bridge_free);
        } else {
            stop(&dev); ddk_alive = 0;
            assert(!b->stage && !live_bindings);
            assert(!bridge_release(NULL, &second)); ddk_alive = 1;
        }
        empty();
    }
}

static int publish_owner(void *context, const struct sgx545_boot_owner *message)
{
    assert(message->operation == SGX545_OWNER_RELEASE ? !message->held : message->held == 1);
    return context ? -EFAULT : 0;
}
static int publish_live(void *context, const struct sgx545_live_boot *message)
{ assert(message->sealed==1 && message->error==(firmware_info_enabled ? 0 : ETIMEDOUT));return context ? -EFAULT : 0; }
static int publish_fifteen(void *context, const struct sgx545_init_stage *message)
{ (void)context; assert(message->buffers == 15 && message->pages == 60); return 0; }
static void boot_owner_lifetime(void)
{
    unsigned mode, i;
    for (mode = 0; mode < 9; mode++) {
        firmware_info_enabled=mode>=7;firmware_query_calls=0;
        struct device dev = {0}; struct file file;
        struct gma_sgx_bridge *b = start(&dev);
        struct gma_sgx_file *f = open_(b, &file);
        struct sgx545_init2_in32 wire = {.device=2};
        struct sgx545_init_stage stage = {.services=1,.device=2,.request_bytes=sizeof(wire)};
        struct sgx545_alloc_device_out allocation;
        struct sgx545_native_runtime runtime = {.state={.services=1,.device=2}};
        struct sgx545_boot_owner message = {.services=1,.device=2}, clean;
        BM_HEAP heap = {.pMMUHeap=&fake_device}; u32 token, tokens[15];
        assert(!backend_connect(f, &token)); f->session.services=1; f->session.device=2; attach_device(f);
        assert(!backend_init_connect(f)); f->info_ready = true; f->init_info.page_directory=0x100000; f->session.initializer=1;
        f->init_info.heaps[0].handle=100; f->init_info.heaps[0].attributes=SGX545_HEAP_FLAGS;
        assert(!PVRSRVAllocHandle(f->handles, &f->heap_handles[0], &heap,
            PVRSRV_HANDLE_TYPE_DEV_MEM_HEAP, PVRSRV_HANDLE_ALLOC_FLAG_SHARED));
        for (i=0;i<15;i++) {
            assert(!backend_alloc_device(f,100,SGX545_INTEL_INIT_FLAGS,16384,4096,&allocation)); tokens[i]=allocation.kernel_mem;
        }
        wire.info.ccb=tokens[0];wire.info.ccb_control=tokens[1];wire.info.event_kicker=tokens[2];
        wire.info.host_control=tokens[3];wire.info.ta3d_control=tokens[4];wire.info.misc=tokens[5];
        wire.info.hwperf=tokens[6];wire.info.ta_signature=tokens[7];wire.info.signature_3d=tokens[8];
        for(i=9;i<15;i++)wire.info.mem_handles[i-9]=tokens[i];
        assert(!stage_publish(f,&wire,&stage,publish_fifteen,NULL));
        runtime.state.stage=message.stage=stage.stage; clean=message;
        assert(!stage_runtime(f,&runtime,publish_runtime,NULL));
        fail_lease_acquire=1;
        assert(stage_boot_owner(f,&message,publish_owner,NULL)==-EIO && !lease_identity && !b->stage->boot_plan);
        fail_lease_acquire=0; message=clean;
        assert(stage_boot_owner(f,&message,publish_owner,&dev)==-EFAULT && !lease_identity && !b->stats.boot_owners);
        message=clean; assert(!stage_boot_owner(f,&message,publish_owner,NULL));
        assert(lease_identity==b->stage && b->stats.boot_owners==1 && b->stats.parent_leases==1);
        assert(message.parent_abi==3 && message.buffers==15 && message.pages==60 && message.verified);
        message=clean; message.operation=SGX545_OWNER_QUERY;
        assert(stage_boot_owner(f,&message,publish_owner,&dev)==-EFAULT && lease_identity && native_live);
        message=clean; message.operation=SGX545_OWNER_QUERY;
        assert(!stage_boot_owner(f,&message,publish_owner,NULL));
        message=clean; assert(stage_boot_owner(f,&message,publish_owner,NULL)==-EALREADY);
        runtime=(struct sgx545_native_runtime){.state={.services=1,.device=2,.stage=stage.stage},.operation=SGX545_NATIVE_UNBIND};
        assert(stage_runtime(f,&runtime,publish_runtime,NULL)==-EBUSY && native_live);
        if(mode>=5) {
            struct sgx545_live_boot live={.services=1,.device=2,.stage=stage.stage}, query;
            message=clean;message.operation=SGX545_OWNER_RELEASE;
            assert(!stage_boot_owner(f,&message,publish_owner,NULL));
            assert(stage_live(f,&live,publish_live,NULL)==-EOPNOTSUPP && !b->stage->live);
            firmware_enabled=true;
            assert(stage_live(f,&live,publish_live,(mode==6 || mode==8) ? &dev : NULL)==((mode==6 || mode==8) ? -EFAULT : 0));
            assert(lease_identity && native_live && b->stage->live->sealed);
            assert(b->stats.live_phase == GMA_SGX_BOOT_RESET);
            assert(firmware_query_calls==(mode>=7) && b->stats.info.complete==(mode>=7));
            query=(struct sgx545_live_boot){.services=1,.device=2,.stage=stage.stage,.operation=SGX545_LIVE_QUERY};
            assert(!stage_live(f,&query,publish_live,NULL));
            assert(b->stats.live_phase == GMA_SGX_BOOT_RESET);
            assert(firmware_query_calls==(mode>=7) && b->stats.info.complete==(mode>=7));
            query=(struct sgx545_live_boot){.services=1,.device=2,.stage=stage.stage};
            assert(stage_live(f,&query,publish_live,NULL)==-EALREADY);
            assert(stage_abort(b)==-EBUSY && !b->stats.stage_errors && !b->stats.owner_errors);
            assert(!bridge_release(NULL,&file) && native_live && lease_identity);
            stop(&dev);
            assert(!b->online && native_live && live_bindings==15 && !b->stage->live->attached);
            /* Test-only teardown of mocked hardware. A production sealed
             * owner has no unseal path and remains retained until reboot. */
            b->stage->live->sealed=b->stage->live->boot.owned=0;
            bridge_stop(b);firmware_enabled=firmware_info_enabled=false;empty();continue;
        }
        if(mode==0) {
            message=clean;message.operation=SGX545_OWNER_RELEASE;
            assert(stage_boot_owner(f,&message,publish_owner,&dev)==-EFAULT && !lease_identity && native_live);
            message=clean; assert(!stage_boot_owner(f,&message,publish_owner,NULL));
            message=clean;message.operation=SGX545_OWNER_RELEASE;
            assert(!stage_boot_owner(f,&message,publish_owner,NULL) && !lease_identity && native_live);
        } else if(mode==1) {
            fail_lease_release=1;
            assert(stage_abort(b)==-EIO && native_live && live_bindings==15 && b->stage->parent_leased);
            assert(b->stats.owner_errors==1); fail_lease_release=0;
        } else if(mode==2) {
            stop(&dev); assert(!native_live && !lease_identity && !b->stage);
        } else if(mode==4) {
            fail_lease_release=1; stop(&dev);
            assert(!b->online && lease_identity && native_live && live_bindings==15);
            assert(!bridge_release(NULL,&file));
            assert(lease_identity && native_live && live_bindings==15);
            /* Test-only recovery while the mocked common DDK is still live.
             * Real failed removal retains its owner/context until reboot. */
            fail_lease_release=0; bridge_stop(b); empty(); continue;
        }
        /* Explicit owner retirement, failed-retirement recovery, forced
         * detach and last-close all retire parent before native/PTE backing. */
        assert(!bridge_release(NULL,&file));
        assert(!lease_identity && !native_live && !live_bindings);
        if(dev.action)stop(&dev);
        empty();
    }
}

int main(void)
{
    struct device dev = {0};
    struct gma_sgx_bridge *b, *result = NULL;
    struct file file, second;
    struct gma_sgx_file *f;
    u32 token;

    fail_alloc = 1;
    assert(gma3600_sgx_bridge_register(&dev, &result) == -ENOMEM && !result);
    empty();
    fail_devm = 1;
    assert(gma3600_sgx_bridge_register(&dev, &result) == -ENOMEM && !result);
    fail_devm = 0; empty();
    fail_misc = 1;
    assert(gma3600_sgx_bridge_register(&dev, &result) == -ENOMEM && !result);
    stop(&dev); fail_misc = 0; empty();

    b = start(&dev);
    fail_alloc = 1; file.private_data = &b->misc;
    assert(bridge_open(NULL, &file) == -ENOMEM && b->stats.files == 0);
    f = open_(b, &file);
    assert(!backend_connect(f, &token) && token == 1 && b->stats.connections == 1);
    assert(backend_connect(f, &token) == -EIO);
    assert(!bridge_release(NULL, &file) && !b->stats.files && !b->stats.connections);
    stop(&dev); empty();

    /* Auxiliary detach drains live files; late close uses no dead DDK state. */
    b = start(&dev); f = open_(b, &file);
    assert(!backend_connect(f, &token));
    open_(b, &second);
    stop(&dev); ddk_alive = 0;
    assert(!b->online && b->stats.files == 2 && !b->stats.connections && !f->handles);
    assert(!bridge_release(NULL, &file));
    assert(!bridge_release(NULL, &second));
    empty(); ddk_alive = 1;

    /* Failed close stays owned; stop retries before destroying services. */
    b = start(&dev); f = open_(b, &file);
    assert(!backend_connect(f, &token));
    fail_free = 1;
    assert(!bridge_release(NULL, &file));
    assert(!b->stats.files && b->stats.connections == 1 && b->stats.errors == 1);
    stop(&dev); empty();

    /* Failed partial connect cleanup must not lose the native handle base. */
    b = start(&dev); f = open_(b, &file);
    fail_handle = 1; fail_free = 1;
    assert(backend_connect(f, &token) == 17 && f->handles && !b->stats.connections);
    fail_handle = 0;
    assert(!bridge_release(NULL, &file) && !b->stats.connections);
    stop(&dev); empty();

    /* A detach cleanup error retains CPU metadata; late close cannot retry DDK. */
    b = start(&dev); f = open_(b, &file);
    assert(!backend_connect(f, &token));
    fail_free = 1;
    stop(&dev); ddk_alive = 0;
    assert(!b->online && f->handles && b->stats.connections == 1 && b->stats.errors == 1);
    assert(!bridge_release(NULL, &file) && !b->stats.files && f->handles && f->closed);
    assert(allocations == 3 && current_pid.refs == 1);
    /* Test-only reclamation of intentionally retained metadata. */
    ddk_alive = 1;
    assert(!PVRSRVFreeHandleBase(f->handles)); /* pool already stopped */
    f->handles = NULL; b->stats.connections--;
    bridge_file_free(f); kref_put(&b->ref, bridge_free);
    empty();

    b = start(&dev); b->next_token = U32_MAX;
    f = open_(b, &file);
    assert(backend_connect(f, &token) == -ENOSPC && !f->handles);
    assert(!bridge_release(NULL, &file));
    stop(&dev); empty();
    assert(freed_bases == 5);
    {
        struct vm_area_struct vma = {0};
        b = start(&dev); f = open_(b, &file);
        mutex_lock(&b->lock);
        assert(bridge_mmap(&file, &vma) == -EAGAIN); /* mmap_lock must not wait for an ioctl's copy fault */
        mutex_unlock(&b->lock);
        assert(!bridge_mmap(&file, &vma));
        stop(&dev);
        assert(bridge_mmap(&file, &vma) == -ENODEV);
        assert(!bridge_release(NULL, &file)); empty();
    }
    initializer_lifetime();
    client_context_lifetime();
    client_live_submission();
    mmu_bridge_validation();
    device_allocation_lifetime();
    initializer_stage_lifetime();
    use_native_bm = true;
    device_allocation_lifetime();
    initializer_stage_lifetime();
    boot_owner_lifetime();
    use_native_bm = false;
    puts("SGX bridge lifetime tests passed: ownership, heap translation/rollback, device allocation/pin ordering, failed unmap retention, close and detach");
    return 0;
}
