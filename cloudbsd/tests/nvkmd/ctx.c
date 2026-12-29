/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nvkmd/ctx.c: contexts, exec and the errors of the device.
 *
 * CloudBSD private fork (FORK-NOTES.md).
 */

#include "nvkmd_test.h"

/* The copy engine's methods, as the fake runs them. */
#define COPY_OFFSET_IN_UPPER	0x400

#define COPY_PITCH_IN		0x410

#define COPY_LAUNCH_DMA		0x300

#define COPY_SUBCH		4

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
	/* without the injection the fake answers as the backend it stands for:
	 * the older fakes let a graphics channel bind the copy class, and the
	 * context keeps the engine (its class is bound when the context is made,
	 * ctx_bind_copy_class); the fake that refuses it by default, as the RM
	 * does, takes the engine out of the mask and says so.  Either way the
	 * context is made and the engines the RM does bind are kept. */
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ, NVKMD_ENGINE_3D |
	    NVKMD_ENGINE_COMPUTE | NVKMD_ENGINE_COPY, &ctx), VK_SUCCESS);
	CHECK(nvkmd_nvrm_ctx(ctx)->engines & NVKMD_ENGINE_3D);
	CHECK(nvkmd_nvrm_ctx(ctx)->engines & NVKMD_ENGINE_COMPUTE);
	nvkmd_ctx_destroy(ctx);
	/* the copy engine on its own channel: always bound, and kept */
	CHECK_VK(nvkmd_dev_create_ctx(dev, DEVOBJ, NVKMD_ENGINE_COPY, &ctx),
	    VK_SUCCESS);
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

void
run_ctx(void)
{
	test_ctx();
	test_ctx_errors();
	test_dev_errors();
}
