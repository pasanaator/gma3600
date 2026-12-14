/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SGX545_RENDER_H
#define SGX545_RENDER_H
#include "sgx545_abi.h"

/* Original i386 services ABI. SGX_CCB_KICK ends at the memory context
 * in 1.7.862890. The hybrid DDK appends three more words. */
#define SGX545_CMD_KICK 86U
#define SGX545_CMD_TRANSFER 96U
#define SGX545_MAX_DESTINATIONS 16U
struct sgx545_status32 { __u32 address, value; };
struct sgx545_update32 { struct sgx545_status32 status; __u32 memory; };
struct sgx545_kick32 {
	__u32 flags, device;
	__u32 service, cache, data[6];
	__u32 ccb, dst_count, dst_list, dst_pointer;
	__u32 ta_count, d3_count;
	struct sgx545_update32 ta[32], d3[4];
	__u32 first, last, offset, src_count, src[8];
	__u32 dependency, ta3d_sync, ta_sync, d3_sync, context;
};
struct sgx545_transfer32 {
	__u32 flags, device;
	__u32 ccb, offset, hw_address, ta_sync, d3_sync;
	__u32 src_count, src[5], dst_count, dst[5];
	__u32 tq_flags, pdump, context;
};
struct sgx545_submission {
	union {
		struct sgx545_kick32 kick;
		struct sgx545_transfer32 transfer;
	};
	__u32 dst[SGX545_MAX_DESTINATIONS];
};

/* Intel firmware shared portions. Queue syncs put the write pair first.
 * Regular device sync objects put the read pair first. */
struct sgx545_device_sync {
	__u32 read_pending, read_address, write_pending, write_address;
};
struct sgx545_queue_sync {
	__u32 write_pending, write_address, read_pending, read_address;
};
struct sgx545_ta_shared {
	__u32 control, ta_count, d3_count;
	struct sgx545_queue_sync ta_sync, d3_sync;
	__u32 src_count;
	struct sgx545_device_sync src[8], dependency;
	struct sgx545_status32 ta[32], d3[4];
};
struct sgx545_transfer_shared {
	__u32 src_count;
	struct sgx545_device_sync src[8];
	__u32 dst_count;
	struct sgx545_device_sync dst[1];
	struct sgx545_queue_sync ta_sync, d3_sync;
	__u32 status_count;
	struct sgx545_status32 status[4];
};
struct sgx545_dst_list {
	__u32 access_address, count;
	struct sgx545_device_sync dst[SGX545_MAX_DESTINATIONS];
};
#endif
