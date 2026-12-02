/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend, physical device.
 */
#include "nvkmd_nvrm_priv.h"

#include "util/cache_ops.h"
#include "util/log.h"
#include "util/os_misc.h"
#include "util/u_atomic.h"
#include "util/u_memory.h"

#include "vk_log.h"
#include "vk_sync_timeline.h"

#include "cla040.h"
#include "cla140.h"
#include "cl902d.h"

#include <stdio.h>
#include <string.h>

struct nvkmd_nvrm_enum {
   uint32_t refcnt;
   nvrm_ctx *ctx;
};

/* Chipset ids NVK knows by number: architecture plus implementation, the way
 * the RM reports them (GB206 = 0x1b0 + 0x6).
 */
#define NVKMD_NVRM_CHIPSET_GB10 0x1bb

static struct nvkmd_nvrm_enum *
nvkmd_nvrm_enum_ref(struct nvkmd_nvrm_enum *nvenum)
{
   p_atomic_inc(&nvenum->refcnt);
   return nvenum;
}

void
nvkmd_nvrm_enum_unref(struct nvkmd_nvrm_enum *nvenum)
{
   if (nvenum == NULL)
      return;

   if (p_atomic_dec_zero(&nvenum->refcnt)) {
      nvrm_close(nvenum->ctx);
      FREE(nvenum);
   }
}

VkResult
nvkmd_nvrm_enum_open(struct vk_object_base *log_obj,
                     enum nvk_debug debug_flags,
                     struct nvkmd_nvrm_enum **enum_out)
{
   char err[256] = "";
   nvrm_ctx *ctx = NULL;

   /* Least privilege: reading device information needs no allocation or
    * mapping rights.  The device open in libnvrm S2 asks for its own.
    */
   const int ret = nvrm_enumerate(&ctx, NULL, err, sizeof(err));
   if (ret != NVRM_OK) {
      /* No nvidia driver loaded is the common case on a machine without the
       * GPU; it is not an error for the loader, so the GPU list is empty.
       */
      mesa_logd("nvk-nvrm: libnvrm enumeration failed (%s): %s",
                nvrm_error_id(ret), err[0] ? err : nvrm_strerror(ret));
      return VK_ERROR_INCOMPATIBLE_DRIVER;
   }

   struct nvkmd_nvrm_enum *nvenum = CALLOC_STRUCT(nvkmd_nvrm_enum);
   if (nvenum == NULL) {
      nvrm_close(ctx);
      return nvrm_errorf(log_obj, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   nvenum->refcnt = 1;
   nvenum->ctx = ctx;
   *enum_out = nvenum;

   return VK_SUCCESS;
}

uint32_t
nvkmd_nvrm_enum_count(const struct nvkmd_nvrm_enum *nvenum)
{
   return nvrm_device_count(nvenum->ctx);
}

static bool
nvkmd_nvrm_has_class(const nvrm_device_info *info, uint64_t cls)
{
   if (!NVRM_HAVE(info->classes))
      return false;

   for (uint32_t i = 0; i < info->classes.count; i++) {
      if (info->classes.value[i] == cls)
         return true;
   }
   return false;
}

static VkResult
nvkmd_nvrm_skip(uint32_t index, const char *why)
{
   mesa_logw("nvk-nvrm: GPU %u skipped: %s", index, why);
   return VK_ERROR_INCOMPATIBLE_DRIVER;
}

/* The values NVK needs must all be present, else the GPU is skipped. */
static VkResult
nvkmd_nvrm_check_required(uint32_t index, const nvrm_device_info *info)
{
   if (!NVRM_HAVE(info->architecture) || !NVRM_HAVE(info->implementation))
      return nvkmd_nvrm_skip(index, "no architecture or implementation");
   if (!NVRM_HAVE(info->sm_version_major) ||
       !NVRM_HAVE(info->sm_version_minor))
      return nvkmd_nvrm_skip(index, "no SM version");
   if (!NVRM_HAVE(info->gpc_count) || !NVRM_HAVE(info->tpc_count) ||
       !NVRM_HAVE(info->sm_count))
      return nvkmd_nvrm_skip(index, "no GPC, TPC or SM count");
   if (!NVRM_HAVE(info->cls_gpfifo) || !NVRM_HAVE(info->cls_compute) ||
       !NVRM_HAVE(info->cls_eng3d))
      return nvkmd_nvrm_skip(index, "no GPFIFO, compute or 3D class");
   if (!NVRM_HAVE(info->pci_device))
      return nvkmd_nvrm_skip(index, "no PCI device id");
   return VK_SUCCESS;
}

/* Chipset, device type, VRAM and PCI address. */
static VkResult
nvkmd_nvrm_fill_type_pci_vram(uint32_t index, const nvrm_device_info *info,
                              struct nv_device_info *out)
{
   out->chipset = info->architecture.value | info->implementation.value;
   out->device_id = info->pci_device.value;

   /* SoC only on a positive signal: the GB10 id or the RM SoC flag
    * (DESIGN.md note 6.1).
    */
   const nvrm_u64 *soc = &info->caps[4];
   const bool is_soc = out->chipset == NVKMD_NVRM_CHIPSET_GB10 ||
                       (NVRM_HAVE(*soc) && soc->value != 0);
   out->type = is_soc ? NV_DEVICE_TYPE_SOC : NV_DEVICE_TYPE_DIS;

   out->vram_size_B = NVRM_HAVE(info->vram_size) ? info->vram_size.value : 0;
   if (!is_soc && out->vram_size_B == 0)
      return nvkmd_nvrm_skip(index, "a discrete GPU that reports no VRAM");

   if (!is_soc) {
      if (!NVRM_HAVE(info->pci_domain) || !NVRM_HAVE(info->pci_bus) ||
          !NVRM_HAVE(info->pci_slot) || !NVRM_HAVE(info->pci_function))
         return nvkmd_nvrm_skip(index, "no PCI address");
      out->pci.domain = info->pci_domain.value;
      out->pci.bus = info->pci_bus.value;
      out->pci.dev = info->pci_slot.value;
      out->pci.func = info->pci_function.value;
      out->pci.revision_id =
         NVRM_HAVE(info->pci_revision) ? info->pci_revision.value : 0;
   }
   return VK_SUCCESS;
}

/* Name strings, SM, TPC and the per-SM limits, all from libnvrm. */
static VkResult
nvkmd_nvrm_fill_names_sm(uint32_t index, const nvrm_device_info *info,
                         struct nv_device_info *out)
{
   /* NVK appends " (NVK <chipset_name>)" to the device name. */
   if (NVRM_HAVE(info->chipset_name)) {
      snprintf(out->chipset_name, sizeof(out->chipset_name), "%s",
               info->chipset_name.value);
   } else {
      snprintf(out->chipset_name, sizeof(out->chipset_name), "NV%03X",
               out->chipset);
   }
   if (NVRM_HAVE(info->device_name)) {
      snprintf(out->device_name, sizeof(out->device_name), "%s",
               info->device_name.value);
   } else {
      snprintf(out->device_name, sizeof(out->device_name), "NVIDIA GPU");
   }

   /* NVK's "sm" is the compute capability (GB206 is 120), which is not the
    * RM's own sm_version numbering: libnvrm reports both.
    */
   if (!NVRM_HAVE(info->compute_capability_major) ||
       !NVRM_HAVE(info->compute_capability_minor)) {
      return nvkmd_nvrm_skip(index, "libnvrm gives no compute capability");
   }
   out->sm = info->compute_capability_major.value * 10 +
             info->compute_capability_minor.value;

   if (!NVRM_HAVE(info->mp_per_tpc) || !NVRM_HAVE(info->max_warps_per_mp) ||
       !NVRM_HAVE(info->max_blocks_per_mp) ||
       !NVRM_HAVE(info->max_smem_per_wg) ||
       !NVRM_HAVE(info->sm_smem_sizes)) {
      return nvkmd_nvrm_skip(index, "libnvrm gives no per-SM limits for this "
                                    "GPU (mp_per_tpc, max_warps_per_mp, "
                                    "max_blocks_per_mp, max_smem_per_wg or "
                                    "sm_smem_sizes)");
   }

   out->gpc_count = info->gpc_count.value;
   out->tpc_count = info->tpc_count.value;
   out->mp_per_tpc = info->mp_per_tpc.value;
   out->max_warps_per_mp = info->max_warps_per_mp.value;
   out->max_blocks_per_mp = info->max_blocks_per_mp.value;

   /* libnvrm reports bytes; NVK wants KiB. */
   out->max_smem_per_wg_kB = info->max_smem_per_wg.value / 1024;

   const uint32_t n = info->sm_smem_sizes.count;
   if (n > ARRAY_SIZE(out->sm_smem_sizes_kB)) {
      return nvkmd_nvrm_skip(index, "libnvrm lists more shared memory sizes "
                                    "than NVK can hold");
   }
   out->sm_smem_size_count = n;
   for (uint32_t i = 0; i < n; i++)
      out->sm_smem_sizes_kB[i] = info->sm_smem_sizes.value[i] / 1024;

   return VK_SUCCESS;
}

/* Classes, queues, video, atom size and the BAR. */
static void
nvkmd_nvrm_fill_classes_bar(const nvrm_device_info *info,
                            struct nv_device_info *out)
{
   out->cls_gpfifo = info->cls_gpfifo.value;
   out->cls_compute = info->cls_compute.value;
   out->cls_eng3d = info->cls_eng3d.value;
   out->cls_copy = NVRM_HAVE(info->cls_copy) ? info->cls_copy.value : 0;

   /* The 2D, memory-to-memory and video classes are the family's, checked
    * against the class list the GPU reports; a class the GPU does not list
    * is 0.
    */
   out->cls_eng2d = NVRM_HAVE(info->cls_eng2d) ? info->cls_eng2d.value : 0;
   if (NVRM_HAVE(info->cls_m2mf)) {
      out->cls_m2mf = info->cls_m2mf.value;
   } else if (nvkmd_nvrm_has_class(info, KEPLER_INLINE_TO_MEMORY_B)) {
      out->cls_m2mf = KEPLER_INLINE_TO_MEMORY_B;
   } else if (nvkmd_nvrm_has_class(info, KEPLER_INLINE_TO_MEMORY_A)) {
      out->cls_m2mf = KEPLER_INLINE_TO_MEMORY_A;
   } else {
      /* NVK compares this class only with Fermi's (nvk_queue.c, the M2MF
       * state) and no queue it makes has the M2MF engine.  0 would read as
       * "older than Fermi" and push to an engine the queue does not have,
       * so name the newest class NVK knows.  libnvrm's family table has no
       * memory-to-memory class for this GPU (a hardware question: does the
       * RM list KEPLER_INLINE_TO_MEMORY_B on it?).
       */
      out->cls_m2mf = KEPLER_INLINE_TO_MEMORY_B;
   }
   out->cls_vdec = NVRM_HAVE(info->cls_vdec) ? info->cls_vdec.value : 0;

   out->has_transfer_queue = out->cls_copy != 0;
   out->has_video = false;

   out->nc_atom_size_B = NVRM_HAVE(info->nc_flush_granularity) ?
                         info->nc_flush_granularity.value :
                         util_cache_granularity();

   /* Fail closed on the host-visible VRAM heap: report the BAR only with a
    * positive signal that CPU maps of it allow any access.  Capability 6
    * (os_device_wc_active) is the OS layer's sysctl
    * hw.nvidia.altra_device_wc_active: 1 means write-combining falls back to
    * Device-nGnRE (aligned 1, 2, 4 and 8 byte accesses only: the Ampere
    * Altra), 0 means the BAR is mapped write-combined (Normal non-cacheable
    * on arm64).  So the BAR is usable only when the value is reported and is
    * 0.  Without that, VRAM is device-local and not host-visible
    * (DESIGN.md 6.2).  The sysctl exists on arm64 only (the module registers
    * it under __aarch64__), so on amd64 the value is not reported and the BAR
    * is hidden: a lost ReBAR path, not a defect (cloudbsd/README.md).
    *
    * CloudBSD fork: an earlier version tested for a nonzero value, which
    * reported the BAR on exactly the hosts where it is a device mapping.
    */
   const nvrm_u64 *wc = &info->caps[6];
   if (out->type != NV_DEVICE_TYPE_SOC && NVRM_HAVE(*wc) && wc->value == 0 &&
       NVRM_HAVE(info->bar1_size))
      out->bar_size_B = info->bar1_size.value;
}

/* Fills dev_info from libnvrm.  Returns VK_ERROR_INCOMPATIBLE_DRIVER, with a
 * logged reason, when a value NVK needs is not available.
 */
static VkResult
nvkmd_nvrm_fill_dev_info(uint32_t index, const nvrm_device_info *info,
                         struct nv_device_info *out)
{
   VkResult result = nvkmd_nvrm_check_required(index, info);
   if (result != VK_SUCCESS)
      return result;

   memset(out, 0, sizeof(*out));

   result = nvkmd_nvrm_fill_type_pci_vram(index, info, out);
   if (result != VK_SUCCESS)
      return result;

   result = nvkmd_nvrm_fill_names_sm(index, info, out);
   if (result != VK_SUCCESS)
      return result;

   nvkmd_nvrm_fill_classes_bar(info, out);

   /* NVK's zcull code divides by values libnvrm does not report yet: the
    * pixel squares per aliquot, the subregion count and the subregion
    * alignments (an interface request to libnvrm).  Without
    * them zcull stays off, as NVK allows.
    */
   out->has_zcull_info = false;

   return VK_SUCCESS;
}

static void
nvkmd_nvrm_pdev_destroy(struct nvkmd_pdev *_pdev)
{
   struct nvkmd_nvrm_pdev *pdev = nvkmd_nvrm_pdev(_pdev);

   nvkmd_nvrm_enum_unref(pdev->nvenum);
   FREE(pdev);
}

static uint64_t
nvkmd_nvrm_pdev_get_vram_used(struct nvkmd_pdev *_pdev)
{
   struct nvkmd_nvrm_pdev *pdev = nvkmd_nvrm_pdev(_pdev);

   /* Ask the RM again: the value changes with every allocation. */
   if (nvrm_device_refresh(pdev->dev) != NVRM_OK)
      return 0;

   const nvrm_device_info *info = nvrm_device_info_get(pdev->dev);
   if (info == NULL || !NVRM_HAVE(info->vram_used))
      return 0;

   return info->vram_used.value;
}

const struct nvkmd_pdev_ops nvkmd_nvrm_pdev_ops = {
   .destroy = nvkmd_nvrm_pdev_destroy,
   .get_vram_used = nvkmd_nvrm_pdev_get_vram_used,
   .get_drm_primary_fd = NULL,
   .create_dev = nvkmd_nvrm_pdev_create_dev,
};

VkResult
nvkmd_nvrm_enum_create_pdev(struct nvkmd_nvrm_enum *nvenum,
                            uint32_t index,
                            struct vk_object_base *log_obj,
                            enum nvk_debug debug_flags,
                            struct nvkmd_pdev **pdev_out)
{
   nvrm_device *dev = nvrm_device_get(nvenum->ctx, index);
   if (dev == NULL)
      return nvkmd_nvrm_skip(index, "libnvrm has no device at this index");

   const nvrm_device_info *info = nvrm_device_info_get(dev);
   if (info == NULL)
      return nvkmd_nvrm_skip(index, "libnvrm has no device information");

   struct nvkmd_nvrm_pdev *pdev = CALLOC_STRUCT(nvkmd_nvrm_pdev);
   if (pdev == NULL)
      return nvrm_errorf(log_obj, VK_ERROR_OUT_OF_HOST_MEMORY);

   VkResult result = nvkmd_nvrm_fill_dev_info(index, info,
                                              &pdev->base.dev_info);
   if (result != VK_SUCCESS) {
      FREE(pdev);
      return result;
   }

   pdev->base.ops = &nvkmd_nvrm_pdev_ops;
   pdev->base.debug_flags = debug_flags;

   /* No dma-buf (the RM shares memory through its own export descriptors),
    * no tiled allocation (libnvrm names three page kinds, not the hardware's
    * kind numbers), no compression yet.
    */
   pdev->base.kmd_info = (struct nvkmd_info) {
      .has_dma_buf = false,
      .has_get_vram_used = NVRM_HAVE(info->vram_used),
      .has_alloc_tiled = false,
      /* NVK maps over an address range the application reserved
       * (VK_EXT_map_memory_placed), and libnvrm's fixed map refuses an
       * occupied range (MAP_EXCL), so it cannot serve that.  The backend
       * implements fixed map and overmap and the unit tests cover them; they
       * stay off until libnvrm can replace a mapping the caller owns
       * (an interface request to libnvrm).
       */
      .has_map_fixed = false,
      .has_overmap = false,
      .has_compression = false,
   };

   /* The largest page the library picks for video memory (64 KiB), so a VA
    * range is aligned for any memory bound in it.
    */
   pdev->base.bind_align_B = 64 * 1024;

   /* No DRM device: VK_EXT_physical_device_drm is not reported. */
   pdev->base.drm.render_dev = 0;
   pdev->base.drm.primary_dev = 0;

   pdev->sync_timeline_type = vk_sync_timeline_get_type(&nvkmd_nvrm_sync_type);
   /* NVK takes the first type as its timeline type (nvk_mem_stream_init). */
   pdev->sync_types[0] = &pdev->sync_timeline_type.sync;
   pdev->sync_types[1] = &nvkmd_nvrm_sync_type;
   pdev->sync_types[2] = NULL;
   pdev->base.sync_types = pdev->sync_types;

   pdev->nvenum = nvkmd_nvrm_enum_ref(nvenum);
   pdev->dev = dev;

   *pdev_out = &pdev->base;

   return VK_SUCCESS;
}
