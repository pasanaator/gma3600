// SPDX-License-Identifier: GPL-2.0-only
/* Display handles for already-shared SGX545 render targets. */
#include <linux/dma-buf.h>
#include <linux/dma-map-ops.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <drm/drm_gem_atomic_helper.h>
#include <drm/drm_prime.h>

#include "gma3600_drv.h"

struct gma3600_import {
	struct gma3600_gem_object object;
	struct sg_table *sgt;
	struct mutex lock;
	unsigned int pins;
};

/* The display GTT consumes physical PTEs, not IOVAs. The paired SGX driver
 * requires direct DMA. Reject a bounce, partial page or differing DMA view.
 */
static int gma3600_import_addresses(struct gma3600_gem_object *obj,
				    struct sg_table *sgt)
{
	struct scatterlist *sg;
	unsigned int i, page = 0;

	if (!sgt->nents || sg_dma_is_swiotlb(sgt->sgl))
		return -EINVAL;
	/* Only the mapped segments belong to the importer. In particular,
	 * CONFIG_DMABUF_DEBUG intentionally obscures the backing pages.
	 */
	for_each_sgtable_dma_sg(sgt, sg, i) {
		dma_addr_t start = sg_dma_address(sg);
		unsigned int offset, length = sg_dma_len(sg);

		if (!length || !PAGE_ALIGNED(start) || !PAGE_ALIGNED(length) ||
		    sg_dma_is_bus_address(sg) || sg_dma_is_swiotlb(sg))
			return -EINVAL;
		if (start > U32_MAX || length - 1 > U32_MAX - start)
			return -EOVERFLOW;
		for (offset = 0; offset < length; offset += PAGE_SIZE) {
			if (page >= obj->gtt_num_pages)
				return -EINVAL;
			obj->phys_addrs[page++] = start + offset;
		}
	}
	return page == obj->gtt_num_pages ? 0 : -EINVAL;
}

static void gma3600_import_free(struct drm_gem_object *gem)
{
	struct gma3600_import *import = container_of(gem, struct gma3600_import, object.base);

	/* Drop PTEs before letting the exporter unpin or recycle its pages. */
	if (WARN_ON_ONCE(import->object.in_gtt))
		gma3600_gtt_remove(to_gma3600(gem->dev), &import->object);
	drm_prime_gem_destroy(gem, import->sgt);
	drm_gem_object_release(gem);
	kvfree(import->object.phys_addrs);
	kfree(import);
}

/* No CPU aliases. PRIME retains the original dma-buf for re-export. */
static const struct drm_gem_object_funcs gma3600_import_funcs = {
	.free = gma3600_import_free,
};

struct drm_gem_object *
gma3600_prime_import_sg_table(struct drm_device *dev, struct dma_buf_attachment *attach,
			      struct sg_table *sgt)
{
	struct dma_buf *buf = attach->dmabuf;
	struct gma3600_device *gdev = to_gma3600(dev);
	struct drm_gem_object *source;
	struct gma3600_import *import;
	struct gma3600_gem_object *obj;
	int ret;

	/* Only the DRM GEM exporter uses the private object layout below.
	 * The dma-buf owns references to the original GEM object and device.
	 */
	if (buf->ops->release != drm_gem_dmabuf_release ||
	    buf->ops->map_dma_buf != drm_gem_map_dma_buf)
		return ERR_PTR(-EOPNOTSUPP);
	source = buf->priv;
	if (!source || !source->dev->dev || source->dev->dev->parent != dev->dev ||
	    strcmp(source->dev->driver->name, "powervr_sgx"))
		return ERR_PTR(-EXDEV);
	if (attach->dev != dev->dev || get_dma_ops(dev->dev) ||
	    device_iommu_mapped(dev->dev) || dev->dev->dma_range_map)
		return ERR_PTR(-EOPNOTSUPP);
	if (!buf->size || !PAGE_ALIGNED(buf->size) || buf->size != source->size ||
	    buf->size > gdev->aperture_size || (buf->size >> PAGE_SHIFT) > INT_MAX)
		return ERR_PTR(-EINVAL);

	import = kzalloc(sizeof(*import), GFP_KERNEL);
	if (!import)
		return ERR_PTR(-ENOMEM);
	obj = &import->object;
	obj->num_pages = buf->size >> PAGE_SHIFT;
	obj->gtt_num_pages = obj->num_pages;
	obj->phys_addrs = kvmalloc_array(obj->num_pages, sizeof(*obj->phys_addrs), GFP_KERNEL);
	if (!obj->phys_addrs) {
		ret = -ENOMEM;
		goto fail;
	}
	ret = gma3600_import_addresses(obj, sgt);
	if (ret)
		goto fail;

	mutex_init(&import->lock);
	import->sgt = sgt;
	drm_gem_private_object_init(dev, &obj->base, buf->size);
	obj->base.funcs = &gma3600_import_funcs;
	return &obj->base;
fail:
	/* drm_gem_prime_import_dev owns the attachment until we succeed. */
	kvfree(obj->phys_addrs);
	kfree(import);
	return ERR_PTR(ret);
}

static struct gma3600_import *gma3600_plane_import(struct drm_plane_state *state)
{
	struct drm_gem_object *gem;

	if (!state->fb)
		return NULL;
	gem = drm_gem_fb_get_obj(state->fb, 0);
	if (!gem || gem->funcs != &gma3600_import_funcs)
		return NULL;
	return container_of(gem, struct gma3600_import, object.base);
}

/* Xorg also imports buffers it only composites. Reserve display aperture
 * for active planes, including both sides of a pending atomic flip.
 */
int gma3600_prepare_fb(struct drm_plane *plane, struct drm_plane_state *state)
{
	struct gma3600_import *import = gma3600_plane_import(state);
	int ret;

	ret = drm_gem_plane_helper_prepare_fb(plane, state);
	if (ret || !import)
		return ret;
	mutex_lock(&import->lock);
	if (!import->pins)
		ret = gma3600_gtt_insert(to_gma3600(plane->dev), &import->object);
	if (!ret)
		import->pins++;
	mutex_unlock(&import->lock);
	return ret;
}

void gma3600_cleanup_fb(struct drm_plane *plane, struct drm_plane_state *state)
{
	struct gma3600_import *import = gma3600_plane_import(state);

	if (!import)
		return;
	mutex_lock(&import->lock);
	if (!WARN_ON_ONCE(!import->pins) && !--import->pins)
		gma3600_gtt_remove(to_gma3600(plane->dev), &import->object);
	mutex_unlock(&import->lock);
}
