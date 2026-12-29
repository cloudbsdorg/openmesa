/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend, context: one GPFIFO channel of libnvrm (or none, for
 * a bind context).  Waits and signals run on the CPU: a wait blocks the
 * calling thread until the sync has its value, and a signal waits for the GPU
 * to finish the work submitted so far and then signals the sync.  NVK calls
 * a context from the thread of its queue, so this blocks the queue and not
 * the application when the runtime's threaded submit is on.
 */
#include "nvkmd_nvrm_priv.h"

#include "nv_push.h"

#include "util/log.h"
#include "util/u_memory.h"

#include "vk_device.h"
#include "vk_log.h"
#include "vk_sync.h"

static VkResult
ctx_need_channel(struct nvkmd_nvrm_ctx *ctx, struct vk_object_base *log_obj,
                 const char *op)
{
   if (ctx->ch != NULL)
      return VK_SUCCESS;

   return nvrm_errorf(log_obj, VK_ERROR_FEATURE_NOT_PRESENT,
                    "nvk-nvrm: %s needs a context with an engine; this one "
                    "only binds memory", op);
}

static void
nvkmd_nvrm_ctx_destroy(struct nvkmd_ctx *_ctx)
{
   struct nvkmd_nvrm_ctx *ctx = nvkmd_nvrm_ctx(_ctx);

   if (ctx->ch != NULL) {
      /* Work still on the channel finishes or is dropped with it; NVK waits
       * for its queue before it destroys the context.
       */
      nvrm_chan_destroy(ctx->ch);
   }
   simple_mtx_destroy(&ctx->lock);
   FREE(ctx);
}

static VkResult
nvkmd_nvrm_ctx_wait(struct nvkmd_ctx *_ctx, struct vk_object_base *log_obj,
                    uint32_t wait_count, const struct vk_sync_wait *waits)
{
   struct nvkmd_nvrm_ctx *ctx = nvkmd_nvrm_ctx(_ctx);

   for (uint32_t i = 0; i < wait_count; i++) {
      VkResult result = vk_sync_wait(ctx->vk, waits[i].sync,
                                     waits[i].wait_value,
                                     VK_SYNC_WAIT_COMPLETE, UINT64_MAX);
      if (result != VK_SUCCESS)
         return nvrm_errorf(log_obj, result, "nvk-nvrm: sync wait %u failed", i);
   }

   return VK_SUCCESS;
}

static VkResult
nvkmd_nvrm_ctx_exec(struct nvkmd_ctx *_ctx, struct vk_object_base *log_obj,
                    uint32_t exec_count, const struct nvkmd_ctx_exec *execs)
{
   struct nvkmd_nvrm_ctx *ctx = nvkmd_nvrm_ctx(_ctx);

   VkResult result = ctx_need_channel(ctx, log_obj, "exec");
   if (result != VK_SUCCESS)
      return result;
   if (exec_count == 0)
      return VK_SUCCESS;

   nvrm_gp_entry *entries = malloc(exec_count * sizeof(nvrm_gp_entry));
   if (entries == NULL)
      return nvrm_errorf(log_obj, VK_ERROR_OUT_OF_HOST_MEMORY);

   for (uint32_t i = 0; i < exec_count; i++) {
      if (execs[i].size_B == 0 || execs[i].size_B % 4 != 0) {
         result = nvrm_errorf(log_obj, VK_ERROR_UNKNOWN,
                            "nvk-nvrm: push %u has %u bytes, not a whole "
                            "number of dwords", i, execs[i].size_B);
         goto out;
      }
      entries[i] = (nvrm_gp_entry) {
         .va = execs[i].addr,
         .dwords = execs[i].size_B / 4,
         .flags = (execs[i].incomplete ? NVRM_GP_INCOMPLETE : 0) |
                  (execs[i].no_prefetch ? NVRM_GP_SYNC_WAIT : 0),
      };
   }

   const nvrm_submit_opts so = {
      .size = sizeof(so),
      .timeout_ns = NVKMD_NVRM_SUBMIT_TIMEOUT_NS,
   };
   nvrm_submit_result sr = { .size = sizeof(sr) };

   simple_mtx_lock(&ctx->lock);
   int rc = nvrm_chan_submit(ctx->ch, entries, exec_count, &so, &sr);
   /* The point of what was accepted is recorded first, so that a later sync
    * waits for it even when the submit is reported as failed.  A successful
    * submit of entries that names no point, or took fewer than it was given,
    * is an error: a sync could not wait for the work, and a fence would
    * signal before the GPU is done.
    */
   if (sr.point != 0)
      ctx->last_point = sr.point;
   if (rc == NVRM_OK && (sr.accepted != exec_count || sr.point == 0))
      rc = NVRM_E_IO;
   simple_mtx_unlock(&ctx->lock);

   if (rc != NVRM_OK) {
      result = nvkmd_nvrm_error(log_obj, ctx->dev->cl, rc,
                                VK_ERROR_DEVICE_LOST, "GPFIFO submit");
   }

out:
   free(entries);
   return result;
}

static VkResult
nvkmd_nvrm_ctx_bind(struct nvkmd_ctx *_ctx, struct vk_object_base *log_obj,
                    uint32_t bind_count, const struct nvkmd_ctx_bind *binds)
{
   /* RM maps are synchronous: the binds are done when this returns, in the
    * order given, and a bind context has nothing to wait for.
    */
   for (uint32_t i = 0; i < bind_count; i++) {
      struct nvkmd_nvrm_va *va = nvkmd_nvrm_va(binds[i].va);
      VkResult result;

      if (binds[i].op == NVKMD_BIND_OP_BIND) {
         result = nvkmd_nvrm_va_bind(va, log_obj, binds[i].va_offset_B,
                                     binds[i].mem, binds[i].mem_offset_B,
                                     binds[i].range_B, true);
      } else {
         result = nvkmd_nvrm_va_unbind(va, log_obj, binds[i].va_offset_B,
                                       binds[i].range_B);
      }
      if (result != VK_SUCCESS)
         return result;
   }

   return VK_SUCCESS;
}

/* Wait until the GPU finished everything this context submitted. */
static VkResult
ctx_wait_idle(struct nvkmd_nvrm_ctx *ctx, struct vk_object_base *log_obj)
{
   if (ctx->ch == NULL)
      return VK_SUCCESS;

   simple_mtx_lock(&ctx->lock);
   const uint64_t point = ctx->last_point;
   simple_mtx_unlock(&ctx->lock);

   if (point == 0)
      return VK_SUCCESS;

   int rc = nvrm_chan_wait(ctx->ch, point, NVKMD_NVRM_SUBMIT_TIMEOUT_NS);
   if (rc != NVRM_OK) {
      return nvkmd_nvrm_error(log_obj, ctx->dev->cl, rc,
                              VK_ERROR_DEVICE_LOST, "wait for the GPU");
   }

   return VK_SUCCESS;
}

static VkResult
nvkmd_nvrm_ctx_flush(struct nvkmd_ctx *_ctx, struct vk_object_base *log_obj)
{
   struct nvkmd_nvrm_ctx *ctx = nvkmd_nvrm_ctx(_ctx);

   if (ctx->ch == NULL)
      return VK_SUCCESS;

   /* exec rings the doorbell, so the work is on its way already; kicking
    * again is harmless and makes flush mean what it says.
    */
   simple_mtx_lock(&ctx->lock);
   int rc = nvrm_chan_kick(ctx->ch);
   simple_mtx_unlock(&ctx->lock);
   if (rc != NVRM_OK) {
      return nvkmd_nvrm_error(log_obj, ctx->dev->cl, rc,
                              VK_ERROR_DEVICE_LOST, "doorbell");
   }

   return VK_SUCCESS;
}

static VkResult
nvkmd_nvrm_ctx_sync(struct nvkmd_ctx *_ctx, struct vk_object_base *log_obj)
{
   struct nvkmd_nvrm_ctx *ctx = nvkmd_nvrm_ctx(_ctx);

   VkResult result = nvkmd_nvrm_ctx_flush(_ctx, log_obj);
   if (result != VK_SUCCESS)
      return result;

   return ctx_wait_idle(ctx, log_obj);
}

static VkResult
nvkmd_nvrm_ctx_signal(struct nvkmd_ctx *_ctx, struct vk_object_base *log_obj,
                      uint32_t signal_count,
                      const struct vk_sync_signal *signals)
{
   struct nvkmd_nvrm_ctx *ctx = nvkmd_nvrm_ctx(_ctx);

   VkResult result = nvkmd_nvrm_ctx_sync(_ctx, log_obj);
   if (result != VK_SUCCESS)
      return result;

   for (uint32_t i = 0; i < signal_count; i++) {
      result = vk_sync_signal(ctx->vk, signals[i].sync,
                              signals[i].signal_value);
      if (result != VK_SUCCESS) {
         return nvrm_errorf(log_obj, result, "nvk-nvrm: sync signal %u failed",
                          i);
      }
   }

   return VK_SUCCESS;
}

const struct nvkmd_ctx_ops nvkmd_nvrm_ctx_ops = {
   .destroy = nvkmd_nvrm_ctx_destroy,
   .wait = nvkmd_nvrm_ctx_wait,
   .exec = nvkmd_nvrm_ctx_exec,
   .bind = nvkmd_nvrm_ctx_bind,
   .signal = nvkmd_nvrm_ctx_signal,
   .flush = nvkmd_nvrm_ctx_flush,
   .sync = nvkmd_nvrm_ctx_sync,
};

static uint32_t
engines_to_nvrm(enum nvkmd_engines engines)
{
   uint32_t e = 0;

   if (engines & NVKMD_ENGINE_COPY)
      e |= NVRM_ENG_COPY;
   if (engines & NVKMD_ENGINE_2D)
      e |= NVRM_ENG_2D;
   if (engines & NVKMD_ENGINE_3D)
      e |= NVRM_ENG_3D;
   if (engines & NVKMD_ENGINE_M2MF)
      e |= NVRM_ENG_I2M;
   if (engines & NVKMD_ENGINE_COMPUTE)
      e |= NVRM_ENG_COMPUTE;

   return e;
}

/* The method that binds a class on a subchannel: every channel has it. */
#define SET_OBJECT_MTHD 0x0000

/* Bind the copy class on its subchannel.  NVK's push code sets the 3D and the
 * compute class itself and leaves the copy class to the kernel driver; libnvrm
 * hands the channel over with nothing bound.  An unbound subchannel faults the
 * channel at its first method, so this runs before the context is given out.
 */
static VkResult
ctx_bind_copy_class(struct nvkmd_nvrm_ctx *ctx, struct vk_object_base *log_obj)
{
   const uint32_t cls_copy = ctx->dev->base.pdev->dev_info.cls_copy;
   struct nvkmd_mem *mem = NULL;
   struct nv_push push;

   VkResult result =
      nvkmd_dev_alloc_mapped_mem(&ctx->dev->base, log_obj, 4096, 0,
                                 NVKMD_MEM_GART, NVKMD_MEM_MAP_WR, &mem);
   if (result != VK_SUCCESS)
      return result;

   nv_push_init(&push, mem->map, 2, BITFIELD_BIT(SUBC_NV90B5));
   __push_mthd(&push, SUBC_NV90B5, SET_OBJECT_MTHD);
   nv_push_val(&push, SET_OBJECT_MTHD, cls_copy);

   const struct nvkmd_ctx_exec exec = {
      .addr = mem->va->addr,
      .size_B = nv_push_dw_count(&push) * 4,
   };
   result = nvkmd_nvrm_ctx_exec(&ctx->base, log_obj, 1, &exec);
   if (result == VK_SUCCESS)
      result = nvkmd_nvrm_ctx_sync(&ctx->base, log_obj);

   /* CloudBSD fork: a submit that is reported as failed may have been
    * accepted (its point is recorded), and a sync that timed out leaves the
    * work on the channel: the channel may still read the push.  The channel
    * goes first, then the memory, so that the memory is never freed under a
    * live channel.
    */
   if (result != VK_SUCCESS && ctx->ch != NULL) {
      nvrm_chan_destroy(ctx->ch);
      ctx->ch = NULL;
   }
   nvkmd_mem_unref(mem);
   return result;
}

VkResult
nvkmd_nvrm_ctx_create(struct nvkmd_nvrm_dev *dev,
                      struct vk_object_base *log_obj,
                      enum nvkmd_engines engines, struct nvkmd_ctx **ctx_out)
{
   if (engines == 0) {
      return nvrm_errorf(log_obj, VK_ERROR_UNKNOWN,
                       "nvk-nvrm: a context with no engine");
   }
   if (engines & NVKMD_ENGINE_VDEC) {
      return nvrm_errorf(log_obj, VK_ERROR_FEATURE_NOT_PRESENT,
                       "nvk-nvrm: video decode is not supported");
   }
   if ((engines & NVKMD_ENGINE_BIND) && (engines & ~NVKMD_ENGINE_BIND)) {
      return nvrm_errorf(log_obj, VK_ERROR_UNKNOWN,
                       "nvk-nvrm: a bind context cannot have other engines");
   }
   /* The context signals and waits on the device's syncs, so it needs the
    * device: NVK passes the device's own object when it makes a context.
    */
   if (log_obj == NULL || log_obj->type != VK_OBJECT_TYPE_DEVICE) {
      mesa_loge("nvk-nvrm: a context needs the device object of the device "
                "it works for");
      return VK_ERROR_UNKNOWN;
   }

   struct nvkmd_nvrm_ctx *ctx = CALLOC_STRUCT(nvkmd_nvrm_ctx);
   if (ctx == NULL)
      return nvrm_errorf(log_obj, VK_ERROR_OUT_OF_HOST_MEMORY);

   if (!(engines & NVKMD_ENGINE_BIND)) {
      nvrm_chan_params cp = {
         .size = sizeof(cp),
         .engines = engines_to_nvrm(engines),
      };
      int rc = nvrm_chan_create(dev->cl, &cp, &ctx->ch);

      /* NVK puts the copy engine on its graphics queue, in the push stream
       * of the 3D and compute engines.  libnvrm's RM backend does not bind
       * the copy class on a graphics channel (it has not been tried on a
       * card): the channel is made without it.  Everything NVK pushes to
       * the other engines works; a copy pushed to the copy subchannel of
       * this channel does not, so the context says so, once.  The upload
       * queue has a context of its own on the copy engine alone, which is
       * not affected.
       */
      if (rc == NVRM_E_NOTSUP && (cp.engines & NVRM_ENG_COPY) &&
          (cp.engines & ~NVRM_ENG_COPY)) {
         mesa_logw("nvk-nvrm: the copy engine cannot be bound on a graphics "
                   "channel (%s): this context has no copy engine, so a "
                   "copy pushed on it will fail",
                   nvrm_client_errmsg(dev->cl));
         cp.engines &= ~NVRM_ENG_COPY;
         engines &= ~NVKMD_ENGINE_COPY;
         rc = nvrm_chan_create(dev->cl, &cp, &ctx->ch);
      }
      if (rc != NVRM_OK) {
         VkResult result = nvkmd_nvrm_error(log_obj, dev->cl, rc,
                                            VK_ERROR_INITIALIZATION_FAILED,
                                            "channel creation");
         FREE(ctx);
         return result;
      }
   }

   ctx->base.ops = &nvkmd_nvrm_ctx_ops;
   ctx->base.dev = &dev->base;
   ctx->dev = dev;
   ctx->vk = container_of(log_obj, struct vk_device, base);
   ctx->engines = engines;
   simple_mtx_init(&ctx->lock, mtx_plain);

   if (engines & NVKMD_ENGINE_COPY) {
      VkResult result = ctx_bind_copy_class(ctx, log_obj);
      if (result != VK_SUCCESS) {
         nvkmd_nvrm_ctx_destroy(&ctx->base);
         return result;
      }
   }

   *ctx_out = &ctx->base;

   return VK_SUCCESS;
}
