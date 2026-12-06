/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nvkmd/bar.c: the BAR of a host that maps device memory as a device mapping.
 *
 * CloudBSD private fork (FORK-NOTES.md).
 */

#include "nvkmd_test.h"

/* A discrete GPU on a host whose OS layer maps device memory write-combined
 * as Device-nGnRE (the "altra" profile on an arm64 host: a 256 MiB BAR, and
 * hw.nvidia.altra_device_wc_active is 1).  The BAR must not be reported as
 * host-visible, and the memory NVK maps (LOCAL and CAN_MAP: its heaps, zero
 * page and command buffers) must come from system memory, so that the CPU
 * map works.  Before the fix the capability was read the wrong way round:
 * the BAR was reported, the memory went to VRAM and every map failed with
 * "the CPU mapping of this memory is a device mapping" at vkCreateDevice. */
static void
test_bar_device_mapped(void)
{
	struct nvkmd_nvrm_enum *e = NULL;
	struct nvkmd_pdev *p = NULL;
	struct nvkmd_dev *d = NULL;
	struct nvkmd_mem *m = NULL;
	void *map = NULL;
	VkResult r;

	setenv("NVRM_FAKE_PROFILE", "altra", 1);
	setenv("NVRM_FAKE_HOST", "arm64", 1);
	CHECK_VK(nvkmd_nvrm_enum_open(NULL, 0, &e), VK_SUCCESS);
	CHECK_EQ(nvkmd_nvrm_enum_count(e), 1);
	CHECK_VK(nvkmd_nvrm_enum_create_pdev(e, 0, NULL, 0, &p), VK_SUCCESS);
	CHECK_VK(nvkmd_pdev_create_dev(p, NULL, &d), VK_SUCCESS);

	/* the card has a BAR, and no safe CPU map of it */
	CHECK_EQ(p->dev_info.type, NV_DEVICE_TYPE_DIS);
	CHECK(p->dev_info.vram_size_B > 0);
	CHECK_EQ(p->dev_info.bar_size_B, 0);

	/* what NVK maps: LOCAL | CAN_MAP is system memory, and maps */
	CHECK_VK(nvkmd_dev_alloc_mem(d, DEVOBJ, K64, 0,
	    NVKMD_MEM_LOCAL | NVKMD_MEM_CAN_MAP, &m), VK_SUCCESS);
	CHECK(nvkmd_nvrm_mem(m)->cpu_attr != NVRM_ATTR_DEVICE);
	CHECK_VK(nvkmd_mem_map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL, &map),
	    VK_SUCCESS);
	CHECK(map != NULL);
	if (map != NULL) {
		memset(map, 0x5a, K64);	/* unaligned and wide: no trap */
		nvkmd_mem_unmap(m, 0);
	}
	nvkmd_mem_unref(m);

	/* nvkmd_dev_alloc_mapped_mem is the call NVK's heaps use */
	CHECK_VK(nvkmd_dev_alloc_mapped_mem(d, DEVOBJ, K64, 0, NVKMD_MEM_LOCAL,
	    NVKMD_MEM_MAP_WR, &m), VK_SUCCESS);
	CHECK(m->map != NULL);
	nvkmd_mem_unref(m);

	/* negative: memory that names VRAM keeps VRAM, and its CPU map is
	 * refused with the reason, not faulted on */
	CHECK_VK(nvkmd_dev_alloc_mem(d, DEVOBJ, K64, 0,
	    NVKMD_MEM_VRAM | NVKMD_MEM_CAN_MAP, &m), VK_SUCCESS);
	CHECK_EQ(nvkmd_nvrm_mem(m)->cpu_attr, NVRM_ATTR_DEVICE);
	r = nvkmd_mem_map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL, &map);
	CHECK_VK(r, VK_ERROR_MEMORY_MAP_FAILED);
	/* negative: VRAM that is not mappable is refused too */
	nvkmd_mem_unref(m);
	CHECK_VK(nvkmd_dev_alloc_mem(d, DEVOBJ, K64, 0, NVKMD_MEM_VRAM, &m),
	    VK_SUCCESS);
	CHECK_VK(nvkmd_mem_map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL, &map),
	    VK_ERROR_MEMORY_MAP_FAILED);
	nvkmd_mem_unref(m);
	nvkmd_dev_destroy(d);
	nvkmd_pdev_destroy(p);

	/* The enumeration reads the GPU's information once, so each case
	 * below injects before it opens its own. */
	nvkmd_nvrm_enum_unref(e);

	/* negative: the OS layer reports nothing about it (fail closed): no
	 * BAR */
	nvrm_fake_inject(NVRM_P_CAP_OS_DEVICE_WC, NVRM_R_OS_NOT_REPORTED);
	CHECK_VK(nvkmd_nvrm_enum_open(NULL, 0, &e), VK_SUCCESS);
	CHECK_VK(nvkmd_nvrm_enum_create_pdev(e, 0, NULL, 0, &p), VK_SUCCESS);
	CHECK_EQ(p->dev_info.bar_size_B, 0);
	nvkmd_pdev_destroy(p);
	nvkmd_nvrm_enum_unref(e);
	nvrm_fake_inject_clear();

	/* the other way: write-combining is Normal non-cacheable (the value is
	 * 0), and the BAR is reported with the size libnvrm gives */
	nvrm_fake_inject_value(NVRM_P_CAP_OS_DEVICE_WC, 0);
	CHECK_VK(nvkmd_nvrm_enum_open(NULL, 0, &e), VK_SUCCESS);
	CHECK_VK(nvkmd_nvrm_enum_create_pdev(e, 0, NULL, 0, &p), VK_SUCCESS);
	CHECK_EQ(p->dev_info.bar_size_B, 256ull << 20);

	/* and the access, not only the metadata: with the BAR host-visible,
	 * mappable LOCAL memory stays in VRAM, the CPU map of it is not a
	 * Device map, and it takes a misaligned memset and 8 byte store (the
	 * fake does not trap on a Device map here; the check is that the map
	 * is made and is not a Device map, and that data survives) */
	CHECK_VK(nvkmd_pdev_create_dev(p, NULL, &d), VK_SUCCESS);
	m = NULL;
	CHECK_VK(nvkmd_dev_alloc_mem(d, DEVOBJ, K64, 0,
	    NVKMD_MEM_LOCAL | NVKMD_MEM_CAN_MAP, &m), VK_SUCCESS);
	if (m != NULL) {
		nvrm_mem_info mi = { .size = sizeof(mi) };
		CHECK_EQ(nvrm_mem_info_get(nvkmd_nvrm_mem(m)->mem, &mi), NVRM_OK);
		CHECK_EQ(mi.place, NVRM_PLACE_VIDMEM);
		CHECK(nvkmd_nvrm_mem(m)->cpu_attr != NVRM_ATTR_DEVICE);
		map = NULL;
		CHECK_VK(nvkmd_mem_map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL,
		    &map), VK_SUCCESS);
		CHECK(map != NULL);
		if (map != NULL) {
			uint8_t *b = map;
			uint64_t w = 0x1122334455667788ull;
			uint64_t back = 0;
			/* misaligned: a start one byte in, and an 8 byte
			 * store at an odd offset */
			memset(b + 1, 0xa5, K64 - 3);
			memcpy(b + 3, &w, sizeof(w));
			memcpy(&back, b + 3, sizeof(back));
			CHECK_EQ(back, w);
			CHECK_EQ(b[K64 - 3], 0xa5);
			nvkmd_mem_unmap(m, 0);
		}
		nvkmd_mem_unref(m);
	}
	nvkmd_dev_destroy(d);
	nvkmd_pdev_destroy(p);
	nvkmd_nvrm_enum_unref(e);
	nvrm_fake_inject_clear();

	setenv("NVRM_FAKE_PROFILE", "discrete", 1);
	unsetenv("NVRM_FAKE_HOST");
}

void
run_bar(void)
{
	test_bar_device_mapped();
}
