/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * nvkmd_test.h: what the files of the unit tests of the nvkmd nvrm backend share.
 *
 * CloudBSD private fork (FORK-NOTES.md).
 */

#ifndef NVKMD_NVRM_TEST_H
#define NVKMD_NVRM_TEST_H

#include "nvkmd/nvrm/nvkmd_nvrm_priv.h"

#include "util/os_time.h"

#include "vk_alloc.h"
#include "vk_device.h"
#include "vk_instance.h"
#include "vk_physical_device.h"
#include "vk_sync.h"

#include "c11/threads.h"

#include <sys/mman.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* libnvrm's test controls of the fake backend (lib/libnvrm/nvrm_fake.h and
 * nvrm_internal.h, not installed): the operations whose failure it injects,
 * the properties it makes unavailable, and the software GPU's access.
 * test_fake_ops() (mem.c) reads each operation back by the failure it injects. */
#include "nvrm_fake.h"
#include "nvrm_internal.h"

#define FAKE_OP_CLIENT_OPEN	NVRM_FAKE_OP_CLIENT_OPEN

#define FAKE_OP_VA_RESERVE	NVRM_FAKE_OP_VA_RESERVE

#define FAKE_OP_ALLOC		NVRM_FAKE_OP_ALLOC

#define FAKE_OP_MAP_GPU		NVRM_FAKE_OP_MAP_GPU

#define FAKE_OP_MAP_CPU		NVRM_FAKE_OP_MAP_CPU

#define FAKE_OP_UNMAP_GPU	NVRM_FAKE_OP_UNMAP_GPU

#define FAKE_OP_UNMAP_CPU	NVRM_FAKE_OP_UNMAP_CPU

#define FAKE_OP_OVERMAP_CPU	NVRM_FAKE_OP_OVERMAP_CPU

typedef nvrm_fake_mem_stats fake_mem_stats;

extern int checks, failed;

#define CHECK(c) do { \
	checks++; \
	if (!(c)) { \
		failed++; \
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
	} \
} while (0)

#define CHECK_EQ(a, b) do { \
	long long a_ = (long long)(a), b_ = (long long)(b); \
	checks++; \
	if (a_ != b_) { \
		failed++; \
		printf("FAIL %s:%d: %s == %s (%lld, %lld)\n", __FILE__, \
		    __LINE__, #a, #b, a_, b_); \
	} \
} while (0)

#define CHECK_VK(a, b) do { \
	VkResult va_ = (a), vb_ = (b); \
	checks++; \
	if (va_ != vb_) { \
		failed++; \
		printf("FAIL %s:%d: %s == %s (%d, %d)\n", __FILE__, __LINE__, \
		    #a, #b, (int)va_, (int)vb_); \
	} \
} while (0)

extern struct vk_device vkdev;

extern struct vk_object_base *DEVOBJ;

extern struct nvkmd_pdev *pdev;

extern struct nvkmd_dev *dev;

/* ---- helpers ------------------------------------------------------------ */

#define PAGE 4096ull

#define K64 (64ull * 1024)

extern const struct vk_sync_type fail_type;

void
init_runtime_objects(void);

nvrm_client *
cl(void);

fake_mem_stats
stats(void);

bool
same_live(const fake_mem_stats *a, const fake_mem_stats *b);

VkResult
alloc(uint64_t size, enum nvkmd_mem_flags flags, struct nvkmd_mem **m);

void *
cpu_map(struct nvkmd_mem *m);

int
gpu_read(uint64_t va, void *buf, size_t len);

bool
gpu_sees(uint64_t va, size_t len);

struct vk_sync *
make_sync(const struct vk_sync_type *type, enum vk_sync_flags t,
    uint64_t v);

int
signal_later(void *arg);

void
run_pdev(void);

void
run_sync(void);

void
run_mem(void);

void
run_va(void);

void
run_ctx(void);

void
run_bar(void);

void
run_decisions(void);

void
run_ext_caps(void);

#endif
