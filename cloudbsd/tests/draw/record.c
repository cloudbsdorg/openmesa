/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (FORK-NOTES.md).
 *
 * nvk-nvrm-draw: the command buffer of a run (clear, draws, copy to the
 * readback buffer), its submit and wait, and the check of the image.
 */
#include <stdio.h>
#include <string.h>

#include "draw.h"

/* One draw: the colour and the depth in the push constants, and which of
 * the nine vertices of draw.vert. */
struct draw {
	struct rgba color;
	float z;
	uint32_t first_vertex, vertex_count;
};

/* The draws of a case (draw.vert: the triangle is 0..2, the quad 3..8).
 * The depth case draws the quad at depth 0.5, the blue triangle in front of
 * it (0.25) and the red one behind it (0.75): with the depth test the red
 * one is never seen, and drawn last it would be if the test did nothing. */
static unsigned
draws_of(enum draw_case c, struct draw out[DRAWS_MAX])
{
	const struct draw tri_red = { COLOR_RED, Z_MID, TRI_FIRST_VERTEX,
	    TRI_VERTEX_COUNT };
	const struct draw quad_green = { COLOR_GREEN, Z_MID, QUAD_FIRST_VERTEX,
	    QUAD_VERTEX_COUNT };
	const struct draw tri_blue_near = { COLOR_BLUE, Z_NEAR, TRI_FIRST_VERTEX,
	    TRI_VERTEX_COUNT };
	const struct draw tri_red_far = { COLOR_RED, Z_FAR, TRI_FIRST_VERTEX,
	    TRI_VERTEX_COUNT };

	switch (c) {
	case CASE_TRIANGLE:
		out[0] = tri_red;
		return (1);
	case CASE_QUAD:
		out[0] = quad_green;
		return (1);
	default:
		out[0] = quad_green;
		out[1] = tri_blue_near;
		out[2] = tri_red_far;
		return (3);
	}
}

static void
float4(float f[4], struct rgba c)
{
	f[0] = c.r / COLOR_COMPONENT_MAX;
	f[1] = c.g / COLOR_COMPONENT_MAX;
	f[2] = c.b / COLOR_COMPONENT_MAX;
	f[3] = c.a / COLOR_COMPONENT_MAX;
}

/* One image layout change and the dependency that goes with it. */
struct barrier {
	VkImage image;
	VkImageAspectFlags aspect;
	VkImageLayout from, to;
	VkPipelineStageFlags src_stage, dst_stage;
	VkAccessFlags src_access, dst_access;
};

static void
image_barrier(VkCommandBuffer cb, const struct barrier *d)
{
	VkImageMemoryBarrier b = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		.srcAccessMask = d->src_access,
		.dstAccessMask = d->dst_access,
		.oldLayout = d->from,
		.newLayout = d->to,
		.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
		.image = d->image,
		.subresourceRange = { d->aspect, 0, 1, 0, 1 },
	};

	vkCmdPipelineBarrier(cb, d->src_stage, d->dst_stage, 0, 0, NULL, 0, NULL,
	    1, &b);
}

static void
begin_dynamic(const struct run *r, VkClearValue clears[ATTACH_COLOR_DEPTH])
{
	VkRenderingAttachmentInfo color = {
		.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
		.imageView = r->color_view,
		.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
		.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
		.storeOp = VK_ATTACHMENT_STORE_OP_STORE,
		.clearValue = clears[0],
	};
	VkRenderingAttachmentInfo depth = {
		.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
		.imageView = r->depth_view,
		.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
		.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
		.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
		.clearValue = clears[1],
	};
	VkRenderingInfo ri = {
		.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
		.renderArea = { { 0, 0 }, { FB_WIDTH, FB_HEIGHT } },
		.layerCount = 1,
		.colorAttachmentCount = 1,
		.pColorAttachments = &color,
		.pDepthAttachment = r->c == CASE_DEPTH ? &depth : NULL,
	};

	vkCmdBeginRendering(r->cb, &ri);
}

static void
draw_all(const struct state *st, const struct run *r)
{
	struct draw d[DRAWS_MAX];
	unsigned n = draws_of(r->c, d);

	for (unsigned i = 0; i < n; i++) {
		struct push pc = { .z = d[i].z };

		float4(pc.color, d[i].color);
		vkCmdPushConstants(r->cb, st->pl, VK_SHADER_STAGE_VERTEX_BIT |
		    VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
		vkCmdDraw(r->cb, d[i].vertex_count, 1, d[i].first_vertex, 0);
	}
}

/* The render pass ends with the colour image ready to be copied from.  On
 * the dynamic path the layout changes are barriers of ours. */
static void
render(const struct state *st, const struct run *r)
{
	VkClearValue clears[ATTACH_COLOR_DEPTH] = {
		{ .color = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } } },	/* COLOR_CLEAR */
		{ .depthStencil = { DEPTH_CLEAR, 0 } },
	};
	const VkPipelineStageFlags depth_stages =
	    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
	    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;

	if (r->p == PATH_RENDERPASS) {
		VkRenderPassBeginInfo rpb = {
			.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
			.renderPass = r->rp,
			.framebuffer = r->fb,
			.renderArea = { { 0, 0 }, { FB_WIDTH, FB_HEIGHT } },
			.clearValueCount = ATTACH_COLOR_DEPTH,
			.pClearValues = clears,
		};

		vkCmdBeginRenderPass(r->cb, &rpb, VK_SUBPASS_CONTENTS_INLINE);
		vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, r->pipe);
		draw_all(st, r);
		vkCmdEndRenderPass(r->cb);
		return;
	}
	image_barrier(r->cb, &(struct barrier){
	    .image = r->color, .aspect = VK_IMAGE_ASPECT_COLOR_BIT,
	    .from = VK_IMAGE_LAYOUT_UNDEFINED,
	    .to = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
	    .src_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
	    .dst_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
	    .dst_access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT });
	if (r->c == CASE_DEPTH)
		image_barrier(r->cb, &(struct barrier){
		    .image = r->depth, .aspect = VK_IMAGE_ASPECT_DEPTH_BIT,
		    .from = VK_IMAGE_LAYOUT_UNDEFINED,
		    .to = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
		    .src_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
		    .dst_stage = depth_stages,
		    .dst_access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
		    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT });
	begin_dynamic(r, clears);
	vkCmdBindPipeline(r->cb, VK_PIPELINE_BIND_POINT_GRAPHICS, r->pipe);
	draw_all(st, r);
	vkCmdEndRendering(r->cb);
	image_barrier(r->cb, &(struct barrier){
	    .image = r->color, .aspect = VK_IMAGE_ASPECT_COLOR_BIT,
	    .from = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
	    .to = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
	    .src_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
	    .src_access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
	    .dst_stage = VK_PIPELINE_STAGE_TRANSFER_BIT,
	    .dst_access = VK_ACCESS_TRANSFER_READ_BIT });
}

int
run_record(struct state *st, struct run *r)
{
	VkCommandBufferAllocateInfo cbai = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
		.commandPool = st->cp,
		.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
		.commandBufferCount = 1,
	};
	VkCommandBufferBeginInfo cbbi = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
	};
	VkBufferImageCopy copy = {
		.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
		.imageExtent = { FB_WIDTH, FB_HEIGHT, 1 },
	};
	VkMemoryBarrier to_host = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_HOST_READ_BIT,
	};

	report_run(r->label);
	STEP("vkAllocateCommandBuffers",
	    vkAllocateCommandBuffers(st->dev, &cbai, &r->cb), DRIVER_REASON);
	STEP("vkBeginCommandBuffer", vkBeginCommandBuffer(r->cb, &cbbi),
	    DRIVER_REASON);
	render(st, r);
	vkCmdCopyImageToBuffer(r->cb, r->color,
	    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, st->rb, 1, &copy);
	vkCmdPipelineBarrier(r->cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
	    VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &to_host, 0, NULL, 0, NULL);
	STEP("vkEndCommandBuffer", vkEndCommandBuffer(r->cb), DRIVER_REASON);
	return (0);
}

int
run_submit(struct state *st, struct run *r)
{
	VkSubmitInfo si = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
		.commandBufferCount = 1,
		.pCommandBuffers = &r->cb,
	};
	VkMappedMemoryRange range = {
		.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
		.memory = st->rb_mem,
		.size = VK_WHOLE_SIZE,
	};
	VkResult res;

	report_run(r->label);
	memset(st->rb_map, UNWRITTEN_BYTE, FB_BYTES);
	if (!st->rb_coherent)
		STEP("vkFlushMappedMemoryRanges",
		    vkFlushMappedMemoryRanges(st->dev, 1, &range), DRIVER_REASON);
	STEP("vkResetFences", vkResetFences(st->dev, 1, &st->fence), DRIVER_REASON);
	STEP("vkQueueSubmit", vkQueueSubmit(st->queue, 1, &si, st->fence),
	    "the submit failed (GPFIFO ring, channel or sync)");
	res = vkWaitForFences(st->dev, 1, &st->fence, VK_TRUE, FENCE_TIMEOUT_NS);
	STEP("vkWaitForFences", res, res == VK_TIMEOUT ?
	    "the GPU did not finish the draw in 30 seconds" :
	    "the wait failed (device lost: the channel's error notifier or the "
	    "semaphore is in the driver log)");
	return (0);
}

static void
hex(char out[HEX_COLOR_LEN], struct rgba c)
{
	snprintf(out, HEX_COLOR_LEN, "%02x%02x%02x%02x", c.r, c.g, c.b, c.a);
}

/* The chosen points, then the whole image against the rules; the number of
 * wrong pixels. */
unsigned
run_verify(struct state *st, const struct run *r)
{
	VkMappedMemoryRange range = {
		.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
		.memory = st->rb_mem,
		.size = VK_WHOLE_SIZE,
	};
	struct pix_report rep;
	size_t n;
	const struct pix_point *pts = pixels_points(r->c, &n);
	char got[HEX_COLOR_LEN], want[HEX_COLOR_LEN], alt[HEX_COLOR_LEN];

	report_run(r->label);
	if (!st->rb_coherent && step("vkInvalidateMappedMemoryRanges",
	    vkInvalidateMappedMemoryRanges(st->dev, 1, &range),
	    DRIVER_REASON) != 0)
		return (FB_WIDTH * FB_HEIGHT);
	for (size_t i = 0; i < n; i++) {
		struct pix_expect e;
		const uint8_t *p = st->rb_map +
		    ((size_t)pts[i].y * FB_WIDTH + pts[i].x) * FB_BYTES_PER_PIXEL;

		pixels_expected(r->c, pts[i].x, pts[i].y, &e);
		hex(got, (struct rgba){ p[0], p[1], p[2], p[3] });
		hex(want, e.want);
		hex(alt, e.alt);
		report_object("\"point\":\"%s\",\"x\":%u,\"y\":%u,\"got\":\"%s\","
		    "\"want\":\"%s\",\"alt\":\"%s\",\"tie\":%s", pts[i].name,
		    pts[i].x, pts[i].y, got, want, alt, e.tie ? "true" : "false");
	}
	if (pixels_check(r->c, st->rb_map, FB_BYTES, &rep) == PIX_BAD_ARGS) {
		step("verify", VK_ERROR_UNKNOWN, "the checker refused its input");
		return (FB_WIDTH * FB_HEIGHT);
	}
	for (unsigned i = 0; i < rep.shown; i++) {
		hex(got, rep.first[i].got);
		hex(want, rep.first[i].want);
		hex(alt, rep.first[i].alt);
		report_object("\"mismatch\":%u,\"x\":%u,\"y\":%u,\"got\":\"%s\","
		    "\"want\":\"%s\",\"alt\":\"%s\"", i, rep.first[i].x,
		    rep.first[i].y, got, want, alt);
	}
	report_object("\"pixels_wrong\":%u,\"pixels\":%u", rep.bad,
	    FB_WIDTH * FB_HEIGHT);
	step("verify", rep.bad == 0 ? VK_SUCCESS : VK_ERROR_UNKNOWN,
	    "the image is not what the draw should have made: the shaders ran "
	    "wrong, did not run, the rasterizer or the depth test differs, or "
	    "the host reads stale memory");
	return (rep.bad);
}
