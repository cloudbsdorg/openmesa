/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (FORK-NOTES.md).
 *
 * What nvk-nvrm-draw expects to find in the image it draws, and the check of
 * an image against that.  No Vulkan here: the check runs on an image made by
 * the CPU (pixels-test.c) as well as on one the card made.
 *
 * The framebuffer is FB_WIDTH x FB_HEIGHT, R8G8B8A8_UNORM, row 0 at the top.
 * A pixel (x, y) is the square from (x, y) to (x + 1, y + 1); its sample is
 * its centre, (x + 0.5, y + 0.5).  Every colour component is 0 or 255, which
 * a clear value or a shader output of 0.0 or 1.0 gives on every GPU, so the
 * comparison is exact.
 *
 * The triangle has the corners (TRI_MIN, TRI_MIN), (TRI_MAX, TRI_MIN) and
 * (TRI_MIN, TRI_MAX).  Its left edge (x = TRI_MIN) and top edge
 * (y = TRI_MIN) lie on pixel boundaries, so no sample is on them: a pixel is
 * in or out, exactly.  Its third edge, from (TRI_MAX, TRI_MIN) to
 * (TRI_MIN, TRI_MAX), is the line x + y = TRI_MAX + TRI_MIN, and the samples
 * with x + y + 1 = TRI_MAX + TRI_MIN lie exactly on it.  Rule for those
 * samples (the tie rule): Vulkan leaves the choice of which side owns a
 * sample on an edge to the implementation, so a tie pixel may hold the
 * triangle colour or what is behind it, and nothing else.  Every pixel with
 * x + y + 1 < TRI_MAX + TRI_MIN is inside, every one with more is outside.
 * The quad is two triangles that share their diagonal; the samples on it
 * are covered by one of the two, so the whole image is the quad colour (a
 * gap would show the clear colour).
 */
#ifndef NVK_NVRM_DRAW_PIXELS_H
#define NVK_NVRM_DRAW_PIXELS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FB_WIDTH		64u
#define FB_HEIGHT		64u
#define FB_BYTES_PER_PIXEL	4u
#define FB_BYTES		(FB_WIDTH * FB_HEIGHT * FB_BYTES_PER_PIXEL)

#define TRI_MIN			16u
#define TRI_MAX			48u

struct rgba {
	uint8_t r, g, b, a;
};

#define COLOR_CLEAR	((struct rgba){ 0, 0, 0, 255 })
#define COLOR_RED	((struct rgba){ 255, 0, 0, 255 })
#define COLOR_GREEN	((struct rgba){ 0, 255, 0, 255 })
#define COLOR_BLUE	((struct rgba){ 0, 0, 255, 255 })

/* One case is one clear and the draws that follow it (draw.c). */
enum draw_case {
	CASE_TRIANGLE,	/* clear, one red triangle */
	CASE_QUAD,	/* clear, one green full-screen quad */
	CASE_DEPTH,	/* green quad, blue triangle nearer, red triangle behind */
	CASE_COUNT
};

const char *case_name(enum draw_case c);

/* The pixel's colour: want, or alt as well when tie is set. */
struct pix_expect {
	struct rgba want;
	struct rgba alt;
	bool tie;
};

void pixels_expected(enum draw_case c, unsigned x, unsigned y,
    struct pix_expect *e);

enum pix_status {
	PIX_OK,
	PIX_MISMATCH,	/* at least one pixel is not what it should be */
	PIX_BAD_ARGS	/* no image, no report, or an image of the wrong size */
};

#define PIX_REPORT_MAX	4u

struct pix_mismatch {
	unsigned x, y;
	struct rgba got, want, alt;
	bool tie;
};

struct pix_report {
	unsigned bad;			/* pixels that are wrong */
	unsigned shown;			/* entries of first[] that are set */
	struct pix_mismatch first[PIX_REPORT_MAX];
};

/* Checks every pixel of the len bytes of image against pixels_expected. */
enum pix_status pixels_check(enum draw_case c, const uint8_t *image,
    size_t len, struct pix_report *rep);

/* Pixels chosen for the report: inside, outside, either side of an edge. */
struct pix_point {
	const char *name;
	unsigned x, y;
};

const struct pix_point *pixels_points(enum draw_case c, size_t *n);

#endif /* NVK_NVRM_DRAW_PIXELS_H */
