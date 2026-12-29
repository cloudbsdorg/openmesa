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
 */

#include "util/detect_os.h"
#include "util/macros.h"
#include "util/os_misc.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#if DETECT_OS_FREEBSD
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#define SMALL_DATA_LIMIT ((rlim_t)64 << 20)
/* A mapping larger than the data limit: the control of the premise. */
#define CONTROL_MAPPING ((size_t)128 << 20)

/* What the child says by its exit status; Meson reads 77 as a skip. */
enum child_status {
   CHILD_OK = 0,
   CHILD_NO_QUERY = 2,
   CHILD_NO_WRITE = 3,
   CHILD_MMAP_BOUND = 4,
   CHILD_NO_LIMIT = 5,
   CHILD_SKIP = 77,
};

/* The child: lower the data limit, check that a mapping beyond it still
 * succeeds (the premise: RLIMIT_DATA does not bound mappings), ask for the
 * figure and hand it to the parent. */
static void
child(int fd)
{
   struct rlimit rl;
   uint64_t value = 0;
   void *map;

   if (getrlimit(RLIMIT_DATA, &rl) != 0)
      _exit(CHILD_NO_LIMIT);
   rl.rlim_cur = MIN2(SMALL_DATA_LIMIT, rl.rlim_max);
   if (rl.rlim_cur >= SMALL_DATA_LIMIT && setrlimit(RLIMIT_DATA, &rl) != 0)
      _exit(CHILD_NO_LIMIT);
   if (rl.rlim_cur < SMALL_DATA_LIMIT)
      _exit(CHILD_SKIP); /* the hard limit is lower than the one the test sets */
   map = mmap(NULL, CONTROL_MAPPING, PROT_READ | PROT_WRITE,
              MAP_PRIVATE | MAP_ANON, -1, 0);
   if (map == MAP_FAILED)
      _exit(CHILD_MMAP_BOUND);
   munmap(map, CONTROL_MAPPING);
   if (!os_get_available_system_memory(&value))
      _exit(CHILD_NO_QUERY);
   _exit(write(fd, &value, sizeof(value)) == sizeof(value) ? CHILD_OK : CHILD_NO_WRITE);
}

/* The child's exit status, or -1 when it could not be run; the figure when 0. */
static int
figure_under_data_limit(uint64_t *figure)
{
   int fds[2];
   pid_t pid;
   int status;

   if (pipe(fds) != 0)
      return -1;
   pid = fork();
   if (pid < 0)
      return -1;
   if (pid == 0) {
      close(fds[0]);
      child(fds[1]);
   }
   close(fds[1]);
   if (read(fds[0], figure, sizeof(*figure)) != sizeof(*figure))
      *figure = 0;
   close(fds[0]);
   waitpid(pid, &status, 0);
   return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
#endif

int
main(void)
{
#if DETECT_OS_FREEBSD
   uint64_t figure = 0;
   int status = figure_under_data_limit(&figure);

   if (status == CHILD_SKIP) {
      printf("skip - the hard data limit is below %llu MiB: the test cannot set its limit\n",
             (unsigned long long)(SMALL_DATA_LIMIT >> 20));
      return CHILD_SKIP;
   }
   if (status == CHILD_MMAP_BOUND) {
      printf("not ok - RLIMIT_DATA is enforced against mmap on this kernel: the premise of the change is false\n");
      return 1;
   }
   if (status != CHILD_OK) {
      printf("not ok - the child failed with status %d (2: the query, 3: the pipe, 5: the limit)\n", status);
      return 1;
   }
   if (figure <= SMALL_DATA_LIMIT) {
      printf("not ok - the available memory follows RLIMIT_DATA: %llu MiB under a limit of %llu MiB\n",
             (unsigned long long)(figure >> 20), (unsigned long long)(SMALL_DATA_LIMIT >> 20));
      return 1;
   }
   printf("ok - the available memory (%llu MiB) does not follow RLIMIT_DATA, and a %llu MiB mapping beyond it succeeds\n",
          (unsigned long long)(figure >> 20), (unsigned long long)(CONTROL_MAPPING >> 20));
#else
   printf("skip - nothing to check on this system\n");
   return 77;
#endif
   return 0;
}
