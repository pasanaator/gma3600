// SPDX-License-Identifier: GPL-2.0-only
/* Development-only Mesa reference for the pbuffer and GLES2 shader path.
 * This binary cannot validate SGX execution. Never use Intel libraries here. */
#include "sgx545_gles.h"
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void exercise(unsigned w, unsigned h)
{
	size_t bytes = (size_t)w * h * 4;
	unsigned char *buf = malloc(bytes + 2), *capture = malloc(bytes);
	struct sgx545_gles g = {0};
	unsigned frame;

	assert(buf && capture);
	memset(buf, 0x5a, bytes + 2);
	assert(!sgx545_gles_open(&g, w, h));
	printf("GLES2 development reference %s / %s / %s\n", g.vendor, g.renderer, g.version);
	assert(strstr(g.vendor, "Mesa") && strstr(g.version, "OpenGL ES"));
	assert(sgx545_gles_draw(&g, 0, buf + 1, bytes - 1) == -1);
	assert(sgx545_gles_read(&g, NULL, bytes) == -1);
	for (frame = 0; frame < 5; frame++) {
		assert(!sgx545_gles_draw(&g, frame, buf + 1, bytes));
		assert(!sgx545_gles_validate(w, h, frame, buf + 1, bytes));
		assert(buf[0] == 0x5a && buf[bytes + 1] == 0x5a);
		assert(!sgx545_gles_read(&g, capture, bytes));
		assert(!memcmp(buf + 1, capture, bytes));
	}
	assert(sgx545_gles_validate(w, h, 1, capture, bytes) == -1);
	assert(sgx545_gles_validate(w, h, 4, capture, bytes - 1) == -1);
	capture[0] ^= 0xff;
	assert(sgx545_gles_validate(w, h, 4, capture, bytes) == -1);
	assert(eglMakeCurrent(g.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
	assert(sgx545_gles_read(&g, buf + 1, bytes) == -1);
	assert(eglMakeCurrent(g.display, g.surface, g.surface, g.context));
	sgx545_gles_close(&g);
	assert(!g.renderer && !g.context && !g.surface && !g.display);
	assert(sgx545_gles_read(&g, buf + 1, bytes) == -1);
	sgx545_gles_close(&g);
	free(capture);
	free(buf);
}

int main(void)
{
	struct sgx545_gles g = {0};

	assert(getenv("LIBGL_ALWAYS_SOFTWARE") && !strcmp(getenv("LIBGL_ALWAYS_SOFTWARE"), "1"));
	assert(getenv("EGL_PLATFORM") && !strcmp(getenv("EGL_PLATFORM"), "surfaceless"));
	fputs("Testing rejection of invalid sizes, stale frames, corrupt pixels and missing contexts\n", stderr);
	assert(sgx545_gles_open(&g, 0, 0) == -1);
	assert(sgx545_gles_open(&g, UINT_MAX, UINT_MAX) == -1);
	exercise(16, 16);
	exercise(67, 41);
	puts("PASS GLES2 development reference only, no SGX hardware tested");
	return 0;
}
