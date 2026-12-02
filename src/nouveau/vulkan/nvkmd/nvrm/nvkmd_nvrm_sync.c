/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend, binary sync: a flag with a lock and a condition.  The
 * context signals it from the CPU after the GPU finished the work (see
 * nvkmd_nvrm_ctx.c), and the timeline sync of the runtime is made from it.
 * The wait follows the shape of the runtime's own CPU syncs.
 */
#include "nvkmd_nvrm_priv.h"

#include "c11/threads.h"
#include "util/os_time.h"
#include "util/timespec.h"

#include "vk_device.h"
#include "vk_log.h"
#include "vk_sync.h"


struct nvkmd_nvrm_sync {
   struct vk_sync base;

   mtx_t lock;
   cnd_t changed;
   bool signaled;
};

static inline struct nvkmd_nvrm_sync *
to_nvrm_sync(struct vk_sync *sync)
{
   assert(sync->type == &nvkmd_nvrm_sync_type);
   return container_of(sync, struct nvkmd_nvrm_sync, base);
}

static VkResult
nvkmd_nvrm_sync_init(struct vk_device *device, struct vk_sync *vk_sync,
                     uint64_t initial_value)
{
   struct nvkmd_nvrm_sync *sync = to_nvrm_sync(vk_sync);

   if (mtx_init(&sync->lock, mtx_plain) != thrd_success)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   if (cnd_init(&sync->changed) != thrd_success) {
      mtx_destroy(&sync->lock);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   sync->signaled = initial_value != 0;

   return VK_SUCCESS;
}

static void
nvkmd_nvrm_sync_finish(struct vk_device *device, struct vk_sync *vk_sync)
{
   struct nvkmd_nvrm_sync *sync = to_nvrm_sync(vk_sync);

   cnd_destroy(&sync->changed);
   mtx_destroy(&sync->lock);
}

static VkResult
nvkmd_nvrm_sync_signal(struct vk_device *device, struct vk_sync *vk_sync,
                       uint64_t value)
{
   struct nvkmd_nvrm_sync *sync = to_nvrm_sync(vk_sync);

   mtx_lock(&sync->lock);
   sync->signaled = true;
   cnd_broadcast(&sync->changed);
   mtx_unlock(&sync->lock);

   return VK_SUCCESS;
}

static VkResult
nvkmd_nvrm_sync_reset(struct vk_device *device, struct vk_sync *vk_sync)
{
   struct nvkmd_nvrm_sync *sync = to_nvrm_sync(vk_sync);

   mtx_lock(&sync->lock);
   sync->signaled = false;
   mtx_unlock(&sync->lock);

   return VK_SUCCESS;
}

static VkResult
nvkmd_nvrm_sync_move(struct vk_device *device, struct vk_sync *vk_dst,
                     struct vk_sync *vk_src)
{
   struct nvkmd_nvrm_sync *dst = to_nvrm_sync(vk_dst);
   struct nvkmd_nvrm_sync *src = to_nvrm_sync(vk_src);

   mtx_lock(&src->lock);
   const bool signaled = src->signaled;
   src->signaled = false;
   mtx_unlock(&src->lock);

   mtx_lock(&dst->lock);
   dst->signaled = signaled;
   cnd_broadcast(&dst->changed);
   mtx_unlock(&dst->lock);

   return VK_SUCCESS;
}

static VkResult
nvkmd_nvrm_sync_wait(struct vk_device *device, struct vk_sync *vk_sync,
                     uint64_t wait_value, enum vk_sync_wait_flags wait_flags,
                     uint64_t abs_timeout_ns)
{
   struct nvkmd_nvrm_sync *sync = to_nvrm_sync(vk_sync);
   VkResult result = VK_SUCCESS;

   mtx_lock(&sync->lock);

   uint64_t now_ns = os_time_get_nano();
   while (!sync->signaled) {
      if (now_ns >= abs_timeout_ns) {
         result = VK_TIMEOUT;
         break;
      }

      int ret;
      if (abs_timeout_ns >= INT64_MAX) {
         ret = cnd_wait(&sync->changed, &sync->lock);
      } else {
         /* The C11 condition uses CLOCK_REALTIME and the timeouts are
          * CLOCK_MONOTONIC: convert, and re-check the time on every wake.
          */
         struct timespec now_ts, abs_ts;
         timespec_get(&now_ts, TIME_UTC);
         if (timespec_add_nsec(&abs_ts, &now_ts, abs_timeout_ns - now_ns))
            ret = cnd_wait(&sync->changed, &sync->lock);
         else
            ret = cnd_timedwait(&sync->changed, &sync->lock, &abs_ts);
      }
      if (ret == thrd_error) {
         result = nvrm_errorf(device != NULL ? &device->base : NULL,
                            VK_ERROR_UNKNOWN,
                            "nvk-nvrm: waiting on a sync failed");
         break;
      }

      now_ns = os_time_get_nano();
   }

   mtx_unlock(&sync->lock);

   return result;
}

const struct vk_sync_type nvkmd_nvrm_sync_type = {
   .size = sizeof(struct nvkmd_nvrm_sync),
   .features = VK_SYNC_FEATURE_BINARY |
               VK_SYNC_FEATURE_GPU_WAIT |
               VK_SYNC_FEATURE_GPU_MULTI_WAIT |
               VK_SYNC_FEATURE_CPU_WAIT |
               VK_SYNC_FEATURE_CPU_RESET |
               VK_SYNC_FEATURE_CPU_SIGNAL,
   .init = nvkmd_nvrm_sync_init,
   .finish = nvkmd_nvrm_sync_finish,
   .signal = nvkmd_nvrm_sync_signal,
   .reset = nvkmd_nvrm_sync_reset,
   .move = nvkmd_nvrm_sync_move,
   .wait = nvkmd_nvrm_sync_wait,
};
