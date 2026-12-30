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
 *   nvk_queue_families_test ICD-LIBRARY [PROFILE]     the test (starts itself for each case)
 *   nvk_queue_families_test ICD-LIBRARY count         print the number of families
 */

#include <dlfcn.h>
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

/* The number of queue families of the first device; -1 when no device could be made. */
static int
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

   if (!lib) {
      fprintf(stderr, "dlopen: %s\n", dlerror());
      return -1;
   }
   get_proc = (get_proc_fn)dlsym(lib, "vk_icdGetInstanceProcAddr");
   if (!get_proc)
      return -1;
   create = (PFN_vkCreateInstance)get_proc(NULL, "vkCreateInstance");
   VkResult res = create ? create(&info, NULL, &instance) : VK_ERROR_INITIALIZATION_FAILED;

   if (res != VK_SUCCESS) {
      fprintf(stderr, "vkCreateInstance: %d\n", (int)res);
      return -1;
   }
   enumerate = (PFN_vkEnumeratePhysicalDevices)get_proc(instance, "vkEnumeratePhysicalDevices");
   families = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)get_proc(
      instance, "vkGetPhysicalDeviceQueueFamilyProperties");
   res = enumerate ? enumerate(instance, &ndev, devices) : VK_ERROR_INITIALIZATION_FAILED;
   if (!families || res < 0 || ndev == 0) {
      fprintf(stderr, "vkEnumeratePhysicalDevices: %d, %u devices\n", (int)res, ndev);
      return -1;
   }
   families(devices[0], &nfam, props);
   return (int)nfam;
}

/* The count the driver gives in a child with that value of the option (NULL: unset). */
static int
family_count_with(const char *self, const char *icd, const char *profile, const char *value)
{
   int fds[2], status, n = -1;
   pid_t pid;
   FILE *in;

   if (pipe(fds) != 0)
      return -1;
   pid = fork();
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
      execl(self, self, icd, "count", (char *)NULL);
      _exit(127);
   }
   close(fds[1]);
   in = fdopen(fds[0], "r");
   if (in && fscanf(in, "%d", &n) != 1)
      n = -1;
   if (in)
      fclose(in);
   waitpid(pid, &status, 0);
   return n;
}

int
main(int argc, char **argv)
{
   static const struct { const char *value; int want; } rows[] = {
      { NULL, 2 }, { "1", 1 }, { "true", 1 }, { "yes", 1 }, { "0", 2 }, { "false", 2 },
      { "maybe", 2 }, { "2", 2 }, { "", 2 },
   };
   const char *profile = argc > 2 ? argv[2] : DEFAULT_PROFILE;
   int failed = 0;

   if (argc < 2)
      return 2;
   if (argc == 2 && !getenv("NVK_TEST_FAKE_LIBNVRM")) {
      /* the made-up profiles are in a test build of libnvrm only (-Dnvrm-fake-lib-dir) */
      printf("skipped: no libnvrm with the made-up fake profiles\n");
      return EXIT_SKIP;
   }
   if (argc > 2 && !strcmp(argv[2], "count")) {
      printf("%d\n", count_families(argv[1]));
      return 0;
   }
   for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
      int got = family_count_with(argv[0], argv[1], profile, rows[i].value);

      if (got != rows[i].want) {
         printf("not ok - %s=%s: %d queue families, want %d\n", OPTION, rows[i].value ? rows[i].value : "(unset)",
                got, rows[i].want);
         failed++;
      } else {
         printf("ok - %s=%s: %d queue families\n", OPTION, rows[i].value ? rows[i].value : "(unset)", got);
      }
   }
   return failed != 0;
}
