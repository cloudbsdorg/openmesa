/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (FORK-NOTES.md).
 *
 * nvk-nvrm-draw: the device, the two shaders, the pipeline layout, the
 * command pool, the fence and the host-visible readback buffer.
 */
#include <stdio.h>
#include <string.h>

#include "draw.h"
#include "shaders.h"

#define QUEUE_FAMILIES_MAX	16u

/* The first memory type of bits that has all of want; -1 if none does. */
int
find_memory(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits,
    VkMemoryPropertyFlags want)
{
	for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
		if ((bits & (1u << i)) != 0 &&
		    (mp->memoryTypes[i].propertyFlags & want) == want)
			return ((int)i);
	}
	return (-1);
}

static int
pick_queue_family(struct state *st)
{
	uint32_t nq = 0;
	VkQueueFamilyProperties qf[QUEUE_FAMILIES_MAX];

	vkGetPhysicalDeviceQueueFamilyProperties(st->pd, &nq, NULL);
	if (nq > QUEUE_FAMILIES_MAX)
		nq = QUEUE_FAMILIES_MAX;
	vkGetPhysicalDeviceQueueFamilyProperties(st->pd, &nq, qf);
	st->family = -1;
	for (uint32_t i = 0; i < nq && st->family < 0; i++) {
		if ((qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0)
			st->family = (int)i;
	}
	if (st->family < 0) {
		step("queue family", VK_ERROR_FEATURE_NOT_PRESENT,
		    "no queue family has the graphics bit");
		return (1);
	}
	return (0);
}

/* The formats the runs use must do what the runs ask of them. */
static int
check_formats(const struct state *st)
{
	VkFormatProperties fp;
	const VkFormatFeatureFlags color_need =
	    VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
	    VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;

	vkGetPhysicalDeviceFormatProperties(st->pd, COLOR_FORMAT, &fp);
	if ((fp.optimalTilingFeatures & color_need) != color_need) {
		step("format R8G8B8A8_UNORM", VK_ERROR_FORMAT_NOT_SUPPORTED,
		    "R8G8B8A8_UNORM is not a colour attachment and a transfer "
		    "source in optimal tiling");
		return (1);
	}
	vkGetPhysicalDeviceFormatProperties(st->pd, DEPTH_FORMAT, &fp);
	if ((fp.optimalTilingFeatures &
	    VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) == 0) {
		step("format D32_SFLOAT", VK_ERROR_FORMAT_NOT_SUPPORTED,
		    "D32_SFLOAT is not a depth attachment in optimal tiling");
		return (1);
	}
	return (0);
}

int
make_device(struct state *st)
{
	VkApplicationInfo app = {
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
		.pApplicationName = "nvk-nvrm-draw",
		.apiVersion = VK_API_VERSION_1_3,
	};
	VkInstanceCreateInfo ici = {
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pApplicationInfo = &app,
	};
	uint32_t n = 0;
	VkResult r;

	STEP("vkCreateInstance", vkCreateInstance(&ici, NULL, &st->inst),
	    "the loader found no usable ICD or the driver refused the instance");
	r = vkEnumeratePhysicalDevices(st->inst, &n, NULL);
	if (r != VK_SUCCESS || n == 0) {
		step("vkEnumeratePhysicalDevices", r != VK_SUCCESS ? r :
		    VK_ERROR_INITIALIZATION_FAILED, r != VK_SUCCESS ?
		    "the enumeration failed: see the driver's log lines on stderr" :
		    "no physical device (this result is the test's, the driver "
		    "listed none): libnvrm found no GPU, or the nvidia driver "
		    "is not loaded, or VK_ICD_FILENAMES does not name the NVK "
		    "ICD and NVK_I_WANT_A_BROKEN_VULKAN_DRIVER=1 is not set");
		return (r != VK_SUCCESS ? EXIT_STEP_FAILED : EXIT_NO_DEVICE);
	}
	n = 1;
	r = vkEnumeratePhysicalDevices(st->inst, &n, &st->pd);
	if (r != VK_SUCCESS && r != VK_INCOMPLETE) {
		step("vkEnumeratePhysicalDevices", r, "enumeration failed");
		return (EXIT_STEP_FAILED);
	}
	step("vkEnumeratePhysicalDevices", VK_SUCCESS, "");

	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(st->pd, &props);
	report_object("\"device\":\"%s\",\"vendorID\":%u,\"deviceID\":%u,"
	    "\"apiVersion\":%u", props.deviceName, props.vendorID,
	    props.deviceID, props.apiVersion);
	vkGetPhysicalDeviceMemoryProperties(st->pd, &st->mp);
	if (check_formats(st) != 0 || pick_queue_family(st) != 0)
		return (EXIT_STEP_FAILED);

	VkPhysicalDeviceVulkan13Features f13 = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
	};
	VkPhysicalDeviceFeatures2 f2 = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
		.pNext = &f13,
	};
	if (props.apiVersion >= VK_API_VERSION_1_3)
		vkGetPhysicalDeviceFeatures2(st->pd, &f2);
	st->dynamic = f13.dynamicRendering == VK_TRUE;
	/* only what the device has is asked for; a run that needs dynamic
	 * rendering says so when it is made (run_setup) */
	memset(&f13, 0, sizeof(f13));
	f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
	f13.dynamicRendering = st->dynamic ? VK_TRUE : VK_FALSE;

	float prio = 1.0f;
	VkDeviceQueueCreateInfo qci = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
		.queueFamilyIndex = (uint32_t)st->family,
		.queueCount = 1,
		.pQueuePriorities = &prio,
	};
	VkDeviceCreateInfo dci = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
		.pNext = st->dynamic ? &f13 : NULL,
		.queueCreateInfoCount = 1,
		.pQueueCreateInfos = &qci,
	};
	STEP("vkCreateDevice", vkCreateDevice(st->pd, &dci, NULL, &st->dev),
	    "the driver refused the device: see its log lines on stderr "
	    "(each names the libnvrm call and the RM status)");
	vkGetDeviceQueue(st->dev, (uint32_t)st->family, 0, &st->queue);
	return (0);
}

static int
make_readback(struct state *st)
{
	VkBufferCreateInfo bci = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.size = FB_BYTES,
		.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};
	VkMemoryRequirements mr;
	VkMappedMemoryRange range = {
		.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
		.size = VK_WHOLE_SIZE,
	};
	const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
	const VkMemoryPropertyFlags both = visible |
	    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	void *map;
	int mt;

	STEP("vkCreateBuffer", vkCreateBuffer(st->dev, &bci, NULL, &st->rb),
	    DRIVER_REASON);
	vkGetBufferMemoryRequirements(st->dev, st->rb, &mr);
	mt = find_memory(&st->mp, mr.memoryTypeBits, both);
	if (mt < 0)
		mt = find_memory(&st->mp, mr.memoryTypeBits, visible);
	if (mt < 0) {
		step("memory type", VK_ERROR_FEATURE_NOT_PRESENT,
		    "no host-visible memory type fits the readback buffer");
		return (1);
	}
	VkMemoryAllocateInfo mai = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = mr.size,
		.memoryTypeIndex = (uint32_t)mt,
	};
	STEP("vkAllocateMemory", vkAllocateMemory(st->dev, &mai, NULL, &st->rb_mem),
	    "the allocation failed (libnvrm memory or VA)");
	STEP("vkBindBufferMemory",
	    vkBindBufferMemory(st->dev, st->rb, st->rb_mem, 0), DRIVER_REASON);
	STEP("vkMapMemory", vkMapMemory(st->dev, st->rb_mem, 0, FB_BYTES, 0, &map),
	    "the CPU map failed (libnvrm CPU mapping)");
	st->rb_map = map;
	st->rb_coherent = (st->mp.memoryTypes[mt].propertyFlags &
	    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
	/* memory that is not host-coherent needs the CPU's writes flushed
	 * before the GPU runs and the GPU's invalidated before the host reads
	 * (run_verify) */
	memset(st->rb_map, UNWRITTEN_BYTE, FB_BYTES);
	range.memory = st->rb_mem;
	if (!st->rb_coherent)
		STEP("vkFlushMappedMemoryRanges",
		    vkFlushMappedMemoryRanges(st->dev, 1, &range), DRIVER_REASON);
	return (0);
}

/* What every run uses: the shaders, the layout, the pool, the fence, the
 * readback buffer. */
int
make_shared(struct state *st)
{
	VkShaderModuleCreateInfo vsi = {
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.codeSize = sizeof(draw_vert_spv),
		.pCode = draw_vert_spv,
	};
	VkShaderModuleCreateInfo fsi = vsi;
	VkPushConstantRange pcr = {
		.stageFlags = VK_SHADER_STAGE_VERTEX_BIT |
		    VK_SHADER_STAGE_FRAGMENT_BIT,
		.size = sizeof(struct push),
	};
	VkPipelineLayoutCreateInfo plci = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.pushConstantRangeCount = 1,
		.pPushConstantRanges = &pcr,
	};
	VkCommandPoolCreateInfo cpi = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.queueFamilyIndex = (uint32_t)st->family,
	};
	VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };

	fsi.codeSize = sizeof(draw_frag_spv);
	fsi.pCode = draw_frag_spv;
	STEP("vkCreateShaderModule vertex",
	    vkCreateShaderModule(st->dev, &vsi, NULL, &st->vs), DRIVER_REASON);
	STEP("vkCreateShaderModule fragment",
	    vkCreateShaderModule(st->dev, &fsi, NULL, &st->fs), DRIVER_REASON);
	STEP("vkCreatePipelineLayout",
	    vkCreatePipelineLayout(st->dev, &plci, NULL, &st->pl), DRIVER_REASON);
	STEP("vkCreateCommandPool", vkCreateCommandPool(st->dev, &cpi, NULL, &st->cp),
	    DRIVER_REASON);
	STEP("vkCreateFence", vkCreateFence(st->dev, &fci, NULL, &st->fence),
	    DRIVER_REASON);
	return (make_readback(st));
}

void
destroy_shared(struct state *st)
{
	vkDestroyFence(st->dev, st->fence, NULL);
	vkDestroyCommandPool(st->dev, st->cp, NULL);
	vkDestroyPipelineLayout(st->dev, st->pl, NULL);
	vkDestroyShaderModule(st->dev, st->fs, NULL);
	vkDestroyShaderModule(st->dev, st->vs, NULL);
	if (st->rb_map != NULL)
		vkUnmapMemory(st->dev, st->rb_mem);
	vkFreeMemory(st->dev, st->rb_mem, NULL);
	vkDestroyBuffer(st->dev, st->rb, NULL);
	vkDestroyDevice(st->dev, NULL);
	vkDestroyInstance(st->inst, NULL);
}
