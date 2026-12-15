/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (FORK-NOTES.md).
 *
 * The check of nvk-nvrm-draw's image (pixels.c) on images the CPU makes: each
 * case is green on a correct image under both ways a rasterizer may resolve a
 * sample on an edge, and red on an image with one thing wrong.  No GPU, no
 * Vulkan.  The CPU rasterizer here is a second, independent statement of the
 * rules (edge functions on doubled coordinates), not a copy of pixels.c.
 *
 * Exit status: 0 every check held, 1 a check failed.
 */
#include <stdio.h>
#include <string.h>

#include "pixels.h"

static unsigned checks, failures;

#define CHECK(cond, what) \
	do { \
		checks++; \
		if (!(cond)) { \
			failures++; \
			printf("FAIL %s (line %d)\n", what, __LINE__); \
		} \
	} while (0)

enum tie_policy { TIE_COVER, TIE_SKIP };

struct image {
	uint8_t px[FB_BYTES];
	float depth[FB_WIDTH * FB_HEIGHT];
};

struct point2 {
	int x, y;	/* pixels */
};

static void
clear(struct image *im, struct rgba c, float depth)
{
	for (unsigned i = 0; i < FB_WIDTH * FB_HEIGHT; i++) {
		memcpy(im->px + i * FB_BYTES_PER_PIXEL, &c, sizeof(c));
		im->depth[i] = depth;
	}
}

/* The edge function of a to b at the sample (px, py), all in half pixels. */
static long
edge(struct point2 a, struct point2 b, long px, long py)
{
	return ((long)(b.x - a.x) * 2 * (py - 2L * a.y) -
	    (long)(b.y - a.y) * 2 * (px - 2L * a.x));
}

/* One triangle with a depth test (LESS) when depth_test is set. */
static void
draw_tri(struct image *im, struct point2 v0, struct point2 v1, struct point2 v2,
    struct rgba c, float z, bool depth_test, enum tie_policy tp)
{
	long area = edge(v0, v1, 2L * v2.x, 2L * v2.y);

	for (unsigned y = 0; y < FB_HEIGHT; y++) {
		for (unsigned x = 0; x < FB_WIDTH; x++) {
			long px = 2L * x + 1, py = 2L * y + 1;
			long e0 = edge(v0, v1, px, py) * (area < 0 ? -1 : 1);
			long e1 = edge(v1, v2, px, py) * (area < 0 ? -1 : 1);
			long e2 = edge(v2, v0, px, py) * (area < 0 ? -1 : 1);
			bool in = e0 > 0 && e1 > 0 && e2 > 0;
			bool on = e0 >= 0 && e1 >= 0 && e2 >= 0;
			unsigned i = y * FB_WIDTH + x;

			if (!(in || (on && tp == TIE_COVER)))
				continue;
			if (depth_test && !(z < im->depth[i]))
				continue;
			memcpy(im->px + i * FB_BYTES_PER_PIXEL, &c, sizeof(c));
			im->depth[i] = z;
		}
	}
}

static void
draw_triangle(struct image *im, struct rgba c, float z, bool dt,
    enum tie_policy tp)
{
	draw_tri(im, (struct point2){ TRI_MIN, TRI_MIN },
	    (struct point2){ TRI_MAX, TRI_MIN },
	    (struct point2){ TRI_MIN, TRI_MAX }, c, z, dt, tp);
}

static void
draw_quad(struct image *im, struct rgba c, float z, bool dt,
    enum tie_policy tp)
{
	struct point2 a = { 0, 0 }, b = { FB_WIDTH, 0 };
	struct point2 d = { FB_WIDTH, FB_HEIGHT }, e = { 0, FB_HEIGHT };

	draw_tri(im, a, b, d, c, z, dt, tp);
	draw_tri(im, a, d, e, c, z, dt, tp);
}

/* tp settles the samples on the triangle's slant, qp those on the quad's
 * diagonal (the quad's two triangles must not both give them up). */
static void
make_with(struct image *im, enum draw_case c, enum tie_policy tp,
    enum tie_policy qp)
{
	clear(im, COLOR_CLEAR, 1.0f);
	switch (c) {
	case CASE_TRIANGLE:
		draw_triangle(im, COLOR_RED, 0.5f, false, tp);
		break;
	case CASE_QUAD:
		draw_quad(im, COLOR_GREEN, 0.5f, false, qp);
		break;
	default:
		draw_quad(im, COLOR_GREEN, 0.5f, true, qp);
		draw_triangle(im, COLOR_BLUE, 0.25f, true, tp);
		draw_triangle(im, COLOR_RED, 0.75f, true, tp);
		break;
	}
}

static void
make(struct image *im, enum draw_case c, enum tie_policy tp)
{
	make_with(im, c, tp, TIE_COVER);
}

static void
put(struct image *im, unsigned x, unsigned y, struct rgba c)
{
	memcpy(im->px + ((size_t)y * FB_WIDTH + x) * FB_BYTES_PER_PIXEL, &c,
	    sizeof(c));
}

static enum pix_status
run(enum draw_case c, const struct image *im, struct pix_report *rep)
{
	return (pixels_check(c, im->px, FB_BYTES, rep));
}

/* A correct image is accepted whichever way the rasterizer settles ties. */
static void
test_green(void)
{
	static struct image im;
	struct pix_report rep;

	for (int c = 0; c < CASE_COUNT; c++) {
		for (int tp = TIE_COVER; tp <= TIE_SKIP; tp++) {
			make(&im, (enum draw_case)c, (enum tie_policy)tp);
			CHECK(run((enum draw_case)c, &im, &rep) == PIX_OK &&
			    rep.bad == 0, case_name((enum draw_case)c));
		}
	}
}

/* One pixel wrong, in each kind of place, is found, and found where it is. */
static void
test_one_pixel(enum draw_case c, unsigned x, unsigned y, struct rgba with,
    const char *what)
{
	static struct image im;
	struct pix_report rep;

	make(&im, c, TIE_COVER);
	put(&im, x, y, with);
	CHECK(run(c, &im, &rep) == PIX_MISMATCH && rep.bad == 1 &&
	    rep.shown == 1 && rep.first[0].x == x && rep.first[0].y == y, what);
}

static void
test_red(void)
{
	static struct image im;
	struct pix_report rep;

	test_one_pixel(CASE_TRIANGLE, 24, 24, COLOR_CLEAR, "inside pixel clear");
	test_one_pixel(CASE_TRIANGLE, 60, 60, COLOR_RED, "outside pixel red");
	test_one_pixel(CASE_TRIANGLE, 15, 30, COLOR_RED, "left edge, one out");
	test_one_pixel(CASE_TRIANGLE, 16, 30, COLOR_CLEAR, "left edge, one in");
	test_one_pixel(CASE_TRIANGLE, 30, 15, COLOR_RED, "top edge, one out");
	test_one_pixel(CASE_TRIANGLE, 30, 16, COLOR_CLEAR, "top edge, one in");
	test_one_pixel(CASE_TRIANGLE, 32, 32, COLOR_RED, "slant, one out");
	test_one_pixel(CASE_TRIANGLE, 31, 31, COLOR_CLEAR, "slant, one in");
	test_one_pixel(CASE_TRIANGLE, 31, 32, COLOR_GREEN, "tie pixel, third colour");
	test_one_pixel(CASE_TRIANGLE, 24, 24, (struct rgba){ 255, 0, 0, 254 },
	    "alpha off by one");
	test_one_pixel(CASE_TRIANGLE, 24, 24, (struct rgba){ 254, 0, 0, 255 },
	    "red off by one");
	test_one_pixel(CASE_QUAD, 0, 63, COLOR_CLEAR, "quad corner clear");
	test_one_pixel(CASE_QUAD, 63, 0, COLOR_RED, "quad corner wrong colour");
	test_one_pixel(CASE_DEPTH, 24, 24, COLOR_RED, "depth: red shows in front");
	test_one_pixel(CASE_DEPTH, 60, 60, COLOR_BLUE, "depth: blue outside");
	test_one_pixel(CASE_DEPTH, 31, 32, COLOR_RED, "depth: tie pixel red");

	/* a triangle one pixel to the right */
	clear(&im, COLOR_CLEAR, 1.0f);
	draw_tri(&im, (struct point2){ TRI_MIN + 1, TRI_MIN },
	    (struct point2){ TRI_MAX + 1, TRI_MIN },
	    (struct point2){ TRI_MIN + 1, TRI_MAX }, COLOR_RED, 0.5f, false,
	    TIE_COVER);
	CHECK(run(CASE_TRIANGLE, &im, &rep) == PIX_MISMATCH && rep.bad > 2,
	    "triangle shifted by a pixel");

	/* no depth test: the red triangle behind shows over the blue one */
	clear(&im, COLOR_CLEAR, 1.0f);
	draw_quad(&im, COLOR_GREEN, 0.5f, false, TIE_COVER);
	draw_triangle(&im, COLOR_BLUE, 0.25f, false, TIE_COVER);
	draw_triangle(&im, COLOR_RED, 0.75f, false, TIE_COVER);
	CHECK(run(CASE_DEPTH, &im, &rep) == PIX_MISMATCH && rep.bad > 100,
	    "depth: no depth test");

	/* an image of one case is not the image of another */
	make(&im, CASE_TRIANGLE, TIE_COVER);
	CHECK(run(CASE_QUAD, &im, &rep) == PIX_MISMATCH, "triangle is not a quad");
	CHECK(run(CASE_DEPTH, &im, &rep) == PIX_MISMATCH,
	    "triangle is not depth");
	make(&im, CASE_QUAD, TIE_COVER);
	CHECK(run(CASE_TRIANGLE, &im, &rep) == PIX_MISMATCH,
	    "quad is not a triangle");

	/* a cleared image (the draw never ran) */
	clear(&im, COLOR_CLEAR, 1.0f);
	CHECK(run(CASE_TRIANGLE, &im, &rep) == PIX_MISMATCH && rep.bad > 100 &&
	    rep.shown == PIX_REPORT_MAX, "nothing drawn");
}

/* Two triangles that leave their shared diagonal uncovered leave a gap. */
static void
test_quad_gap(void)
{
	static struct image im;
	struct pix_report rep;

	make_with(&im, CASE_QUAD, TIE_COVER, TIE_SKIP);
	CHECK(run(CASE_QUAD, &im, &rep) == PIX_MISMATCH &&
	    rep.bad == FB_WIDTH, "quad gap on the diagonal");
	CHECK(rep.first[0].x == rep.first[0].y, "the gap is on the diagonal");
}

static void
test_bad_args(void)
{
	static struct image im;
	struct pix_report rep;

	make(&im, CASE_TRIANGLE, TIE_COVER);
	CHECK(pixels_check(CASE_TRIANGLE, NULL, FB_BYTES, &rep) == PIX_BAD_ARGS,
	    "no image");
	CHECK(pixels_check(CASE_TRIANGLE, im.px, FB_BYTES, NULL) == PIX_BAD_ARGS,
	    "no report");
	CHECK(pixels_check(CASE_TRIANGLE, im.px, FB_BYTES - 1, &rep) == PIX_BAD_ARGS,
	    "image one byte short");
	CHECK(pixels_check(CASE_TRIANGLE, im.px, FB_BYTES + 1, &rep) == PIX_BAD_ARGS,
	    "image one byte long");
	CHECK(pixels_check(CASE_TRIANGLE, im.px, 0, &rep) == PIX_BAD_ARGS,
	    "empty image");
	CHECK(pixels_check(CASE_COUNT, im.px, FB_BYTES, &rep) == PIX_BAD_ARGS,
	    "case out of range");
}

/* The model: 32 tie pixels, in the places the rules name; the chosen points
 * are in the image and say what they say. */
static void
test_model(void)
{
	struct pix_expect e;
	unsigned ties = 0, red = 0;
	size_t n;

	for (unsigned y = 0; y < FB_HEIGHT; y++) {
		for (unsigned x = 0; x < FB_WIDTH; x++) {
			pixels_expected(CASE_TRIANGLE, x, y, &e);
			ties += e.tie;
			red += (!e.tie && e.want.r == 255);
		}
	}
	CHECK(ties == TRI_MAX - TRI_MIN, "the slant has one tie pixel per row");
	/* rows TRI_MIN.. hold TRI_MAX - TRI_MIN - 1 - k inside pixels */
	CHECK(red == (TRI_MAX - TRI_MIN - 1) * (TRI_MAX - TRI_MIN) / 2,
	    "triangle area in pixels");

	for (int c = 0; c < CASE_COUNT; c++) {
		const struct pix_point *p = pixels_points((enum draw_case)c, &n);

		CHECK(p != NULL && n > 0, "points of a case");
		for (size_t i = 0; p != NULL && i < n; i++) {
			bool is_tie_name = strstr(p[i].name, "tie") != NULL;

			CHECK(p[i].x < FB_WIDTH && p[i].y < FB_HEIGHT,
			    p[i].name);
			pixels_expected((enum draw_case)c, p[i].x, p[i].y, &e);
			if (c != CASE_QUAD)
				CHECK(e.tie == is_tie_name, p[i].name);
		}
	}
	CHECK(pixels_points(CASE_COUNT, &n) == NULL && n == 0,
	    "no points for no case");
	CHECK(strcmp(case_name(CASE_COUNT), "unknown") == 0, "no name for no case");
}

int
main(void)
{
	test_green();
	test_red();
	test_quad_gap();
	test_bad_args();
	test_model();
	printf("pixels-test: %u checks, %u failed\n", checks, failures);
	return (failures == 0 ? 0 : 1);
}
