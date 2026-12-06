/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 *
 * CloudBSD private fork (see FORK-NOTES.md at the top of the tree).
 *
 * nvkmd "nvrm" backend: the chips NVK knows by chipset number.  One file per
 * chip family beside this one holds its row; chips.c lists the rows and finds
 * one.  The generic files of the backend name no chip: they ask this table.
 */
#ifndef NVKMD_NVRM_CHIPS_H
#define NVKMD_NVRM_CHIPS_H 1

#include <stdint.h>

/* What the backend must know about a chip beyond what libnvrm reports. */
enum nvkmd_nvrm_chip_flags {
   /* The GPU is part of an SoC: it shares system memory and has no PCI
    * address.
    */
   NVKMD_NVRM_CHIP_FLAG_SOC = 1u << 0,
};

struct nvkmd_nvrm_chip {
   /* Architecture plus implementation, the way the RM reports them
    * (GB206 = 0x1b0 + 0x6).
    */
   uint32_t chipset;
   uint32_t flags; /* enum nvkmd_nvrm_chip_flags */
   const char *name;
};

/* The rows, one per file beside this header; chips.c lists them. */
extern const struct nvkmd_nvrm_chip nvkmd_nvrm_chip_gb10;

/* The row of a chipset, or NULL for a chip with no row. */
const struct nvkmd_nvrm_chip *
nvkmd_nvrm_chip_find(uint32_t chipset);

#endif
