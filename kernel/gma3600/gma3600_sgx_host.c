// SPDX-License-Identifier: GPL-2.0-only
#include <linux/idr.h>
#include <linux/module.h>
#include <linux/slab.h>

#include "gma3600_drv.h"
#include "gma3600_sgx.h"

static DEFINE_IDA(gma3600_sgx_ids);
#ifdef GMA3600_SGX_OPEN_HOST
#define SGX_ADEV render.adev
#define SGX_NAME "sgx_open"
static bool sgx_host;
module_param_named(sgx_open, sgx_host, bool, 0444);
MODULE_PARM_DESC(sgx_open, "Publish the SGX545 to the open render driver (default off)");

/* Probe and removal are serialized by the auxiliary bus. Detach drains the
 * parent's hard IRQ before the child cancels the deferred completion work. */
static int gma3600_sgx_route(struct gma500_sgx_device *render,
			     gma500_sgx_irq_handler_t handler, void *data)
{
	struct gma3600_sgx_device *sgx = container_of(render, struct gma3600_sgx_device, render);
	const struct gma3600_sgx_irq_ops *ops = sgx->irq_ops;
	int ret;

	if (!handler) {
		if (sgx->render_irq_data)
			ops->unregister_handler(sgx, sgx->render_irq_data);
		sgx->render_irq_data = NULL;
		return 0;
	}
	ret = ops->register_handler(sgx, handler, data);
	if (ret)
		return ret;
	ret = ops->enable(sgx, data, true);
	if (ret) {
		ops->unregister_handler(sgx, data);
		return ret;
	}
	sgx->render_irq_data = data;
	return 0;
}
#else
#define SGX_ADEV adev
#define SGX_NAME "sgx"
static bool sgx_host;
module_param(sgx_host, bool, 0444);
MODULE_PARM_DESC(sgx_host, "Publish experimental SGX identification companion (default off)");

#endif

static void gma3600_sgx_release(struct device *dev)
{
	struct auxiliary_device *adev = to_auxiliary_dev(dev);
	struct gma3600_sgx_device *sgx = container_of(adev,
					struct gma3600_sgx_device, SGX_ADEV);

	ida_free(&gma3600_sgx_ids, adev->id);
	kfree(sgx);
}

int gma3600_sgx_host_init(struct gma3600_device *gdev)
{
	struct gma3600_sgx_device *sgx;
	int id, ret;

	if (!sgx_host)
		return 0;
	if (gdev->mmio_size < GMA3600_SGX_REG_OFFSET + GMA3600_SGX_REG_SIZE)
		return -ENODEV;
	sgx = kzalloc(sizeof(*sgx), GFP_KERNEL);
	if (!sgx)
		return -ENOMEM;
	id = ida_alloc(&gma3600_sgx_ids, GFP_KERNEL);
	if (id < 0) {
		kfree(sgx);
		return id;
	}
	sgx->SGX_ADEV.name = SGX_NAME;
	sgx->SGX_ADEV.id = id;
	sgx->SGX_ADEV.dev.parent = &gdev->pdev->dev;
	sgx->SGX_ADEV.dev.release = gma3600_sgx_release;
	sgx->pdev = gdev->pdev;
	sgx->regs = gdev->mmio + GMA3600_SGX_REG_OFFSET;
	sgx->regs_phys = gdev->mmio_phys + GMA3600_SGX_REG_OFFSET;
	sgx->host_abi = GMA3600_SGX_HOST_ABI;
	sgx->host = gdev;
	sgx->irq_ops = &gma3600_sgx_irq_ops;
#ifdef GMA3600_SGX_OPEN_HOST
	if (sgx->pdev->vendor != 0x8086 || sgx->pdev->device != 0x0be1 ||
	    pci_channel_offline(sgx->pdev) || sgx->pdev->current_state != PCI_D0 ||
	    readl(sgx->regs + GMA3600_SGX_CORE_ID) != 0x01150000 ||
	    readl(sgx->regs + GMA3600_SGX_CORE_REV) != 0x0001000d) {
		ida_free(&gma3600_sgx_ids, id);
		kfree(sgx);
		return -ENODEV;
	}
	sgx->render.core = 545;
	sgx->render.regs = sgx->regs;
	sgx->render.regs_len = GMA3600_SGX_REG_SIZE;
	sgx->render.set_irq_handler = gma3600_sgx_route;
#else
	sgx->lease_ops = &gma3600_sgx_lease_ops;
#endif
	gma3600_sgx_irq_init(gdev);
	ret = auxiliary_device_init(&sgx->SGX_ADEV);
	if (ret) {
		ida_free(&gma3600_sgx_ids, id);
		kfree(sgx);
		return ret;
	}
	ret = auxiliary_device_add(&sgx->SGX_ADEV);
	if (ret) {
		auxiliary_device_uninit(&sgx->SGX_ADEV);
		return ret;
	}
	gdev->sgx = sgx;
	return 0;
}

void gma3600_sgx_host_fini(struct gma3600_device *gdev)
{
	gma3600_sgx_remove_begin(gdev);
	if (!gdev->sgx)
		return;
	/* Let the child drain jobs with IRQs available, unregister its callback,
	 * cancel deferred work and free its data, in that order. Closing the IRQ
	 * gate first could deadlock a valid remove callback waiting for completion.
	 */
	auxiliary_device_delete(&gdev->sgx->SGX_ADEV);
	gma3600_sgx_irq_shutdown(gdev);
	auxiliary_device_uninit(&gdev->sgx->SGX_ADEV);
	gdev->sgx = NULL;
}
