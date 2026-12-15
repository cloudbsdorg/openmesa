/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (FORK-NOTES.md).
 *
 * nvk-nvrm-draw: the first graphics work for NVK on libnvrm.  It makes a
 * device on the first Vulkan GPU and, for each case (a triangle, a
 * full-screen quad, a depth test) on each path (a render pass, dynamic
 * rendering), clears an offscreen 64 x 64 R8G8B8A8 image, draws into it with
 * a graphics pipeline, copies the image to a host-visible buffer, waits on a
 * fence and checks the pixels (pixels.h says which and how: inside, outside,
 * either side of an edge, and every other pixel).  Each step prints one JSON
 * Lines object (schema nvk-nvrm-draw/1) with the run, the step name, the
 * VkResult and, for a failure, the reason.  The last object is the verdict.
 *
 * usage: nvk-nvrm-draw [--submit-only] [--path renderpass|dynamic]
 *                      [--case triangle|quad|depth]
 *
 * Exit status: 0 every draw completed and every image is right (with
 * --submit-only: every draw completed), 1 a step failed, 2 there is no
 * Vulkan device, 3 the draws completed and an image is wrong, 4 a bad
 * command line.
 *
 * --submit-only: do not check the images.  libnvrm's fake backend runs no
 * NVK shaders: it faults the channel (error notifier 13), so on the fake the
 * first submit returns VK_ERROR_DEVICE_LOST.  Every step before that submit
 * (the device, the images, the pipelines of all runs, the recorded command
 * buffers) runs and is checked there ("make test": draw_faults_at_engine);
 * the completed draws and the image checks run only on the card.
 *
 * The shaders are the SPIR-V of draw.vert and draw.frag, kept as words in
 * a header that make build makes from the shaders (spv2h.sh).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "draw.h"

#define USAGE "usage: nvk-nvrm-draw [--submit-only] " \
	"[--path renderpass|dynamic] [--case triangle|quad|depth]\n"

struct options {
	bool submit_only;
	bool all_paths;
	enum path path;
	bool all_cases;
	enum draw_case c;
};

/* 0 when the command line is good; EXIT_USAGE and a message otherwise. */
static int
parse_args(int argc, char **argv, struct options *o)
{
	o->submit_only = false;
	o->all_paths = o->all_cases = true;
	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		const char *v = i + 1 < argc ? argv[i + 1] : NULL;

		if (strcmp(a, "--submit-only") == 0) {
			o->submit_only = true;
		} else if (strcmp(a, "--path") == 0 && v != NULL) {
			i++;
			o->all_paths = false;
			if (strcmp(v, "renderpass") == 0)
				o->path = PATH_RENDERPASS;
			else if (strcmp(v, "dynamic") == 0)
				o->path = PATH_DYNAMIC;
			else
				goto bad;
		} else if (strcmp(a, "--case") == 0 && v != NULL) {
			i++;
			o->all_cases = false;
			for (int c = 0; c <= CASE_COUNT; c++) {
				if (c == CASE_COUNT)
					goto bad;
				if (strcmp(v, case_name((enum draw_case)c)) == 0) {
					o->c = (enum draw_case)c;
					break;
				}
			}
		} else {
			goto bad;
		}
	}
	return (0);
bad:
	fputs(USAGE, stderr);
	return (EXIT_USAGE);
}

static void
plan_runs(struct state *st, const struct options *o)
{
	st->nruns = 0;
	for (int p = 0; p < PATH_COUNT; p++) {
		for (int c = 0; c < CASE_COUNT; c++) {
			if ((!o->all_paths && o->path != (enum path)p) ||
			    (!o->all_cases && o->c != (enum draw_case)c))
				continue;
			st->runs[st->nruns].p = (enum path)p;
			st->runs[st->nruns].c = (enum draw_case)c;
			st->nruns++;
		}
	}
}

/* Every run's images and pipeline, then every run's commands: all before
 * the first submit, so that what the fake can run is all run. */
static int
prepare(struct state *st)
{
	int rc = make_device(st);

	if (rc == 0)
		rc = make_shared(st);
	for (unsigned i = 0; rc == 0 && i < st->nruns; i++)
		rc = run_setup(st, &st->runs[i]);
	for (unsigned i = 0; rc == 0 && i < st->nruns; i++)
		rc = run_record(st, &st->runs[i]);
	report_run(NULL);
	return (rc);
}

int
main(int argc, char **argv)
{
	struct options o;
	struct state st;
	unsigned wrong = 0;
	int rc;

	rc = parse_args(argc, argv, &o);
	if (rc != 0)
		return (rc);
	memset(&st, 0, sizeof(st));
	plan_runs(&st, &o);
	rc = prepare(&st);
	if (rc != 0) {
		verdict(rc == EXIT_NO_DEVICE ? "no device" : "a step failed", false);
		return (rc);
	}
	for (unsigned i = 0; i < st.nruns; i++) {
		if (run_submit(&st, &st.runs[i]) != 0) {
			verdict("a step failed", false);
			return (EXIT_STEP_FAILED);
		}
		if (!o.submit_only)
			wrong += run_verify(&st, &st.runs[i]) != 0;
	}
	for (unsigned i = 0; i < st.nruns; i++)
		run_destroy(&st, &st.runs[i]);
	destroy_shared(&st);

	report_run(NULL);
	verdict(o.submit_only ? "draws completed" : wrong == 0 ?
	    "every draw made the image it should" :
	    "draws completed, an image is wrong", wrong == 0);
	return (wrong == 0 ? EXIT_DRAWN : EXIT_PIXELS_WRONG);
}
