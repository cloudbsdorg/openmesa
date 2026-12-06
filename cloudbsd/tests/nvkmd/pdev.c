/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nvkmd/pdev.c: the physical device and the error reporting.
 *
 * CloudBSD private fork (FORK-NOTES.md).
 */

#include "nvkmd_test.h"

/* ---- pdev, sync type ---------------------------------------------------- */

static void
test_pdev(void)
{
	const struct nv_device_info *di = &pdev->dev_info;

	CHECK_EQ(di->type, NV_DEVICE_TYPE_DIS);
	CHECK_EQ(di->chipset, 0x1b6);
	CHECK(strcmp(di->chipset_name, "GB206") == 0);
	CHECK(di->device_name[0] != '\0');
	CHECK_EQ(di->sm, 120);
	CHECK(di->mp_per_tpc > 0 && di->max_warps_per_mp > 0);
	CHECK(di->max_blocks_per_mp > 0 && di->max_smem_per_wg_kB > 0);
	CHECK(di->sm_smem_size_count > 0);
	CHECK(di->nc_atom_size_B > 0);
	CHECK(di->cls_gpfifo != 0 && di->cls_compute != 0 && di->cls_eng3d != 0);
	/* NVK compares the class with Fermi's: it is never 0 */
	CHECK(di->cls_m2mf > 0x9039);
	CHECK(!di->has_zcull_info);
	/* the discrete profile has no write-combined BAR signal */
	CHECK_EQ(di->bar_size_B, 0);
	CHECK(pdev->kmd_info.has_get_vram_used);
	CHECK(!pdev->kmd_info.has_dma_buf);
	CHECK(!pdev->kmd_info.has_alloc_tiled);
	CHECK(!pdev->kmd_info.has_map_fixed);
	CHECK(!pdev->kmd_info.has_overmap);
	CHECK_EQ(pdev->bind_align_B, 64 * 1024);
	CHECK_EQ(nvkmd_pdev_get_drm_primary_fd(pdev), -1);
	CHECK(nvkmd_pdev_get_vram_used(pdev) > 0);
	CHECK(pdev->sync_types[0]->features & VK_SYNC_FEATURE_TIMELINE);
	CHECK(pdev->sync_types[1]->features & VK_SYNC_FEATURE_BINARY);
	CHECK(pdev->sync_types[2] == NULL);
	CHECK(dev->va_end > dev->va_start);
	CHECK_EQ(nvkmd_dev_get_drm_fd(dev), -1);
}

/* A GPU whose information lacks a value NVK needs is skipped, with the
 * reason logged: each value the backend requires is made unavailable in
 * turn, and the enumeration or the pdev must refuse the GPU.  The control
 * (nothing injected) makes a pdev. */
static void
pdev_refused(int prop, const char *what)
{
	struct nvkmd_nvrm_enum *e = NULL;
	struct nvkmd_pdev *p = NULL;
	VkResult r;

	nvrm_fake_inject(prop, NVRM_R_RM_FAILED);
	r = nvkmd_nvrm_enum_open(NULL, 0, &e);
	if (r == VK_SUCCESS) {
		r = nvkmd_nvrm_enum_create_pdev(e, 0, NULL, 0, &p);
		nvkmd_nvrm_enum_unref(e);
	}
	nvrm_fake_inject_clear();
	checks++;
	if (r != VK_ERROR_INCOMPATIBLE_DRIVER || p != NULL) {
		failed++;
		printf("FAIL %s: a GPU with no %s was not refused (%d)\n",
		    __FILE__, what, (int)r);
		if (p != NULL)
			nvkmd_pdev_destroy(p);
	}
}

static void
test_pdev_refused(void)
{
	struct nvkmd_nvrm_enum *e = NULL;
	struct nvkmd_pdev *p = NULL;
	static const uint32_t unknown_classes[] = { 0x0080, 0x2080, 0x1234 };

	pdev_refused(NVRM_P_ARCHITECTURE, "architecture");
	pdev_refused(NVRM_P_IMPLEMENTATION, "implementation");
	pdev_refused(NVRM_P_SM_VERSION, "SM version");
	pdev_refused(NVRM_P_GPC_MASK, "GPC count");
	pdev_refused(NVRM_P_PCI_DEVICE, "PCI device id");
	pdev_refused(NVRM_P_PCI_DOMAIN, "PCI address");
	pdev_refused(NVRM_P_VRAM_KB, "VRAM size on a discrete GPU");
	pdev_refused(NVRM_P_MAX_WARPS_PER_MP, "warps per multiprocessor");

	/* classes the GPU does not list: no GPFIFO, compute or 3D class */
	nvrm_fake_inject_classes(unknown_classes, 3);
	CHECK_VK(nvkmd_nvrm_enum_open(NULL, 0, &e), VK_SUCCESS);
	CHECK_VK(nvkmd_nvrm_enum_create_pdev(e, 0, NULL, 0, &p),
	    VK_ERROR_INCOMPATIBLE_DRIVER);
	nvkmd_nvrm_enum_unref(e);
	nvrm_fake_inject_clear();

	/* no NVIDIA driver, and no GPU: no pdev and no error of NVK's own */
	e = NULL;
	setenv("NVRM_FAKE_FAIL", "open", 1);
	CHECK_VK(nvkmd_nvrm_enum_open(NULL, 0, &e),
	    VK_ERROR_INCOMPATIBLE_DRIVER);
	CHECK(e == NULL);
	setenv("NVRM_FAKE_FAIL", "nogpu", 1);
	CHECK_VK(nvkmd_nvrm_enum_open(NULL, 0, &e), VK_SUCCESS);
	CHECK_EQ(nvkmd_nvrm_enum_count(e), 0);
	nvkmd_nvrm_enum_unref(e);
	unsetenv("NVRM_FAKE_FAIL");
	nvkmd_nvrm_enum_unref(NULL);

	/* the control: nothing injected, a pdev is made */
	CHECK_VK(nvkmd_nvrm_enum_open(NULL, 0, &e), VK_SUCCESS);
	CHECK_VK(nvkmd_nvrm_enum_create_pdev(e, 0, NULL, 0, &p), VK_SUCCESS);
	nvkmd_pdev_destroy(p);
	nvkmd_nvrm_enum_unref(e);
}

static void
test_errorf(void)
{
	struct vk_object_base pobj = {
		.type = VK_OBJECT_TYPE_PHYSICAL_DEVICE,
	};

	/* The runtime asserts on a device-class code with a physical device
	 * object: the backend logs these itself and returns the code. */
	CHECK_VK(nvrm_errorf(&pobj, VK_ERROR_MEMORY_MAP_FAILED, "x %d", 1),
	    VK_ERROR_MEMORY_MAP_FAILED);
	CHECK_VK(nvrm_errorf(&pobj, VK_ERROR_OUT_OF_DEVICE_MEMORY),
	    VK_ERROR_OUT_OF_DEVICE_MEMORY);
	/* no object at all */
	CHECK_VK(nvrm_errorf(NULL, VK_ERROR_UNKNOWN, "no object"),
	    VK_ERROR_UNKNOWN);
	/* a device object goes through the runtime */
	CHECK_VK(nvrm_errorf(DEVOBJ, VK_ERROR_MEMORY_MAP_FAILED, "dev"),
	    VK_ERROR_MEMORY_MAP_FAILED);
	/* the mapping of libnvrm errors */
	CHECK_VK(nvkmd_nvrm_error(NULL, NULL, NVRM_E_NOMEM,
	    VK_ERROR_UNKNOWN, "t"), VK_ERROR_OUT_OF_HOST_MEMORY);
	CHECK_VK(nvkmd_nvrm_error(NULL, NULL, NVRM_E_TIMEOUT,
	    VK_ERROR_UNKNOWN, "t"), VK_ERROR_DEVICE_LOST);
	CHECK_VK(nvkmd_nvrm_error(NULL, NULL, NVRM_E_LOST,
	    VK_ERROR_UNKNOWN, "t"), VK_ERROR_DEVICE_LOST);
	CHECK_VK(nvkmd_nvrm_error(NULL, cl(), NVRM_E_RM,
	    VK_ERROR_OUT_OF_DEVICE_MEMORY, "t"), VK_ERROR_OUT_OF_DEVICE_MEMORY);
}

void
run_pdev(void)
{
	test_pdev();
	test_pdev_refused();
	test_errorf();
}
