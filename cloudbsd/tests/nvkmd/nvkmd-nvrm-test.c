/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * Unit tests of the nvkmd "nvrm" backend against libnvrm's fake backend (a
 * software GPU with a GPFIFO engine that runs semaphore methods and pitch
 * copies).  The test builds the backend's own objects (pdev, dev, mem, va,
 * ctx, sync) and drives every operation, and every error path of every
 * operation: bad arguments, each libnvrm call failing (libnvrm's fault
 * injection), a dead channel, a sync that fails.  After the last test the
 * fake must hold no client, object, reservation or mapping.
 *
 * Run by "make test" (meson test nvkmd_nvrm).  Exit status: the number of
 * failed checks.
 */

#include "nvkmd_test.h"

static struct nvkmd_nvrm_enum *nvenum;

/* ---- main ---------------------------------------------------------------- */

int
main(void)
{
	setenv("NVRM_BACKEND", "fake", 1);
	setenv("NVRM_FAKE_PROFILE", "discrete", 1);
	setvbuf(stdout, NULL, _IOLBF, 0);

	init_runtime_objects();
	CHECK_VK(nvkmd_nvrm_enum_open(NULL, 0, &nvenum), VK_SUCCESS);
	if (nvenum == NULL) {
		printf("nvkmd_nvrm_test: no fake GPU\n");
		return 1;
	}
	CHECK_EQ(nvkmd_nvrm_enum_count(nvenum), 1);
	CHECK_VK(nvkmd_nvrm_enum_create_pdev(nvenum, 0, NULL, 0, &pdev),
	    VK_SUCCESS);
	CHECK_VK(nvkmd_nvrm_enum_create_pdev(nvenum, 7, NULL, 0, &pdev),
	    VK_ERROR_INCOMPATIBLE_DRIVER);
	CHECK_VK(nvkmd_nvrm_enum_create_pdev(nvenum, 0, NULL, 0, &pdev),
	    VK_SUCCESS);
	CHECK_VK(nvkmd_pdev_create_dev(pdev, NULL, &dev), VK_SUCCESS);

	run_pdev();
	run_sync();
	run_mem();
	run_va();
	run_ctx();
	run_bar();
	run_decisions();
	run_ext_caps();

	/* nothing is left in the device */
	nvkmd_dev_destroy(dev);
	nvkmd_pdev_destroy(pdev);
	nvkmd_nvrm_enum_unref(nvenum);
	fake_mem_stats st = stats();
	CHECK_EQ(st.clients, 0);
	CHECK_EQ(st.objects, 0);
	CHECK_EQ(st.reservations, 0);
	CHECK_EQ(st.gpu_maps, 0);

	printf("nvkmd_nvrm_test: %d checks, %d failed\n", checks, failed);
	return failed != 0 ? 1 : 0;
}
