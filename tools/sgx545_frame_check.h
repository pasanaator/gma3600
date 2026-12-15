/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SGX545_FRAME_CHECK_H
#define SGX545_FRAME_CHECK_H
#include <stdio.h>
#include <string.h>

struct sgx545_frame_stats {
	unsigned long long issued, ta, render, transfer, cleanup;
	unsigned kicks;
};

/* Parse the complete attribute. Missing fields or any job failure are fatal. */
static inline int sgx545_frame_parse(const char *line, unsigned kicks, struct sgx545_frame_stats *s)
{
	int used = 0;
	struct sgx545_frame_stats next = { .kicks = kicks };

	if (!line || !s || strpbrk(line, "+-") ||
	    sscanf(line, "enabled=1 issued=%llu ta_complete=%llu render_complete=%llu "
		   "transfer_complete=%llu cleanup_complete=%llu error=0%n",
		   &next.issued, &next.ta, &next.render, &next.transfer, &next.cleanup, &used) != 5 ||
	    !used || strcmp(line + used, "\n") || next.render > next.ta ||
	    next.ta > next.issued || next.transfer > next.issued - next.ta ||
	    next.cleanup != next.issued - next.ta - next.transfer)
		return -1;
	*s = next;
	return 0;
}

static inline int sgx545_frame_progress(const struct sgx545_frame_stats *a,
				       const struct sgx545_frame_stats *b)
{
	/* Compare independent counters over the same readback interval. The
	 * bridge serializes live client contexts. A mismatch fails closed. */
	return b->issued > a->issued && b->ta > a->ta && b->render > a->render &&
		b->render - a->render <= b->ta - a->ta &&
		b->transfer >= a->transfer && b->cleanup >= a->cleanup &&
		b->ta - a->ta == (unsigned)(b->kicks - a->kicks);
}
#endif
