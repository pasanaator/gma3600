// SPDX-License-Identifier: GPL-2.0-only
/* Internal fixed workload. No app-supplied commands, shaders or library names. */
#include "sgx545_gles.h"
#include "sgx545_frame_check.h"
#include <glob.h>
#include <unistd.h>

extern unsigned gma3600_sgx_render_kicks(void);
extern int drmOpen(const char *, const char *);
extern int drmCommandWriteRead(int, unsigned long, void *, unsigned long);
extern int drmClose(int);

static int ready(void)
{
	unsigned enabled = 0;
	int result, fd = drmOpen("psb", "pci:0000:00:02.0");

	if (fd < 0)
		return 0;
	result = drmCommandWriteRead(fd, 0x16, &enabled, sizeof(enabled));
	return !drmClose(fd) && !result && enabled == 1;
}

static int sample(const char *path, struct sgx545_frame_stats *s)
{
	FILE *file = fopen(path, "r");
	char line[256];
	int result = -1;

	if (!file)
		return -1;
	if (fgets(line, sizeof(line), file) && fgetc(file) == EOF && !ferror(file))
		result = sgx545_frame_parse(line, gma3600_sgx_render_kicks(), s);
	fclose(file);
	return result;
}

int main(int argc, char **argv)
{
	enum { W = 128, H = 96 };
	static unsigned char rgba[2][W * H * 4];
	struct sgx545_gles g;
	struct sgx545_frame_stats before, after;
	glob_t stats = {0};
	int result = 1;
	unsigned i;

	if (argc != 2 || strcmp(argv[1], "--verify-pbuffer") || geteuid() || !ready()) {
		fprintf(stderr, "Private SGX545 render bridge unavailable or unarmed\n");
		return 2;
	}
	if (glob("/sys/bus/auxiliary/devices/gma3600.sgx.*/render_stats", 0, NULL, &stats) ||
	    stats.gl_pathc != 1 || sample(stats.gl_pathv[0], &before)) {
		fprintf(stderr, "Missing or unhealthy SGX545 completion counters\n");
		goto done;
	}
	if (sgx545_gles_open(&g, W, H))
		goto done;
	fprintf(stderr, "GL_VENDOR=%s\nGL_RENDERER=%s\nGL_VERSION=%s\n", g.vendor, g.renderer, g.version);
	if (!strstr(g.renderer, "SGX") || !strstr(g.renderer, "545") ||
	    !strstr(g.version, "OpenGL ES")) {
		fprintf(stderr, "Unexpected GLES renderer\n");
		goto close;
	}
	for (i = 0; i < 2; i++) {
		if (sample(stats.gl_pathv[0], &before) ||
		    sgx545_gles_draw(&g, i, rgba[i], sizeof(rgba[i])) ||
		    sample(stats.gl_pathv[0], &after) ||
		    !sgx545_frame_progress(&before, &after) ||
		    sgx545_gles_validate(W, H, i, rgba[i], sizeof(rgba[i]))) {
			fprintf(stderr, "Frame %u failed readback or submission and fence checks\n", i);
			goto close;
		}
		fprintf(stderr, "frame=%u kicks=%u final_3d=%llu\n", i,
			after.kicks - before.kicks, after.render - before.render);
	}
	if (memcmp(rgba[0], rgba[1], sizeof(rgba[0])))
		result = 0;
close:
	sgx545_gles_close(&g);
	if (sample(stats.gl_pathv[0], &after))
		result = 1;
done:
	globfree(&stats);
	return result;
}
