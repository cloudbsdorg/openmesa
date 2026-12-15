/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (FORK-NOTES.md).
 *
 * The expected image of each case and the exact check (pixels.h).
 */
#include <string.h>

#include "pixels.h"

enum cover { COVER_OUT, COVER_TIE, COVER_IN };

/* The triangle's coverage of pixel (x, y): see the rules in pixels.h. */
static enum cover
triangle_cover(unsigned x, unsigned y)
{
	const unsigned edge = TRI_MAX + TRI_MIN;

	if (x < TRI_MIN || y < TRI_MIN)
		return (COVER_OUT);
	if (x + y + 1 < edge)
		return (COVER_IN);
	if (x + y + 1 == edge)
		return (COVER_TIE);
	return (COVER_OUT);
}

const char *
case_name(enum draw_case c)
{
	switch (c) {
	case CASE_TRIANGLE: return ("triangle");
	case CASE_QUAD: return ("quad");
	case CASE_DEPTH: return ("depth");
	default: return ("unknown");
	}
}

static void
expect_one(struct pix_expect *e, struct rgba want)
{
	e->want = want;
	e->alt = want;
	e->tie = false;
}

static void
expect_cover(struct pix_expect *e, enum cover cv, struct rgba in,
    struct rgba out)
{
	expect_one(e, cv == COVER_IN ? in : out);
	if (cv == COVER_TIE) {
		e->want = in;
		e->alt = out;
		e->tie = true;
	}
}

void
pixels_expected(enum draw_case c, unsigned x, unsigned y, struct pix_expect *e)
{
	enum cover cv = triangle_cover(x, y);

	switch (c) {
	case CASE_TRIANGLE:
		expect_cover(e, cv, COLOR_RED, COLOR_CLEAR);
		break;
	case CASE_QUAD:
		expect_one(e, COLOR_GREEN);
		break;
	case CASE_DEPTH:
		/* the blue triangle is nearer than the quad and shows; the red
		 * one is behind it and never does */
		expect_cover(e, cv, COLOR_BLUE, COLOR_GREEN);
		break;
	default:
		expect_one(e, COLOR_CLEAR);
		break;
	}
}

static bool
same(struct rgba a, struct rgba b)
{
	return (a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a);
}

enum pix_status
pixels_check(enum draw_case c, const uint8_t *image, size_t len,
    struct pix_report *rep)
{
	if (image == NULL || rep == NULL || len != FB_BYTES || c >= CASE_COUNT)
		return (PIX_BAD_ARGS);
	memset(rep, 0, sizeof(*rep));
	for (unsigned y = 0; y < FB_HEIGHT; y++) {
		for (unsigned x = 0; x < FB_WIDTH; x++) {
			const uint8_t *p = image +
			    ((size_t)y * FB_WIDTH + x) * FB_BYTES_PER_PIXEL;
			struct rgba got = { p[0], p[1], p[2], p[3] };
			struct pix_expect e;

			pixels_expected(c, x, y, &e);
			if (same(got, e.want) || (e.tie && same(got, e.alt)))
				continue;
			if (rep->shown < PIX_REPORT_MAX)
				rep->first[rep->shown++] = (struct pix_mismatch){
				    x, y, got, e.want, e.alt, e.tie };
			rep->bad++;
		}
	}
	return (rep->bad == 0 ? PIX_OK : PIX_MISMATCH);
}

/* The coordinates are the ones in pixels.h: TRI_MIN is 16, TRI_MAX is 48. */
static const struct pix_point triangle_points[] = {
	{ "inside", 24, 24 },
	{ "corner-in", 16, 16 },
	{ "left-edge-in", 16, 30 },
	{ "left-edge-out", 15, 30 },
	{ "top-edge-in", 30, 16 },
	{ "top-edge-out", 30, 15 },
	{ "slant-in", 31, 31 },
	{ "slant-tie", 31, 32 },
	{ "slant-out", 32, 32 },
	{ "outside", 60, 60 },
};

static const struct pix_point quad_points[] = {
	{ "corner-top-left", 0, 0 },
	{ "corner-top-right", 63, 0 },
	{ "corner-bottom-left", 0, 63 },
	{ "corner-bottom-right", 63, 63 },
	{ "centre", 32, 32 },
	{ "diagonal", 10, 10 },
};

const struct pix_point *
pixels_points(enum draw_case c, size_t *n)
{
	switch (c) {
	case CASE_TRIANGLE:
		*n = sizeof(triangle_points) / sizeof(triangle_points[0]);
		return (triangle_points);
	case CASE_QUAD:
		*n = sizeof(quad_points) / sizeof(quad_points[0]);
		return (quad_points);
	case CASE_DEPTH:
		/* the same places: blue in the triangle, green around it */
		*n = sizeof(triangle_points) / sizeof(triangle_points[0]);
		return (triangle_points);
	default:
		*n = 0;
		return (NULL);
	}
}
