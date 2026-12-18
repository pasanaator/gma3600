// SPDX-License-Identifier: GPL-2.0-only
/* Shared pbuffer and readback code. A pixel match alone cannot identify
 * the renderer or demonstrate hardware completion. */
#include "sgx545_gles.h"
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int fits(unsigned width, unsigned height, size_t bytes)
{
	return width >= 16 && height >= 16 && width <= INT_MAX && height <= INT_MAX &&
		width <= bytes / 4 / height;
}

static int gl_check(const char *operation)
{
	GLenum error = glGetError();

	if (error == GL_NO_ERROR)
		return 0;
	fprintf(stderr, "%s failed with GL error 0x%04x\n", operation, error);
	return -1;
}

void sgx545_gles_close(struct sgx545_gles *g)
{
	if (!g || g->display == EGL_NO_DISPLAY)
		return;
	if (g->context != EGL_NO_CONTEXT && eglGetCurrentContext() == g->context) {
		glUseProgram(0);
		if (g->program)
			glDeleteProgram(g->program);
		if (g->texture)
			glDeleteTextures(1, &g->texture);
		eglMakeCurrent(g->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
	}
	if (g->context != EGL_NO_CONTEXT)
		eglDestroyContext(g->display, g->context);
	if (g->surface != EGL_NO_SURFACE)
		eglDestroySurface(g->display, g->surface);
	eglTerminate(g->display);
	*g = (struct sgx545_gles){0};
}

int sgx545_gles_open(struct sgx545_gles *g, unsigned width, unsigned height)
{
	const EGLint config_attrs[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_RED_SIZE, 5, EGL_GREEN_SIZE, 6, EGL_BLUE_SIZE, 5, EGL_NONE
	};
	const EGLint ctx_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLint surface_attrs[] = { EGL_WIDTH, 0, EGL_HEIGHT, 0, EGL_NONE };
	EGLint count, w, h;
	EGLConfig config;
	const char *step = "eglGetDisplay";

	if (!g)
		return -1;
	*g = (struct sgx545_gles){0};
	if (!fits(width, height, SIZE_MAX)) {
		fprintf(stderr, "Invalid GLES2 pbuffer dimensions\n");
		return -1;
	}
	g->width = width;
	g->height = height;
	g->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (g->display == EGL_NO_DISPLAY)
		goto egl_fail;
	step = "eglInitialize";
	if (!eglInitialize(g->display, NULL, NULL))
		goto egl_fail;
	step = "eglBindAPI";
	if (!eglBindAPI(EGL_OPENGL_ES_API))
		goto egl_fail;
	step = "eglChooseConfig";
	if (!eglChooseConfig(g->display, config_attrs, &config, 1, &count))
		goto egl_fail;
	if (count != 1) {
		fprintf(stderr, "No EGL configuration supports a GLES2 RGB pbuffer\n");
		goto fail;
	}
	surface_attrs[1] = width;
	surface_attrs[3] = height;
	step = "eglCreatePbufferSurface";
	g->surface = eglCreatePbufferSurface(g->display, config, surface_attrs);
	if (g->surface == EGL_NO_SURFACE)
		goto egl_fail;
	step = "eglQuerySurface";
	if (!eglQuerySurface(g->display, g->surface, EGL_WIDTH, &w) ||
	    !eglQuerySurface(g->display, g->surface, EGL_HEIGHT, &h))
		goto egl_fail;
	if (w != (EGLint)width || h != (EGLint)height) {
		fprintf(stderr, "Unexpected EGL pbuffer dimensions %dx%d\n", w, h);
		goto fail;
	}
	step = "eglCreateContext";
	g->context = eglCreateContext(g->display, config, EGL_NO_CONTEXT, ctx_attrs);
	if (g->context == EGL_NO_CONTEXT)
		goto egl_fail;
	step = "eglMakeCurrent";
	if (!eglMakeCurrent(g->display, g->surface, g->surface, g->context))
		goto egl_fail;
	g->vendor = (const char *)glGetString(GL_VENDOR);
	g->renderer = (const char *)glGetString(GL_RENDERER);
	g->version = (const char *)glGetString(GL_VERSION);
	if (gl_check("glGetString") || !g->vendor || !*g->vendor || !g->renderer ||
	    !*g->renderer || !g->version || !*g->version) {
		fprintf(stderr, "Missing GLES2 context identity\n");
		goto fail;
	}
	return 0;

egl_fail:
	fprintf(stderr, "%s failed with EGL error 0x%04x\n", step, eglGetError());
fail:
	sgx545_gles_close(g);
	return -1;
}

static GLuint compile(GLenum type, const char *source)
{
	GLuint shader = glCreateShader(type);
	GLint ok = GL_FALSE;
	char log[512] = {0};

	if (!shader) {
		gl_check("glCreateShader");
		return 0;
	}
	glShaderSource(shader, 1, &source, NULL);
	glCompileShader(shader);
	glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		glGetShaderInfoLog(shader, sizeof(log), NULL, log);
		fprintf(stderr, "GLES2 %s shader compilation failed (%s)\n",
			type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
		glDeleteShader(shader);
		return 0;
	}
	return shader;
}

static int prepare_pattern(struct sgx545_gles *g)
{
	static const char vertex[] =
		"attribute vec2 position;\n"
		"uniform mat2 rotation;\n"
		"varying mediump vec2 uv;\n"
		"void main() {\n"
		"    gl_Position = vec4(position * 0.75, 0.0, 1.0);\n"
		"    uv = 0.5 + 0.5 * (rotation * position);\n"
		"}\n";
	static const char fragment[] =
		"precision mediump float;\n"
		"varying mediump vec2 uv;\n"
		"uniform sampler2D image;\n"
		"void main() { gl_FragColor = texture2D(image, uv); }\n";
	static const GLubyte texels[] = {
		255, 0, 0, 255,    0, 255, 0, 255,
		0, 0, 255, 255,    255, 255, 0, 255
	};
	GLuint vertex_shader = compile(GL_VERTEX_SHADER, vertex);
	GLuint fragment_shader = 0, program = 0, texture = 0;
	GLint ok = GL_FALSE, sampler;
	char log[512] = {0};

	if (!vertex_shader)
		return -1;
	fragment_shader = compile(GL_FRAGMENT_SHADER, fragment);
	if (!fragment_shader)
		goto fail;
	program = glCreateProgram();
	if (!program)
		goto fail;
	glAttachShader(program, vertex_shader);
	glAttachShader(program, fragment_shader);
	glBindAttribLocation(program, 0, "position");
	glLinkProgram(program);
	glGetProgramiv(program, GL_LINK_STATUS, &ok);
	if (!ok) {
		glGetProgramInfoLog(program, sizeof(log), NULL, log);
		fprintf(stderr, "GLES2 program link failed (%s)\n", log);
		goto fail;
	}
	g->rotation = glGetUniformLocation(program, "rotation");
	sampler = glGetUniformLocation(program, "image");
	if (g->rotation < 0 || sampler < 0) {
		fprintf(stderr, "Missing GLES2 pattern uniforms\n");
		goto fail;
	}
	glUseProgram(program);
	glUniform1i(sampler, 0);
	glActiveTexture(GL_TEXTURE0);
	glGenTextures(1, &texture);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
	if (gl_check("GLES2 texture setup") || !texture)
		goto fail;
	glDeleteShader(vertex_shader);
	glDeleteShader(fragment_shader);
	g->program = program;
	g->texture = texture;
	return 0;
fail:
	gl_check("GLES2 pattern setup");
	if (texture)
		glDeleteTextures(1, &texture);
	if (program) {
		glUseProgram(0);
		glDeleteProgram(program);
	}
	if (fragment_shader)
		glDeleteShader(fragment_shader);
	glDeleteShader(vertex_shader);
	return -1;
}

static int ready(struct sgx545_gles *g, const unsigned char *rgba, size_t bytes)
{
	if (!g || !rgba || !fits(g->width, g->height, bytes) ||
	    g->context == EGL_NO_CONTEXT || eglGetCurrentContext() != g->context ||
	    eglGetCurrentSurface(EGL_DRAW) != g->surface || eglGetCurrentSurface(EGL_READ) != g->surface) {
		fprintf(stderr, "Invalid GLES2 pbuffer or readback buffer\n");
		return 0;
	}
	return 1;
}

int sgx545_gles_read(struct sgx545_gles *g, unsigned char *rgba, size_t bytes)
{
	if (!ready(g, rgba, bytes))
		return -1;
	/* GLES2 glReadPixels into client memory already waits for the draw.
	 * Avoid a second synchronization point and a separate driver flush. */
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, g->width, g->height, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	return gl_check("GLES2 readback");
}

int sgx545_gles_draw(struct sgx545_gles *g, unsigned frame, unsigned char *rgba, size_t bytes)
{
	static const GLfloat positions[] = { -1,-1, 1,-1, -1,1, 1,1 };
	static const GLfloat rotations[][4] = {
		{ 1, 0, 0, 1 }, { 0, 1,-1, 0 }, {-1, 0, 0,-1 }, { 0,-1, 1, 0 }
	};

	if (!ready(g, rgba, bytes))
		return -1;
	if (!g->program && prepare_pattern(g))
		return -1;
	glViewport(0, 0, g->width, g->height);
	glDisable(GL_DITHER);
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glUseProgram(g->program);
	glUniformMatrix2fv(g->rotation, 1, GL_FALSE, rotations[frame % 4]);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, g->texture);
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, positions);
	glEnableVertexAttribArray(0);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	glDisableVertexAttribArray(0);
	if (gl_check("GLES2 textured draw"))
		return -1;
	return sgx545_gles_read(g, rgba, bytes);
}

int sgx545_gles_validate(unsigned width, unsigned height, unsigned frame,
			 const unsigned char *rgba, size_t bytes)
{
	/* Order is bottom left, bottom right, top left, top right. Avoid
	 * rasterization boundaries and use values exact even in RGB565. */
	static const unsigned char colors[][4] = {
		{255,0,0,255}, {0,255,0,255}, {0,0,255,255}, {255,255,0,255}, {0,0,0,255}
	};
	static const unsigned char expected[][4] = {
		{0,1,2,3}, {1,3,0,2}, {3,2,1,0}, {2,0,3,1}
	};
	unsigned i;

	if (!rgba || !fits(width, height, bytes)) {
		fprintf(stderr, "Invalid GLES2 validation buffer\n");
		return -1;
	}
	for (i = 0; i < 8; i++) {
		unsigned x = i < 4 ? width / 4 : 0;
		unsigned y = i < 4 ? height / 4 : 0;
		unsigned color = i < 4 ? expected[frame % 4][i] : 4;
		const unsigned char *pixel;

		if (i & 1) x = width - 1 - x;
		if (i & 2) y = height - 1 - y;
		pixel = rgba + ((size_t)y * width + x) * 4;
		if (memcmp(pixel, colors[color], 4)) {
			fprintf(stderr, "GLES2 frame %u pixel (%u,%u) was %u,%u,%u,%u\n",
				frame, x, y, pixel[0], pixel[1], pixel[2], pixel[3]);
			return -1;
		}
	}
	return 0;
}
