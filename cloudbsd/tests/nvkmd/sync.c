/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nvkmd/sync.c: the sync type.
 *
 * CloudBSD private fork (FORK-NOTES.md).
 */

#include "nvkmd_test.h"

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

const struct vk_sync_type fail_type = {
	.size = sizeof(struct vk_sync),
	.features = VK_SYNC_FEATURE_BINARY | VK_SYNC_FEATURE_CPU_WAIT |
	    VK_SYNC_FEATURE_CPU_SIGNAL | VK_SYNC_FEATURE_GPU_WAIT,
	.init = fail_init,
	.finish = fail_finish,
	.signal = fail_signal,
	.wait = fail_wait,
};

struct vk_sync *
make_sync(const struct vk_sync_type *type, enum vk_sync_flags t,
    uint64_t v)
{
	struct vk_sync *s = NULL;

	if (vk_sync_create(&vkdev, type, t, v, &s) != VK_SUCCESS)
		return NULL;
	return s;
}

int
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

void
run_sync(void)
{
	test_sync_type();
}
