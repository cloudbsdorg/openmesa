/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * os_available_memory.c: the figure "available memory" of FreeBSD.
 *
 * The Linux branch of os_get_available_system_memory takes MemAvailable: the
 * memory a program can get without pushing the system into swap, which is
 * the free memory and what the system gives back on demand.  FreeBSD has no
 * one figure for it, so it is put together from the counters that exist:
 *
 *   free pages                         taken as they are
 *   inactive pages                     the pages the system reclaims first
 *   the ZFS ARC above vfs.zfs.arc.min  the cache gives it back under pressure
 *                                      (zero when ZFS is not loaded)
 *
 * The pages of the laundry queue are dirty by definition, they are written out
 * before they can be used again, and are not counted.  The sum is never above
 * hw.usermem (the physical memory less the wired memory, which the system
 * itself reports) and never above RLIMIT_VMEM (RLIMIT_AS), the one limit the
 * kernel checks for the memory a process maps (sys/vm/vm_mmap.c).  RLIMIT_DATA
 * is not read: it bounds brk() only.
 *
 * The counters are read one by one with sysctlbyname, a lookup each, and
 * nothing is walked: the call is made by VK_EXT_memory_budget at every query.
 * The reading goes through a getter so that a test can give the values.
 */

#include "os_misc.h"

#include "macros.h"
#include "detect_os.h"

#include <inttypes.h>
#include <stdint.h>
#include <string.h>

#if DETECT_OS_FREEBSD
#include <sys/types.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#endif

/* The names of the values the figure is made of. */
#define OS_MEM_USERMEM "hw.usermem"
#define OS_MEM_PAGE_SIZE "hw.pagesize"
#define OS_MEM_FREE_PAGES "vm.stats.vm.v_free_count"
#define OS_MEM_INACTIVE_PAGES "vm.stats.vm.v_inactive_count"
#define OS_MEM_ARC_SIZE "kstat.zfs.misc.arcstats.size"
#define OS_MEM_ARC_MIN "vfs.zfs.arc.min"
#define OS_MEM_ARC_MIN_OLD "vfs.zfs.arc_min"
/* Not a sysctl: the getter answers it from getrlimit(RLIMIT_VMEM); it is OS_MEM_NO_LIMIT when infinite. */
#define OS_MEM_VMEM_LIMIT "rlimit.vmem"

/* a + b without wrapping */
static uint64_t
saturating_add(uint64_t a, uint64_t b)
{
   return a > UINT64_MAX - b ? UINT64_MAX : a + b;
}

bool
os_available_memory_from(os_memory_getter get, void *data, uint64_t *size)
{
   uint64_t usermem, page, free_pages, inactive_pages, arc_size = 0, arc_min = 0, vmem;
   uint64_t available, pages;

   if (get(OS_MEM_USERMEM, &usermem, data) != 0 || get(OS_MEM_PAGE_SIZE, &page, data) != 0 ||
       get(OS_MEM_FREE_PAGES, &free_pages, data) != 0 ||
       get(OS_MEM_INACTIVE_PAGES, &inactive_pages, data) != 0)
      return false;

   /* ZFS is optional: no ARC counter is an ARC of nothing. */
   if (get(OS_MEM_ARC_SIZE, &arc_size, data) != 0)
      arc_size = 0;
   if (get(OS_MEM_ARC_MIN, &arc_min, data) != 0 && get(OS_MEM_ARC_MIN_OLD, &arc_min, data) != 0)
      arc_min = 0;
   if (get(OS_MEM_VMEM_LIMIT, &vmem, data) != 0)
      vmem = OS_MEM_NO_LIMIT;

   if (page == 0)
      return false;
   pages = saturating_add(free_pages, inactive_pages);
   available = pages > UINT64_MAX / page ? UINT64_MAX : pages * page;
   available = saturating_add(available, arc_size > arc_min ? arc_size - arc_min : 0);
   *size = MIN3(available, usermem, vmem);
   return true;
}

#if DETECT_OS_FREEBSD
/* One value of the system: a sysctl of 4 or 8 bytes, or the limit of the address space. */
static int
os_freebsd_getter(const char *name, uint64_t *value, void *data)
{
   (void)data;

   if (!strcmp(name, OS_MEM_VMEM_LIMIT)) {
      struct rlimit rl;

      if (getrlimit(RLIMIT_VMEM, &rl) != 0)
         return -1;
      *value = rl.rlim_cur == RLIM_INFINITY ? OS_MEM_NO_LIMIT : (uint64_t)rl.rlim_cur;
      return 0;
   } else {
      union {
         uint32_t u32;
         uint64_t u64;
      } v = { 0 };
      size_t len = sizeof(v);

      if (sysctlbyname(name, &v, &len, NULL, 0) != 0)
         return -1;
      if (len == sizeof(v.u32))
         *value = v.u32;
      else if (len == sizeof(v.u64))
         *value = v.u64;
      else
         return -1;
      return 0;
   }
}

bool
os_freebsd_available_memory(uint64_t *size)
{
   return os_available_memory_from(os_freebsd_getter, NULL, size);
}
#endif
