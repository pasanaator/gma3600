// SPDX-License-Identifier: GPL-2.0-only
/* Simulate the open driver's PRIME import and plane lifecycle. */
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define PAGE_SHIFT 12
#define PAGE_SIZE (1u << PAGE_SHIFT)
#define PAGE_ALIGNED(n) (!((n) & (PAGE_SIZE - 1)))
#define U32_MAX UINT32_MAX
#define GFP_KERNEL 0
#define ERR_PTR(n) ((void *)(intptr_t)(n))
#define WARN_ON_ONCE(cond) (!!(cond))
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))
#define kzalloc(bytes, flags) calloc(1, bytes)
#define kvmalloc_array(count, bytes, flags) calloc(count, bytes)
#define kfree free
#define kvfree free

typedef uint64_t dma_addr_t;
struct scatterlist { dma_addr_t dma; unsigned int length; bool bus, bounce; };
struct sg_table { struct scatterlist *sgl; unsigned int nents; };
#define sg_dma_is_bus_address(entry) ((entry)->bus)
#define sg_dma_is_swiotlb(entry) ((entry)->bounce)
#define sg_dma_address(entry) ((entry)->dma)
#define sg_dma_len(entry) ((entry)->length)
#define for_each_sgtable_dma_sg(table, sg, i) \
    for ((i) = 0, (sg) = (table)->sgl; (i) < (table)->nents; (i)++, (sg)++)

struct mutex { bool locked; };
static void mutex_init(struct mutex *lock) { lock->locked = false; }
static void mutex_lock(struct mutex *lock) { assert(!lock->locked); lock->locked = true; }
static void mutex_unlock(struct mutex *lock) { assert(lock->locked); lock->locked = false; }

struct device { struct device *parent; bool iommu, ops, dma_range_map; };
#define get_dma_ops(d) ((d)->ops)
#define device_iommu_mapped(d) ((d)->iommu)
struct drm_driver { const char *name; };
struct drm_device { struct device *dev; struct drm_driver *driver; };
struct gma3600_device { struct drm_device drm; size_t aperture_size; };
#define to_gma3600(dev) container_of(dev, struct gma3600_device, drm)
struct drm_gem_object;
struct drm_gem_object_funcs { void (*free)(struct drm_gem_object *); };
struct drm_gem_object {
    struct drm_device *dev;
    size_t size;
    const struct drm_gem_object_funcs *funcs;
};
struct gma3600_gem_object {
    struct drm_gem_object base;
    int num_pages;
    unsigned int gtt_num_pages;
    dma_addr_t *phys_addrs;
    bool in_gtt;
};
struct drm_plane { struct drm_device *dev; };
struct drm_plane_state { struct drm_gem_object *fb; };
#define drm_gem_fb_get_obj(fb, index) (fb)
struct dma_buf_ops { void (*release)(void); void (*map_dma_buf)(void); };
struct dma_buf { struct dma_buf_ops *ops; void *priv; size_t size; };
struct dma_buf_attachment { struct device *dev; struct dma_buf *dmabuf; };
static void drm_gem_dmabuf_release(void) {}
static void drm_gem_map_dma_buf(void) {}
static void drm_gem_private_object_init(struct drm_device *dev, struct drm_gem_object *obj,
                                        size_t size)
{
    obj->dev = dev;
    obj->size = size;
}

static int inserts, removes, destroys, releases, prepared, fence_error, bind_error;
static struct sg_table *expected;
static void drm_prime_gem_destroy(struct drm_gem_object *gem, struct sg_table *sgt)
{
    assert(sgt == expected && !((struct gma3600_gem_object *)gem)->in_gtt);
    destroys++;
}
static void drm_gem_object_release(struct drm_gem_object *gem)
{
    assert(gem->size == 3 * PAGE_SIZE && releases < destroys);
    releases++;
}
static int drm_gem_plane_helper_prepare_fb(struct drm_plane *plane, struct drm_plane_state *state)
{
    assert(plane && state);
    prepared++;
    return fence_error;
}
static int gma3600_gtt_insert(struct gma3600_device *dev, struct gma3600_gem_object *obj)
{
    assert(dev && !obj->in_gtt && obj->num_pages == 3 && obj->gtt_num_pages == 3);
    if (bind_error)
        return bind_error;
    assert(obj->phys_addrs[0] == 0x88000 && obj->phys_addrs[1] == 0x89000 &&
           obj->phys_addrs[2] == 0xfffff000);
    obj->in_gtt = true;
    inserts++;
    return 0;
}
static void gma3600_gtt_remove(struct gma3600_device *dev, struct gma3600_gem_object *obj)
{
    assert(dev && obj->in_gtt);
    obj->in_gtt = false;
    removes++;
}

#include "prime_import.inc"

int main(void)
{
    struct device pci = {0}, child = {.parent = &pci};
    struct drm_driver driver = {"powervr_sgx"};
    struct gma3600_device display = {.drm.dev = &pci, .aperture_size = 128 << 20};
    struct drm_device render = {&child, &driver};
    struct drm_gem_object source = {.dev = &render, .size = 3 * PAGE_SIZE};
    struct dma_buf_ops ops = {drm_gem_dmabuf_release, drm_gem_map_dma_buf};
    struct dma_buf buf = {&ops, &source, source.size};
    struct dma_buf_attachment attach = {&pci, &buf};
    struct scatterlist ranges[] = {
        {.dma = 0x88000, .length = 2 * PAGE_SIZE},
        {.dma = 0xfffff000, .length = PAGE_SIZE},
    };
    struct sg_table sgt = {ranges, 2};
    struct drm_plane plane = {&display.drm};
    struct drm_gem_object local = {.dev = &display.drm};
    struct drm_plane_state a = {.fb = &local}, b = {0};
    struct drm_gem_object *gem;
    expected = &sgt;

#define IMPORT() gma3600_prime_import_sg_table(&display.drm, &attach, &sgt)
    child.parent = NULL;
    assert(IMPORT() == ERR_PTR(-EXDEV));
    child.parent = &pci;
    driver.name = "foreign";
    assert(IMPORT() == ERR_PTR(-EXDEV));
    driver.name = "powervr_sgx";
    ops.map_dma_buf = NULL;
    assert(IMPORT() == ERR_PTR(-EOPNOTSUPP));
    ops.map_dma_buf = drm_gem_map_dma_buf;
    pci.iommu = true;
    assert(IMPORT() == ERR_PTR(-EOPNOTSUPP));
    pci.iommu = false;
    pci.dma_range_map = true;
    assert(IMPORT() == ERR_PTR(-EOPNOTSUPP));
    pci.dma_range_map = false;
    buf.size--;
    assert(IMPORT() == ERR_PTR(-EINVAL));
    buf.size++;
    ranges[0].bounce = true;
    assert(IMPORT() == ERR_PTR(-EINVAL));
    ranges[0].bounce = false;
    ranges[1].bus = true;
    assert(IMPORT() == ERR_PTR(-EINVAL));
    ranges[1].bus = false;
    ranges[1].dma++;
    assert(IMPORT() == ERR_PTR(-EINVAL));
    ranges[1].dma--;
    ranges[1].length = 2 * PAGE_SIZE;
    assert(IMPORT() == ERR_PTR(-EOVERFLOW));
    ranges[1].length = PAGE_SIZE;
    ranges[0].length = 3 * PAGE_SIZE;
    assert(IMPORT() == ERR_PTR(-EINVAL));
    ranges[0].length = PAGE_SIZE;
    assert(IMPORT() == ERR_PTR(-EINVAL));
    ranges[0].length = 2 * PAGE_SIZE;
    assert(!destroys && !releases);

    /* A local surface or plane disable uses only the core fence helper. */
    assert(!gma3600_prepare_fb(&plane, &a) && !gma3600_prepare_fb(&plane, &b));
    gma3600_cleanup_fb(&plane, &a);
    gma3600_cleanup_fb(&plane, &b);
    assert(prepared == 2 && !inserts && !removes);
    gem = IMPORT();
    assert(gem->dev == &display.drm && !inserts);
    a.fb = b.fb = gem;
    fence_error = -EBUSY;
    assert(gma3600_prepare_fb(&plane, &a) == -EBUSY);
    fence_error = 0;
    bind_error = -ENOSPC;
    assert(gma3600_prepare_fb(&plane, &a) == -ENOSPC);
    assert(!inserts && !removes);
    bind_error = 0;
    assert(!gma3600_prepare_fb(&plane, &a));
    assert(!gma3600_prepare_fb(&plane, &b));
    assert(inserts == 1);
    gma3600_cleanup_fb(&plane, &a);
    assert(!removes);
    gma3600_cleanup_fb(&plane, &b);
    assert(removes == 1);
    assert(!gma3600_prepare_fb(&plane, &a));
    gma3600_cleanup_fb(&plane, &a);
    gem->funcs->free(gem);
    assert(inserts == 2 && removes == 2 && destroys == 1 && releases == 1);
    return 0;
}
