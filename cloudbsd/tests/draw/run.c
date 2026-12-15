/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (FORK-NOTES.md).
 *
 * nvk-nvrm-draw: what a run draws into and with: the colour image (and the
 * depth image of the depth case), the render pass and framebuffer of the
 * render pass path, and the graphics pipeline of either path.
 */
#include <stdio.h>
#include <string.h>

#include "draw.h"

static bool
has_depth(const struct run *r)
{
	return (r->c == CASE_DEPTH);
}

/* An image of the framebuffer's size, its memory (device-local when the
 * device has such a type of its own for it) and its view. */
static int
make_image(struct state *st, VkFormat format, VkImageUsageFlags usage,
    VkImageAspectFlags aspect, VkImage *img, VkDeviceMemory *mem,
    VkImageView *view)
{
	VkImageCreateInfo ici = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
		.imageType = VK_IMAGE_TYPE_2D,
		.format = format,
		.extent = { FB_WIDTH, FB_HEIGHT, 1 },
		.mipLevels = 1,
		.arrayLayers = 1,
		.samples = VK_SAMPLE_COUNT_1_BIT,
		.tiling = VK_IMAGE_TILING_OPTIMAL,
		.usage = usage,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
		.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};
	VkMemoryRequirements mr;
	int mt;

	STEP("vkCreateImage", vkCreateImage(st->dev, &ici, NULL, img),
	    DRIVER_REASON);
	vkGetImageMemoryRequirements(st->dev, *img, &mr);
	mt = find_memory(&st->mp, mr.memoryTypeBits,
	    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (mt < 0)
		mt = find_memory(&st->mp, mr.memoryTypeBits, 0);
	if (mt < 0) {
		step("memory type", VK_ERROR_FEATURE_NOT_PRESENT,
		    "no memory type fits the image");
		return (1);
	}
	VkMemoryAllocateInfo mai = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = mr.size,
		.memoryTypeIndex = (uint32_t)mt,
	};
	STEP("vkAllocateMemory image", vkAllocateMemory(st->dev, &mai, NULL, mem),
	    "the allocation failed (libnvrm memory or VA)");
	STEP("vkBindImageMemory", vkBindImageMemory(st->dev, *img, *mem, 0),
	    DRIVER_REASON);
	VkImageViewCreateInfo vci = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
		.image = *img,
		.viewType = VK_IMAGE_VIEW_TYPE_2D,
		.format = format,
		.subresourceRange = { aspect, 0, 1, 0, 1 },
	};
	STEP("vkCreateImageView", vkCreateImageView(st->dev, &vci, NULL, view),
	    DRIVER_REASON);
	return (0);
}

/* The render pass: clear the colour (and the depth) on load, leave the
 * colour ready to be copied from, with the two dependencies that make the
 * layout changes and the copy wait for the draws. */
static int
make_render_pass(struct state *st, struct run *r)
{
	VkAttachmentDescription at[ATTACH_COLOR_DEPTH] = {
		{
			.format = COLOR_FORMAT,
			.samples = VK_SAMPLE_COUNT_1_BIT,
			.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
			.storeOp = VK_ATTACHMENT_STORE_OP_STORE,
			.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
			.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
			.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		},
		{
			.format = DEPTH_FORMAT,
			.samples = VK_SAMPLE_COUNT_1_BIT,
			.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
			.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
			.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
			.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
			.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
		},
	};
	VkAttachmentReference cref = {
		0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkAttachmentReference dref = {
		1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
	VkSubpassDescription sub = {
		.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
		.colorAttachmentCount = 1,
		.pColorAttachments = &cref,
		.pDepthStencilAttachment = has_depth(r) ? &dref : NULL,
	};
	const VkPipelineStageFlags attach_stages =
	    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
	    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
	    VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	VkSubpassDependency dep[RP_DEPENDENCIES] = {
		{
			.srcSubpass = VK_SUBPASS_EXTERNAL,
			.dstSubpass = 0,
			.srcStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
			.dstStageMask = attach_stages,
			.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
			    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
			    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
		},
		{
			.srcSubpass = 0,
			.dstSubpass = VK_SUBPASS_EXTERNAL,
			.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
			.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
			.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
		},
	};
	VkRenderPassCreateInfo rpi = {
		.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
		.attachmentCount = has_depth(r) ? ATTACH_COLOR_DEPTH :
		    ATTACH_COLOR_ONLY,
		.pAttachments = at,
		.subpassCount = 1,
		.pSubpasses = &sub,
		.dependencyCount = RP_DEPENDENCIES,
		.pDependencies = dep,
	};
	VkImageView views[ATTACH_COLOR_DEPTH] = { r->color_view, r->depth_view };
	VkFramebufferCreateInfo fbi = {
		.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
		.attachmentCount = rpi.attachmentCount,
		.pAttachments = views,
		.width = FB_WIDTH,
		.height = FB_HEIGHT,
		.layers = 1,
	};

	STEP("vkCreateRenderPass", vkCreateRenderPass(st->dev, &rpi, NULL, &r->rp),
	    DRIVER_REASON);
	fbi.renderPass = r->rp;
	STEP("vkCreateFramebuffer", vkCreateFramebuffer(st->dev, &fbi, NULL, &r->fb),
	    DRIVER_REASON);
	return (0);
}

static int
make_pipeline(struct state *st, struct run *r)
{
	VkPipelineShaderStageCreateInfo stages[SHADER_STAGES] = {
		{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.stage = VK_SHADER_STAGE_VERTEX_BIT,
			.module = st->vs,
			.pName = "main",
		},
		{
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.stage = VK_SHADER_STAGE_FRAGMENT_BIT,
			.module = st->fs,
			.pName = "main",
		},
	};
	VkPipelineVertexInputStateCreateInfo vi = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
	};
	VkPipelineInputAssemblyStateCreateInfo ia = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
		.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
	};
	VkViewport vp = { 0, 0, FB_WIDTH, FB_HEIGHT, 0.0f, 1.0f };
	VkRect2D sc = { { 0, 0 }, { FB_WIDTH, FB_HEIGHT } };
	VkPipelineViewportStateCreateInfo vps = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
		.viewportCount = 1,
		.pViewports = &vp,
		.scissorCount = 1,
		.pScissors = &sc,
	};
	VkPipelineRasterizationStateCreateInfo rs = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
		.polygonMode = VK_POLYGON_MODE_FILL,
		.cullMode = VK_CULL_MODE_NONE,
		.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
		.lineWidth = 1.0f,
	};
	VkPipelineMultisampleStateCreateInfo ms = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
		.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
	};
	VkPipelineDepthStencilStateCreateInfo ds = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
		.depthTestEnable = has_depth(r) ? VK_TRUE : VK_FALSE,
		.depthWriteEnable = has_depth(r) ? VK_TRUE : VK_FALSE,
		.depthCompareOp = VK_COMPARE_OP_LESS,
		.maxDepthBounds = 1.0f,
	};
	VkPipelineColorBlendAttachmentState cba = {
		.colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
		    VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
		    VK_COLOR_COMPONENT_A_BIT,
	};
	VkPipelineColorBlendStateCreateInfo cb = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
		.attachmentCount = 1,
		.pAttachments = &cba,
	};
	const VkFormat color_format = COLOR_FORMAT;
	VkPipelineRenderingCreateInfo ri = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
		.colorAttachmentCount = 1,
		.pColorAttachmentFormats = &color_format,
		.depthAttachmentFormat = has_depth(r) ? DEPTH_FORMAT :
		    VK_FORMAT_UNDEFINED,
	};
	VkGraphicsPipelineCreateInfo gpi = {
		.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
		.pNext = r->p == PATH_DYNAMIC ? &ri : NULL,
		.stageCount = SHADER_STAGES,
		.pStages = stages,
		.pVertexInputState = &vi,
		.pInputAssemblyState = &ia,
		.pViewportState = &vps,
		.pRasterizationState = &rs,
		.pMultisampleState = &ms,
		.pDepthStencilState = &ds,
		.pColorBlendState = &cb,
		.layout = st->pl,
		.renderPass = r->p == PATH_RENDERPASS ? r->rp : VK_NULL_HANDLE,
	};

	STEP("vkCreateGraphicsPipelines",
	    vkCreateGraphicsPipelines(st->dev, VK_NULL_HANDLE, 1, &gpi, NULL,
	    &r->pipe),
	    "the shaders did not compile (NAK) or the pipeline or its shader "
	    "memory failed");
	return (0);
}

/* The label of a run: the path, a slash, the case. */
static const char *
path_name(enum path p)
{
	return (p == PATH_RENDERPASS ? "renderpass" : "dynamic");
}

int
run_setup(struct state *st, struct run *r)
{
	snprintf(r->label, sizeof(r->label), "%s/%s", path_name(r->p),
	    case_name(r->c));
	report_run(r->label);
	if (r->p == PATH_DYNAMIC && !st->dynamic) {
		step("dynamic rendering", VK_ERROR_FEATURE_NOT_PRESENT,
		    "the device does not report Vulkan 1.3 dynamicRendering "
		    "(VkPhysicalDeviceVulkan13Features)");
		return (1);
	}
	if (make_image(st, COLOR_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
	    VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
	    &r->color, &r->color_mem, &r->color_view) != 0)
		return (1);
	if (has_depth(r) && make_image(st, DEPTH_FORMAT,
	    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
	    VK_IMAGE_ASPECT_DEPTH_BIT, &r->depth, &r->depth_mem,
	    &r->depth_view) != 0)
		return (1);
	if (r->p == PATH_RENDERPASS && make_render_pass(st, r) != 0)
		return (1);
	return (make_pipeline(st, r));
}

void
run_destroy(struct state *st, struct run *r)
{
	vkDestroyPipeline(st->dev, r->pipe, NULL);
	vkDestroyFramebuffer(st->dev, r->fb, NULL);
	vkDestroyRenderPass(st->dev, r->rp, NULL);
	vkDestroyImageView(st->dev, r->depth_view, NULL);
	vkDestroyImage(st->dev, r->depth, NULL);
	vkFreeMemory(st->dev, r->depth_mem, NULL);
	vkDestroyImageView(st->dev, r->color_view, NULL);
	vkDestroyImage(st->dev, r->color, NULL);
	vkFreeMemory(st->dev, r->color_mem, NULL);
	memset(r, 0, sizeof(*r));
}
