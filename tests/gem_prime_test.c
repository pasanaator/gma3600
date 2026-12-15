// SPDX-License-Identifier: GPL-2.0-only
/* Simulate a PRIME consumer attaching twice and mapping part of a dumb BO. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#define PAGE_SHIFT 12
#define ERR_PTR(n) ((void *)(intptr_t)(n))
typedef unsigned long pgoff_t;
typedef enum { VM_FAULT_SIGBUS, VM_FAULT_OOM, VM_FAULT_NOPAGE } vm_fault_t;

struct page { int id; };
struct drm_gem_object { void *dev; size_t size; pgoff_t vma_node; };
struct gma3600_gem_object {
    struct drm_gem_object base;
    struct page **pages;
    int num_pages;
    bool pages_wc, stolen;
};
#define to_gma3600_gem(obj) ((struct gma3600_gem_object *)(obj))
struct vm_area_struct { void *vm_private_data; };
struct vm_fault { struct vm_area_struct *vma; pgoff_t pgoff; unsigned long address; };
struct dma_buf { struct drm_gem_object *object; int flags; };
struct sg_table { struct page **pages; unsigned count; };

static struct dma_buf exported;
static struct page *inserted;
static int sg_error;
static struct dma_buf *drm_gem_prime_export(struct drm_gem_object *obj, int flags)
{
    exported = (struct dma_buf){obj, flags};
    return &exported;
}
static struct sg_table *drm_prime_pages_to_sg(void *dev, struct page **pages, unsigned count)
{
    struct sg_table *table;

    assert(dev == exported.object->dev);
    if (sg_error)
        return ERR_PTR(sg_error);
    table = malloc(sizeof(*table));
    assert(table);
    *table = (struct sg_table){pages, count};
    return table;
}
static pgoff_t drm_vma_node_start(pgoff_t *node) { return *node; }
static int vm_insert_page(struct vm_area_struct *vma, unsigned long address, struct page *page)
{
    assert(vma->vm_private_data == exported.object && address == 0x20000);
    inserted = page;
    return 0;
}

#include "gem_prime_functions.inc"

int main(void)
{
    struct page pages[3] = {{8}, {3}, {6}};
    struct page *array[] = {pages, pages + 1, pages + 2};
    struct gma3600_gem_object bo = {
        .base = {&pages, 3 << PAGE_SHIFT, 0x100000},
        .pages = array, .num_pages = 3, .pages_wc = true,
    };
    struct vm_area_struct vma = {&bo.base};
    struct vm_fault fault = {&vma, bo.base.vma_node + 2, 0x20000};
    struct sg_table *a, *b;

    bo.stolen = true;
    assert(gma3600_gem_prime_export(&bo.base, 2) == ERR_PTR(-EINVAL));
    bo.stolen = false;
    bo.pages_wc = false;
    assert(gma3600_gem_prime_export(&bo.base, 2) == ERR_PTR(-EINVAL));
    bo.pages_wc = true;
    bo.num_pages--;
    assert(gma3600_gem_prime_export(&bo.base, 2) == ERR_PTR(-EINVAL));
    bo.num_pages++;
    bo.pages = NULL;
    assert(gma3600_gem_prime_export(&bo.base, 2) == ERR_PTR(-EINVAL));
    assert(!exported.object);
    bo.pages = array;
    assert(gma3600_gem_prime_export(&bo.base, 2) == &exported);
    assert(exported.object == &bo.base && exported.flags == 2);
    a = gma3600_gem_get_sg_table(&bo.base);
    b = gma3600_gem_get_sg_table(&bo.base);
    assert(a != b && a->pages == array && b->pages == array && a->count == 3 && b->count == 3);
    free(a);
    sg_error = -ENOMEM;
    assert(gma3600_gem_get_sg_table(&bo.base) == ERR_PTR(-ENOMEM));
    /* The faulting address can start a partial mapping or a split VMA. */
    assert(gma3600_gem_fault(&fault) == VM_FAULT_NOPAGE && inserted == b->pages[2]);
    fault.pgoff = bo.base.vma_node;
    assert(gma3600_gem_fault(&fault) == VM_FAULT_NOPAGE && inserted == b->pages[0]);
    fault.pgoff = bo.base.vma_node - 1;
    assert(gma3600_gem_fault(&fault) == VM_FAULT_SIGBUS);
    fault.pgoff = bo.base.vma_node + 3;
    assert(gma3600_gem_fault(&fault) == VM_FAULT_SIGBUS);
    free(b);
    return 0;
}
