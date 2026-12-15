/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SGX545_GLES_H
#define SGX545_GLES_H

#include <stddef.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

/* One private pbuffer on a dedicated renderer thread. The GL strings are
 * owned by its context. Use open, draw/read and close on the same thread. */
struct sgx545_gles {
	EGLDisplay display;
	EGLSurface surface;
	EGLContext context;
	const char *renderer, *vendor, *version;
	unsigned width, height;
	GLuint program, texture;
	GLint rotation;
};

int sgx545_gles_open(struct sgx545_gles *g, unsigned width, unsigned height);
void sgx545_gles_close(struct sgx545_gles *g);

/* Tightly packed RGBA8 starting with the bottom row. Read waits for
 * rendering to finish. Draw renders a textured test pattern and reads it. */
int sgx545_gles_read(struct sgx545_gles *g, unsigned char *rgba, size_t bytes);
int sgx545_gles_draw(struct sgx545_gles *g, unsigned frame, unsigned char *rgba, size_t bytes);
int sgx545_gles_validate(unsigned width, unsigned height, unsigned frame,
			 const unsigned char *rgba, size_t bytes);

#endif
