/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * The queue families of a device on the whole driver: libvulkan_nvk_nvrm.so
 * is loaded as an ICD (no loader), a physical device is made on the fake
 * backend of libnvrm and its queue families are counted.  Without
 * NVK_NVRM_NO_TRANSFER_QUEUE the graphics and compute family and the family
 * of the copy engine are there (2); with it only the first (1); a value that
 * is not a yes is not taken for one.  The option itself is checked row by row
 * in nvkmd_nvrm_options_test.c; this test checks that the driver uses it.
 *
 * It checks which families are there and not only how many: with the option the family of graphics and compute is the one that is
 * left, and without it the other is a family of transfer alone (the copy engine).
 *
 *   nvk_queue_families_test ICD-LIBRARY [PROFILE]     the test (starts itself for each case)
 *   nvk_queue_families_test ICD-LIBRARY count         print the number of families and the flags of each, in hexadecimal
 *
 * The test is skipped (status 77) unless NVK_TEST_FAKE_LIBNVRM is 1: meson sets it to 1 when the fake libnvrm is given and to 0 when not.
 * It starts itself with the path NVK_TEST_SELF (meson gives it) or argv[0] when that has a directory, and never looks a bare name up in the PATH.
 */

#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <vulkan/vulkan.h>

#define OPTION "NVK_NVRM_NO_TRANSFER_QUEUE"
#define EXIT_SKIP 77 /* the status meson reads as a skipped test */
/* a profile of the fixtures of tests/libnvrm with a copy engine and a complete device */
#define DEFAULT_PROFILE "discrete"
#define MAX_DEVICES 4
#define MAX_FAMILIES 8

typedef PFN_vkVoidFunction (*get_proc_fn)(VkInstance, const char *);

/* The families of the first device: their number, and their flags; -1 when no device could be made. */
struct families {
   int n;
   VkQueueFlags flags[MAX_FAMILIES];
};

static struct families
count_families(const char *icd)
{
   void *lib = dlopen(icd, RTLD_NOW | RTLD_LOCAL);
   get_proc_fn get_proc;
   PFN_vkCreateInstance create;
   PFN_vkEnumeratePhysicalDevices enumerate;
   PFN_vkGetPhysicalDeviceQueueFamilyProperties families;
   VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
   VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
   VkInstance instance;
   VkPhysicalDevice devices[MAX_DEVICES];
   VkQueueFamilyProperties props[MAX_FAMILIES];
   uint32_t ndev = MAX_DEVICES, nfam = MAX_FAMILIES;
   struct families none = { .n = -1 }, found = { 0 };

   if (!lib) {
      fprintf(stderr, "dlopen: %s\n", dlerror());
      return none;
   }
   get_proc = (get_proc_fn)dlsym(lib, "vk_icdGetInstanceProcAddr");
   if (!get_proc)
      return none;
   create = (PFN_vkCreateInstance)get_proc(NULL, "vkCreateInstance");
   VkResult res = create ? create(&info, NULL, &instance) : VK_ERROR_INITIALIZATION_FAILED;

   if (res != VK_SUCCESS) {
      fprintf(stderr, "vkCreateInstance: %d\n", (int)res);
      return none;
   }
   enumerate = (PFN_vkEnumeratePhysicalDevices)get_proc(instance, "vkEnumeratePhysicalDevices");
   families = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)get_proc(
      instance, "vkGetPhysicalDeviceQueueFamilyProperties");
   res = enumerate ? enumerate(instance, &ndev, devices) : VK_ERROR_INITIALIZATION_FAILED;
   if (!families || res < 0 || ndev == 0) {
      fprintf(stderr, "vkEnumeratePhysicalDevices: %d, %u devices\n", (int)res, ndev);
      return none;
   }
   families(devices[0], &nfam, props);
   found.n = (int)nfam;
   for (uint32_t i = 0; i < nfam; i++)
      found.flags[i] = props[i].queueFlags;
   return found;
}

/*
 * The families the driver gives in a child with that value of the option (NULL: unset).  n is -1 when the child could not be run, did
 * not end with status 0 or did not print what it should.
 */
static struct families
families_with(const char *self, const char *icd, const char *profile, const char *value)
{
   struct families got = { .n = -1 };
   int fds[2], status = 0;
   pid_t pid;
   FILE *in;

   if (pipe(fds) != 0)
      return got;
   pid = fork();
   if (pid < 0) {
      close(fds[0]);
      close(fds[1]);
      return got;
   }
   if (pid == 0) {
      dup2(fds[1], STDOUT_FILENO);
      close(fds[0]);
      setenv("NVRM_BACKEND", "fake", 1);
      setenv("NVRM_FAKE_PROFILE", profile, 1);
      setenv("NVK_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 1);
      if (value)
         setenv(OPTION, value, 1);
      else
         unsetenv(OPTION);
      /* the path of this very program, never a lookup in the PATH by a bare name */
      execv(self, (char *const[]){ (char *)self, (char *)icd, (char *)"count", NULL });
      _exit(127);
   }
   close(fds[1]);
   in = fdopen(fds[0], "r");
   if (in) {
      int n = -1;

      if (fscanf(in, "%d", &n) == 1 && n >= 0 && n <= MAX_FAMILIES) {
         got.n = n;
         for (int i = 0; i < n; i++) {
            unsigned flags;

            if (fscanf(in, "%x", &flags) != 1)
               got.n = -1;
            else
               got.flags[i] = flags;
         }
      }
      fclose(in);
   } else {
      close(fds[0]);
   }
   if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
      got.n = -1;
   return got;
}

/* The families the option leaves: the one of graphics and compute, and (without it) the copy engine alone. */
static bool
families_are_right(const struct families *f, int want)
{
   const VkQueueFlags gc = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
   int graphics = 0, copy_only = 0;

   for (int i = 0; i < f->n; i++) {
      graphics += (f->flags[i] & gc) == gc;
      copy_only += (f->flags[i] & ~VK_QUEUE_SPARSE_BINDING_BIT) == VK_QUEUE_TRANSFER_BIT; /* the copy engine: transfer, and sparse binding that the driver gives it, nothing else */
   }
   return f->n == want && graphics == 1 && copy_only == want - 1;
}

int
main(int argc, char **argv)
{
   static const struct { const char *value; int want; } rows[] = {
      { NULL, 2 }, { "1", 1 }, { "true", 1 }, { "yes", 1 }, { "0", 2 }, { "false", 2 },
      { "maybe", 2 }, { "2", 2 }, { "", 2 },
   };
   const char *profile = argc > 2 ? argv[2] : DEFAULT_PROFILE;
   /* the program starts itself by an absolute path: meson gives it, or argv[0] has a directory; a bare name would be looked up in the PATH */
   const char *self = getenv("NVK_TEST_SELF") ? getenv("NVK_TEST_SELF") : argc > 0 ? argv[0] : "";
   int failed = 0;

   if (argc < 2)
      return 2;
   if (argc > 2 && !strcmp(argv[2], "count")) {
      struct families f = count_families(argv[1]);

      printf("%d", f.n);
      for (int i = 0; i < f.n; i++)
         printf(" %x", (unsigned)f.flags[i]);
      printf("\n");
      return f.n < 0;
   }
   if (!getenv("NVK_TEST_FAKE_LIBNVRM") || strcmp(getenv("NVK_TEST_FAKE_LIBNVRM"), "1")) {
      /* the made-up profiles are in a test build of libnvrm only (-Dnvrm-fake-lib-dir) */
      printf("skipped: no libnvrm with the made-up fake profiles\n");
      return EXIT_SKIP;
   }
   if (!strchr(self, '/')) {
      printf("not ok - the test does not know where it is: give NVK_TEST_SELF the path of the program\n");
      return 1;
   }
   for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      struct families got = families_with(self, argv[1], profile, rows[i].value);
      const char *name = rows[i].value ? rows[i].value : "(unset)";

      if (!families_are_right(&got, rows[i].want)) {
         printf("not ok - %s=%s: %d queue families, want %d with one of graphics and compute and the rest transfer only; flags:",
                OPTION, name, got.n, rows[i].want);
         for (int f = 0; f < got.n; f++)
            printf(" %x", (unsigned)got.flags[f]);
         printf("\n");
         failed++;
      } else {
         printf("ok - %s=%s: %d queue families, the family of graphics and compute is there\n", OPTION, name, got.n);
      }
   }
   return failed != 0;
}
