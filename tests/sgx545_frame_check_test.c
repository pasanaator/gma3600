// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <limits.h>
#include "sgx545_frame_check.h"

int main(void)
{
	struct sgx545_frame_stats old, now;
	const char *idle = "enabled=1 issued=1 ta_complete=1 render_complete=1 transfer_complete=0 cleanup_complete=0 error=0\n";
	const char *busy = "enabled=1 issued=4 ta_complete=3 render_complete=2 transfer_complete=1 cleanup_complete=0 error=0\n";
	assert(sgx545_frame_parse("state=offline\n", 0, &old));
	assert(sgx545_frame_parse("enabled=1 issued=2 ta_complete=1 render_complete=1 transfer_complete=0 cleanup_complete=0 error=0\n", 0, &old));
	assert(sgx545_frame_parse("enabled=1 issued=1 ta_complete=1 render_complete=1 transfer_complete=0 cleanup_complete=0 error=-110\n", 0, &old));
	assert(!sgx545_frame_parse(idle, UINT_MAX, &old));
	assert(!sgx545_frame_parse(busy, 1, &now));
	assert(sgx545_frame_progress(&old, &now));
	assert(!sgx545_frame_progress(&old, &old));
	assert(!sgx545_frame_progress(&now, &old));
	now.kicks = old.kicks;
	assert(!sgx545_frame_progress(&old, &now));
	now.kicks = 1;
	now.render = old.render;
	assert(!sgx545_frame_progress(&old, &now));
	puts("SGX545 frame counter tests passed");
	return 0;
}
