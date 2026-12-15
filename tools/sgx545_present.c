// SPDX-License-Identifier: GPL-2.0-only
/* CPU presentation for frames already rendered into an EGL surface. */
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <X11/Xutil.h>
#include "sgx545_present.h"

/* Padding on the last row need not be accessible. Check before multiplying. */
static size_t image_span(size_t bytes, size_t pitch, unsigned width, unsigned height)
{
	size_t row = (size_t)width * 4;

	if (!width || !height || row / 4 != width || pitch < row || bytes < row ||
	    height - 1 > (bytes - row) / pitch)
		return 0;
	return (height - 1) * pitch + row;
}

int sgx545_rgba_to_xrgb(void *dst, size_t dst_bytes, size_t dst_pitch,
			const void *src, size_t src_bytes, size_t src_pitch,
			unsigned width, unsigned height)
{
	size_t dlen = image_span(dst_bytes, dst_pitch, width, height);
	size_t slen = image_span(src_bytes, src_pitch, width, height);
	uintptr_t d = (uintptr_t)dst, s = (uintptr_t)src;
	unsigned y, x;

	if (!src || !dst || !dlen || !slen ||
	    dlen - 1 > UINTPTR_MAX - d || slen - 1 > UINTPTR_MAX - s ||
	    (s > d ? s - d < dlen : d - s < slen))
		return -EINVAL;

	for (y = 0; y < height; y++) {
		const unsigned char *in = (const unsigned char *)src + (height - y - 1) * src_pitch;
		unsigned char *out = (unsigned char *)dst + y * dst_pitch;

		for (x = 0; x < width; x++, in += 4, out += 4) {
			out[0] = in[2];
			out[1] = in[1];
			out[2] = in[0];
			out[3] = 255;
		}
	}
	return 0;
}

int sgx545_present_rgba(Display *display, Drawable drawable,
			const void *src, size_t src_bytes, size_t src_pitch,
			unsigned width, unsigned height)
{
	Window root;
	unsigned w, h, border, depth;
	int x, y, screen, ret;
	size_t bytes;
	Visual *visual;
	XImage *image;
	GC gc;

	/* XPutImage can split large images into requests with signed offsets. */
	if (!display || !drawable || !src || width > INT16_MAX || height > INT16_MAX ||
	    !image_span(src_bytes, src_pitch, width, height))
		return -EINVAL;
	screen = DefaultScreen(display);
	visual = DefaultVisual(display, screen);
	if (DefaultDepth(display, screen) != 24 || visual->class != TrueColor ||
	    visual->red_mask != 0xff0000 || visual->green_mask != 0xff00 ||
	    visual->blue_mask != 0xff || ImageByteOrder(display) != LSBFirst)
		return -ENOTSUP;
	if (!XGetGeometry(display, drawable, &root, &x, &y, &w, &h, &border, &depth))
		return -EIO;
	if (root != RootWindow(display, screen) || depth != 24)
		return -ENOTSUP;
	if (width != w || height != h)
		return -ESTALE;

	image = XCreateImage(display, visual, depth, ZPixmap, 0, NULL, w, h, 32, 0);
	if (!image)
		return -ENOMEM;
	ret = -ENOTSUP;
	if (image->bits_per_pixel != 32 || image->byte_order != LSBFirst ||
	    image->bytes_per_line < (int)w * 4 || (size_t)image->bytes_per_line > SIZE_MAX / h)
		goto done;
	bytes = (size_t)image->bytes_per_line * h;
	image->data = calloc(1, bytes);
	ret = -ENOMEM;
	if (!image->data)
		goto done;
	ret = sgx545_rgba_to_xrgb(image->data, bytes, image->bytes_per_line,
				  src, src_bytes, src_pitch, w, h);
	if (ret)
		goto done;

	/* An application may have changed its default GC's clip or raster op. */
	gc = XCreateGC(display, drawable, 0, NULL);
	if (!gc) {
		ret = -ENOMEM;
		goto done;
	}
	XPutImage(display, drawable, gc, image, 0, 0, 0, 0, w, h);
	XFreeGC(display, gc);
	XFlush(display);
done:
	XDestroyImage(image);
	return ret;
}
