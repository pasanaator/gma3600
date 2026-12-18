#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Test the x86 SGX kmem mapping paths of a staged open-driver build.

Developer check after sgx545_desktop.py build or sgx545_open_build.py:
    python3 tests/sgx545_kmem_test.py BUILD/render

Only host code runs. Use a trusted build tree.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

from sgx545_source_test import extract_function

HARNESS = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef uint32_t u32;
typedef unsigned int gfp_t;
struct page { u32 data; };
struct pvrsgx_device { void *kernel_mmu; };

#define PAGE_SHIFT 12
#define PAGE_SIZE (1u << PAGE_SHIFT)
#define PAGE_ALIGN(n) (((n) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1))
#define kvcalloc(n, size, flags) calloc(n, size)
#define alloc_page(flags) calloc(1, sizeof(struct page))
#define kvfree(p) free(p)
#define __free_page(p) do { assert(!wc); free(p); } while (0)
#define pvrsgx_pages_wc(dev, pages, n) (wc = true, 0)
#define pvrsgx_pages_wb(pages, n) do { assert(wc && !mapped); wc = false; } while (0)
#define pvrsgx_mmu_map_pages(...) (fail_gpu ? -EIO : 0)
#define pgprot_writecombine(x) 1
#define VM_MAP 1

static bool wc, mapped, fail_gpu, fail_vmap;
static unsigned int vmaps, unmaps;
static u32 multi;

static void *vmap(struct page **pages, unsigned int n, int flags, int prot)
{
        assert(wc && n > 1 && pages[1] && flags == VM_MAP && prot == 1);
        vmaps++;
        if (fail_vmap)
                return NULL;
        mapped = true;
        return &multi;
}

static void vunmap(void *cpu)
{
        assert(wc && mapped && cpu == &multi);
        unmaps++;
        mapped = false;
}

static u32 *page_address(struct page *p)
{
        assert(wc);
        return &p->data;
}

#include "kmem.inc"

static void check(unsigned int bytes, int expected)
{
        struct pvrsgx_device device = {};
        struct pvrsgx_kmem km = {};
        bool many = bytes > PAGE_SIZE;

        vmaps = unmaps = 0;
        assert(pvrsgx_kmem_alloc(&device, &km, PAGE_SIZE, bytes, 0, 0) == expected);
        if (!expected) {
                assert(wc);
                assert(km.cpu == (many ? &multi : &km.pages[0]->data));
                pvrsgx_kmem_release(&km);
        }
        assert(!wc && !mapped && !km.pages);
        pvrsgx_kmem_release(&km);
        assert(vmaps == many && unmaps == (many && !fail_vmap));
}

int main(void)
{
        check(4, 0);
        check(PAGE_SIZE, 0);
        check(PAGE_SIZE + 1, 0);
        fail_gpu = true;
        check(PAGE_SIZE, -EIO);
        check(2 * PAGE_SIZE, -EIO);
        fail_gpu = false;
        fail_vmap = true;
        check(4, 0);
        check(2 * PAGE_SIZE, -ENOMEM);
        puts("SGX kernel memory mapping tests passed");
}
"""


def check(render):
    header = (render / "pvrsgx_device.h").read_text()
    cache = (render / "pvrsgx_cache.h").read_text()
    device = (render / "pvrsgx_device.c").read_text()
    start = header.index("struct pvrsgx_kmem {")
    kmem = header[start:header.index("};", start) + 2]
    # The x86 helpers precede the non-x86 vmap implementation.
    start = cache.index("static inline u32 *pvrsgx_table_map(")
    mapping = cache[start:cache.index("#else", start)]
    code = "".join(extract_function(device, signature) for signature in (
        "static void *kmem_map(", "static void kmem_unmap(",
        "int pvrsgx_kmem_alloc(", "void pvrsgx_kmem_release("))
    with tempfile.TemporaryDirectory() as directory:
        out = Path(directory)
        (out / "kmem.inc").write_text(kmem + "\n" + mapping + code)
        (out / "kmem.c").write_text(HARNESS)
        binary = out / "kmem"
        subprocess.run([os.environ.get("HOSTCC", "cc"), "-std=gnu11", "-Wall", "-Wextra",
                        "-Wno-unused-parameter", "-Werror", "-fsanitize=address,undefined",
                        str(out / "kmem.c"), "-o", binary], check=True)
        subprocess.run([binary], check=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("render", type=Path)
    check(parser.parse_args().render)
