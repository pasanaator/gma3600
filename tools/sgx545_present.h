/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SGX545_PRESENT_H
#define SGX545_PRESENT_H

#include <stddef.h>
#include <X11/Xlib.h>

/* Convert bottom-up glReadPixels(GL_RGBA, GL_UNSIGNED_BYTE) to top-down
 * little-endian XRGB8888. Byte pitches may differ. The image spans must be
 * disjoint. A negative errno leaves the destination untouched. */
int sgx545_rgba_to_xrgb(void *dst, size_t dst_bytes, size_t dst_pitch,
			const void *src, size_t src_bytes, size_t src_pitch,
			unsigned width, unsigned height);

/* Caller owns the existing default-visual window or matching pixmap and the
 * X connection. Zero means XPutImage was queued and flushed. X protocol
 * errors are asynchronous and use the application's Xlib error handler. */
int sgx545_present_rgba(Display *display, Drawable drawable,
			const void *src, size_t src_bytes, size_t src_pitch,
			unsigned width, unsigned height);

#endif
