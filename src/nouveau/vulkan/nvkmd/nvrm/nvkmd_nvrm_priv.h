/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend: the types the backend's files share.  Design:
 * nvidia-gb10-freebsd mesa/nvk-nvrm/DESIGN.md.
 */
#ifndef NVKMD_NVRM_PRIV_H
#define NVKMD_NVRM_PRIV_H 1

#include "nvkmd_nvrm.h"

#include "util/list.h"
#include "util/simple_mtx.h"

#include "vk_sync_timeline.h"

#include <nvrm/nvrm.h>
#include <nvrm/nvrm_chan.h>

#include <inttypes.h>

struct vk_device;

/* The longest a submit may wait for room in the GPFIFO ring, and the longest
 * the CPU waits for the GPU to finish a batch, before the device is called
 * lost.  libnvrm reports a stuck wait as NVRM_E_TIMEOUT with the semaphore,
 * the point and the ring offsets in the client message.
 */
#define NVKMD_NVRM_SUBMIT_TIMEOUT_NS  (30ull * 1000 * 1000 * 1000)

struct nvkmd_nvrm_pdev {
   struct nvkmd_pdev base;

   /* Keeps the nvrm_device behind this pdev alive. */
   struct nvkmd_nvrm_enum *nvenum;
   nvrm_device *dev;

   /* The binary sync every sync of the device is built on, and the timeline
    * sync made from it.  The syncs are CPU syncs: a signal is made after the
    * GPU finished the work (see nvkmd_nvrm_ctx.c).
    */
   struct vk_sync_timeline_type sync_timeline_type;
   const struct vk_sync_type *sync_types[3];
};

NVKMD_DECL_SUBCLASS(pdev, nvrm);

struct nvkmd_nvrm_dev {
   struct nvkmd_dev base;

   /* One RM client for the device: its own VA space and every object. */
   nvrm_client *cl;
   nvrm_device *rm_dev;
};

NVKMD_DECL_SUBCLASS(dev, nvrm);

struct nvkmd_nvrm_mem {
   struct nvkmd_mem base;

   nvrm_mem *mem;
   uint32_t handle;
   enum nvrm_cpu_attr cpu_attr;
};

NVKMD_DECL_SUBCLASS(mem, nvrm);

/* One bound range of a VA: [va_off_B, va_off_B + size_B) shows the memory
 * from mem_off_B on.  The bindings of a VA never overlap.
 */
struct nvkmd_nvrm_bind {
   struct list_head link;
   uint64_t va_off_B;
   uint64_t size_B;
   uint64_t mem_off_B;
   nvrm_mem *mem;
   /* A reference on the memory, so it outlives its binding, or NULL for the
    * VA the memory owns (the memory frees it).
    */
   struct nvkmd_mem *ref;
};

struct nvkmd_nvrm_va {
   struct nvkmd_va base;

   nvrm_client *cl;
   simple_mtx_t lock;
   struct list_head binds;
};

NVKMD_DECL_SUBCLASS(va, nvrm);

struct nvkmd_nvrm_ctx {
   struct nvkmd_ctx base;

   struct nvkmd_nvrm_dev *dev;
   struct vk_device *vk;
   enum nvkmd_engines engines;

   /* NULL for a bind context: RM maps are synchronous. */
   nvrm_chan *ch;

   /* Serialises exec and flush, and guards last_point. */
   simple_mtx_t lock;
   uint64_t last_point;
};

NVKMD_DECL_SUBCLASS(ctx, nvrm);

extern const struct vk_sync_type nvkmd_nvrm_sync_type;

VkResult nvkmd_nvrm_pdev_create_dev(struct nvkmd_pdev *pdev,
                                    struct vk_object_base *log_obj,
                                    struct nvkmd_dev **dev_out);

/* Log a failure and return its VkResult.  The runtime's vk_errorf() looks up
 * the device of its object for the codes that name a device, and a physical
 * device object (NVK passes one for some allocations) has none, so a
 * vk_errorf() of such a code on it asserts.  This logs through the runtime
 * where that is safe, and with mesa_loge() where it is not, or where there is
 * no object (the unit tests pass NULL).  "message" may be empty.
 */
VkResult nvkmd_nvrm_errorf(struct vk_object_base *log_obj, VkResult result,
                           const char *fmt, ...) PRINTFLIKE(3, 4);
#define nvrm_errorf(obj, result, ...) \
   nvkmd_nvrm_errorf((obj), (result), "" __VA_ARGS__)

/* Log an libnvrm failure and map it to a VkResult.  "fallback" is the result
 * for a failure that has no better one (a refused RM call, a bad argument).
 */
VkResult nvkmd_nvrm_error(struct vk_object_base *log_obj, nvrm_client *cl,
                          int rc, VkResult fallback, const char *what);

/* The VAs and memory of the device (nvkmd_nvrm_va.c, nvkmd_nvrm_mem.c). */
VkResult nvkmd_nvrm_va_create(struct nvkmd_nvrm_dev *dev,
                              struct vk_object_base *log_obj,
                              enum nvkmd_va_flags flags, uint8_t pte_kind,
                              uint64_t size_B, uint64_t align_B,
                              uint64_t fixed_addr,
                              struct nvkmd_nvrm_va **va_out);

VkResult nvkmd_nvrm_va_bind(struct nvkmd_nvrm_va *va,
                            struct vk_object_base *log_obj,
                            uint64_t va_offset_B, struct nvkmd_mem *mem,
                            uint64_t mem_offset_B, uint64_t range_B,
                            bool take_ref);

void nvkmd_nvrm_va_forget_mem(struct nvkmd_nvrm_va *va, nvrm_mem *mem);

VkResult nvkmd_nvrm_va_unbind(struct nvkmd_nvrm_va *va,
                              struct vk_object_base *log_obj,
                              uint64_t va_offset_B, uint64_t range_B);

/* What a memory allocation asks for.  pte_kind counts only when tiled is set
 * (alloc_tiled_mem).
 */
struct nvkmd_nvrm_mem_req {
   uint64_t size_B;
   uint64_t align_B;
   uint8_t pte_kind;
   bool tiled;
   enum nvkmd_mem_flags flags;
};

VkResult nvkmd_nvrm_mem_create(struct nvkmd_nvrm_dev *dev,
                               struct vk_object_base *log_obj,
                               const struct nvkmd_nvrm_mem_req *req,
                               struct nvkmd_mem **mem_out);

VkResult nvkmd_nvrm_ctx_create(struct nvkmd_nvrm_dev *dev,
                               struct vk_object_base *log_obj,
                               enum nvkmd_engines engines,
                               struct nvkmd_ctx **ctx_out);

#endif /* NVKMD_NVRM_PRIV_H */
