// SPDX-License-Identifier: GPL-2.0-only
/* Native X11 EGL check. Keep the context alive while the parent samples
 * this process's DRM file descriptors before and after each draw.
 */
#include "sgx545_gles.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int checkpoint(char stage)
{
	return putchar(stage) == EOF || fflush(stdout) || getchar() != stage;
}

int main(void)
{
	enum { W = 128, H = 96 };
	static unsigned char pixels[2][W * H * 4];
	struct sgx545_gles g;
	unsigned int i;
	int result = 1;

	if (!geteuid() || sgx545_gles_open(&g, W, H))
		return 1;
	fprintf(stderr, "%s / %s / %s\n", g.vendor, g.renderer, g.version);
	if (strcmp(g.renderer, "PowerVR SGX545") || strncmp(g.version, "OpenGL ES ", 10))
		goto close;
	glFinish();
	if (glGetError() != GL_NO_ERROR || checkpoint('R'))
		goto close;
	for (i = 0; i < 2; i++) {
		if (sgx545_gles_draw(&g, i, pixels[i], sizeof(pixels[i])) ||
		    sgx545_gles_validate(W, H, i, pixels[i], sizeof(pixels[i])) ||
		    (i && !memcmp(pixels[0], pixels[1], sizeof(pixels[0]))) ||
		    checkpoint('0' + i))
			goto close;
	}
	result = 0;
close:
	sgx545_gles_close(&g);
	return result;
}
