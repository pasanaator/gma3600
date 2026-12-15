// SPDX-License-Identifier: GPL-2.0-only
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <X11/Xutil.h>
#include "sgx545_present.h"
#ifdef SGX545_TEST_GLES
#include <stdlib.h>
#include "sgx545_gles.h"
#endif

/* Width 3, height 2, 16-byte source pitch. No padding after the last row. */
static const unsigned char pixels[] = {
	18, 11, 10, 1, 29, 30, 11, 2, 40, 49, 12, 3, 221, 221, 221, 221,
	1, 2, 3, 0, 12, 21, 4, 1, 23, 40, 5, 2,
};

static void conversion(void)
{
	static const unsigned char expected[] = {
		3, 2, 1, 255, 4, 21, 12, 255, 5, 40, 23, 255,
		165, 165, 165, 165, 165, 165, 165, 165,
		10, 11, 18, 255, 11, 30, 29, 255, 12, 49, 40, 255,
	};
	unsigned char dst[sizeof(expected)], before[sizeof(expected)];

	memset(dst, 0xa5, sizeof(dst));
	assert(!sgx545_rgba_to_xrgb(dst, 32, 20, pixels, 28, 16, 3, 2));
	assert(!memcmp(expected, dst, sizeof(dst)));
	assert(!sgx545_rgba_to_xrgb(dst, 4, SIZE_MAX, pixels, 4, SIZE_MAX, 1, 1));
	assert(!memcmp(dst, expected + 20, 4));

	memset(dst, 0xa5, sizeof(dst));
	memcpy(before, dst, sizeof(dst));
	assert(sgx545_rgba_to_xrgb(dst, 31, 20, pixels, 28, 16, 3, 2) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(dst, 32, 20, pixels, 27, 16, 3, 2) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(dst, 32, 11, pixels, 28, 16, 3, 2) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(dst, 32, 20, pixels, 28, 11, 3, 2) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(dst, 32, 20, pixels, 28, 16, 0, 2) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(dst, 32, 20, pixels, 28, 16, 3, 0) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(dst, 32, SIZE_MAX, pixels, 28, 16, 3, 2) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(dst, 32, 20, pixels, 28, SIZE_MAX, 3, 2) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(dst, 32, 20, pixels, 28, 16, 0x40000001u, 1) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(dst, 32, 20, pixels, 28, 16, 1, UINT_MAX) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(dst, 32, 20, NULL, 28, 16, 3, 2) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(NULL, 32, 20, pixels, 28, 16, 3, 2) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(dst, 32, 20, dst + 1, 28, 16, 3, 2) == -EINVAL);
	assert(sgx545_rgba_to_xrgb(dst + 1, 28, 16, dst, 32, 20, 3, 2) == -EINVAL);
	assert(!memcmp(dst, before, sizeof(dst)));
}

static void padded_rows(void)
{
	unsigned char src[11 * 80], dst[sizeof(src)], reference[sizeof(src)];
	unsigned w, h, pad, x, y, i;

	for (i = 0; i < sizeof(src); i++)
		src[i] = (unsigned char)(i * 31 + 17);
	for (w = 1; w <= 17; w++)
		for (h = 1; h <= 11; h++)
			for (pad = 0; pad < 12; pad++) {
				unsigned p = 4 * w + pad, q = 4 * w + 11 - pad;

				memset(dst, 165, sizeof(dst));
				memset(reference, 165, sizeof(reference));
				for (y = 0; y < h; y++)
					for (x = 0; x < w; x++) {
						const unsigned char *rgb = src + y * p + x * 4;
						uint32_t pixel = 0xff000000U | (rgb[0] << 16) |
								 (rgb[1] << 8) | rgb[2];

						memcpy(reference + (h - 1 - y) * q + x * 4, &pixel, 4);
					}
				assert(!sgx545_rgba_to_xrgb(dst, (h - 1) * q + w * 4, q,
							    src, (h - 1) * p + w * 4, p, w, h));
				assert(!memcmp(dst, reference, sizeof(dst)));
			}
}

static void verify_drawable(Display *display, Drawable drawable)
{
	static const unsigned long expected[] = {
		0x010203, 0x0c1504, 0x172805,
		0x120b0a, 0x1d1e0b, 0x28310c,
	};
	XImage *readback;
	unsigned x, y;

	assert(!sgx545_present_rgba(display, drawable, pixels, sizeof(pixels), 16, 3, 2));
	readback = XGetImage(display, drawable, 0, 0, 3, 2, AllPlanes, ZPixmap);
	assert(readback);
	for (y = 0; y < 2; y++)
		for (x = 0; x < 3; x++)
			assert(XGetPixel(readback, x, y) == expected[3 * y + x]);
	XDestroyImage(readback);
}

static void x11(int depth)
{
	Display *display = XOpenDisplay(NULL);
	Window window;
	Pixmap pixmap;

	assert(display && DefaultDepth(display, DefaultScreen(display)) == depth);
	window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 3, 2, 0, 0, 0);
	XMapWindow(display, window);
	assert(sgx545_present_rgba(display, window, pixels, 27, 16, 3, 2) == -EINVAL);
	if (depth == 24) {
		verify_drawable(display, window);
		assert(sgx545_present_rgba(display, window, pixels, 28, 16, 2, 2) == -ESTALE);
		pixmap = XCreatePixmap(display, window, 3, 2, 24);
		verify_drawable(display, pixmap);
		XFreePixmap(display, pixmap);
		pixmap = XCreatePixmap(display, window, 3, 2, 1);
		assert(sgx545_present_rgba(display, pixmap, pixels, 28, 16, 3, 2) == -ENOTSUP);
		XFreePixmap(display, pixmap);
		puts("X11 window and pixmap readback passed");
	} else {
		assert(sgx545_present_rgba(display, window, pixels, 28, 16, 3, 2) == -ENOTSUP);
		puts("Unsupported X11 depth rejected");
	}
	XDestroyWindow(display, window);
	XCloseDisplay(display);
}

#ifdef SGX545_TEST_GLES
/* Host-only development check. Use a frame large enough for Xlib to split
 * XPutImage into multiple requests and verify the desktop's top-down view. */
static void present_gles(void)
{
	static const unsigned long quadrants[2][4] = {
		{0x0000ff, 0xffff00, 0xff0000, 0x00ff00},
		{0xff0000, 0x0000ff, 0x00ff00, 0xffff00},
	};
	enum { W = 512, H = 384, BYTES = W * H * 4 };
	struct sgx545_gles g = {0};
	unsigned char *rgba = malloc(BYTES);
	Display *display = XOpenDisplay(NULL);
	Window window;
	unsigned frame, x, y;

	assert(getenv("LIBGL_ALWAYS_SOFTWARE") && !strcmp(getenv("LIBGL_ALWAYS_SOFTWARE"), "1"));
	assert(getenv("EGL_PLATFORM") && !strcmp(getenv("EGL_PLATFORM"), "surfaceless"));
	assert(display && rgba);
	window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, W, H, 0, 0, 0);
	XMapWindow(display, window);
	assert(!sgx545_gles_open(&g, W, H));
	assert(strstr(g.vendor, "Mesa"));
	printf("Host-only GLES2 to Xvfb reference on %s\n", g.renderer);
	for (frame = 0; frame < 2; frame++) {
		XImage *readback;

		assert(!sgx545_gles_draw(&g, frame, rgba, BYTES));
		assert(!sgx545_gles_validate(W, H, frame, rgba, BYTES));
		assert(!sgx545_present_rgba(display, window, rgba, BYTES, W * 4, W, H));
		readback = XGetImage(display, window, 0, 0, W, H, AllPlanes, ZPixmap);
		assert(readback);
		for (y = 0; y < H; y++)
			for (x = 0; x < W; x++) {
				unsigned i = (x >= W / 2) + 2 * (y >= H / 2);
				unsigned long expected = 0;

				if (x >= W / 8 && x < 7 * W / 8 && y >= H / 8 && y < 7 * H / 8)
					expected = quadrants[frame][i];
				assert(XGetPixel(readback, x, y) == expected);
			}
		XDestroyImage(readback);
	}
	sgx545_gles_close(&g);
	XDestroyWindow(display, window);
	XCloseDisplay(display);
	free(rgba);
	puts("Both rotated frames passed X11 readback (software reference only)");
}
#endif

int main(int argc, char **argv)
{
	if (argc == 1) {
		conversion();
		padded_rows();
		puts("SGX presentation conversion passed 2,245 reference frames and boundary cases");
	} else if (argc == 2 && !strcmp(argv[1], "24")) {
		x11(24);
	} else if (argc == 2 && !strcmp(argv[1], "16")) {
		x11(16);
#ifdef SGX545_TEST_GLES
	} else if (argc == 2 && !strcmp(argv[1], "--gles")) {
		present_gles();
#endif
	} else {
		return 2;
	}
	return 0;
}
