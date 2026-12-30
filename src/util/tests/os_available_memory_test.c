/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * os_get_available_system_memory on FreeBSD.
 *
 * RLIMIT_DATA bounds the heap that brk() grows and nothing else: malloc of a
 * large block and every mapping come from mmap(), which the kernel checks
 * against RLIMIT_VMEM (RLIMIT_AS) only (sys/vm/vm_mmap.c, sys/vm/vm_unix.c).
 * A figure of "available memory" that follows RLIMIT_DATA is therefore wrong:
 * a program with the usual small data limit was offered a few hundred MiB on
 * a machine with over a hundred GiB.  This test runs the call in a child with
 * a small RLIMIT_DATA and requires the figure not to follow it.
 *
 * The figure is free + inactive pages + the ZFS ARC above vfs.zfs.arc.min,
 * never above hw.usermem or RLIMIT_VMEM (os_available_memory.c).  A table of
 * values, given through the getter of the seam, checks the sum: the three
 * measured samples (usermem, free and ARC as measured; the inactive pages
 * and arc.min are assumptions of the test, as the measurement gave none),
 * the case without ZFS, the old name of arc.min, the two caps, a missing
 * counter and a sum that would wrap.  One run on the live system checks the
 * bounds only.
 */

#include "util/detect_os.h"
#include "util/os_misc.h"

#include <stdint.h>
#include <stdio.h>

#include <string.h>

/* The values of the table are in MiB; a page is 4 KiB in the table. */
#define MIB ((uint64_t)1 << 20)
#define TABLE_PAGE 4096
#define ABSENT UINT64_MAX
#define GIB_MIB 1024

struct row {
   const char *name;
   uint64_t usermem, free_mib, inactive_mib, arc_size, arc_min, arc_min_old, vmem; /* MiB, ABSENT: no such value */
   bool works;
   uint64_t want_mib;
};

/* GiB with one decimal, in MiB, rounded: 12.2 GiB is 12493. */
#define G(x) ((uint64_t)((x) * GIB_MIB + 0.5))

static const struct row table[] = {
   /* usermem, free and ARC are the measurements of the 35B model on the test machine: before, loaded, answering. */
   { "sample before the model is loaded", G(79.5), G(12.2), G(13.5), G(31.8), G(1.0), ABSENT, ABSENT, true,
     G(12.2) + G(13.5) + (G(31.8) - G(1.0)) },
   { "sample with the model loaded", G(88.7), G(2.9), G(16.0), G(25.2), G(1.0), ABSENT, ABSENT, true,
     G(2.9) + G(16.0) + (G(25.2) - G(1.0)) },
   { "sample while it answers", G(89.5), G(3.0), G(16.5), G(24.5), G(1.0), ABSENT, ABSENT, true,
     G(3.0) + G(16.5) + (G(24.5) - G(1.0)) },
   { "no ZFS: free and inactive only", G(32), G(4), G(6), ABSENT, ABSENT, ABSENT, ABSENT, true, G(10) },
   { "the old name of arc.min", G(64), G(4), G(6), G(10), ABSENT, G(2), ABSENT, true, G(4) + G(6) + G(8) },
   { "ARC size without arc.min: all of it", G(64), G(4), G(6), G(10), ABSENT, ABSENT, ABSENT, true, G(20) },
   { "ARC at its minimum gives nothing", G(64), G(4), G(6), G(2), G(2), ABSENT, ABSENT, true, G(10) },
   { "ARC below its minimum gives nothing", G(64), G(4), G(6), G(1), G(2), ABSENT, ABSENT, true, G(10) },
   { "never above hw.usermem", G(8), G(4), G(6), G(20), G(1), ABSENT, ABSENT, true, G(8) },
   { "never above RLIMIT_VMEM", G(64), G(4), G(6), G(20), G(1), ABSENT, G(5), true, G(5) },
   { "a limit above the sum is not a cap", G(64), G(4), G(6), ABSENT, ABSENT, ABSENT, G(50), true, G(10) },
   { "no free count: no figure", G(64), ABSENT, G(6), G(20), G(1), ABSENT, ABSENT, false, 0 },
   { "no usermem: no figure", ABSENT, G(4), G(6), G(20), G(1), ABSENT, ABSENT, false, 0 },
   { "nothing free, nothing to give back", G(64), 0, 0, ABSENT, ABSENT, ABSENT, ABSENT, true, 0 },
};

struct getter_data {
   const struct row *row;
   uint64_t page;
};

static int
table_getter(const char *name, uint64_t *value, void *data)
{
   const struct getter_data *g = data;
   const struct row *r = g->row;
   uint64_t mib = ABSENT;

   if (!strcmp(name, "hw.pagesize")) {
      *value = g->page;
      return 0;
   }
   if (!strcmp(name, "hw.usermem"))
      mib = r->usermem;
   else if (!strcmp(name, "vm.stats.vm.v_free_count"))
      mib = r->free_mib;
   else if (!strcmp(name, "vm.stats.vm.v_inactive_count"))
      mib = r->inactive_mib;
   else if (!strcmp(name, "kstat.zfs.misc.arcstats.size"))
      mib = r->arc_size;
   else if (!strcmp(name, "vfs.zfs.arc.min"))
      mib = r->arc_min;
   else if (!strcmp(name, "vfs.zfs.arc_min"))
      mib = r->arc_min_old;
   else if (!strcmp(name, "rlimit.vmem"))
      mib = r->vmem;
   else
      return -1;
   if (mib == ABSENT)
      return -1;
   /* the counters of pages are pages, the others bytes */
   if (!strncmp(name, "vm.stats.vm.", 12))
      *value = mib * MIB / g->page;
   else
      *value = mib * MIB;
   return 0;
}

static int
run_table(void)
{
   int failed = 0;

   for (unsigned i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      struct getter_data g = { &table[i], TABLE_PAGE };
      uint64_t got = 0;
      bool ok = os_available_memory_from(table_getter, &g, &got);

      if (ok != table[i].works || (ok && got != table[i].want_mib * MIB)) {
         printf("not ok - %s: %s, got %llu MiB want %llu MiB\n", table[i].name,
                ok ? "a figure" : "no figure", (unsigned long long)(got / MIB),
                (unsigned long long)table[i].want_mib);
         failed++;
      } else {
         printf("ok - %s\n", table[i].name);
      }
   }

   /* a page size of 16 KiB (arm64) gives the same bytes for the same memory */
   {
      struct getter_data g = { &table[0], 16384 };
      uint64_t got = 0;

      if (!os_available_memory_from(table_getter, &g, &got) || got != table[0].want_mib * MIB) {
         printf("not ok - a page of 16 KiB changes the figure\n");
         failed++;
      } else {
         printf("ok - a page of 16 KiB gives the same figure\n");
      }
   }
   return failed;
}

/* The sum of the pages does not wrap: counts that overflow when multiplied by the page are a cap, not a small number. */
static int
huge_getter(const char *name, uint64_t *value, void *data)
{
   (void)data;
   if (!strcmp(name, "hw.pagesize"))
      *value = TABLE_PAGE;
   else if (!strcmp(name, "hw.usermem"))
      *value = UINT64_MAX;
   else if (!strcmp(name, "vm.stats.vm.v_free_count") || !strcmp(name, "vm.stats.vm.v_inactive_count"))
      *value = UINT64_MAX / 2;
   else
      return -1;
   return 0;
}

static int
run_overflow(void)
{
   uint64_t got = 0;

   if (!os_available_memory_from(huge_getter, NULL, &got) || got < ((uint64_t)1 << 62)) {
      printf("not ok - a sum that would wrap is a large figure, got %llu\n", (unsigned long long)got);
      return 1;
   }
   printf("ok - a sum that would wrap is a large figure\n");
   return 0;
}

#if DETECT_OS_FREEBSD
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <sys/sysctl.h>

#define SMALL_DATA_LIMIT ((rlim_t)64 << 20)
#define VMEM_LIMIT ((rlim_t)4 << 30)

/* The figure the call gives in a child with that limit set; false when it could not be read. */
static bool
figure_under_limit(int resource, rlim_t limit, uint64_t *figure)
{
   int fds[2];
   pid_t pid;
   int status;

   if (pipe(fds) != 0)
      return false;
   pid = fork();
   if (pid < 0)
      return false;
   if (pid == 0) {
      struct rlimit rl;
      uint64_t value = 0;

      close(fds[0]);
      getrlimit(resource, &rl);
      rl.rlim_cur = limit;
      if (setrlimit(resource, &rl) != 0 || !os_get_available_system_memory(&value))
         _exit(2);
      _exit(write(fds[1], &value, sizeof(value)) == sizeof(value) ? 0 : 3);
   }
   close(fds[1]);
   if (read(fds[0], figure, sizeof(*figure)) != sizeof(*figure)) {
      close(fds[0]);
      waitpid(pid, &status, 0);
      return false;
   }
   close(fds[0]);
   waitpid(pid, &status, 0);
   return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#endif

#if DETECT_OS_FREEBSD
/* The live system: the figure is a figure, below hw.usermem, and below RLIMIT_VMEM in a child that has one. */
static int
run_live(void)
{
   uint64_t figure = 0, usermem = 0, under_data = 0, under_vmem = 0;
   unsigned long um = 0;
   size_t len = sizeof(um);
   int failed = 0;

   if (sysctlbyname("hw.usermem", &um, &len, NULL, 0) != 0 || !os_get_available_system_memory(&figure)) {
      printf("not ok - the live figure could not be read\n");
      return 1;
   }
   usermem = um;
   if (figure == 0 || figure > usermem) {
      printf("not ok - the live figure %llu MiB is not in (0, hw.usermem = %llu MiB]\n",
             (unsigned long long)(figure >> 20), (unsigned long long)(usermem >> 20));
      failed++;
   } else {
      printf("ok - the live figure (%llu MiB) is in (0, hw.usermem]\n", (unsigned long long)(figure >> 20));
   }
   if (!figure_under_limit(RLIMIT_DATA, SMALL_DATA_LIMIT, &under_data) || under_data <= SMALL_DATA_LIMIT) {
      printf("not ok - the available memory follows RLIMIT_DATA: %llu MiB under a limit of %llu MiB\n",
             (unsigned long long)(under_data >> 20), (unsigned long long)(SMALL_DATA_LIMIT >> 20));
      failed++;
   } else {
      printf("ok - the available memory (%llu MiB) does not follow RLIMIT_DATA\n",
             (unsigned long long)(under_data >> 20));
   }
   if (!figure_under_limit(RLIMIT_VMEM, VMEM_LIMIT, &under_vmem) || under_vmem > VMEM_LIMIT) {
      printf("not ok - the available memory (%llu MiB) is above RLIMIT_VMEM (%llu MiB)\n",
             (unsigned long long)(under_vmem >> 20), (unsigned long long)(VMEM_LIMIT >> 20));
      failed++;
   } else {
      printf("ok - the available memory (%llu MiB) is within RLIMIT_VMEM\n",
             (unsigned long long)(under_vmem >> 20));
   }
   return failed;
}
#endif

int
main(void)
{
   int failed = run_table() + run_overflow();

#if DETECT_OS_FREEBSD
   failed += run_live();
#endif
   return failed != 0;
}
