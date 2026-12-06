/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * cloudbsd/tests/nvkmd/decisions.c: the unit tests of the nvkmd nvrm
 * backend: the chip table (chips/) and the two host decisions (platform/):
 * is the GPU part of an SoC, and can the CPU use the BAR.  They run on
 * hand-made device descriptions, no fake backend needed.
 */

#include "nvkmd_test.h"

#include "nvkmd/nvrm/chips/chips.h"
#include "nvkmd/nvrm/platform/platform.h"

/* A chipset no row names (GB206). */
#define CHIPSET_NO_ROW 0x1b6

/* The value of a capability as libnvrm reports it. */
static void
cap_set(nvrm_device_info *info, enum nvkmd_nvrm_cap cap, uint64_t value)
{
	info->caps[cap].value = value;
	info->caps[cap].reason = NVRM_R_NONE;
}

/* A capability the OS layer does not report. */
static void
cap_unreported(nvrm_device_info *info, enum nvkmd_nvrm_cap cap)
{
	info->caps[cap].value = 0;
	info->caps[cap].reason = NVRM_R_OS_NOT_REPORTED;
}

static void
test_chip_table(void)
{
	const struct nvkmd_nvrm_chip *chip;

	chip = nvkmd_nvrm_chip_find(nvkmd_nvrm_chip_gb10.chipset);
	CHECK(chip == &nvkmd_nvrm_chip_gb10);
	CHECK(chip != NULL && (chip->flags & NVKMD_NVRM_CHIP_FLAG_SOC) != 0);
	CHECK(chip != NULL && chip->name != NULL && chip->name[0] != '\0');
	CHECK(nvkmd_nvrm_chip_find(CHIPSET_NO_ROW) == NULL);
	CHECK(nvkmd_nvrm_chip_find(0) == NULL);
}

/* The capability indexes of platform.h are libnvrm's. */
static void
test_cap_names(void)
{
	CHECK(strcmp(nvrm_cap_name(NVKMD_NVRM_CAP_SOC), "soc") == 0);
	CHECK(strcmp(nvrm_cap_name(NVKMD_NVRM_CAP_OS_DEVICE_WC_ACTIVE),
	    "os_device_wc_active") == 0);
}

static void
test_is_soc(void)
{
	nvrm_device_info info;

	memset(&info, 0, sizeof(info));

	/* the chip row is the positive signal, the RM flag may be missing */
	cap_unreported(&info, NVKMD_NVRM_CAP_SOC);
	CHECK(nvkmd_nvrm_platform_is_soc(nvkmd_nvrm_chip_gb10.chipset, &info));
	cap_set(&info, NVKMD_NVRM_CAP_SOC, 0);
	CHECK(nvkmd_nvrm_platform_is_soc(nvkmd_nvrm_chip_gb10.chipset, &info));

	/* a chip with no row is an SoC only when the RM says so */
	cap_set(&info, NVKMD_NVRM_CAP_SOC, 1);
	CHECK(nvkmd_nvrm_platform_is_soc(CHIPSET_NO_ROW, &info));
	cap_set(&info, NVKMD_NVRM_CAP_SOC, 0);
	CHECK(!nvkmd_nvrm_platform_is_soc(CHIPSET_NO_ROW, &info));
	cap_unreported(&info, NVKMD_NVRM_CAP_SOC);
	CHECK(!nvkmd_nvrm_platform_is_soc(CHIPSET_NO_ROW, &info));
}

/* Fail closed: the BAR is usable only when the capability is reported as 0. */
static void
test_host_bar(void)
{
	nvrm_device_info info;

	memset(&info, 0, sizeof(info));

	cap_unreported(&info, NVKMD_NVRM_CAP_OS_DEVICE_WC_ACTIVE);
	CHECK(!nvkmd_nvrm_platform_host_bar_visible(&info));
	cap_set(&info, NVKMD_NVRM_CAP_OS_DEVICE_WC_ACTIVE, 0);
	CHECK(nvkmd_nvrm_platform_host_bar_visible(&info));
	cap_set(&info, NVKMD_NVRM_CAP_OS_DEVICE_WC_ACTIVE, 1);
	CHECK(!nvkmd_nvrm_platform_host_bar_visible(&info));
	cap_set(&info, NVKMD_NVRM_CAP_OS_DEVICE_WC_ACTIVE, 2);
	CHECK(!nvkmd_nvrm_platform_host_bar_visible(&info));
}

void
run_decisions(void)
{
	test_chip_table();
	test_cap_names();
	test_is_soc();
	test_host_bar();
}
