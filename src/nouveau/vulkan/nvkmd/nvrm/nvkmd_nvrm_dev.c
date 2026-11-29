/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend, device: one libnvrm client with its own VA space.
 */
#include "nvkmd_nvrm_priv.h"

#include "util/log.h"
#include "util/os_time.h"
#include "util/u_memory.h"

#include "vk_enum_to_str.h"
#include "vk_log.h"

#include <stdarg.h>

#include <stdio.h>
#include <string.h>

/* The descriptors a client keeps ready for CPU mappings.  NVK keeps an
 * internal and a client mapping per object, so this is a budget, not a limit
 * on the objects.
 */
#define NVKMD_NVRM_MAP_SLOTS 256

VkResult
nvkmd_nvrm_errorf(struct vk_object_base *log_obj, VkResult result,
                  const char *fmt, ...)
{
   char msg[512];
   va_list va;

   va_start(va, fmt);
   vsnprintf(msg, sizeof(msg), fmt, va);
   va_end(va);

   const bool device_code = result == VK_ERROR_OUT_OF_DEVICE_MEMORY ||
                            result == VK_ERROR_MEMORY_MAP_FAILED ||
                            result == VK_ERROR_TOO_MANY_OBJECTS;
   const bool has_device = log_obj != NULL &&
      (log_obj->device != NULL || log_obj->type == VK_OBJECT_TYPE_INSTANCE);
   const bool is_pdev = log_obj != NULL &&
                        log_obj->type == VK_OBJECT_TYPE_PHYSICAL_DEVICE;

   /* The reason always goes to the log: the runtime's own log is off unless
    * the application or MESA_VK_LOG turns it on, and a failure here is what
    * the test-boot probe has to report in full.  The runtime also gets it,
    * for the application's debug callbacks.
    */
   mesa_loge("%s (%s)", msg, vk_Result_to_str(result));

   if (log_obj != NULL && (has_device || (is_pdev && !device_code)))
      return vk_errorf(log_obj, result, "%s", msg);

   return result;
}

VkResult
nvkmd_nvrm_error(struct vk_object_base *log_obj, nvrm_client *cl, int rc,
                 VkResult fallback, const char *what)
{
   const char *msg = cl != NULL ? nvrm_client_errmsg(cl) : "";
   VkResult result = fallback;

   switch (rc) {
   case NVRM_E_NOMEM:
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      break;
   case NVRM_E_TIMEOUT:
   case NVRM_E_LOST:
      result = VK_ERROR_DEVICE_LOST;
      break;
   default:
      break;
   }

   return nvrm_errorf(log_obj, result, "nvk-nvrm: %s: %s (%s)%s%s", what,
                      nvrm_strerror(rc), nvrm_error_id(rc),
                      msg[0] != '\0' ? ": " : "", msg);
}

static void
nvkmd_nvrm_dev_destroy(struct nvkmd_dev *_dev)
{
   struct nvkmd_nvrm_dev *dev = nvkmd_nvrm_dev(_dev);

   /* Closing the client frees every object, mapping and reservation left. */
   nvrm_client_close(dev->cl);
   simple_mtx_destroy(&dev->base.mems_mutex);
   FREE(dev);
}

/* The GPU timestamp.  libnvrm has no call for the GPU clock yet (an
 * interface request to libnvrm), so this is the host
 * monotonic clock in nanoseconds: it is monotonic and has the unit NVK
 * expects, but it is not the GPU's own counter.
 */
static uint64_t
nvkmd_nvrm_dev_get_gpu_timestamp(struct nvkmd_dev *dev)
{
   return os_time_get_nano();
}

static VkResult
nvkmd_nvrm_dev_alloc_mem(struct nvkmd_dev *_dev,
                         struct vk_object_base *log_obj,
                         uint64_t size_B, uint64_t align_B,
                         enum nvkmd_mem_flags flags,
                         struct nvkmd_mem **mem_out)
{
   struct nvkmd_nvrm_dev *dev = nvkmd_nvrm_dev(_dev);

   const struct nvkmd_nvrm_mem_req req = {
      .size_B = size_B,
      .align_B = align_B,
      .flags = flags,
   };

   return nvkmd_nvrm_mem_create(dev, log_obj, &req, mem_out);
}

static VkResult
nvkmd_nvrm_dev_alloc_tiled_mem(struct nvkmd_dev *_dev,
                               struct vk_object_base *log_obj,
                               uint64_t size_B, uint64_t align_B,
                               uint8_t pte_kind, uint16_t tile_mode,
                               enum nvkmd_mem_flags flags,
                               struct nvkmd_mem **mem_out)
{
   struct nvkmd_nvrm_dev *dev = nvkmd_nvrm_dev(_dev);

   /* tile_mode is not passed on: libnvrm has no parameter for it (the block
    * size of a tiled layout is set when NVK binds the VA).
    */
   const struct nvkmd_nvrm_mem_req req = {
      .size_B = size_B,
      .align_B = align_B,
      .pte_kind = pte_kind,
      .tiled = true,
      .flags = flags,
   };

   return nvkmd_nvrm_mem_create(dev, log_obj, &req, mem_out);
}

static VkResult
nvkmd_nvrm_dev_import_dma_buf(struct nvkmd_dev *dev,
                              struct vk_object_base *log_obj, int fd,
                              struct nvkmd_mem **mem_out)
{
   return nvrm_errorf(log_obj, VK_ERROR_FEATURE_NOT_PRESENT,
                    "nvk-nvrm: dma-buf import is not supported: the NVIDIA "
                    "resource manager (RM) shares memory through its own "
                    "export descriptors, so copy the data instead");
}

static VkResult
nvkmd_nvrm_dev_alloc_va(struct nvkmd_dev *_dev,
                        struct vk_object_base *log_obj,
                        enum nvkmd_va_flags flags, uint8_t pte_kind,
                        uint64_t size_B, uint64_t align_B,
                        uint64_t fixed_addr, struct nvkmd_va **va_out)
{
   struct nvkmd_nvrm_dev *dev = nvkmd_nvrm_dev(_dev);
   struct nvkmd_nvrm_va *va;

   VkResult result = nvkmd_nvrm_va_create(dev, log_obj, flags, pte_kind,
                                          size_B, align_B, fixed_addr, &va);
   if (result != VK_SUCCESS)
      return result;

   *va_out = &va->base;
   return VK_SUCCESS;
}

static VkResult
nvkmd_nvrm_dev_create_ctx(struct nvkmd_dev *_dev,
                          struct vk_object_base *log_obj,
                          enum nvkmd_engines engines,
                          struct nvkmd_ctx **ctx_out)
{
   struct nvkmd_nvrm_dev *dev = nvkmd_nvrm_dev(_dev);

   return nvkmd_nvrm_ctx_create(dev, log_obj, engines, ctx_out);
}

const struct nvkmd_dev_ops nvkmd_nvrm_dev_ops = {
   .destroy = nvkmd_nvrm_dev_destroy,
   .get_gpu_timestamp = nvkmd_nvrm_dev_get_gpu_timestamp,
   .get_drm_fd = NULL,
   .alloc_mem = nvkmd_nvrm_dev_alloc_mem,
   .alloc_tiled_mem = nvkmd_nvrm_dev_alloc_tiled_mem,
   .import_dma_buf = nvkmd_nvrm_dev_import_dma_buf,
   .alloc_va = nvkmd_nvrm_dev_alloc_va,
   .create_ctx = nvkmd_nvrm_dev_create_ctx,
};

VkResult
nvkmd_nvrm_pdev_create_dev(struct nvkmd_pdev *_pdev,
                           struct vk_object_base *log_obj,
                           struct nvkmd_dev **dev_out)
{
   struct nvkmd_nvrm_pdev *pdev = nvkmd_nvrm_pdev(_pdev);
   char err[256] = "";

   struct nvkmd_nvrm_dev *dev = CALLOC_STRUCT(nvkmd_nvrm_dev);
   if (dev == NULL)
      return nvrm_errorf(log_obj, VK_ERROR_OUT_OF_HOST_MEMORY);

   const nvrm_open_opts oo = {
      .size = sizeof(oo),
      .flags = NVRM_OPEN_ALLOW_MAP,
      .map_slots = NVKMD_NVRM_MAP_SLOTS,
   };
   int rc = nvrm_client_open(pdev->dev, &oo, &dev->cl, err, sizeof(err));
   if (rc != NVRM_OK) {
      FREE(dev);
      return nvrm_errorf(log_obj, VK_ERROR_INITIALIZATION_FAILED,
                       "nvk-nvrm: cannot open an RM client: %s (%s)%s%s",
                       nvrm_strerror(rc), nvrm_error_id(rc),
                       err[0] != '\0' ? ": " : "", err);
   }

   nvrm_vaspace_info vi = { .size = sizeof(vi) };
   rc = nvrm_vaspace_info_get(dev->cl, &vi);
   if (rc != NVRM_OK) {
      VkResult result = nvkmd_nvrm_error(log_obj, dev->cl, rc,
                                         VK_ERROR_INITIALIZATION_FAILED,
                                         "cannot read the VA space");
      nvrm_client_close(dev->cl);
      FREE(dev);
      return result;
   }

   dev->rm_dev = pdev->dev;
   dev->base.ops = &nvkmd_nvrm_dev_ops;
   dev->base.pdev = _pdev;
   dev->base.va_start = vi.base;
   dev->base.va_end = vi.end;
   list_inithead(&dev->base.mems);
   simple_mtx_init(&dev->base.mems_mutex, mtx_plain);

   *dev_out = &dev->base;

   return VK_SUCCESS;
}
