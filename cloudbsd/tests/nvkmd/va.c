/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nvkmd/va.c: VA ranges and their binds.
 *
 * CloudBSD private fork (FORK-NOTES.md).
 */

#include "nvkmd_test.h"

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

void
run_va(void)
{
	test_va();
	test_va_errors();
}
