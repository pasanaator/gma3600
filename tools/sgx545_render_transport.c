// SPDX-License-Identifier: GPL-2.0-only
/* Private i386 libdrm entry points for the trusted SGX rendering process.
 * No installer, DRM master, display ioctls, initializer or generic passthrough.
 * This module must never replace system libdrm. */
#define SGX545_FREESTANDING
#include "sgx545_render.h"

#define EXPORT __attribute__((visibility("default")))
#define BAD_FD (-9)
#define INVALID (-22)
#define UNSUPPORTED (-95)
_Static_assert(sizeof(void *) == 4, "i386 only");

#ifndef SGX545_RENDER_TRANSPORT_TEST
static int client_syscall(unsigned nr, unsigned a, unsigned b, unsigned c)
{
	int result;
	__asm__ volatile("int $0x80" : "=a"(result) : "0"(nr), "b"(a), "c"(b), "d"(c)
			 : "memory", "cc");
	return result;
}
#endif

/* A slot combines fd+1 (low 20 bits) and outstanding calls. A simultaneous
 * close cannot recycle the fd between lookup and ioctl. */
#define FD_MASK 0xfffffU
#define CALL (FD_MASK + 1U)
static unsigned slots[32];
static unsigned kicks;

/* Process-local transport evidence. Pair with the kernel's final 3D fence
 * count and readback checks. An ioctl return alone cannot establish either. */
EXPORT unsigned gma3600_sgx_render_kicks(void)
{
	return __atomic_load_n(&kicks, __ATOMIC_ACQUIRE);
}

static int same(const char *a, const char *b)
{
	while (*a && *a == *b) { a++; b++; }
	return *a == *b;
}

static unsigned *hold(int fd)
{
	unsigned i, value, key = (unsigned)fd + 1;

	if (!key || key > FD_MASK)
		return 0;
	for (i = 0; i < 32; i++) {
		value = __atomic_load_n(&slots[i], __ATOMIC_ACQUIRE);
		while ((value & FD_MASK) == key && value <= ~0U - CALL)
			if (__atomic_compare_exchange_n(&slots[i], &value, value + CALL,
							0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
				return &slots[i];
	}
	return 0;
}

EXPORT int drmOpen(const char *name, const char *busid)
{
	unsigned i;
	int fd;

	if ((!name && !busid) || (name && !same(name, "psb") && !same(name, "pvrsrvkm")) ||
	    (busid && !same(busid, "pci:0000:00:02.0")))
		return INVALID;
	fd = client_syscall(5, (unsigned)"/dev/gma3600-sgx-bridge", 02000000 | 0400000 | 2, 0);
	if (fd < 0)
		return fd;
	if ((unsigned)fd < FD_MASK)
		for (i = 0; i < 32; i++) {
			unsigned empty = 0;
			if (__atomic_compare_exchange_n(&slots[i], &empty, (unsigned)fd + 1,
							0, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
				return fd;
		}
	client_syscall(6, fd, 0, 0);
	return -24; /* EMFILE */
}

EXPORT int drmClose(int fd)
{
	unsigned i, key = (unsigned)fd + 1;

	if (!key || key > FD_MASK)
		return BAD_FD;
	for (i = 0; i < 32; i++) {
		unsigned value = key;
		if (__atomic_compare_exchange_n(&slots[i], &value, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
			return client_syscall(6, fd, 0, 0);
		if ((value & FD_MASK) == key)
			return -16; /* EBUSY */
	}
	return BAD_FD;
}

static int render_command(int fd, unsigned long command, void *data, unsigned long bytes)
{
	const struct sgx545_bridge32 *wire = data;

	if (command == 0x16 && data && bytes == 4 && !*(unsigned *)data)
		return client_syscall(54, fd, SGX545_IOCTL_RENDER_READY, (unsigned)data);
	if (command != 0x12)
		return UNSUPPORTED;
	if (!wire || bytes != sizeof(*wire) || wire->size != sizeof(*wire) ||
	    (wire->bridge_id & ~255U) != SGX545_COMMAND_BASE)
		return INVALID;
	/* The kernel copies and bounds the envelope, command and nested arrays.
	 * Never forward stage, boot or CPU diagnostic ioctls from a renderer. */
	switch (wire->bridge_id & 255U) {
	case SGX545_CMD_CONNECT: case SGX545_CMD_DISCONNECT:
	case SGX545_CMD_ENUMERATE: case SGX545_CMD_ACQUIRE:
	case SGX545_CMD_CLIENT_INFO: case SGX545_CMD_INTERNAL_INFO: case SGX545_CMD_RELEASE_CLIENT:
	case SGX545_CMD_SGX_MISC: case SGX545_CMD_QUERY_BLITS:
	case SGX545_CMD_MISC_INFO: case SGX545_CMD_EVENT_OPEN:
	case SGX545_CMD_EVENT_CLOSE: case SGX545_CMD_EVENT_WAIT:
	case SGX545_CMD_CREATE_CONTEXT: case SGX545_CMD_HEAP_INFO: case SGX545_CMD_DESTROY_CONTEXT:
	case SGX545_CMD_ALLOC_DEVICE: case SGX545_CMD_FREE_DEVICE:
	case SGX545_CMD_MAP_INFO: case SGX545_CMD_RELEASE_MAP:
	case SGX545_CMD_REGISTER_RENDER: case SGX545_CMD_UNREGISTER_RENDER:
	case SGX545_CMD_REGISTER_TRANSFER: case SGX545_CMD_UNREGISTER_TRANSFER:
	case SGX545_CMD_TRANSFER:
		return client_syscall(54, fd, SGX545_IOCTL_SERVICES, (unsigned)data);
	case SGX545_CMD_KICK: {
		int result = client_syscall(54, fd, SGX545_IOCTL_SERVICES, (unsigned)data);

		if (!result)
			__atomic_fetch_add(&kicks, 1, __ATOMIC_RELEASE);
		return result;
	}
	default:
		return UNSUPPORTED;
	}
}

EXPORT int drmCommandWrite(int fd, unsigned long command, void *data, unsigned long bytes)
{
	unsigned *slot = hold(fd);
	int result;

	if (!slot)
		return BAD_FD;
	result = render_command(fd, command, data, bytes);
	__atomic_fetch_sub(slot, CALL, __ATOMIC_RELEASE);
	return result;
}

EXPORT int drmCommandWriteRead(int fd, unsigned long command, void *data, unsigned long bytes)
{
	return drmCommandWrite(fd, command, data, bytes);
}

EXPORT int drmCommandNone(int fd, unsigned long command)
{
	unsigned *slot = hold(fd);

	if (!slot)
		return BAD_FD;
	__atomic_fetch_sub(slot, CALL, __ATOMIC_RELEASE);
	return command == 0x15 ? -13 : UNSUPPORTED; /* No master rights */
}

EXPORT int drmDropMaster(int fd)
{
	return drmCommandNone(fd, 0x15);
}
