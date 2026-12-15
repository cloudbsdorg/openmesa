/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (FORK-NOTES.md).
 *
 * nvk-nvrm-draw: what the files of the test share (main.c).
 */
#ifndef NVK_NVRM_DRAW_H
#define NVK_NVRM_DRAW_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

#include "pixels.h"

#define SCHEMA		"nvk-nvrm-draw/1"

/* The exit status (the numbers of nvk-nvrm-compute, the test-boot kit reads
 * them). */
enum exit_code {
	EXIT_DRAWN = 0,		/* every draw completed and every image is right */
	EXIT_STEP_FAILED = 1,	/* a step failed: its reason is in the output */
	EXIT_NO_DEVICE = 2,	/* there is no Vulkan device */
	EXIT_PIXELS_WRONG = 3,	/* the draws completed and an image is wrong */
	EXIT_USAGE = 4		/* a bad command line */
};

/* How a case renders: a render pass and a framebuffer, or dynamic rendering. */
enum path {
	PATH_RENDERPASS,
	PATH_DYNAMIC,
	PATH_COUNT
};

#define RUN_COUNT	(PATH_COUNT * CASE_COUNT)
#define RUN_LABEL_MAX	48u

#define COLOR_FORMAT	VK_FORMAT_R8G8B8A8_UNORM
#define DEPTH_FORMAT	VK_FORMAT_D32_SFLOAT
#define FENCE_TIMEOUT_NS	(30ull * 1000000000ull)
#define UNWRITTEN_BYTE	0xee	/* the readback buffer before the GPU wrote it */

#define HEX_COLOR_LEN		9u	/* "rrggbbaa" and its terminating NUL */
#define ATTACH_COLOR_ONLY	1u	/* attachments of a case: the colour image */
#define ATTACH_COLOR_DEPTH	2u	/* the colour image and the depth image */
#define SHADER_STAGES		2u	/* vertex and fragment */
#define RP_DEPENDENCIES		2u	/* into the pass, out of it to the copy */
#define DRAWS_MAX		3u	/* the most draws of one case */
/* the depths of the draws: all in front of the clear, three apart */
#define Z_NEAR			0.25f
#define Z_MID			0.5f
#define Z_FAR			0.75f
#define DEPTH_CLEAR		1.0f	/* the far plane: the depth test is LESS */
#define COLOR_COMPONENT_MAX	255.0f	/* a component of 255 is a float 1.0 */

/* The vertices of draw.vert: the triangle is 0..2, the quad 3..8. */
#define TRI_FIRST_VERTEX	0u
#define TRI_VERTEX_COUNT	3u
#define QUAD_FIRST_VERTEX	3u
#define QUAD_VERTEX_COUNT	6u

/* The push constant block of draw.vert and draw.frag: vec4 color, float z. */
struct push {
	float color[4];
	float z;
};

/* The objects of one run (one case on one path), made by run_setup. */
struct run {
	enum draw_case c;
	enum path p;
	char label[RUN_LABEL_MAX];
	VkImage color, depth;
	VkDeviceMemory color_mem, depth_mem;
	VkImageView color_view, depth_view;
	VkRenderPass rp;
	VkFramebuffer fb;
	VkPipeline pipe;
	VkCommandBuffer cb;
};

/* Everything the steps make, so each step is a function of its own. */
struct state {
	VkInstance inst;
	VkPhysicalDevice pd;
	VkDevice dev;
	VkQueue queue;
	int family;
	VkPhysicalDeviceMemoryProperties mp;
	bool dynamic;		/* the device has dynamic rendering */
	VkShaderModule vs, fs;
	VkPipelineLayout pl;
	VkCommandPool cp;
	VkBuffer rb;		/* the readback buffer */
	VkDeviceMemory rb_mem;
	uint8_t *rb_map;
	bool rb_coherent;
	VkFence fence;
	struct run runs[RUN_COUNT];
	unsigned nruns;
};

/* The reason of a step that has no cause of its own to name. */
#define DRIVER_REASON \
	"the driver returned this result: its log lines on stderr name the " \
	"libnvrm call and the RM status that caused it"

/* report.c: one JSON Lines object per step, and the verdict. */
const char *result_name(VkResult r);
void report_run(const char *label);
int step(const char *name, VkResult r, const char *reason);
void report_object(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void verdict(const char *what, bool ok);
const char *report_failed_step(void);

/* A step that failed prints itself and returns 1 from the function that
 * made it. */
#define STEP(name, expr, reason) \
	do { \
		VkResult r_ = (expr); \
		if (step(name, r_, reason) != 0) \
			return (1); \
	} while (0)

/* device.c: the device, the shaders, the readback buffer. */
int make_device(struct state *st);
int make_shared(struct state *st);
int find_memory(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits,
    VkMemoryPropertyFlags want);
void destroy_shared(struct state *st);

/* run.c: one run's images, render pass, framebuffer and pipeline. */
int run_setup(struct state *st, struct run *r);
void run_destroy(struct state *st, struct run *r);

/* record.c: the command buffer of a run, its submit and its check. */
int run_record(struct state *st, struct run *r);
int run_submit(struct state *st, struct run *r);
unsigned run_verify(struct state *st, const struct run *r);

#endif /* NVK_NVRM_DRAW_H */
