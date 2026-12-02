/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (FORK-NOTES.md).
 *
 * Unit tests of the nvkmd "nvrm" backend against libnvrm's fake backend (a
 * software GPU with a GPFIFO engine that runs semaphore methods and pitch
 * copies).  The test builds the backend's own objects (pdev, dev, mem, va,
 * ctx, sync) and drives every operation, and every error path of every
 * operation: bad arguments, each libnvrm call failing (libnvrm's fault
 * injection), a dead channel, a sync that fails.  After the last test the
 * fake must hold no client, object, reservation or mapping.
 *
 * Run by "make test" (meson test nvkmd_nvrm).  Exit status: the number of
 * failed checks.
 */
#include "nvkmd/nvrm/nvkmd_nvrm_priv.h"

#include "util/os_time.h"

#include "vk_alloc.h"
#include "vk_device.h"
#include "vk_instance.h"
#include "vk_physical_device.h"
#include "vk_sync.h"

#include "c11/threads.h"

#include <sys/mman.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* libnvrm's test controls of the fake backend (lib/libnvrm/nvrm_fake.h and
 * nvrm_internal.h, not installed): the operations whose failure it injects,
 * the properties it makes unavailable, and the software GPU's access.
 * test_fake_ops() reads each operation back by the failure it injects. */
#include "nvrm_fake.h"
#include "nvrm_internal.h"

#define FAKE_OP_CLIENT_OPEN	NVRM_FAKE_OP_CLIENT_OPEN
#define FAKE_OP_VA_RESERVE	NVRM_FAKE_OP_VA_RESERVE
#define FAKE_OP_ALLOC		NVRM_FAKE_OP_ALLOC
#define FAKE_OP_MAP_GPU		NVRM_FAKE_OP_MAP_GPU
#define FAKE_OP_MAP_CPU		NVRM_FAKE_OP_MAP_CPU
#define FAKE_OP_UNMAP_GPU	NVRM_FAKE_OP_UNMAP_GPU
#define FAKE_OP_UNMAP_CPU	NVRM_FAKE_OP_UNMAP_CPU
#define FAKE_OP_OVERMAP_CPU	NVRM_FAKE_OP_OVERMAP_CPU

typedef nvrm_fake_mem_stats fake_mem_stats;

/* The copy engine's methods, as the fake runs them. */
#define COPY_OFFSET_IN_UPPER	0x400
#define COPY_PITCH_IN		0x410
#define COPY_LAUNCH_DMA		0x300
#define COPY_SUBCH		4

static int checks, failed;

#define CHECK(c) do { \
	checks++; \
	if (!(c)) { \
		failed++; \
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
	} \
} while (0)
#define CHECK_EQ(a, b) do { \
	long long a_ = (long long)(a), b_ = (long long)(b); \
	checks++; \
	if (a_ != b_) { \
		failed++; \
		printf("FAIL %s:%d: %s == %s (%lld, %lld)\n", __FILE__, \
		    __LINE__, #a, #b, a_, b_); \
	} \
} while (0)
#define CHECK_VK(a, b) do { \
	VkResult va_ = (a), vb_ = (b); \
	checks++; \
	if (va_ != vb_) { \
		failed++; \
		printf("FAIL %s:%d: %s == %s (%d, %d)\n", __FILE__, __LINE__, \
		    #a, #b, (int)va_, (int)vb_); \
	} \
} while (0)

/* The device the backend works for, with just enough of the runtime's
 * objects behind it for vk_errorf() and the syncs. */
static struct vk_instance instance;
static struct vk_physical_device phys;
static struct vk_device vkdev;
static struct vk_object_base *DEVOBJ = &vkdev.base;

static struct nvkmd_nvrm_enum *nvenum;
static struct nvkmd_pdev *pdev;
static struct nvkmd_dev *dev;

static void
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

static nvrm_client *
cl(void)
{
	return nvkmd_nvrm_dev(dev)->cl;
}

static fake_mem_stats
stats(void)
{
	fake_mem_stats st;

	nvrm_fake_mem_stats_get(&st);
	return st;
}

static bool
same_live(const fake_mem_stats *a, const fake_mem_stats *b)
{
	return a->objects == b->objects && a->reservations == b->reservations &&
	    a->gpu_maps == b->gpu_maps;
}

/* ---- helpers ------------------------------------------------------------ */

#define PAGE 4096ull
#define K64 (64ull * 1024)

static VkResult
alloc(uint64_t size, enum nvkmd_mem_flags flags, struct nvkmd_mem **m)
{
	return nvkmd_dev_alloc_mem(dev, DEVOBJ, size, 0, flags, m);
}

static void *
cpu_map(struct nvkmd_mem *m)
{
	void *p = NULL;

	if (nvkmd_mem_map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL, &p) != VK_SUCCESS)
		return NULL;
	return p;
}

/* Read the bytes the GPU sees at va. */
static int
gpu_read(uint64_t va, void *buf, size_t len)
{
	return nvrm_fake_gpu_access(cl(), va, buf, len, 0);
}

static bool
gpu_sees(uint64_t va, size_t len)
{
	uint8_t b[64];

	return gpu_read(va, b, len < sizeof(b) ? len : sizeof(b)) == 0;
}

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

/* ---- sync ---------------------------------------------------------------- */

static VkResult
fail_wait(struct vk_device *d, struct vk_sync *s, uint64_t v,
    enum vk_sync_wait_flags f, uint64_t t)
{
	return VK_ERROR_DEVICE_LOST;
}

static VkResult
fail_signal(struct vk_device *d, struct vk_sync *s, uint64_t v)
{
	return VK_ERROR_DEVICE_LOST;
}

static VkResult
fail_init(struct vk_device *d, struct vk_sync *s, uint64_t v)
{
	return VK_SUCCESS;
}

static void
fail_finish(struct vk_device *d, struct vk_sync *s)
{
}

static const struct vk_sync_type fail_type = {
	.size = sizeof(struct vk_sync),
	.features = VK_SYNC_FEATURE_BINARY | VK_SYNC_FEATURE_CPU_WAIT |
	    VK_SYNC_FEATURE_CPU_SIGNAL | VK_SYNC_FEATURE_GPU_WAIT,
	.init = fail_init,
	.finish = fail_finish,
	.signal = fail_signal,
	.wait = fail_wait,
};

static struct vk_sync *
make_sync(const struct vk_sync_type *type, enum vk_sync_flags t,
    uint64_t v)
{
	struct vk_sync *s = NULL;

	if (vk_sync_create(&vkdev, type, t, v, &s) != VK_SUCCESS)
		return NULL;
	return s;
}

static int
signal_later(void *arg)
{
	struct timespec ts = { 0, 50 * 1000 * 1000 };

	thrd_sleep(&ts, NULL);
	return vk_sync_signal(&vkdev, arg, 0) == VK_SUCCESS ? 0 : 1;
}

static void
test_sync_type(void)
{
	const struct vk_sync_type *bin = pdev->sync_types[1];
	struct vk_sync *a = make_sync(bin, 0, 0), *b = make_sync(bin, 0, 1);
	uint64_t now = os_time_get_nano();

	CHECK(a != NULL && b != NULL);
	/* initial value: a is unsignaled, b is signaled */
	CHECK_VK(vk_sync_wait(&vkdev, b, 0, VK_SYNC_WAIT_COMPLETE, now),
	    VK_SUCCESS);
	CHECK_VK(vk_sync_wait(&vkdev, a, 0, VK_SYNC_WAIT_COMPLETE, now),
	    VK_TIMEOUT);
	/* a wait with a short deadline times out and does not hang */
	CHECK_VK(vk_sync_wait(&vkdev, a, 0, VK_SYNC_WAIT_COMPLETE,
	    now + 20 * 1000 * 1000), VK_TIMEOUT);
	CHECK_VK(vk_sync_signal(&vkdev, a, 0), VK_SUCCESS);
	CHECK_VK(vk_sync_wait(&vkdev, a, 0, VK_SYNC_WAIT_COMPLETE, now),
	    VK_SUCCESS);
	CHECK_VK(vk_sync_reset(&vkdev, a), VK_SUCCESS);
	CHECK_VK(vk_sync_wait(&vkdev, a, 0, VK_SYNC_WAIT_COMPLETE, now),
	    VK_TIMEOUT);
	/* move: the payload goes to the destination and the source is reset */
	CHECK_VK(vk_sync_move(&vkdev, a, b), VK_SUCCESS);
	CHECK_VK(vk_sync_wait(&vkdev, a, 0, VK_SYNC_WAIT_COMPLETE, now),
	    VK_SUCCESS);
	CHECK_VK(vk_sync_wait(&vkdev, b, 0, VK_SYNC_WAIT_COMPLETE, now),
	    VK_TIMEOUT);
	/* a wait with no deadline is woken by a signal from another thread */
	thrd_t t;
	CHECK_EQ(thrd_create(&t, signal_later, b), thrd_success);
	CHECK_VK(vk_sync_wait(&vkdev, b, 0, VK_SYNC_WAIT_COMPLETE, UINT64_MAX),
	    VK_SUCCESS);
	int rc = 1;
	thrd_join(t, &rc);
	CHECK_EQ(rc, 0);
	vk_sync_destroy(&vkdev, a);
	vk_sync_destroy(&vkdev, b);

	/* the timeline made from it */
	struct vk_sync *tl = make_sync(pdev->sync_types[0], VK_SYNC_IS_TIMELINE, 2);
	uint64_t v = 0;
	CHECK(tl != NULL);
	CHECK_VK(vk_sync_get_value(&vkdev, tl, &v), VK_SUCCESS);
	CHECK_EQ(v, 2);
	CHECK_VK(vk_sync_signal(&vkdev, tl, 5), VK_SUCCESS);
	CHECK_VK(vk_sync_get_value(&vkdev, tl, &v), VK_SUCCESS);
	CHECK_EQ(v, 5);
	vk_sync_destroy(&vkdev, tl);
}

/* ---- memory -------------------------------------------------------------- */

static void
test_mem(void)
{
	struct nvkmd_mem *m = NULL, *v = NULL;
	fake_mem_stats base = stats();

	/* system memory (GART) */
	CHECK_VK(alloc(PAGE, NVKMD_MEM_GART | NVKMD_MEM_CAN_MAP, &m), VK_SUCCESS);
	CHECK(m != NULL && m->va != NULL);
	CHECK_EQ(m->size_B, PAGE);
	CHECK_EQ(m->bind_align_B, PAGE);
	CHECK(m->va->addr >= dev->va_start && m->va->addr + m->va->size_B <=
	    dev->va_end);
	CHECK_EQ(m->va->size_B, m->size_B);
	CHECK(m->ops->log_handle(m) != 0);
	CHECK(gpu_sees(m->va->addr, PAGE));
	void *p = cpu_map(m);
	CHECK(p != NULL);
	memset(p, 0x5a, PAGE);
	uint8_t seen[16];
	CHECK_EQ(gpu_read(m->va->addr, seen, sizeof(seen)), 0);
	CHECK_EQ(seen[0], 0x5a);
	/* the internal map is reference counted */
	void *p2 = NULL;
	CHECK_VK(nvkmd_mem_map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL, &p2),
	    VK_SUCCESS);
	CHECK(p2 == p);
	nvkmd_mem_unmap(m, 0);
	nvkmd_mem_unmap(m, 0);
	/* cached sysmem needs cache operations; other mappings are coherent */
	CHECK_EQ(!!(m->flags & NVKMD_MEM_COHERENT),
	    nvkmd_nvrm_mem(m)->cpu_attr != NVRM_ATTR_CACHED);
	nvkmd_mem_sync_map_to_gpu(m, 0, 0);
	nvkmd_mem_sync_map_from_gpu(m, 0, 0);
	m->ops->sync_to_gpu(m, 0, PAGE);
	m->ops->sync_from_gpu(m, 0, PAGE);
	nvkmd_mem_unref(m);
	CHECK(same_live(&base, &(fake_mem_stats){ .objects = stats().objects,
	    .reservations = stats().reservations, .gpu_maps = stats().gpu_maps }));
	base = stats();

	/* LOCAL and mappable on a GPU with no safe BAR goes to system memory:
	 * the map works */
	CHECK_VK(alloc(PAGE, NVKMD_MEM_LOCAL | NVKMD_MEM_CAN_MAP, &m),
	    VK_SUCCESS);
	CHECK(nvkmd_nvrm_mem(m)->cpu_attr != NVRM_ATTR_DEVICE);
	p = cpu_map(m);
	CHECK(p != NULL);
	nvkmd_mem_unmap(m, 0);
	nvkmd_mem_unref(m);

	/* video memory: 64 KiB pages; a map of it is refused when the CPU map
	 * would be a device map */
	CHECK_VK(alloc(K64, NVKMD_MEM_VRAM | NVKMD_MEM_CAN_MAP, &v), VK_SUCCESS);
	CHECK_EQ(v->bind_align_B, K64);
	CHECK_EQ(v->size_B, K64);
	VkResult r = nvkmd_mem_map(v, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL, &p);
	if (nvkmd_nvrm_mem(v)->cpu_attr == NVRM_ATTR_DEVICE) {
		CHECK_VK(r, VK_ERROR_MEMORY_MAP_FAILED);
	} else {
		CHECK_VK(r, VK_SUCCESS);
		nvkmd_mem_unmap(v, 0);
	}
	CHECK(gpu_sees(v->va->addr, 64));
	nvkmd_mem_unref(v);

	/* a size that is not a page multiple is rounded up */
	CHECK_VK(alloc(PAGE + 1, NVKMD_MEM_GART, &m), VK_SUCCESS);
	CHECK_EQ(m->size_B, 2 * PAGE);
	CHECK_EQ(m->flags & NVKMD_MEM_CAN_MAP, 0);
	nvkmd_mem_unref(m);

	/* an alignment above the page size is honoured */
	CHECK_VK(nvkmd_dev_alloc_mem(dev, DEVOBJ, PAGE, K64, NVKMD_MEM_GART, &m),
	    VK_SUCCESS);
	nvkmd_mem_unref(m);

	/* the memory made by alloc_mapped_mem is mapped */
	CHECK_VK(nvkmd_dev_alloc_mapped_mem(dev, DEVOBJ, PAGE, 0,
	    NVKMD_MEM_LOCAL, NVKMD_MEM_MAP_WR, &m), VK_SUCCESS);
	CHECK(m->map != NULL);
	nvkmd_mem_unmap(m, 0);
	nvkmd_mem_unref(m);

	/* the fake's live counts are back where they were */
	fake_mem_stats now = stats();
	CHECK(same_live(&base, &now));

	/* dma-buf is not supported */
	CHECK_VK(nvkmd_dev_import_dma_buf(dev, DEVOBJ, -1, &m),
	    VK_ERROR_FEATURE_NOT_PRESENT);
}

static void
test_mem_errors(void)
{
	struct nvkmd_mem *m = NULL;
	fake_mem_stats base = stats(), now;
	VkResult r;
	int p = 0;

	/* arguments */
	CHECK_VK(alloc(0, NVKMD_MEM_GART, &m), VK_ERROR_OUT_OF_DEVICE_MEMORY);
	CHECK_VK(nvkmd_dev_alloc_mem(dev, DEVOBJ, PAGE, 3, NVKMD_MEM_GART, &m),
	    VK_ERROR_UNKNOWN);
	CHECK_VK(alloc(PAGE, NVKMD_MEM_CAN_MAP, &m), VK_ERROR_UNKNOWN);
	/* more than the GPU has, in either place: refused (and nothing made) */
	r = alloc(1ull << 50, NVKMD_MEM_GART, &m);
	CHECK(r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY);
	r = alloc(1ull << 50, NVKMD_MEM_VRAM, &m);
	CHECK(r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY);

	/* each libnvrm call of the allocation failing leaves nothing behind */
	static const int ops[] = { FAKE_OP_ALLOC, FAKE_OP_VA_RESERVE,
	    FAKE_OP_MAP_GPU };
	for (p = 0; p < 3; p++) {
		nvrm_fake_mem_fail(ops[p], 1);
		CHECK_VK(alloc(PAGE, NVKMD_MEM_GART, &m),
		    VK_ERROR_OUT_OF_DEVICE_MEMORY);
		nvrm_fake_mem_fail_clear();
		now = stats();
		CHECK(same_live(&base, &now));
	}
	nvrm_fake_mem_fail(FAKE_OP_ALLOC, 1);
	CHECK_VK(nvkmd_dev_alloc_tiled_mem(dev, DEVOBJ, PAGE, 0, 0xfe, 0,
	    NVKMD_MEM_VRAM, &m), VK_ERROR_OUT_OF_DEVICE_MEMORY);
	nvrm_fake_mem_fail_clear();

	/* tiled allocation: a block-linear object, pitch for kind 0 */
	CHECK_VK(nvkmd_dev_alloc_tiled_mem(dev, DEVOBJ, K64, 0, 0xfe, 0,
	    NVKMD_MEM_VRAM, &m), VK_SUCCESS);
	nvkmd_mem_unref(m);
	CHECK_VK(nvkmd_dev_alloc_tiled_mem(dev, DEVOBJ, K64, 0, 0, 0,
	    NVKMD_MEM_VRAM, &m), VK_SUCCESS);
	nvkmd_mem_unref(m);

	/* CPU maps */
	CHECK_VK(alloc(PAGE, NVKMD_MEM_GART, &m), VK_SUCCESS);
	void *map = NULL;
	CHECK_VK(nvkmd_mem_map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL, &map),
	    VK_ERROR_MEMORY_MAP_FAILED);		/* not CAN_MAP */
	nvkmd_mem_unref(m);
	CHECK_VK(nvkmd_dev_alloc_mem(dev, DEVOBJ, PAGE, 0,
	    NVKMD_MEM_GART | NVKMD_MEM_CAN_MAP, &m), VK_SUCCESS);
	CHECK_VK(m->ops->map(m, DEVOBJ, 0, NULL, &map),
	    VK_ERROR_MEMORY_MAP_FAILED);		/* no access */
	nvrm_fake_mem_fail(FAKE_OP_MAP_CPU, 1);
	CHECK_VK(nvkmd_mem_map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL, &map),
	    VK_ERROR_MEMORY_MAP_FAILED);
	nvrm_fake_mem_fail_clear();
	CHECK(m->map == NULL);

	/* a fixed map in free address space works, in a taken range it is
	 * refused and the mapping that is there stays */
	size_t span = 4 * PAGE;
	void *area = mmap(NULL, span, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
	CHECK(area != MAP_FAILED);
	munmap(area, span);
	void *fixed = NULL;
	CHECK_VK(m->ops->map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR | NVKMD_MEM_MAP_FIXED,
	    area, &fixed), VK_SUCCESS);
	CHECK(fixed == area);
	((uint8_t *)fixed)[0] = 7;
	void *again = NULL;
	CHECK_VK(m->ops->map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR | NVKMD_MEM_MAP_FIXED,
	    area, &again), VK_ERROR_MEMORY_MAP_FAILED);
	CHECK_EQ(((uint8_t *)fixed)[0], 7);

	/* overmap: the range stays mapped and reads zero */
	nvrm_fake_mem_fail(FAKE_OP_OVERMAP_CPU, 1);
	CHECK_VK(m->ops->overmap(m, DEVOBJ, NVKMD_MEM_MAP_CLIENT, fixed),
	    VK_ERROR_MEMORY_MAP_FAILED);
	nvrm_fake_mem_fail_clear();
	CHECK_EQ(((uint8_t *)fixed)[0], 7);
	CHECK_VK(m->ops->overmap(m, DEVOBJ, NVKMD_MEM_MAP_CLIENT, fixed),
	    VK_SUCCESS);
	CHECK_EQ(((uint8_t *)fixed)[0], 0);
	munmap(fixed, PAGE);

	/* an unmap the RM refuses is logged and does not crash */
	CHECK_VK(m->ops->map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL, &map),
	    VK_SUCCESS);
	nvrm_fake_mem_fail(FAKE_OP_UNMAP_CPU, 1);
	m->ops->unmap(m, 0, map);
	nvrm_fake_mem_fail_clear();
	/* an unmap of an address that is not a mapping of the object */
	m->ops->unmap(m, 0, (void *)(uintptr_t)PAGE);
	nvkmd_mem_unref(m);

	/* the RM refusing the unmap of a memory object that is freed: the free
	 * goes on, and nothing touches the object afterwards (the fake keeps
	 * the mapping until the client closes; the teardown checks it is gone) */
	CHECK_VK(nvkmd_dev_alloc_mem(dev, DEVOBJ, PAGE, 0, NVKMD_MEM_GART, &m),
	    VK_SUCCESS);
	nvrm_fake_mem_fail(FAKE_OP_UNMAP_GPU, 1);
	nvkmd_mem_unref(m);
	nvrm_fake_mem_fail_clear();
	base = stats();

	/* dma-buf export */
	CHECK_VK(nvkmd_dev_alloc_mem(dev, DEVOBJ, PAGE, 0, NVKMD_MEM_GART, &m),
	    VK_SUCCESS);
	int fd = -1;
	CHECK_VK(m->ops->export_dma_buf(m, DEVOBJ, &fd),
	    VK_ERROR_FEATURE_NOT_PRESENT);
	nvkmd_mem_unref(m);

	now = stats();
	CHECK(same_live(&base, &now));
}

/* The fake's operation numbers (the FAKE_OP_* above) are the ones its
 * message names: "operation N failed (injected)".  Each operation the tests
 * inject is triggered once and its number read back, so a renumbering in
 * libnvrm shows up here and not as a test that injects the wrong failure.
 */
#define FAKE_OP_SEEN(op, call) do { \
	char want_[64]; \
	nvrm_fake_mem_fail((op), 1); \
	(void)(call); \
	nvrm_fake_mem_fail_clear(); \
	snprintf(want_, sizeof(want_), "operation %d failed (injected)", (op)); \
	CHECK(strstr(nvrm_client_errmsg(cl()), want_) != NULL); \
} while (0)

static void
test_fake_ops(void)
{
	struct nvkmd_mem *m = NULL, *x = NULL;
	struct nvkmd_va *va = NULL;
	void *map = NULL;

	FAKE_OP_SEEN(FAKE_OP_ALLOC, alloc(PAGE, NVKMD_MEM_GART, &x));
	FAKE_OP_SEEN(FAKE_OP_VA_RESERVE,
	    nvkmd_dev_alloc_va(dev, DEVOBJ, 0, 0, K64, K64, 0, &va));
	CHECK_VK(alloc(PAGE, NVKMD_MEM_GART | NVKMD_MEM_CAN_MAP, &m), VK_SUCCESS);
	CHECK_VK(nvkmd_dev_alloc_va(dev, DEVOBJ, 0, 0, K64, K64, 0, &va),
	    VK_SUCCESS);
	FAKE_OP_SEEN(FAKE_OP_MAP_GPU, nvkmd_va_bind_mem(va, DEVOBJ, 0, m, 0, PAGE));
	CHECK_VK(nvkmd_va_bind_mem(va, DEVOBJ, 0, m, 0, PAGE), VK_SUCCESS);
	FAKE_OP_SEEN(FAKE_OP_UNMAP_GPU, nvkmd_va_unbind(va, DEVOBJ, 0, PAGE));
	FAKE_OP_SEEN(FAKE_OP_MAP_CPU,
	    nvkmd_mem_map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL, &map));
	CHECK_VK(nvkmd_mem_map(m, DEVOBJ, NVKMD_MEM_MAP_RDWR, NULL, &map),
	    VK_SUCCESS);
	FAKE_OP_SEEN(FAKE_OP_OVERMAP_CPU,
	    m->ops->overmap(m, DEVOBJ, NVKMD_MEM_MAP_CLIENT, map));
	FAKE_OP_SEEN(FAKE_OP_UNMAP_CPU, m->ops->unmap(m, 0, map));
	nvkmd_mem_unmap(m, 0);
	nvkmd_mem_unref(m);
	nvkmd_va_free(va);
}

/* Many objects mapped at once: the pool of mapping descriptors the device
 * opens is a budget for a client in capability mode, and outside it the
 * descriptors are opened as they are needed, so 300 mapped objects (more
 * than the pool) all map. */
static void
test_many_maps(void)
{
	enum { N = 300 };
	struct nvkmd_mem *m[N];
	unsigned made = 0, mapped = 0;
	fake_mem_stats base = stats(), now;

	for (unsigned i = 0; i < N; i++) {
		if (nvkmd_dev_alloc_mapped_mem(dev, DEVOBJ, PAGE, 0,
		    NVKMD_MEM_GART, NVKMD_MEM_MAP_WR, &m[i]) != VK_SUCCESS)
			break;
		made++;
		mapped += m[i]->map != NULL;
	}
	CHECK_EQ(made, N);
	CHECK_EQ(mapped, N);
	for (unsigned i = 0; i < made; i++) {
		nvkmd_mem_unmap(m[i], 0);
		nvkmd_mem_unref(m[i]);
	}
	now = stats();
	CHECK(same_live(&base, &now));
}

/* ---- VA ranges ----------------------------------------------------------- */

static void
test_va(void)
{
	struct nvkmd_va *va = NULL, *fixed = NULL;
	struct nvkmd_mem *m = NULL;
	fake_mem_stats base = stats(), now;

	CHECK_VK(nvkmd_dev_alloc_va(dev, DEVOBJ, 0, 0, 16 * K64, K64, 0, &va),
	    VK_SUCCESS);
	CHECK_EQ(va->size_B, 16 * K64);
	CHECK_EQ(va->addr % K64, 0);
	CHECK(va->addr >= dev->va_start && va->addr + va->size_B <= dev->va_end);

	CHECK_VK(alloc(4 * K64, NVKMD_MEM_VRAM, &m), VK_SUCCESS);
	CHECK_EQ(m->bind_align_B, K64);

	/* bind four pages of memory into the middle of the VA */
	CHECK_VK(nvkmd_va_bind_mem(va, DEVOBJ, 4 * K64, m, 0, 4 * K64),
	    VK_SUCCESS);
	for (unsigned i = 0; i < 4; i++)
		CHECK(gpu_sees(va->addr + (4 + i) * K64, 64));
	CHECK(!gpu_sees(va->addr + 3 * K64, 64));
	CHECK(!gpu_sees(va->addr + 8 * K64, 64));

	/* the unbind of the middle splits the binding in two */
	CHECK_VK(nvkmd_va_unbind(va, DEVOBJ, 5 * K64, 2 * K64), VK_SUCCESS);
	CHECK(gpu_sees(va->addr + 4 * K64, 64));
	CHECK(!gpu_sees(va->addr + 5 * K64, 64));
	CHECK(!gpu_sees(va->addr + 6 * K64, 64));
	CHECK(gpu_sees(va->addr + 7 * K64, 64));
	/* an unbind of nothing is fine, and an unbind of 0 bytes inside a
	 * binding does not split it, even when a remap would fail */
	CHECK_VK(nvkmd_va_unbind(va, DEVOBJ, 0, K64), VK_SUCCESS);
	nvrm_fake_mem_fail(FAKE_OP_MAP_GPU, 1);
	CHECK_VK(nvkmd_va_unbind(va, DEVOBJ, 4 * K64 + PAGE, 0), VK_SUCCESS);
	nvrm_fake_mem_fail_clear();
	CHECK(gpu_sees(va->addr + 4 * K64, 64) && gpu_sees(va->addr + 7 * K64, 64));
	/* binding over a bound range replaces it */
	CHECK_VK(nvkmd_va_bind_mem(va, DEVOBJ, 4 * K64, m, 2 * K64, 2 * K64),
	    VK_SUCCESS);
	CHECK(gpu_sees(va->addr + 4 * K64, 64));
	CHECK(gpu_sees(va->addr + 5 * K64, 64));
	CHECK(gpu_sees(va->addr + 7 * K64, 64));
	CHECK(!gpu_sees(va->addr + 6 * K64, 64));
	/* the bind holds a reference: the memory outlives its last unref */
	nvkmd_mem_unref(m);
	CHECK(gpu_sees(va->addr + 4 * K64, 64));
	CHECK_VK(nvkmd_va_unbind(va, DEVOBJ, 0, 16 * K64), VK_SUCCESS);
	CHECK(!gpu_sees(va->addr + 4 * K64, 64));

	/* a sparse VA, and a VA at a fixed address */
	struct nvkmd_va *sp = NULL;
	CHECK_VK(nvkmd_dev_alloc_va(dev, DEVOBJ, NVKMD_VA_SPARSE, 0, 4 * K64,
	    K64, 0, &sp), VK_SUCCESS);
	CHECK(sp->flags & NVKMD_VA_SPARSE);
	nvkmd_va_free(sp);
	CHECK_VK(nvkmd_dev_alloc_va(dev, DEVOBJ,
	    NVKMD_VA_ALLOC_FIXED | NVKMD_VA_REPLAY, 0, 4 * K64, K64,
	    va->addr + 32 * K64, &fixed), VK_SUCCESS);
	CHECK_EQ(fixed->addr, va->addr + 32 * K64);

	/* a bind context does the same, in order */
	struct nvkmd_ctx *bctx = NULL;
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ, NVKMD_ENGINE_BIND, &bctx),
	    VK_SUCCESS);
	CHECK_VK(alloc(2 * K64, NVKMD_MEM_VRAM, &m), VK_SUCCESS);
	struct nvkmd_ctx_bind binds[3] = {
		{ .op = NVKMD_BIND_OP_BIND, .va = va, .va_offset_B = 0,
		  .mem = m, .mem_offset_B = 0, .range_B = 2 * K64 },
		{ .op = NVKMD_BIND_OP_UNBIND, .va = va, .va_offset_B = K64,
		  .range_B = K64 },
		{ .op = NVKMD_BIND_OP_BIND, .va = va, .va_offset_B = 8 * K64,
		  .mem = m, .mem_offset_B = K64, .range_B = K64 },
	};
	CHECK_VK(nvkmd_ctx_bind(bctx, DEVOBJ, 3, binds), VK_SUCCESS);
	CHECK(gpu_sees(va->addr, 64));
	CHECK(!gpu_sees(va->addr + K64, 64));
	CHECK(gpu_sees(va->addr + 8 * K64, 64));
	/* a bind context has no channel */
	struct nvkmd_ctx_exec ex = { .addr = va->addr, .size_B = 8 };
	CHECK_VK(nvkmd_ctx_exec(bctx, DEVOBJ, 1, &ex),
	    VK_ERROR_FEATURE_NOT_PRESENT);
	CHECK_VK(nvkmd_ctx_flush(bctx, DEVOBJ), VK_SUCCESS);
	CHECK_VK(nvkmd_ctx_sync(bctx, DEVOBJ), VK_SUCCESS);
	nvkmd_ctx_destroy(bctx);
	nvkmd_mem_unref(m);

	/* freeing a VA with bindings unmaps them and releases the memory */
	nvkmd_va_free(fixed);
	nvkmd_va_free(va);
	now = stats();
	CHECK(same_live(&base, &now));
}

static void
test_va_errors(void)
{
	struct nvkmd_va *va = NULL, *dup = NULL;
	struct nvkmd_mem *m = NULL;
	fake_mem_stats base = stats(), now;

	CHECK_VK(nvkmd_dev_alloc_va(dev, DEVOBJ, 0, 0, 0, 0, 0, &va),
	    VK_ERROR_OUT_OF_DEVICE_MEMORY);
	CHECK_VK(nvkmd_dev_alloc_va(dev, DEVOBJ, 0, 0, K64, 3, 0, &va),
	    VK_ERROR_UNKNOWN);
	CHECK_VK(nvkmd_dev_alloc_va(dev, DEVOBJ, NVKMD_VA_ALLOC_FIXED, 0, K64,
	    K64, 0, &va), VK_ERROR_UNKNOWN);
	nvrm_fake_mem_fail(FAKE_OP_VA_RESERVE, 1);
	CHECK_VK(nvkmd_dev_alloc_va(dev, DEVOBJ, 0, 0, K64, K64, 0, &va),
	    VK_ERROR_OUT_OF_DEVICE_MEMORY);
	nvrm_fake_mem_fail_clear();
	/* more than the VA space holds */
	CHECK(nvkmd_dev_alloc_va(dev, DEVOBJ, 0, 0, dev->va_end, K64, 0, &va) !=
	    VK_SUCCESS);

	CHECK_VK(nvkmd_dev_alloc_va(dev, DEVOBJ, 0, 0, 4 * K64, K64, 0, &va),
	    VK_SUCCESS);
	/* the same address twice, and a fixed address outside the space */
	CHECK(nvkmd_dev_alloc_va(dev, DEVOBJ, NVKMD_VA_ALLOC_FIXED, 0, K64,
	    K64, va->addr, &dup) != VK_SUCCESS);
	CHECK(nvkmd_dev_alloc_va(dev, DEVOBJ, NVKMD_VA_ALLOC_FIXED, 0, K64,
	    K64, dev->va_end + K64, &dup) != VK_SUCCESS);

	CHECK_VK(alloc(2 * K64, NVKMD_MEM_VRAM, &m), VK_SUCCESS);
	struct nvkmd_nvrm_va *nva = nvkmd_nvrm_va(va);
	/* a bind or an unbind outside the VA, or over the end of the memory
	 * (the core asserts these; the backend refuses them too) */
	CHECK_VK(nvkmd_nvrm_va_bind(nva, DEVOBJ, 4 * K64, m, 0, K64, true),
	    VK_ERROR_UNKNOWN);
	CHECK_VK(nvkmd_nvrm_va_bind(nva, DEVOBJ, 0, m, 0, 5 * K64, true),
	    VK_ERROR_UNKNOWN);
	CHECK_VK(nvkmd_nvrm_va_bind(nva, DEVOBJ, 0, m, 3 * K64, K64, true),
	    VK_ERROR_UNKNOWN);
	CHECK_VK(nvkmd_nvrm_va_bind(nva, DEVOBJ, 0, m, 0, 0, true),
	    VK_ERROR_UNKNOWN);
	CHECK_VK(nvkmd_nvrm_va_unbind(nva, DEVOBJ, 4 * K64, 1), VK_ERROR_UNKNOWN);
	CHECK_VK(nvkmd_nvrm_va_unbind(nva, DEVOBJ, 0, 5 * K64), VK_ERROR_UNKNOWN);
	/* a refused bind keeps no reference on the memory */
	CHECK_EQ(m->refcnt, 1);

	/* the RM refusing the map or the unmap */
	nvrm_fake_mem_fail(FAKE_OP_MAP_GPU, 1);
	CHECK_VK(nvkmd_va_bind_mem(va, DEVOBJ, 0, m, 0, 2 * K64),
	    VK_ERROR_OUT_OF_DEVICE_MEMORY);
	nvrm_fake_mem_fail_clear();
	CHECK_EQ(m->refcnt, 1);
	CHECK(!gpu_sees(va->addr, 64));
	CHECK_VK(nvkmd_va_bind_mem(va, DEVOBJ, 0, m, 0, 2 * K64), VK_SUCCESS);
	nvrm_fake_mem_fail(FAKE_OP_UNMAP_GPU, 1);
	CHECK_VK(nvkmd_va_unbind(va, DEVOBJ, 0, 2 * K64),
	    VK_ERROR_OUT_OF_DEVICE_MEMORY);
	nvrm_fake_mem_fail_clear();
	/* the first remap of a split fails: the part that stays is lost, and
	 * the error says so */
	CHECK_VK(nvkmd_va_unbind(va, DEVOBJ, 0, 2 * K64), VK_SUCCESS);
	CHECK_VK(nvkmd_va_bind_mem(va, DEVOBJ, 0, m, 0, 2 * K64), VK_SUCCESS);
	nvrm_fake_mem_fail(FAKE_OP_MAP_GPU, 1);
	CHECK_VK(nvkmd_va_unbind(va, DEVOBJ, K64, K64),
	    VK_ERROR_OUT_OF_DEVICE_MEMORY);
	nvrm_fake_mem_fail_clear();

	/* the second part of a split fails to map: the first part stays mapped
	 * and recorded, the second is gone, and the call says so */
	struct nvkmd_mem *m3 = NULL;
	CHECK_VK(alloc(3 * K64, NVKMD_MEM_VRAM, &m3), VK_SUCCESS);
	CHECK_VK(nvkmd_va_bind_mem(va, DEVOBJ, 0, m3, 0, 3 * K64), VK_SUCCESS);
	nvrm_fake_mem_fail(FAKE_OP_MAP_GPU, 2);
	CHECK_VK(nvkmd_va_unbind(va, DEVOBJ, K64, K64),
	    VK_ERROR_OUT_OF_DEVICE_MEMORY);
	nvrm_fake_mem_fail_clear();
	CHECK(gpu_sees(va->addr, 64));
	CHECK(!gpu_sees(va->addr + K64, 64));
	CHECK(!gpu_sees(va->addr + 2 * K64, 64));
	/* the part that stayed has its record: an unbind of it unmaps it */
	CHECK_VK(nvkmd_va_unbind(va, DEVOBJ, 0, 3 * K64), VK_SUCCESS);
	CHECK(!gpu_sees(va->addr, 64));
	nvkmd_mem_unref(m3);
	/* a bind that replaces a bound range and then fails leaves it unbound */
	CHECK_VK(nvkmd_va_bind_mem(va, DEVOBJ, 0, m, 0, K64), VK_SUCCESS);
	nvrm_fake_mem_fail(FAKE_OP_MAP_GPU, 1);
	CHECK_VK(nvkmd_va_bind_mem(va, DEVOBJ, 0, m, K64, K64),
	    VK_ERROR_OUT_OF_DEVICE_MEMORY);
	nvrm_fake_mem_fail_clear();
	CHECK(!gpu_sees(va->addr, 64));
	CHECK_EQ(m->refcnt, 1);

	nvkmd_va_free(va);
	/* the mapped part and the references are gone with the VA */
	CHECK_EQ(m->refcnt, 1);
	nvkmd_mem_unref(m);
	now = stats();
	CHECK(same_live(&base, &now));
}

/* ---- contexts ------------------------------------------------------------ */

static uint32_t
mhdr(unsigned subch, unsigned method, unsigned count, unsigned op)
{
	return ((method >> 2) & 0xfffU) | ((subch & 7U) << 13) |
	    ((count & 0x1fffU) << 16) | ((op & 7U) << 29);
}

/* The pushbuffer of one pitch copy, 11 dwords, as the fake runs it. */
static unsigned
put_copy(uint32_t *pb, uint64_t in, uint64_t out, uint32_t pitch,
    uint32_t lines)
{
	unsigned n = 0;

	pb[n++] = mhdr(COPY_SUBCH, COPY_OFFSET_IN_UPPER, 4, 1);
	pb[n++] = in >> 32;
	pb[n++] = (uint32_t)in;
	pb[n++] = out >> 32;
	pb[n++] = (uint32_t)out;
	pb[n++] = mhdr(COPY_SUBCH, COPY_PITCH_IN, 4, 1);
	pb[n++] = pitch;
	pb[n++] = pitch;
	pb[n++] = pitch;
	pb[n++] = lines;
	/* IMMD: the launch word is in the count field: pipelined, pitch to
	 * pitch, several lines */
	pb[n++] = mhdr(COPY_SUBCH, COPY_LAUNCH_DMA, 1 | (1u << 7) | (1u << 8) |
	    (1u << 9), 4);
	return n;
}

static void
test_ctx(void)
{
	struct nvkmd_mem *src, *dst, *pb;
	struct nvkmd_ctx *ctx = NULL;
	fake_mem_stats base = stats(), now;
	const uint32_t lines = 16, pitch = 4096, bytes = lines * pitch;

	CHECK_VK(alloc(bytes, NVKMD_MEM_GART | NVKMD_MEM_CAN_MAP, &src),
	    VK_SUCCESS);
	CHECK_VK(alloc(bytes, NVKMD_MEM_GART | NVKMD_MEM_CAN_MAP, &dst),
	    VK_SUCCESS);
	CHECK_VK(alloc(PAGE, NVKMD_MEM_GART | NVKMD_MEM_CAN_MAP, &pb),
	    VK_SUCCESS);
	uint8_t *s = cpu_map(src), *d = cpu_map(dst);
	uint32_t *push = cpu_map(pb);
	CHECK(s != NULL && d != NULL && push != NULL);
	for (uint32_t i = 0; i < bytes; i++)
		s[i] = (uint8_t)(i * 7 + 3);
	memset(d, 0, bytes);

	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ, NVKMD_ENGINE_COPY, &ctx),
	    VK_SUCCESS);
	unsigned n = put_copy(push, src->va->addr, dst->va->addr, pitch, lines);
	struct nvkmd_ctx_exec ex = { .addr = pb->va->addr, .size_B = n * 4 };
	CHECK_VK(nvkmd_ctx_exec(ctx, DEVOBJ, 1, &ex), VK_SUCCESS);

	/* the signal waits for the GPU: the timeline holds the value after it */
	struct vk_sync *tl = make_sync(pdev->sync_types[0], VK_SYNC_IS_TIMELINE, 0);
	CHECK(tl != NULL);
	struct vk_sync_signal sig = { .sync = tl, .signal_value = 9 };
	CHECK_VK(nvkmd_ctx_signal(ctx, DEVOBJ, 1, &sig), VK_SUCCESS);
	uint64_t v = 0;
	CHECK_VK(vk_sync_get_value(&vkdev, tl, &v), VK_SUCCESS);
	CHECK_EQ(v, 9);
	CHECK(memcmp(s, d, bytes) == 0);

	/* a wait on a value that is there returns; two waits, one of a binary */
	struct vk_sync *bin = make_sync(pdev->sync_types[1], 0, 1);
	struct vk_sync_wait waits[2] = {
		{ .sync = tl, .wait_value = 9 },
		{ .sync = bin, .wait_value = 0 },
	};
	CHECK_VK(nvkmd_ctx_wait(ctx, DEVOBJ, 2, waits), VK_SUCCESS);
	CHECK_VK(nvkmd_ctx_wait(ctx, DEVOBJ, 0, NULL), VK_SUCCESS);
	CHECK_VK(nvkmd_ctx_exec(ctx, DEVOBJ, 0, NULL), VK_SUCCESS);

	/* a second copy, then flush and sync, and a signal with nothing new */
	memset(d, 0, bytes);
	CHECK_VK(nvkmd_ctx_exec(ctx, DEVOBJ, 1, &ex), VK_SUCCESS);
	CHECK_VK(nvkmd_ctx_flush(ctx, DEVOBJ), VK_SUCCESS);
	CHECK_VK(nvkmd_ctx_sync(ctx, DEVOBJ), VK_SUCCESS);
	CHECK(memcmp(s, d, bytes) == 0);
	CHECK_VK(nvkmd_ctx_signal(ctx, DEVOBJ, 0, NULL), VK_SUCCESS);

	/* an exec over many entries: more than the ring holds is split by
	 * libnvrm, and the copies all run */
	memset(d, 0, bytes);
	struct nvkmd_ctx_exec many[3000];
	for (unsigned i = 0; i < 3000; i++)
		many[i] = ex;
	CHECK_VK(nvkmd_ctx_exec(ctx, DEVOBJ, 3000, many), VK_SUCCESS);
	CHECK_VK(nvkmd_ctx_sync(ctx, DEVOBJ), VK_SUCCESS);
	CHECK(memcmp(s, d, bytes) == 0);

	/* a wait that has to wait for another thread */
	struct vk_sync *late = make_sync(pdev->sync_types[1], 0, 0);
	struct vk_sync_wait lw = { .sync = late };
	thrd_t t;
	CHECK_EQ(thrd_create(&t, signal_later, late), thrd_success);
	CHECK_VK(nvkmd_ctx_wait(ctx, DEVOBJ, 1, &lw), VK_SUCCESS);
	int rc = 1;
	thrd_join(t, &rc);
	CHECK_EQ(rc, 0);

	/* the signal of a binary sync */
	struct vk_sync_signal bs = { .sync = late };
	CHECK_VK(vk_sync_reset(&vkdev, late), VK_SUCCESS);
	CHECK_VK(nvkmd_ctx_signal(ctx, DEVOBJ, 1, &bs), VK_SUCCESS);
	CHECK_VK(vk_sync_wait(&vkdev, late, 0, VK_SYNC_WAIT_COMPLETE, 0),
	    VK_SUCCESS);

	vk_sync_destroy(&vkdev, late);
	vk_sync_destroy(&vkdev, bin);
	vk_sync_destroy(&vkdev, tl);
	nvkmd_ctx_destroy(ctx);

	/* the copy engine on a graphics context: where the RM cannot bind it,
	 * the context is made without it and says so */
	setenv("NVRM_FAKE_FAIL", "nocopygraphics", 1);
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ, NVKMD_ENGINE_3D |
	    NVKMD_ENGINE_COMPUTE | NVKMD_ENGINE_COPY, &ctx), VK_SUCCESS);
	CHECK_EQ(nvkmd_nvrm_ctx(ctx)->engines & NVKMD_ENGINE_COPY, 0);
	CHECK(nvkmd_nvrm_ctx(ctx)->engines & NVKMD_ENGINE_COMPUTE);
	nvkmd_ctx_destroy(ctx);
	/* the copy engine alone is not refused, and neither is the same
	 * context when the second create is refused too */
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ, NVKMD_ENGINE_COPY, &ctx),
	    VK_SUCCESS);
	CHECK(nvkmd_nvrm_ctx(ctx)->engines & NVKMD_ENGINE_COPY);
	nvkmd_ctx_destroy(ctx);
	unsetenv("NVRM_FAKE_FAIL");
	/* with the engine bound, the context keeps it */
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ, NVKMD_ENGINE_3D |
	    NVKMD_ENGINE_COMPUTE | NVKMD_ENGINE_COPY, &ctx), VK_SUCCESS);
	CHECK(nvkmd_nvrm_ctx(ctx)->engines & NVKMD_ENGINE_COPY);
	nvkmd_ctx_destroy(ctx);

	/* a context on the graphics engines: the classes NVK binds */
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ,
	    NVKMD_ENGINE_3D | NVKMD_ENGINE_COMPUTE, &ctx), VK_SUCCESS);
	nvkmd_ctx_destroy(ctx);

	nvkmd_mem_unref(pb);
	nvkmd_mem_unref(dst);
	nvkmd_mem_unref(src);
	now = stats();
	CHECK(same_live(&base, &now));
}

static void
test_ctx_errors(void)
{
	struct nvkmd_ctx *ctx = NULL;
	struct nvkmd_mem *pb;
	fake_mem_stats base = stats(), now;
	struct nvkmd_ctx_exec ex;

	/* creation */
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ, 0, &ctx), VK_ERROR_UNKNOWN);
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ, NVKMD_ENGINE_VDEC, &ctx),
	    VK_ERROR_FEATURE_NOT_PRESENT);
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ,
	    NVKMD_ENGINE_BIND | NVKMD_ENGINE_COPY, &ctx), VK_ERROR_UNKNOWN);
	CHECK_VK(nvkmd_dev_create_ctx(dev, NULL, NVKMD_ENGINE_COPY, &ctx),
	    VK_ERROR_UNKNOWN);
	struct vk_object_base notdev = { .type = VK_OBJECT_TYPE_QUEUE };
	CHECK_VK(nvkmd_dev_create_ctx(dev, &notdev, NVKMD_ENGINE_COPY, &ctx),
	    VK_ERROR_UNKNOWN);
	setenv("NVRM_FAKE_FAIL", "chancreate", 1);
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ, NVKMD_ENGINE_COPY, &ctx),
	    VK_ERROR_INITIALIZATION_FAILED);
	unsetenv("NVRM_FAKE_FAIL");

	CHECK_VK(alloc(PAGE, NVKMD_MEM_GART | NVKMD_MEM_CAN_MAP, &pb),
	    VK_SUCCESS);
	uint32_t *push = cpu_map(pb);
	CHECK(push != NULL);
	memset(push, 0, PAGE);
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ, NVKMD_ENGINE_COPY, &ctx),
	    VK_SUCCESS);

	/* a push that is not a whole number of dwords, and an empty one */
	ex = (struct nvkmd_ctx_exec){ .addr = pb->va->addr, .size_B = 6 };
	CHECK_VK(nvkmd_ctx_exec(ctx, DEVOBJ, 1, &ex), VK_ERROR_UNKNOWN);
	ex.size_B = 0;
	CHECK_VK(nvkmd_ctx_exec(ctx, DEVOBJ, 1, &ex), VK_ERROR_UNKNOWN);

	/* a sync whose wait fails, and one whose signal fails */
	struct vk_sync *fs = make_sync(&fail_type, 0, 0);
	CHECK(fs != NULL);
	struct vk_sync_wait fw = { .sync = fs };
	CHECK_VK(nvkmd_ctx_wait(ctx, DEVOBJ, 1, &fw), VK_ERROR_DEVICE_LOST);
	struct vk_sync_signal fsig = { .sync = fs };
	CHECK_VK(nvkmd_ctx_signal(ctx, DEVOBJ, 1, &fsig), VK_ERROR_DEVICE_LOST);

	/* a push at an address no memory is mapped at kills the channel: the
	 * submit is accepted, the wait finds the channel dead, and every later
	 * call says so */
	ex = (struct nvkmd_ctx_exec){ .addr = 0x1000, .size_B = 16 };
	/* the fake runs the engine at the doorbell, so the fault may already
	 * have killed the channel when the submit returns */
	VkResult er = nvkmd_ctx_exec(ctx, DEVOBJ, 1, &ex);
	CHECK(er == VK_SUCCESS || er == VK_ERROR_DEVICE_LOST);
	CHECK_VK(nvkmd_ctx_sync(ctx, DEVOBJ), VK_ERROR_DEVICE_LOST);
	CHECK_VK(nvkmd_ctx_exec(ctx, DEVOBJ, 1, &ex), VK_ERROR_DEVICE_LOST);
	CHECK_VK(nvkmd_ctx_flush(ctx, DEVOBJ), VK_ERROR_DEVICE_LOST);
	struct vk_sync *s2 = make_sync(pdev->sync_types[1], 0, 0);
	struct vk_sync_signal sg = { .sync = s2 };
	CHECK_VK(nvkmd_ctx_signal(ctx, DEVOBJ, 1, &sg), VK_ERROR_DEVICE_LOST);
	/* the sync was not signaled by a lost channel */
	CHECK_VK(vk_sync_wait(&vkdev, s2, 0, VK_SYNC_WAIT_COMPLETE, 0),
	    VK_TIMEOUT);
	vk_sync_destroy(&vkdev, s2);
	vk_sync_destroy(&vkdev, fs);
	nvkmd_ctx_destroy(ctx);

	/* another channel of the same device still works */
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ, NVKMD_ENGINE_COPY, &ctx),
	    VK_SUCCESS);
	CHECK_VK(nvkmd_ctx_sync(ctx, DEVOBJ), VK_SUCCESS);
	nvkmd_ctx_destroy(ctx);

	nvkmd_mem_unref(pb);
	now = stats();
	CHECK(same_live(&base, &now));
}

/* ---- device ------------------------------------------------------------- */

static void
test_dev_errors(void)
{
	struct nvkmd_dev *d2 = NULL;
	fake_mem_stats base = stats(), now;

	nvrm_fake_mem_fail(FAKE_OP_CLIENT_OPEN, 1);
	CHECK_VK(nvkmd_pdev_create_dev(pdev, NULL, &d2),
	    VK_ERROR_INITIALIZATION_FAILED);
	nvrm_fake_mem_fail_clear();
	CHECK(d2 == NULL);
	now = stats();
	CHECK_EQ(now.clients, base.clients);

	/* a second device of the same GPU has a VA space of its own */
	CHECK_VK(nvkmd_pdev_create_dev(pdev, NULL, &d2), VK_SUCCESS);
	CHECK_EQ(stats().clients, base.clients + 1);
	uint64_t t1 = nvkmd_dev_get_gpu_timestamp(d2);
	uint64_t t2 = nvkmd_dev_get_gpu_timestamp(d2);
	CHECK(t1 != 0 && t2 >= t1);
	nvkmd_dev_destroy(d2);
	CHECK_EQ(stats().clients, base.clients);
}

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

/* ---- main ---------------------------------------------------------------- */

int
main(void)
{
	setenv("NVRM_BACKEND", "fake", 1);
	setenv("NVRM_FAKE_PROFILE", "discrete", 1);
	setvbuf(stdout, NULL, _IOLBF, 0);

	init_runtime_objects();
	CHECK_VK(nvkmd_nvrm_enum_open(NULL, 0, &nvenum), VK_SUCCESS);
	if (nvenum == NULL) {
		printf("nvkmd_nvrm_test: no fake GPU\n");
		return 1;
	}
	CHECK_EQ(nvkmd_nvrm_enum_count(nvenum), 1);
	CHECK_VK(nvkmd_nvrm_enum_create_pdev(nvenum, 0, NULL, 0, &pdev),
	    VK_SUCCESS);
	CHECK_VK(nvkmd_nvrm_enum_create_pdev(nvenum, 7, NULL, 0, &pdev),
	    VK_ERROR_INCOMPATIBLE_DRIVER);
	CHECK_VK(nvkmd_nvrm_enum_create_pdev(nvenum, 0, NULL, 0, &pdev),
	    VK_SUCCESS);
	CHECK_VK(nvkmd_pdev_create_dev(pdev, NULL, &dev), VK_SUCCESS);

	test_pdev();
	test_pdev_refused();
	test_errorf();
	test_sync_type();
	test_mem();
	test_fake_ops();
	test_many_maps();
	test_mem_errors();
	test_va();
	test_va_errors();
	test_ctx();
	test_ctx_errors();
	test_dev_errors();
	test_bar_device_mapped();

	/* nothing is left in the device */
	nvkmd_dev_destroy(dev);
	nvkmd_pdev_destroy(pdev);
	nvkmd_nvrm_enum_unref(nvenum);
	fake_mem_stats st = stats();
	CHECK_EQ(st.clients, 0);
	CHECK_EQ(st.objects, 0);
	CHECK_EQ(st.reservations, 0);
	CHECK_EQ(st.gpu_maps, 0);

	printf("nvkmd_nvrm_test: %d checks, %d failed\n", checks, failed);
	return failed != 0 ? 1 : 0;
}
