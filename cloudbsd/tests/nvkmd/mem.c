/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nvkmd/mem.c: memory objects, their errors and the fake operations.
 *
 * CloudBSD private fork (FORK-NOTES.md).
 */

#include "nvkmd_test.h"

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

/* The fake's operation numbers (the FAKE_OP_* of nvkmd_test.h) are the ones its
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

void
run_mem(void)
{
	test_mem();
	test_fake_ops();
	test_many_maps();
	test_mem_errors();
}
