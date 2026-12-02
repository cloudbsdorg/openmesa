/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (FORK-NOTES.md).
 *
 * nvk-nvrm-compute: the smallest compute proof for NVK on libnvrm.  It makes
 * a device on the first Vulkan GPU, puts one storage buffer in host-visible
 * memory, dispatches a compute shader that writes data[i] = 3 * i + 7, waits
 * on a fence and reads the buffer back.  Each step prints one JSON Lines
 * object (schema nvk-nvrm-compute/1) with the step name, the VkResult and,
 * for a failure, the reason: the call that failed and what it returned.  The
 * last object is the verdict.
 *
 * Exit status: 0 the dispatch completed and the buffer is right (or, with
 * --submit-only, the dispatch completed), 1 a step failed (its reason is in
 * the output), 2 there is no Vulkan device, 3 the dispatch completed but the
 * buffer is wrong, 4 a bad command line.
 *
 * --submit-only: do not check the buffer.  libnvrm's fake backend runs no
 * NVK shaders: it faults the channel (error notifier 13), so on the fake the
 * submit returns VK_ERROR_DEVICE_LOST and the fence never completes.  "make
 * test" (compute_faults_at_engine) checks every step up to the fence, then
 * that one submit was made and faulted at the engine.  A completed dispatch
 * and the buffer check run only on the card.
 *
 * The shader is the SPIR-V of cloudbsd/tests/nvk-nvrm-compute.comp, kept as
 * words below so the test needs no shader compiler.  After a change to the
 * .comp, regenerate the words (and the constants COUNT, 3 * i + 7 and the
 * local size 64 used by this program) with
 *   glslangValidator -V --target-env vulkan1.1 -o fill.spv nvk-nvrm-compute.comp
 *   od -An -tx4 -v fill.spv
 * The fake backend runs no shaders, so only the card shows a mismatch.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>

#define COUNT	4096u
#define BYTES	(COUNT * 4u)

/* CPD-OFF -- SPIR-V words: data, not code */
static const uint32_t fill_spv[] = {
	0x07230203, 0x00010300, 0x0008000b, 0x0000002c, 0x00000000,
	0x00020011, 0x00000001, 0x0006000b, 0x00000001, 0x4c534c47,
	0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000,
	0x00000001, 0x0006000f, 0x00000005, 0x00000004, 0x6e69616d,
	0x00000000, 0x0000000b, 0x00060010, 0x00000004, 0x00000011,
	0x00000040, 0x00000001, 0x00000001, 0x00030003, 0x00000002,
	0x000001c2, 0x00040005, 0x00000004, 0x6e69616d, 0x00000000,
	0x00030005, 0x00000008, 0x00000069, 0x00080005, 0x0000000b,
	0x475f6c67, 0x61626f6c, 0x766e496c, 0x7461636f, 0x496e6f69,
	0x00000044, 0x00030005, 0x00000011, 0x00006350, 0x00050006,
	0x00000011, 0x00000000, 0x6e756f63, 0x00000074, 0x00030005,
	0x00000013, 0x00006370, 0x00030005, 0x0000001e, 0x0074754f,
	0x00050006, 0x0000001e, 0x00000000, 0x61746164, 0x00000000,
	0x00030005, 0x00000020, 0x00000000, 0x00040047, 0x0000000b,
	0x0000000b, 0x0000001c, 0x00030047, 0x00000011, 0x00000002,
	0x00050048, 0x00000011, 0x00000000, 0x00000023, 0x00000000,
	0x00040047, 0x0000001d, 0x00000006, 0x00000004, 0x00030047,
	0x0000001e, 0x00000002, 0x00050048, 0x0000001e, 0x00000000,
	0x00000023, 0x00000000, 0x00040047, 0x00000020, 0x00000021,
	0x00000000, 0x00040047, 0x00000020, 0x00000022, 0x00000000,
	0x00040047, 0x0000002b, 0x0000000b, 0x00000019, 0x00020013,
	0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00040015,
	0x00000006, 0x00000020, 0x00000000, 0x00040020, 0x00000007,
	0x00000007, 0x00000006, 0x00040017, 0x00000009, 0x00000006,
	0x00000003, 0x00040020, 0x0000000a, 0x00000001, 0x00000009,
	0x0004003b, 0x0000000a, 0x0000000b, 0x00000001, 0x0004002b,
	0x00000006, 0x0000000c, 0x00000000, 0x00040020, 0x0000000d,
	0x00000001, 0x00000006, 0x0003001e, 0x00000011, 0x00000006,
	0x00040020, 0x00000012, 0x00000009, 0x00000011, 0x0004003b,
	0x00000012, 0x00000013, 0x00000009, 0x00040015, 0x00000014,
	0x00000020, 0x00000001, 0x0004002b, 0x00000014, 0x00000015,
	0x00000000, 0x00040020, 0x00000016, 0x00000009, 0x00000006,
	0x00020014, 0x00000019, 0x0003001d, 0x0000001d, 0x00000006,
	0x0003001e, 0x0000001e, 0x0000001d, 0x00040020, 0x0000001f,
	0x0000000c, 0x0000001e, 0x0004003b, 0x0000001f, 0x00000020,
	0x0000000c, 0x0004002b, 0x00000006, 0x00000023, 0x00000003,
	0x0004002b, 0x00000006, 0x00000025, 0x00000007, 0x00040020,
	0x00000027, 0x0000000c, 0x00000006, 0x0004002b, 0x00000006,
	0x00000029, 0x00000040, 0x0004002b, 0x00000006, 0x0000002a,
	0x00000001, 0x0006002c, 0x00000009, 0x0000002b, 0x00000029,
	0x0000002a, 0x0000002a, 0x00050036, 0x00000002, 0x00000004,
	0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003b,
	0x00000007, 0x00000008, 0x00000007, 0x00050041, 0x0000000d,
	0x0000000e, 0x0000000b, 0x0000000c, 0x0004003d, 0x00000006,
	0x0000000f, 0x0000000e, 0x0003003e, 0x00000008, 0x0000000f,
	0x0004003d, 0x00000006, 0x00000010, 0x00000008, 0x00050041,
	0x00000016, 0x00000017, 0x00000013, 0x00000015, 0x0004003d,
	0x00000006, 0x00000018, 0x00000017, 0x000500b0, 0x00000019,
	0x0000001a, 0x00000010, 0x00000018, 0x000300f7, 0x0000001c,
	0x00000000, 0x000400fa, 0x0000001a, 0x0000001b, 0x0000001c,
	0x000200f8, 0x0000001b, 0x0004003d, 0x00000006, 0x00000021,
	0x00000008, 0x0004003d, 0x00000006, 0x00000022, 0x00000008,
	0x00050084, 0x00000006, 0x00000024, 0x00000022, 0x00000023,
	0x00050080, 0x00000006, 0x00000026, 0x00000024, 0x00000025,
	0x00060041, 0x00000027, 0x00000028, 0x00000020, 0x00000015,
	0x00000021, 0x0003003e, 0x00000028, 0x00000026, 0x000200f9,
	0x0000001c, 0x000200f8, 0x0000001c, 0x000100fd, 0x00010038
};
/* CPD-ON */

static const char *
result_name(VkResult r)
{
	switch (r) {
	case VK_SUCCESS: return "VK_SUCCESS";
	case VK_NOT_READY: return "VK_NOT_READY";
	case VK_TIMEOUT: return "VK_TIMEOUT";
	case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
	case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
	case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
	case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
	case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
	case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
	case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
	case VK_ERROR_UNKNOWN: return "VK_ERROR_UNKNOWN";
	default: return "VK_RESULT_OTHER";
	}
}

static char failed_step[64];

/* One step: its name and result, and the reason when it failed. */
static int
step(const char *name, VkResult r, const char *reason)
{
	if (r != VK_SUCCESS && failed_step[0] == '\0')
		snprintf(failed_step, sizeof(failed_step), "%s", name);
	printf("{\"schema\":\"nvk-nvrm-compute/1\",\"step\":\"%s\","
	    "\"result\":\"%s\",\"code\":%d,\"reason\":\"%s\"}\n", name,
	    result_name(r), (int)r, r == VK_SUCCESS ? "" : reason);
	fflush(stdout);
	return (r == VK_SUCCESS ? 0 : 1);
}

static void
verdict(const char *what, int ok)
{
	printf("{\"schema\":\"nvk-nvrm-compute/1\",\"verdict\":\"%s%s%s\","
	    "\"ok\":%s}\n", what, failed_step[0] != '\0' ? ": " : "",
	    failed_step, ok ? "true" : "false");
	fflush(stdout);
}

/* The memory type that is host-visible and coherent, and the first one that
 * is host-visible when none is coherent. */
static int
find_memory(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits)
{
	const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
	    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	int visible = -1;

	for (uint32_t i = 0; i < mp->memoryTypeCount; i++) {
		if ((bits & (1u << i)) == 0)
			continue;
		if ((mp->memoryTypes[i].propertyFlags & want) == want)
			return ((int)i);
		if (visible < 0 && (mp->memoryTypes[i].propertyFlags &
		    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0)
			visible = (int)i;
	}
	return (visible);
}

/* Everything the steps make, so that each step is a function of its own. */
struct state {
	VkInstance inst;
	VkPhysicalDevice pd;
	VkDevice dev;
	VkQueue queue;
	int family;
	VkBuffer buf;
	VkDeviceMemory mem;
	void *map;
	VkDescriptorSetLayout dsl;
	VkPipelineLayout pl;
	VkShaderModule sm;
	VkPipeline pipe;
	VkDescriptorPool dp;
	VkDescriptorSet ds;
	VkCommandPool cp;
	VkCommandBuffer cb;
	VkFence fence;
	bool coherent;	/* the memory type is host-coherent */
};

/* A step that failed prints itself and returns 1 from the function that
 * made it. */
/* The reason of a step that has no cause of its own to name. */
#define DRIVER_REASON \
	"the driver returned this result: its log lines on stderr name the " \
	"libnvrm call and the RM status that caused it"

#define STEP(name, expr, reason) \
	do { \
		VkResult r_ = (expr); \
		if (step(name, r_, reason) != 0) \
			return (1); \
	} while (0)

static int
make_device(struct state *st)
{
	VkApplicationInfo app = {
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
		.pApplicationName = "nvk-nvrm-compute",
		.apiVersion = VK_API_VERSION_1_1,
	};
	VkInstanceCreateInfo ici = {
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pApplicationInfo = &app,
	};
	STEP("vkCreateInstance", vkCreateInstance(&ici, NULL, &st->inst),
	    "the loader found no usable ICD or the driver refused the instance");

	uint32_t n = 0;
	VkResult r = vkEnumeratePhysicalDevices(st->inst, &n, NULL);
	if (r != VK_SUCCESS || n == 0) {
		step("vkEnumeratePhysicalDevices", r != VK_SUCCESS ? r :
		    VK_ERROR_INITIALIZATION_FAILED, r != VK_SUCCESS ?
		    "the enumeration failed: see the driver's log lines on stderr" :
		    "no physical device (this result is the probe's, the driver "
		    "listed none): libnvrm found no GPU, or the nvidia "
		    "driver is not loaded, or VK_ICD_FILENAMES does not name the "
		    "NVK ICD and NVK_I_WANT_A_BROKEN_VULKAN_DRIVER=1 is not set");
		return (r != VK_SUCCESS ? 1 : 2);
	}
	n = 1;
	r = vkEnumeratePhysicalDevices(st->inst, &n, &st->pd);
	if (r != VK_SUCCESS && r != VK_INCOMPLETE) {
		step("vkEnumeratePhysicalDevices", r, "enumeration failed");
		return (1);
	}
	step("vkEnumeratePhysicalDevices", VK_SUCCESS, "");

	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(st->pd, &props);
	printf("{\"schema\":\"nvk-nvrm-compute/1\",\"device\":\"%s\","
	    "\"vendorID\":%u,\"deviceID\":%u}\n", props.deviceName,
	    props.vendorID, props.deviceID);

	uint32_t nq = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(st->pd, &nq, NULL);
	VkQueueFamilyProperties qf[16];
	if (nq > 16)
		nq = 16;
	vkGetPhysicalDeviceQueueFamilyProperties(st->pd, &nq, qf);
	st->family = -1;
	for (uint32_t i = 0; i < nq && st->family < 0; i++) {
		if ((qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0)
			st->family = (int)i;
	}
	if (st->family < 0) {
		step("queue family", VK_ERROR_FEATURE_NOT_PRESENT,
		    "no queue family has the compute bit");
		return (1);
	}

	float prio = 1.0f;
	VkDeviceQueueCreateInfo qci = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
		.queueFamilyIndex = (uint32_t)st->family,
		.queueCount = 1,
		.pQueuePriorities = &prio,
	};
	VkDeviceCreateInfo dci = {
		.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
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
make_buffer(struct state *st)
{
	VkBufferCreateInfo bci = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.size = BYTES,
		.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};
	STEP("vkCreateBuffer", vkCreateBuffer(st->dev, &bci, NULL, &st->buf),
	    DRIVER_REASON);
	VkMemoryRequirements mr;
	vkGetBufferMemoryRequirements(st->dev, st->buf, &mr);
	VkPhysicalDeviceMemoryProperties mp;
	vkGetPhysicalDeviceMemoryProperties(st->pd, &mp);
	int mt = find_memory(&mp, mr.memoryTypeBits);
	if (mt < 0) {
		step("memory type", VK_ERROR_FEATURE_NOT_PRESENT,
		    "no host-visible memory type fits the buffer");
		return (1);
	}
	VkMemoryAllocateInfo mai = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
		.allocationSize = mr.size,
		.memoryTypeIndex = (uint32_t)mt,
	};
	STEP("vkAllocateMemory", vkAllocateMemory(st->dev, &mai, NULL, &st->mem),
	    "the allocation failed (libnvrm memory or VA)");
	STEP("vkBindBufferMemory", vkBindBufferMemory(st->dev, st->buf, st->mem, 0),
	    DRIVER_REASON);
	STEP("vkMapMemory", vkMapMemory(st->dev, st->mem, 0, BYTES, 0, &st->map),
	    "the CPU map failed (libnvrm CPU mapping)");
	st->coherent = (mp.memoryTypes[mt].propertyFlags &
	    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
	memset(st->map, 0xee, BYTES);
	/* memory that is not host-coherent needs the CPU's writes flushed before
	 * the GPU runs (the driver's sync to the GPU) and the GPU's invalidated
	 * before the host reads (verify_buffer) */
	VkMappedMemoryRange range = {
		.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
		.memory = st->mem,
		.size = VK_WHOLE_SIZE,
	};
	if (!st->coherent)
		STEP("vkFlushMappedMemoryRanges",
		    vkFlushMappedMemoryRanges(st->dev, 1, &range), DRIVER_REASON);
	return (0);
}

static int
make_pipeline(struct state *st)
{
	VkDescriptorSetLayoutBinding b = {
		.binding = 0,
		.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		.descriptorCount = 1,
		.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
	};
	VkDescriptorSetLayoutCreateInfo dslci = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
		.bindingCount = 1,
		.pBindings = &b,
	};
	STEP("vkCreateDescriptorSetLayout",
	    vkCreateDescriptorSetLayout(st->dev, &dslci, NULL, &st->dsl), DRIVER_REASON);
	VkPushConstantRange pcr = {
		.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
		.size = 4,
	};
	VkPipelineLayoutCreateInfo plci = {
		.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
		.setLayoutCount = 1,
		.pSetLayouts = &st->dsl,
		.pushConstantRangeCount = 1,
		.pPushConstantRanges = &pcr,
	};
	STEP("vkCreatePipelineLayout",
	    vkCreatePipelineLayout(st->dev, &plci, NULL, &st->pl), DRIVER_REASON);
	VkShaderModuleCreateInfo smci = {
		.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
		.codeSize = sizeof(fill_spv),
		.pCode = fill_spv,
	};
	STEP("vkCreateShaderModule",
	    vkCreateShaderModule(st->dev, &smci, NULL, &st->sm), DRIVER_REASON);
	VkComputePipelineCreateInfo cpci = {
		.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
		.stage = {
			.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
			.stage = VK_SHADER_STAGE_COMPUTE_BIT,
			.module = st->sm,
			.pName = "main",
		},
		.layout = st->pl,
	};
	STEP("vkCreateComputePipelines",
	    vkCreateComputePipelines(st->dev, VK_NULL_HANDLE, 1, &cpci, NULL,
	    &st->pipe),
	    "the shader did not compile (NAK) or the shader memory failed");
	return (0);
}

static int
make_descriptors(struct state *st)
{
	VkDescriptorPoolSize ps = {
		.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		.descriptorCount = 1,
	};
	VkDescriptorPoolCreateInfo dpci = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
		.maxSets = 1,
		.poolSizeCount = 1,
		.pPoolSizes = &ps,
	};
	STEP("vkCreateDescriptorPool",
	    vkCreateDescriptorPool(st->dev, &dpci, NULL, &st->dp), DRIVER_REASON);
	VkDescriptorSetAllocateInfo dsai = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool = st->dp,
		.descriptorSetCount = 1,
		.pSetLayouts = &st->dsl,
	};
	STEP("vkAllocateDescriptorSets",
	    vkAllocateDescriptorSets(st->dev, &dsai, &st->ds), DRIVER_REASON);
	VkDescriptorBufferInfo dbi = { .buffer = st->buf, .range = BYTES };
	VkWriteDescriptorSet wds = {
		.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		.dstSet = st->ds,
		.descriptorCount = 1,
		.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
		.pBufferInfo = &dbi,
	};
	vkUpdateDescriptorSets(st->dev, 1, &wds, 0, NULL);
	return (0);
}

static int
record_commands(struct state *st)
{
	VkCommandPoolCreateInfo cpi = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.queueFamilyIndex = (uint32_t)st->family,
	};
	STEP("vkCreateCommandPool",
	    vkCreateCommandPool(st->dev, &cpi, NULL, &st->cp), DRIVER_REASON);
	VkCommandBufferAllocateInfo cbai = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
		.commandPool = st->cp,
		.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
		.commandBufferCount = 1,
	};
	STEP("vkAllocateCommandBuffers",
	    vkAllocateCommandBuffers(st->dev, &cbai, &st->cb), DRIVER_REASON);
	VkCommandBufferBeginInfo cbbi = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
	};
	STEP("vkBeginCommandBuffer", vkBeginCommandBuffer(st->cb, &cbbi), DRIVER_REASON);
	vkCmdBindPipeline(st->cb, VK_PIPELINE_BIND_POINT_COMPUTE, st->pipe);
	vkCmdBindDescriptorSets(st->cb, VK_PIPELINE_BIND_POINT_COMPUTE, st->pl,
	    0, 1, &st->ds, 0, NULL);
	uint32_t count = COUNT;
	vkCmdPushConstants(st->cb, st->pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4,
	    &count);
	vkCmdDispatch(st->cb, COUNT / 64, 1, 1);
	VkMemoryBarrier barrier = {
		.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
		.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
		.dstAccessMask = VK_ACCESS_HOST_READ_BIT,
	};
	vkCmdPipelineBarrier(st->cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
	    VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
	STEP("vkEndCommandBuffer", vkEndCommandBuffer(st->cb), DRIVER_REASON);
	return (0);
}

static int
submit_and_wait(struct state *st)
{
	VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	STEP("vkCreateFence", vkCreateFence(st->dev, &fci, NULL, &st->fence),
	    DRIVER_REASON);
	VkSubmitInfo si = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
		.commandBufferCount = 1,
		.pCommandBuffers = &st->cb,
	};
	STEP("vkQueueSubmit", vkQueueSubmit(st->queue, 1, &si, st->fence),
	    "the submit failed (GPFIFO ring, channel or sync)");
	VkResult r = vkWaitForFences(st->dev, 1, &st->fence, VK_TRUE,
	    30ull * 1000000000ull);
	STEP("vkWaitForFences", r, r == VK_TIMEOUT ?
	    "the GPU did not finish the dispatch in 30 seconds" :
	    "the wait failed (device lost: the channel's error notifier or the "
	    "semaphore is in the driver log)");
	return (0);
}

/* The number of words that are not 3 * i + 7; the first four are printed. */
static uint32_t
verify_buffer(const struct state *st)
{
	const uint32_t *d = st->map;
	uint32_t bad = 0;

	if (!st->coherent) {
		VkMappedMemoryRange range = {
			.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
			.memory = st->mem,
			.size = VK_WHOLE_SIZE,
		};
		if (step("vkInvalidateMappedMemoryRanges",
		    vkInvalidateMappedMemoryRanges(st->dev, 1, &range),
		    DRIVER_REASON) != 0)
			return (COUNT);
	}

	for (uint32_t i = 0; i < COUNT; i++) {
		if (d[i] == i * 3u + 7u)
			continue;
		if (bad < 4)
			printf("{\"schema\":\"nvk-nvrm-compute/1\","
			    "\"mismatch\":%u,\"got\":%u,\"want\":%u}\n", i,
			    d[i], i * 3u + 7u);
		bad++;
	}
	step("verify", bad == 0 ? VK_SUCCESS : VK_ERROR_UNKNOWN,
	    "the buffer does not hold 3 * i + 7 after the dispatch: "
	    "the shader ran wrong, did not run, or the host reads stale "
	    "memory");
	return (bad);
}

static void
destroy_all(struct state *st)
{
	vkDestroyFence(st->dev, st->fence, NULL);
	vkDestroyCommandPool(st->dev, st->cp, NULL);
	vkDestroyDescriptorPool(st->dev, st->dp, NULL);
	vkDestroyPipeline(st->dev, st->pipe, NULL);
	vkDestroyShaderModule(st->dev, st->sm, NULL);
	vkDestroyPipelineLayout(st->dev, st->pl, NULL);
	vkDestroyDescriptorSetLayout(st->dev, st->dsl, NULL);
	vkUnmapMemory(st->dev, st->mem);
	vkFreeMemory(st->dev, st->mem, NULL);
	vkDestroyBuffer(st->dev, st->buf, NULL);
	vkDestroyDevice(st->dev, NULL);
	vkDestroyInstance(st->inst, NULL);
}

int
main(int argc, char **argv)
{
	int submit_only = argc > 1 && strcmp(argv[1], "--submit-only") == 0;
	struct state st;

	if (argc > 2 || (argc == 2 && !submit_only)) {
		fprintf(stderr, "usage: nvk-nvrm-compute [--submit-only]\n");
		return (4);
	}
	int (*const steps[])(struct state *) = {
		make_device, make_buffer, make_pipeline, make_descriptors,
		record_commands, submit_and_wait,
	};
	int rc;

	memset(&st, 0, sizeof(st));
	for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
		rc = steps[i](&st);
		if (rc != 0) {
			verdict(rc == 2 ? "no device" : "a step failed", 0);
			return (rc);
		}
	}

	uint32_t bad = submit_only ? 0 : verify_buffer(&st);
	destroy_all(&st);

	verdict(submit_only ? "dispatch completed" :
	    bad == 0 ? "compute dispatch wrote the buffer" :
	    "dispatch completed, buffer wrong", bad == 0);
	return (bad == 0 ? 0 : 3);
}
