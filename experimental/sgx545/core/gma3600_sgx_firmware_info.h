/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GMA_SGX_FIRMWARE_INFO_H
#define GMA_SGX_FIRMWARE_INFO_H
#include "sgx545_abi.h"
#define GMA_SGX_INFO_WORDS 21U
#define GMA_SGX_INFO_SIZES 13U
#define GMA_SGX_INFO_DEADLINE_US 500000U
struct gma_sgx_info_sample {
	__u32 words[GMA_SGX_INFO_WORDS]; /* flags, 7 features, 13 sizes; original Intel layout */
	__u32 read, write, kicker;
};
struct gma_sgx_firmware_info {
	__u32 attempted, issued, complete, polls, error, mismatches, kick;
	__u32 core_id, core_revision;
	struct gma_sgx_info_sample sample;
	__u32 expected[GMA_SGX_INFO_SIZES], command[8];
};
/* Internal fixed request. No command, GPU destination or CPU pointer from userspace. */
int gma3600_sgx_native_info_begin(void *runtime, __u32 *kick, __u32 command[8]);
int gma3600_sgx_native_info_sample(void *runtime, struct gma_sgx_info_sample *out);
#endif
