/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nvkmd/fixtures.c: the device the backend works for, and the helpers every
 * case uses.
 *
 * CloudBSD private fork (FORK-NOTES.md).
 */

#include "nvkmd_test.h"

int checks, failed;

/* The device the backend works for, with just enough of the runtime's
 * objects behind it for vk_errorf() and the syncs. */
static struct vk_instance instance;

static struct vk_physical_device phys;

struct vk_device vkdev;

struct vk_object_base *DEVOBJ = &vkdev.base;

struct nvkmd_pdev *pdev;

struct nvkmd_dev *dev;

void
init_runtime_objects(void)
{
	memset(&instance, 0, sizeof(instance));
	instance.base.type = VK_OBJECT_TYPE_INSTANCE;
	instance.base.client_visible = true;
	list_inithead(&instance.debug_utils.callbacks);
	list_inithead(&instance.debug_report.callbacks);
	memset(&phys, 0, sizeof(phys));
	phys.base.type = VK_OBJECT_TYPE_PHYSICAL_DEVICE;
	phys.base.client_visible = true;
	phys.instance = &instance;
	memset(&vkdev, 0, sizeof(vkdev));
	vkdev.base.type = VK_OBJECT_TYPE_DEVICE;
	vkdev.base.device = &vkdev;
	vkdev.base.client_visible = true;
	vkdev.physical = &phys;
	vkdev.alloc = *vk_default_allocator();
}

nvrm_client *
cl(void)
{
	return nvkmd_nvrm_dev(dev)->cl;
}

fake_mem_stats
stats(void)
{
	fake_mem_stats st;

	nvrm_fake_mem_stats_get(&st);
	return st;
}

bool
same_live(const fake_mem_stats *a, const fake_mem_stats *b)
{
	return a->objects == b->objects && a->reservations == b->reservations &&
	    a->gpu_maps == b->gpu_maps;
}

VkResult
alloc(uint64_t size, enum nvkmd_mem_flags flags, struct nvkmd_mem **m)
{
	return nvkmd_dev_alloc_mem(dev, DEVOBJ, size, 0, flags, m);
}

void *
cpu_map(struct nvkmd_mem *m)
{
	void *p = NULL;

	if (nvkmd_mem_map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL, &p) != VK_SUCCESS)
		return NULL;
	return p;
}

/* Read the bytes the GPU sees at va. */
int
gpu_read(uint64_t va, void *buf, size_t len)
{
	return nvrm_fake_gpu_access(cl(), va, buf, len, 0);
}

bool
gpu_sees(uint64_t va, size_t len)
{
	uint8_t b[64];

	return gpu_read(va, b, len < sizeof(b) ? len : sizeof(b)) == 0;
}
