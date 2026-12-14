/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef GMA_SGX_LIVE_NATIVE_H
#define GMA_SGX_LIVE_NATIVE_H
#include "sgx545_abi.h"
struct gma_sgx_live_roots {
	__u32 kernel_pd, reset_pd, edm_dir, bank, mmu36;
};
enum gma_sgx_job_type {
	GMA_SGX_JOB_TA, GMA_SGX_JOB_TRANSFER,
	GMA_SGX_JOB_CLEAN_RENDER, GMA_SGX_JOB_CLEAN_TRANSFER,
};
/* Internal, synchronous job. The bridge holds its locks and every referenced
 * mapping until completion. commit() runs only after the CCB slot is ready. */
struct gma_sgx_job {
	enum gma_sgx_job_type type;
	__u32 data[6];
	volatile __u32 *fence;
	__u32 fence_count;
	int (*commit)(void *plan);
	void *plan;
	__u64 sequence;
};
int gma3600_sgx_native_job_begin(void *runtime, struct gma_sgx_job *job, __u32 *kick);
int gma3600_sgx_native_job_poll(void *runtime, const struct gma_sgx_job *job);
int gma3600_sgx_native_live_prepare(void *runtime, void *registers, struct gma_sgx_live_roots *roots);
int gma3600_sgx_native_live_arm(void *runtime);
int gma3600_sgx_native_live_reset(void *runtime, __u32 *pvr_error);
int gma3600_sgx_native_live_publish(void *runtime);
int gma3600_sgx_native_live_status(void *runtime, __u32 *status);
#endif
