/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/* card_standin.h: the entry points of the driver that the card runner calls, as the stand-in answers them. */

#ifndef CARD_STANDIN_H
#define CARD_STANDIN_H

#include <stddef.h>
#include <stdint.h>

typedef int CUresult;
typedef uint64_t CUdeviceptr;
typedef void *CUhandle;

CUresult cuInit(unsigned flags);
CUresult cuDeviceGet(int *dev, int ordinal);
CUresult cuCtxCreate(CUhandle *ctx, unsigned flags, int dev);
CUresult cuModuleLoadData(CUhandle *module, const void *image);
CUresult cuModuleUnload(CUhandle module);
CUresult cuModuleGetFunction(CUhandle *fn, CUhandle module, const char *name);
CUresult cuMemAlloc(CUdeviceptr *ptr, size_t bytes);
CUresult cuMemFree(CUdeviceptr ptr);
CUresult cuMemcpyHtoD(CUdeviceptr dst, const void *src, size_t bytes);
CUresult cuMemcpyDtoH(void *dst, CUdeviceptr src, size_t bytes);
CUresult cuLaunchKernel(CUhandle fn, unsigned gx, unsigned gy, unsigned gz, unsigned bx, unsigned by, unsigned bz,
                        unsigned shared);
CUresult cuCtxSynchronize(void);
CUresult cuGetErrorName(CUresult error, const char **name);

#endif
