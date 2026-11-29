/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend, VA ranges.  A VA is one libnvrm reservation.  NVK
 * unbinds any sub-range, and libnvrm unmaps a whole mapping that overlaps the
 * range it is given, so the VA keeps its own list of bindings and splits a
 * binding that is only partly unbound.
 */
#include "nvkmd_nvrm_priv.h"

#include "util/log.h"
#include "util/u_math.h"
#include "util/u_memory.h"

#include "vk_log.h"

#define NVKMD_NVRM_VA_ALIGN_MIN 4096ull

static struct nvkmd_nvrm_bind *
bind_new(uint64_t va_off_B, uint64_t size_B, nvrm_mem *mem,
         uint64_t mem_off_B, struct nvkmd_mem *ref)
{
   struct nvkmd_nvrm_bind *b = CALLOC_STRUCT(nvkmd_nvrm_bind);
   if (b == NULL)
      return NULL;

   b->va_off_B = va_off_B;
   b->size_B = size_B;
   b->mem_off_B = mem_off_B;
   b->mem = mem;
   b->ref = ref;
   return b;
}

static void
bind_free(struct nvkmd_nvrm_bind *b)
{
   if (b->ref != NULL)
      nvkmd_mem_unref(b->ref);
   FREE(b);
}

static int
gpu_map(struct nvkmd_nvrm_va *va, nvrm_mem *mem, uint64_t va_off_B,
        uint64_t mem_off_B, uint64_t size_B)
{
   const nvrm_gpu_map_params gp = {
      .size = sizeof(gp),
      .va = va->base.addr + va_off_B,
      .offset = mem_off_B,
      .length = size_B,
   };
   return nvrm_mem_map_gpu(mem, &gp);
}

/* Map [lo, hi) of the binding b again and record it.  The mapping is undone
 * when the record cannot be made.  The caller holds the lock.
 */
static VkResult
keep_part(struct nvkmd_nvrm_va *va, struct vk_object_base *log_obj,
          const struct nvkmd_nvrm_bind *b, uint64_t lo, uint64_t hi)
{
   const uint64_t mem_off_B = b->mem_off_B + (lo - b->va_off_B);

   int rc = gpu_map(va, b->mem, lo, mem_off_B, hi - lo);
   if (rc != NVRM_OK) {
      return nvkmd_nvrm_error(log_obj, va->cl, rc,
                              VK_ERROR_OUT_OF_DEVICE_MEMORY,
                              "GPU map of the part that stays");
   }

   struct nvkmd_nvrm_bind *part =
      bind_new(lo, hi - lo, b->mem, mem_off_B,
               b->ref != NULL ? nvkmd_mem_ref(b->ref) : NULL);
   if (part == NULL) {
      (void)nvrm_mem_unmap_gpu(b->mem, va->base.addr + lo);
      return nvrm_errorf(log_obj, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   list_addtail(&part->link, &va->binds);
   return VK_SUCCESS;
}

/* Unbind [lo, hi) of the VA.  The caller holds the lock. */
static VkResult
unbind_locked(struct nvkmd_nvrm_va *va, struct vk_object_base *log_obj,
              uint64_t lo, uint64_t hi)
{
   struct nvkmd_nvrm_bind *b, *next;

   LIST_FOR_EACH_ENTRY_SAFE(b, next, &va->binds, link) {
      const uint64_t b_lo = b->va_off_B;
      const uint64_t b_hi = b->va_off_B + b->size_B;
      if (b_hi <= lo || b_lo >= hi)
         continue;

      int rc = nvrm_mem_unmap_gpu(b->mem, va->base.addr + b_lo);
      if (rc != NVRM_OK) {
         return nvkmd_nvrm_error(log_obj, va->cl, rc,
                                 VK_ERROR_OUT_OF_DEVICE_MEMORY,
                                 "GPU unmap");
      }

      /* The parts of the binding that stay, below and above the range.  Each
       * is recorded as soon as it is mapped, so that a failure of the second
       * does not leave a mapping that nothing owns.  A part that could not
       * be mapped again is gone: the call reports the first failure.
       */
      VkResult result = VK_SUCCESS;
      if (b_lo < lo) {
         VkResult r = keep_part(va, log_obj, b, b_lo, lo);
         if (r != VK_SUCCESS)
            result = r;
      }
      if (b_hi > hi) {
         VkResult r = keep_part(va, log_obj, b, hi, b_hi);
         if (r != VK_SUCCESS && result == VK_SUCCESS)
            result = r;
      }

      list_del(&b->link);
      bind_free(b);
      if (result != VK_SUCCESS)
         return result;
   }

   return VK_SUCCESS;
}

VkResult
nvkmd_nvrm_va_bind(struct nvkmd_nvrm_va *va, struct vk_object_base *log_obj,
                   uint64_t va_offset_B, struct nvkmd_mem *_mem,
                   uint64_t mem_offset_B, uint64_t range_B, bool take_ref)
{
   struct nvkmd_nvrm_mem *mem = nvkmd_nvrm_mem(_mem);

   if (range_B == 0 || va_offset_B > va->base.size_B ||
       range_B > va->base.size_B - va_offset_B) {
      return nvrm_errorf(log_obj, VK_ERROR_UNKNOWN,
                       "nvk-nvrm: the bind [0x%" PRIx64 ", +0x%" PRIx64 ") is "
                       "outside the VA of 0x%" PRIx64 " bytes", va_offset_B,
                       range_B, va->base.size_B);
   }
   if (mem_offset_B > _mem->size_B || range_B > _mem->size_B - mem_offset_B) {
      return nvrm_errorf(log_obj, VK_ERROR_UNKNOWN,
                       "nvk-nvrm: the bind reads [0x%" PRIx64 ", +0x%" PRIx64
                       ") of a memory object of 0x%" PRIx64 " bytes",
                       mem_offset_B, range_B, _mem->size_B);
   }

   struct nvkmd_nvrm_bind *b = bind_new(va_offset_B, range_B, mem->mem,
                                        mem_offset_B,
                                        take_ref ? nvkmd_mem_ref(_mem) : NULL);
   if (b == NULL) {
      if (take_ref)
         nvkmd_mem_unref(_mem);
      return nvrm_errorf(log_obj, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   simple_mtx_lock(&va->lock);

   /* Binding over a bound range replaces it: the RM refuses a map over a
    * mapped range, so the old binding is unmapped first.  If the new map
    * then fails, the range is left unbound (the old binding is not put
    * back) and the call fails.  NVK unbinds a range before it binds it
    * again, so this is the rare case.
    */
   VkResult result = unbind_locked(va, log_obj, va_offset_B,
                                   va_offset_B + range_B);
   if (result == VK_SUCCESS) {
      int rc = gpu_map(va, mem->mem, va_offset_B, mem_offset_B, range_B);
      if (rc != NVRM_OK) {
         result = nvkmd_nvrm_error(log_obj, va->cl, rc,
                                   VK_ERROR_OUT_OF_DEVICE_MEMORY, "GPU map");
      }
   }
   if (result == VK_SUCCESS)
      list_addtail(&b->link, &va->binds);

   simple_mtx_unlock(&va->lock);

   if (result != VK_SUCCESS)
      bind_free(b);

   return result;
}

/* Drop the records of the bindings of one memory object without any RM call:
 * the object has been freed, which unmapped it everywhere.
 */
void
nvkmd_nvrm_va_forget_mem(struct nvkmd_nvrm_va *va, nvrm_mem *mem)
{
   struct nvkmd_nvrm_bind *b, *next;

   simple_mtx_lock(&va->lock);
   LIST_FOR_EACH_ENTRY_SAFE(b, next, &va->binds, link) {
      if (b->mem != mem)
         continue;
      list_del(&b->link);
      bind_free(b);
   }
   simple_mtx_unlock(&va->lock);
}

VkResult
nvkmd_nvrm_va_unbind(struct nvkmd_nvrm_va *va, struct vk_object_base *log_obj,
                     uint64_t va_offset_B, uint64_t range_B)
{
   if (va_offset_B > va->base.size_B ||
       range_B > va->base.size_B - va_offset_B) {
      return nvrm_errorf(log_obj, VK_ERROR_UNKNOWN,
                       "nvk-nvrm: the unbind [0x%" PRIx64 ", +0x%" PRIx64 ") "
                       "is outside the VA of 0x%" PRIx64 " bytes",
                       va_offset_B, range_B, va->base.size_B);
   }

   /* Nothing to unbind: a range of 0 bytes inside a binding must not split
    * it.
    */
   if (range_B == 0)
      return VK_SUCCESS;

   simple_mtx_lock(&va->lock);
   VkResult result = unbind_locked(va, log_obj, va_offset_B,
                                   va_offset_B + range_B);
   simple_mtx_unlock(&va->lock);

   return result;
}

static void
nvkmd_nvrm_va_free(struct nvkmd_va *_va)
{
   struct nvkmd_nvrm_va *va = nvkmd_nvrm_va(_va);
   struct nvkmd_nvrm_bind *b, *next;

   /* The memory objects the bindings hold go back; the RM mappings of a
    * memory object that is freed here go away with it.  The reservation is
    * released after the mappings in it.
    */
   LIST_FOR_EACH_ENTRY_SAFE(b, next, &va->binds, link) {
      (void)nvrm_mem_unmap_gpu(b->mem, va->base.addr + b->va_off_B);
      list_del(&b->link);
      bind_free(b);
   }

   int rc = nvrm_va_release(va->cl, va->base.addr);
   if (rc != NVRM_OK) {
      mesa_loge("nvk-nvrm: releasing the VA 0x%" PRIx64 " failed: %s (%s): %s",
                va->base.addr, nvrm_strerror(rc), nvrm_error_id(rc),
                nvrm_client_errmsg(va->cl));
   }

   simple_mtx_destroy(&va->lock);
   FREE(va);
}

static VkResult
nvkmd_nvrm_va_bind_mem(struct nvkmd_va *_va, struct vk_object_base *log_obj,
                       uint64_t va_offset_B, struct nvkmd_mem *mem,
                       uint64_t mem_offset_B, uint64_t range_B)
{
   return nvkmd_nvrm_va_bind(nvkmd_nvrm_va(_va), log_obj, va_offset_B, mem,
                             mem_offset_B, range_B, true);
}

static VkResult
nvkmd_nvrm_va_unbind_op(struct nvkmd_va *_va, struct vk_object_base *log_obj,
                        uint64_t va_offset_B, uint64_t range_B)
{
   return nvkmd_nvrm_va_unbind(nvkmd_nvrm_va(_va), log_obj, va_offset_B,
                               range_B);
}

const struct nvkmd_va_ops nvkmd_nvrm_va_ops = {
   .free = nvkmd_nvrm_va_free,
   .bind_mem = nvkmd_nvrm_va_bind_mem,
   .unbind = nvkmd_nvrm_va_unbind_op,
};

VkResult
nvkmd_nvrm_va_create(struct nvkmd_nvrm_dev *dev,
                     struct vk_object_base *log_obj,
                     enum nvkmd_va_flags flags, uint8_t pte_kind,
                     uint64_t size_B, uint64_t align_B, uint64_t fixed_addr,
                     struct nvkmd_nvrm_va **va_out)
{
   if (size_B == 0) {
      return nvrm_errorf(log_obj, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                       "nvk-nvrm: a VA range of 0 bytes");
   }
   if (align_B != 0 && !util_is_power_of_two_nonzero64(align_B)) {
      return nvrm_errorf(log_obj, VK_ERROR_UNKNOWN,
                       "nvk-nvrm: the VA alignment %" PRIu64 " is not a "
                       "power of two", align_B);
   }
   if ((flags & NVKMD_VA_ALLOC_FIXED) && fixed_addr == 0) {
      return nvrm_errorf(log_obj, VK_ERROR_UNKNOWN,
                       "nvk-nvrm: NVKMD_VA_ALLOC_FIXED with no address");
   }

   struct nvkmd_nvrm_va *va = CALLOC_STRUCT(nvkmd_nvrm_va);
   if (va == NULL)
      return nvrm_errorf(log_obj, VK_ERROR_OUT_OF_HOST_MEMORY);

   /* NVKMD_VA_REPLAY has no pool of its own here: a replayed address is
    * asked for with ALLOC_FIXED, and the RM client's VA space is the
    * client's own, so nothing else uses the address.
    */
   const nvrm_va_params vp = {
      .size = sizeof(vp),
      .flags = (flags & NVKMD_VA_SPARSE) ? NVRM_VA_SPARSE : 0,
      .bytes = size_B,
      .alignment = MAX2(align_B, NVKMD_NVRM_VA_ALIGN_MIN),
      .fixed = (flags & NVKMD_VA_ALLOC_FIXED) ? fixed_addr : 0,
   };
   uint64_t addr = 0;
   int rc = nvrm_va_reserve(dev->cl, &vp, &addr);
   if (rc != NVRM_OK) {
      VkResult result = nvkmd_nvrm_error(log_obj, dev->cl, rc,
                                         VK_ERROR_OUT_OF_DEVICE_MEMORY,
                                         "VA reservation");
      FREE(va);
      return result;
   }

   va->base.ops = &nvkmd_nvrm_va_ops;
   va->base.dev = &dev->base;
   va->base.flags = flags;
   va->base.pte_kind = pte_kind;
   va->base.addr = addr;
   va->base.size_B = size_B;
   va->cl = dev->cl;
   simple_mtx_init(&va->lock, mtx_plain);
   list_inithead(&va->binds);

   *va_out = va;
   return VK_SUCCESS;
}
