// SPDX-License-Identifier: GPL-2.0-only
/* i386 integration fixture, with no libc or real device access. */
#define SGX545_RENDER_TRANSPORT_TEST
static int client_syscall(unsigned nr, unsigned a, unsigned b, unsigned c);
#include "../tools/sgx545_render_transport.c"

static unsigned opens, closes, forwarded, ready, during;
static int injected;
static int client_syscall(unsigned nr, unsigned a, unsigned b, unsigned c)
{
	if (nr == 5) {
		if (!same((const char *)a,"/dev/gma3600-sgx-bridge") || b != 02400002 || c)
			return -22;
		return opens++;
	}
	if (nr == 6) {
		closes++;
		return 0;
	}
	if (nr != 54)
		return -38;
	during = drmClose(a) == -16;
	if (b == SGX545_IOCTL_RENDER_READY) {
		*(unsigned *)c = ready;
		return 0;
	}
	if (b != SGX545_IOCTL_SERVICES)
		return -22;
	forwarded++;
	return injected;
}

#define CHECK(c) do { if (!(c)) return __LINE__; } while (0)
static int test(void)
{
	struct sgx545_bridge32 wire = {.size = sizeof(wire)};
	unsigned value = 0, i, count;
	int fd;

	CHECK(drmOpen("i915",0)==-22 && drmOpen(0,0)==-22 && drmOpen("psb","pci:0000:01:00.0")==-22);
	CHECK(!opens);
	fd=drmOpen(0,"pci:0000:00:02.0");
	CHECK(fd==0 && drmOpen("psb",0)==1 && drmOpen("pvrsrvkm",0)==2);
	CHECK(drmCommandWrite(fd,0x16,&value,4)==0 && value==0 && during);
	ready=1;
	CHECK(drmCommandWriteRead(fd,0x16,&value,4)==0 && value==1);
	CHECK(drmCommandWrite(fd,0x16,&value,4)==-95);
	CHECK(drmCommandNone(fd,0x15)==-13 && drmDropMaster(fd)==-13);
	CHECK(drmCommandWrite(fd,0x12,&wire,28)==-22);
	wire.bridge_id=SGX545_COMMAND(SGX545_CMD_KICK);
	CHECK(drmCommandWrite(fd,0x12,&wire,27)==-22);
	CHECK(drmCommandWrite(fd,SGX545_IOCTL_LIVE_BOOT,&wire,28)==-95);
	CHECK(drmCommandWrite(3,0x12,&wire,28)==-9);
	CHECK(!forwarded);
	for(i=0;i<256;i++) {
		int allowed = i==0 || i==1 || (i>=3 && i<=7) || i==11 || i==12 || i==13 || i==27 ||
			i==38 || (i>=69 && i<=71) || (i>=83 && i<=86) || i==92 || i==96 || i==97 ||
			i==103 || i==105 || i==109 || i==110;
		wire.bridge_id=SGX545_COMMAND(i);
		count=forwarded;
		CHECK(drmCommandWrite(fd,0x12,&wire,28)==(allowed ? 0 : -95));
		CHECK(forwarded==count+(unsigned)allowed);
	}
	wire.bridge_id=SGX545_COMMAND(SGX545_CMD_KICK);
	injected=-110;
	CHECK(drmCommandWrite(fd,0x12,&wire,28)==-110);
	CHECK(gma3600_sgx_render_kicks()==1);
	injected=0;
	for(i=0;i<8192;i++) CHECK(!drmCommandWrite(fd,0x12,&wire,28));
	CHECK(gma3600_sgx_render_kicks()==8193);
	for(i=3;i<32;i++) CHECK(drmOpen("psb",0)==(int)i);
	CHECK(drmOpen("psb",0)==-24 && closes==1);
	for(i=0;i<32;i++) CHECK(!drmClose(i));
	CHECK(closes==33 && drmClose(fd)==-9 && drmClose(-1)==-9);
	CHECK(drmCommandWrite(fd,0x12,&wire,28)==-9);
	return 0;
}

void _start(void)
{
	int code=test();
	__asm__ volatile("int $0x80" :: "a"(1), "b"(code) : "memory", "cc");
	__builtin_unreachable();
}
