/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nvkmd/ext_caps.c: the device extensions and the external handle types
 * follow what the backend can serve.  The nvrm backend refuses dma-buf,
 * tiled allocation, fixed map, fd sync and video, and has no DRM node, so it
 * must advertise none of the extensions built on them; a backend that has
 * the capabilities keeps them.
 *
 * CloudBSD private fork (FORK-NOTES.md).
 */

#include "nvkmd_test.h"

#include "nvk_physical_device.h"
#include "vk_common_entrypoints.h"

#include <sys/types.h>

/* The render node a backend with a DRM device reports (major, minor). */
#define TEST_DRM_RENDER_MAJOR 226
#define TEST_DRM_RENDER_MINOR 128

/* The extensions that need the dma-buf capability. */
#define CHECK_DMA_BUF_EXTS(ext, want) do { \
	CHECK_EQ((ext).KHR_external_memory_fd, (want)); \
	CHECK_EQ((ext).EXT_external_memory_dma_buf, (want)); \
} while (0)

/* The extensions that need tiled allocation as well as dma-buf. */
#define CHECK_MODIFIER_EXTS(ext, want) \
	CHECK_EQ((ext).EXT_image_drm_format_modifier, (want))

#define CHECK_DRM_NODE_EXTS(ext, want) \
	CHECK_EQ((ext).EXT_physical_device_drm, (want))

#define CHECK_MAP_FIXED_EXTS(ext, want) \
	CHECK_EQ((ext).EXT_map_memory_placed, (want))

#define CHECK_FD_SYNC_EXTS(ext, want) do { \
	CHECK_EQ((ext).KHR_external_semaphore_fd, (want)); \
	CHECK_EQ((ext).KHR_external_fence_fd, (want)); \
} while (0)

/* Video decode needs a decode engine; the queue and maintenance extensions
 * follow the codec. */
#define CHECK_VIDEO_EXTS(ext, want) do { \
	CHECK_EQ((ext).KHR_video_queue, (want)); \
	CHECK_EQ((ext).KHR_video_decode_queue, (want)); \
	CHECK_EQ((ext).KHR_video_decode_h264, (want)); \
	CHECK_EQ((ext).KHR_video_maintenance1, (want)); \
	CHECK_EQ((ext).KHR_video_maintenance2, (want)); \
} while (0)

#define NO_HANDLE_TYPES 0

/* A sync type that imports and exports fds, as a backend with fd sync has. */
static VkResult
fd_import(UNUSED struct vk_device *d, UNUSED struct vk_sync *s,
    UNUSED int fd)
{
	return VK_SUCCESS;
}

static VkResult
fd_export(UNUSED struct vk_device *d, UNUSED struct vk_sync *s, UNUSED int *fd)
{
	return VK_SUCCESS;
}

static const struct vk_sync_type fd_sync_type = {
	.features = VK_SYNC_FEATURE_BINARY | VK_SYNC_FEATURE_GPU_WAIT |
	    VK_SYNC_FEATURE_CPU_WAIT | VK_SYNC_FEATURE_CPU_RESET,
	.import_opaque_fd = fd_import,
	.export_opaque_fd = fd_export,
	.import_sync_file = fd_import,
	.export_sync_file = fd_export,
};

static const struct vk_sync_type *const fd_sync_types[] = {
	&fd_sync_type,
	NULL,
};

/* A sync type that can only export a sync file. */
static const struct vk_sync_type export_sync_file_only_type = {
	.features = VK_SYNC_FEATURE_BINARY | VK_SYNC_FEATURE_GPU_WAIT |
	    VK_SYNC_FEATURE_CPU_WAIT | VK_SYNC_FEATURE_CPU_RESET,
	.export_sync_file = fd_export,
};

static const struct vk_sync_type *const export_sync_file_only_types[] = {
	&export_sync_file_only_type,
	NULL,
};

/* A sync type that can only import an opaque fd: it serves no fd handle. */
static const struct vk_sync_type import_only_type = {
	.features = VK_SYNC_FEATURE_BINARY | VK_SYNC_FEATURE_GPU_WAIT |
	    VK_SYNC_FEATURE_CPU_WAIT | VK_SYNC_FEATURE_CPU_RESET,
	.import_opaque_fd = fd_import,
};

static const struct vk_sync_type *const import_only_types[] = {
	&import_only_type,
	NULL,
};

/* A backend that has every capability: the control. */
static void
make_full_backend(struct nvkmd_pdev *p)
{
	p->kmd_info.has_dma_buf = true;
	p->kmd_info.has_alloc_tiled = true;
	p->kmd_info.has_map_fixed = true;
	p->drm.render_dev = makedev(TEST_DRM_RENDER_MAJOR,
	    TEST_DRM_RENDER_MINOR);
	p->sync_types = fd_sync_types;
}

static void
semaphore_types(const struct vk_sync_type *const *types, bool *opaque,
    bool *sync_file)
{
	struct vk_physical_device phys;
	VkExternalSemaphoreProperties props = {
		.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES,
	};
	VkPhysicalDeviceExternalSemaphoreInfo info = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,
	};

	memset(&phys, 0, sizeof(phys));
	phys.base.type = VK_OBJECT_TYPE_PHYSICAL_DEVICE;
	phys.supported_sync_types = types;
	info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
	vk_common_GetPhysicalDeviceExternalSemaphoreProperties(
	    vk_physical_device_to_handle(&phys), &info, &props);
	*opaque = props.compatibleHandleTypes != 0;
	info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
	vk_common_GetPhysicalDeviceExternalSemaphoreProperties(
	    vk_physical_device_to_handle(&phys), &info, &props);
	*sync_file = props.compatibleHandleTypes != 0;
}

static void
fence_types(const struct vk_sync_type *const *types, bool *opaque,
    bool *sync_file)
{
	struct vk_physical_device phys;
	VkExternalFenceProperties props = {
		.sType = VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES,
	};
	VkPhysicalDeviceExternalFenceInfo info = {
		.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO,
	};

	memset(&phys, 0, sizeof(phys));
	phys.base.type = VK_OBJECT_TYPE_PHYSICAL_DEVICE;
	phys.supported_sync_types = types;
	info.handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_FD_BIT;
	vk_common_GetPhysicalDeviceExternalFenceProperties(
	    vk_physical_device_to_handle(&phys), &info, &props);
	*opaque = props.compatibleHandleTypes != 0;
	info.handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT;
	vk_common_GetPhysicalDeviceExternalFenceProperties(
	    vk_physical_device_to_handle(&phys), &info, &props);
	*sync_file = props.compatibleHandleTypes != 0;
}

/* The nvrm backend: its own capability set, as the backend reports it. */
static void
test_nvrm_advertises_only_what_works(void)
{
	struct nvk_instance instance;
	struct vk_device_extension_table ext;
	bool opaque, sync_file;

	/* the user opted in to video: the backend has no decode engine */
	memset(&instance, 0, sizeof(instance));
	instance.experimental_flags = NVK_EXPERIMENTAL_VIDEO;
	nvkmd_get_device_extensions(&instance, pdev, &ext);
	CHECK_DMA_BUF_EXTS(ext, false);
	CHECK_MODIFIER_EXTS(ext, false);
	CHECK_DRM_NODE_EXTS(ext, false);
	CHECK_MAP_FIXED_EXTS(ext, false);
	CHECK_FD_SYNC_EXTS(ext, false);
	CHECK_VIDEO_EXTS(ext, false);

	CHECK_EQ(nvk_external_memory_handle_types(pdev), NO_HANDLE_TYPES);

	semaphore_types(pdev->sync_types, &opaque, &sync_file);
	CHECK(!opaque && !sync_file);
	fence_types(pdev->sync_types, &opaque, &sync_file);
	CHECK(!opaque && !sync_file);
}

/* One capability at a time: only the extensions it carries appear. */
static void
test_each_capability_carries_its_extensions(void)
{
	struct nvk_instance instance;
	struct vk_device_extension_table ext;
	struct nvkmd_pdev p;

	memset(&instance, 0, sizeof(instance));

	p = *pdev;
	p.kmd_info.has_dma_buf = true;
	nvkmd_get_device_extensions(&instance, &p, &ext);
	CHECK_DMA_BUF_EXTS(ext, true);
	CHECK_MODIFIER_EXTS(ext, false);
	CHECK_EQ(nvk_external_memory_handle_types(&p),
	    VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT |
	    VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT);

	p = *pdev;
	p.kmd_info.has_dma_buf = true;
	p.kmd_info.has_alloc_tiled = true;
	nvkmd_get_device_extensions(&instance, &p, &ext);
	CHECK_MODIFIER_EXTS(ext, true);

	/* tiled allocation without dma-buf cannot export a modifier */
	p = *pdev;
	p.kmd_info.has_alloc_tiled = true;
	nvkmd_get_device_extensions(&instance, &p, &ext);
	CHECK_MODIFIER_EXTS(ext, false);

	p = *pdev;
	p.kmd_info.has_map_fixed = true;
	nvkmd_get_device_extensions(&instance, &p, &ext);
	CHECK_MAP_FIXED_EXTS(ext, true);
	CHECK_DMA_BUF_EXTS(ext, false);
	CHECK_EQ(nvk_external_memory_handle_types(&p), NO_HANDLE_TYPES);

	p = *pdev;
	p.drm.render_dev = makedev(TEST_DRM_RENDER_MAJOR,
	    TEST_DRM_RENDER_MINOR);
	nvkmd_get_device_extensions(&instance, &p, &ext);
	CHECK_DRM_NODE_EXTS(ext, true);
	CHECK_EQ(nvk_external_memory_handle_types(&p), NO_HANDLE_TYPES);

	p = *pdev;
	p.sync_types = fd_sync_types;
	nvkmd_get_device_extensions(&instance, &p, &ext);
	CHECK_FD_SYNC_EXTS(ext, true);
	CHECK_EQ(nvk_external_memory_handle_types(&p), NO_HANDLE_TYPES);

	/* half an fd interface serves nothing */
	p = *pdev;
	p.sync_types = import_only_types;
	nvkmd_get_device_extensions(&instance, &p, &ext);
	CHECK_FD_SYNC_EXTS(ext, false);

	p = *pdev;
	p.sync_types = export_sync_file_only_types;
	nvkmd_get_device_extensions(&instance, &p, &ext);
	CHECK_FD_SYNC_EXTS(ext, false);

	/* a DRM node is a render or a primary device number */
	p = *pdev;
	p.drm.primary_dev = makedev(TEST_DRM_RENDER_MAJOR,
	    TEST_DRM_RENDER_MINOR);
	nvkmd_get_device_extensions(&instance, &p, &ext);
	CHECK_DRM_NODE_EXTS(ext, true);
}

/* A backend with every capability keeps what the table lists. */
static void
test_full_backend_keeps_them(void)
{
	struct nvk_instance instance;
	struct vk_device_extension_table ext;
	struct nvkmd_pdev p = *pdev;
	bool opaque, sync_file;

	memset(&instance, 0, sizeof(instance));
	make_full_backend(&p);
	nvkmd_get_device_extensions(&instance, &p, &ext);
	CHECK_DMA_BUF_EXTS(ext, true);
	CHECK_MODIFIER_EXTS(ext, true);
	CHECK_DRM_NODE_EXTS(ext, true);
	CHECK_MAP_FIXED_EXTS(ext, true);
	CHECK_FD_SYNC_EXTS(ext, true);
	CHECK_EQ(nvk_external_memory_handle_types(&p),
	    VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT |
	    VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT);

	semaphore_types(p.sync_types, &opaque, &sync_file);
	CHECK(opaque && sync_file);
	fence_types(p.sync_types, &opaque, &sync_file);
	CHECK(opaque && sync_file);
}

void
run_ext_caps(void)
{
	test_nvrm_advertises_only_what_works();
	test_each_capability_carries_its_extensions();
	test_full_backend_keeps_them();
}
