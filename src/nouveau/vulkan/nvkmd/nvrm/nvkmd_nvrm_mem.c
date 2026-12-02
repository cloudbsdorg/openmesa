/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend, memory.  Every memory object has a VA of its own,
 * bound over the whole object when it is made, as NVK expects (mem->va).
 */
#include "nvkmd_nvrm_priv.h"

#include "util/log.h"
#include "util/u_math.h"
#include "util/u_memory.h"

#include "vk_log.h"

static void
nvkmd_nvrm_mem_free(struct nvkmd_mem *_mem)
{
   struct nvkmd_nvrm_mem *mem = nvkmd_nvrm_mem(_mem);
   struct nvkmd_nvrm_va *va = nvkmd_nvrm_va(mem->base.va);

   /* Freeing the object unmaps it everywhere, the VA's own binding too, and
    * does it even when the RM refuses one unmap.  The records of its
    * bindings go after it, with no RM call on the freed object.  Other VAs
    * hold a reference on the memory for as long as they bind it, so none is
    * left.
    */
   nvrm_mem_free(mem->mem);
   nvkmd_nvrm_va_forget_mem(va, mem->mem);
   nvkmd_va_free(&va->base);
   simple_mtx_destroy(&mem->base.map_mutex);
   FREE(mem);
}

static VkResult
nvkmd_nvrm_mem_map(struct nvkmd_mem *_mem, struct vk_object_base *log_obj,
                   enum nvkmd_mem_map_flags flags, void *fixed_addr,
                   void **map_out)
{
   struct nvkmd_nvrm_mem *mem = nvkmd_nvrm_mem(_mem);

   const unsigned prot = ((flags & NVKMD_MEM_MAP_RD) ? NVRM_CPU_READ : 0) |
                         ((flags & NVKMD_MEM_MAP_WR) ? NVRM_CPU_WRITE : 0);
   if (prot == 0) {
      return nvrm_errorf(log_obj, VK_ERROR_MEMORY_MAP_FAILED,
                       "nvk-nvrm: a CPU map needs read or write access");
   }

   if (!(mem->base.flags & NVKMD_MEM_CAN_MAP)) {
      return nvrm_errorf(log_obj, VK_ERROR_MEMORY_MAP_FAILED,
                       "nvk-nvrm: the memory was not made mappable "
                       "(NVKMD_MEM_CAN_MAP)");
   }

   /* A device mapping (arm64 Device-nGnRE: BAR memory) allows only aligned
    * accesses of 1, 2, 4 or 8 bytes, and NVK copies with memcpy.  Refuse it
    * instead of letting a copy fault (nvrm_mem(7), Memory attributes).
    */
   if (mem->cpu_attr == NVRM_ATTR_DEVICE) {
      return nvrm_errorf(log_obj, VK_ERROR_MEMORY_MAP_FAILED,
                       "nvk-nvrm: the CPU mapping of this memory is a device "
                       "mapping, which allows only aligned 1, 2, 4 and 8 byte "
                       "accesses, and NVK cannot use it: allocate the memory "
                       "from system memory (a host-visible type that is not "
                       "device-local)");
   }

   const nvrm_cpu_map_params mp = {
      .size = sizeof(mp),
      .prot = prot,
      .fixed = (uintptr_t)fixed_addr,
   };
   void *addr = NULL;
   int rc = nvrm_mem_map_cpu_at(mem->mem, &mp, &addr);
   if (rc != NVRM_OK) {
      return nvkmd_nvrm_error(log_obj, nvkmd_nvrm_dev(mem->base.dev)->cl, rc,
                              VK_ERROR_MEMORY_MAP_FAILED, "CPU map");
   }

   *map_out = addr;
   return VK_SUCCESS;
}

static void
nvkmd_nvrm_mem_unmap(struct nvkmd_mem *_mem, enum nvkmd_mem_map_flags flags,
                     void *map)
{
   struct nvkmd_nvrm_mem *mem = nvkmd_nvrm_mem(_mem);

   int rc = nvrm_mem_unmap_cpu_at(mem->mem, (uintptr_t)map);
   if (rc != NVRM_OK) {
      /* There is no one to return it to: the mapping stays with the client
       * until the memory is freed.  Say so, once, with the reason.
       */
      mesa_loge("nvk-nvrm: CPU unmap failed: %s (%s): %s", nvrm_strerror(rc),
                nvrm_error_id(rc),
                nvrm_client_errmsg(nvkmd_nvrm_dev(mem->base.dev)->cl));
   }
}

static VkResult
nvkmd_nvrm_mem_overmap(struct nvkmd_mem *_mem, struct vk_object_base *log_obj,
                       enum nvkmd_mem_map_flags flags, void *map)
{
   struct nvkmd_nvrm_mem *mem = nvkmd_nvrm_mem(_mem);

   int rc = nvrm_mem_overmap_cpu(mem->mem, (uintptr_t)map, mem->base.size_B);
   if (rc != NVRM_OK) {
      return nvkmd_nvrm_error(log_obj, nvkmd_nvrm_dev(mem->base.dev)->cl, rc,
                              VK_ERROR_MEMORY_MAP_FAILED, "CPU overmap");
   }

   return VK_SUCCESS;
}

/* The core flushes and invalidates by range when the host has cache
 * operations (util_has_cache_ops()).  Without them there is nothing to do
 * here: memory that needs a flush is memory the RM maps cached, and the
 * hosts libnvrm supports (arm64 and amd64) have the operations.
 */
static void
nvkmd_nvrm_mem_sync_to_gpu(struct nvkmd_mem *mem, uint64_t offset_B,
                           uint64_t range_B)
{
}

static void
nvkmd_nvrm_mem_sync_from_gpu(struct nvkmd_mem *mem, uint64_t offset_B,
                             uint64_t range_B)
{
}

static VkResult
nvkmd_nvrm_mem_export_dma_buf(struct nvkmd_mem *mem,
                              struct vk_object_base *log_obj, int *fd_out)
{
   return nvrm_errorf(log_obj, VK_ERROR_FEATURE_NOT_PRESENT,
                    "nvk-nvrm: dma-buf export is not supported");
}

static uint32_t
nvkmd_nvrm_mem_log_handle(struct nvkmd_mem *_mem)
{
   return nvkmd_nvrm_mem(_mem)->handle;
}

const struct nvkmd_mem_ops nvkmd_nvrm_mem_ops = {
   .free = nvkmd_nvrm_mem_free,
   .map = nvkmd_nvrm_mem_map,
   .unmap = nvkmd_nvrm_mem_unmap,
   .overmap = nvkmd_nvrm_mem_overmap,
   .sync_to_gpu = nvkmd_nvrm_mem_sync_to_gpu,
   .sync_from_gpu = nvkmd_nvrm_mem_sync_from_gpu,
   .export_dma_buf = nvkmd_nvrm_mem_export_dma_buf,
   .log_handle = nvkmd_nvrm_mem_log_handle,
};

/* NVK's PTE kinds are the hardware's own numbers.  libnvrm names three page
 * kinds, not the numbers, so a tiled
 * allocation is a block-linear object and the exact kind is chosen when the
 * VA is bound.  Pitch (0) stays pitch.
 */
static uint32_t
nvkmd_nvrm_pte_kind(uint8_t pte_kind)
{
   return pte_kind == 0 ? NVRM_PTE_KIND_PITCH : NVRM_PTE_KIND_BLOCK_LINEAR;
}

VkResult
nvkmd_nvrm_mem_create(struct nvkmd_nvrm_dev *dev,
                      struct vk_object_base *log_obj,
                      const struct nvkmd_nvrm_mem_req *req,
                      struct nvkmd_mem **mem_out)
{
   const uint64_t size_B = req->size_B;
   const uint64_t align_B = req->align_B;
   const uint8_t pte_kind = req->pte_kind;
   const bool tiled = req->tiled;
   enum nvkmd_mem_flags flags = req->flags;

   if (size_B == 0) {
      return nvrm_errorf(log_obj, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                       "nvk-nvrm: a memory object of 0 bytes");
   }
   if (align_B != 0 && !util_is_power_of_two_nonzero64(align_B)) {
      return nvrm_errorf(log_obj, VK_ERROR_UNKNOWN,
                       "nvk-nvrm: the alignment %" PRIu64 " is not a power "
                       "of two", align_B);
   }
   if (!(flags & NVKMD_MEM_PLACEMENT_FLAGS)) {
      return nvrm_errorf(log_obj, VK_ERROR_UNKNOWN,
                       "nvk-nvrm: the memory has no placement (local, GART "
                       "or VRAM)");
   }

   /* GART is system memory.  LOCAL and VRAM are the GPU's own memory, which
    * libnvrm gives from system memory on a GPU that has none (the SoC).
    *
    * NVK maps LOCAL memory (its zero page, the upload and descriptor heaps).
    * A CPU map of video memory through the BAR is a device mapping on the
    * hosts where the RM does not report write-combined BAR maps (pdev
    * bar_size_B is 0), and NVK copies with memcpy.  LOCAL means "as local as
    * possible", so a mappable LOCAL object goes to system memory there.
    * Memory that asks for VRAM by name keeps VRAM, and its map is refused.
    */
   const struct nv_device_info *info = &dev->base.pdev->dev_info;
   const bool vram_map_unsafe =
      info->type != NV_DEVICE_TYPE_SOC && info->bar_size_B == 0;
   const bool gart =
      ((flags & NVKMD_MEM_GART) && !(flags & NVKMD_MEM_VRAM)) ||
      ((flags & NVKMD_MEM_LOCAL) && !(flags & NVKMD_MEM_VRAM) &&
       (flags & NVKMD_MEM_CAN_MAP) && vram_map_unsafe);

   struct nvkmd_nvrm_mem *mem = CALLOC_STRUCT(nvkmd_nvrm_mem);
   if (mem == NULL)
      return nvrm_errorf(log_obj, VK_ERROR_OUT_OF_HOST_MEMORY);

   const nvrm_mem_params mp = {
      .size = sizeof(mp),
      .kind = gart ? NVRM_MEM_SYSMEM : NVRM_MEM_VRAM,
      .bytes = size_B,
      .alignment = align_B,
      .pte_kind = tiled ? nvkmd_nvrm_pte_kind(pte_kind) : NVRM_PTE_KIND_DEFAULT,
      .compress = NVRM_COMPRESS_NONE,
   };
   VkResult result;
   int rc = nvrm_mem_alloc(dev->cl, &mp, &mem->mem);
   if (rc != NVRM_OK) {
      result = nvkmd_nvrm_error(log_obj, dev->cl, rc,
                                VK_ERROR_OUT_OF_DEVICE_MEMORY,
                                "memory allocation");
      FREE(mem);
      return result;
   }

   nvrm_mem_info mi = { .size = sizeof(mi) };
   rc = nvrm_mem_info_get(mem->mem, &mi);
   if (rc != NVRM_OK) {
      result = nvkmd_nvrm_error(log_obj, dev->cl, rc, VK_ERROR_UNKNOWN,
                                "memory info");
      goto fail_object;
   }

   mem->handle = (uint32_t)mi.handle;
   mem->cpu_attr = mi.cpu_attr;

   /* System memory the CPU maps uncached or write-combined needs no cache
    * operation; a cached mapping does, because the core flushes by range
    * when the flag is clear.
    */
   if (mi.place == NVRM_PLACE_SYSMEM && mi.cpu_attr != NVRM_ATTR_CACHED)
      flags |= NVKMD_MEM_COHERENT;

   nvkmd_mem_init(&dev->base, &mem->base, &nvkmd_nvrm_mem_ops, flags,
                  mi.bytes, MIN2(mi.page_size, UINT32_MAX));

   /* The VA of the memory, bound over all of it. */
   struct nvkmd_nvrm_va *va;
   result = nvkmd_nvrm_va_create(dev, log_obj, 0, pte_kind, mi.bytes,
                                 mi.page_size, 0, &va);
   if (result != VK_SUCCESS)
      goto fail_init;

   result = nvkmd_nvrm_va_bind(va, log_obj, 0, &mem->base, 0, mi.bytes,
                               false);
   if (result != VK_SUCCESS)
      goto fail_va;

   mem->base.va = &va->base;
   *mem_out = &mem->base;

   return VK_SUCCESS;

   /* The unwind, in the reverse order of what was made. */
fail_va:
   nvkmd_va_free(&va->base);
fail_init:
   simple_mtx_destroy(&mem->base.map_mutex);
fail_object:
   nvrm_mem_free(mem->mem);
   FREE(mem);
   return result;
}
