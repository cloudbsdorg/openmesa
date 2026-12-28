/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * card_standin.c: a stand-in for libcuda that computes nothing.
 *
 * It answers every call the card runner makes: the device, the context, the module and the function exist, memory is
 * ordinary host memory and the copies work, and the launch is accepted and does nothing.  The runner then says that the
 * programs ran, and card_compare.py has to say that they did not: the output is still what the runner poisoned it with.
 * That is the test of the test: a runner and a comparison that pass against this library are broken.
 */

#include "card_standin.h"

#include <stdlib.h>
#include <string.h>

#define STANDIN_SUCCESS 0
#define STANDIN_MODULE ((CUhandle)0x1000)
#define STANDIN_FUNCTION ((CUhandle)0x2000)

CUresult
cuInit(unsigned flags)
{
   (void)flags;
   return STANDIN_SUCCESS;
}

CUresult
cuDeviceGet(int *dev, int ordinal)
{
   *dev = ordinal;
   return STANDIN_SUCCESS;
}

CUresult
cuCtxCreate(CUhandle *ctx, unsigned flags, int dev)
{
   (void)flags;
   (void)dev;
   *ctx = STANDIN_MODULE;
   return STANDIN_SUCCESS;
}

CUresult
cuModuleLoadData(CUhandle *module, const void *image)
{
   (void)image;
   *module = STANDIN_MODULE;
   return STANDIN_SUCCESS;
}

CUresult
cuModuleUnload(CUhandle module)
{
   (void)module;
   return STANDIN_SUCCESS;
}

CUresult
cuModuleGetFunction(CUhandle *fn, CUhandle module, const char *name)
{
   (void)module;
   (void)name;
   *fn = STANDIN_FUNCTION;
   return STANDIN_SUCCESS;
}

CUresult
cuMemAlloc(CUdeviceptr *ptr, size_t bytes)
{
   *ptr = (CUdeviceptr)(uintptr_t)calloc(1, bytes ? bytes : 1);
   return *ptr ? STANDIN_SUCCESS : 2;
}

CUresult
cuMemFree(CUdeviceptr ptr)
{
   free((void *)(uintptr_t)ptr);
   return STANDIN_SUCCESS;
}

CUresult
cuMemcpyHtoD(CUdeviceptr dst, const void *src, size_t bytes)
{
   memcpy((void *)(uintptr_t)dst, src, bytes);
   return STANDIN_SUCCESS;
}

CUresult
cuMemcpyDtoH(void *dst, CUdeviceptr src, size_t bytes)
{
   memcpy(dst, (const void *)(uintptr_t)src, bytes);
   return STANDIN_SUCCESS;
}

/*
 * The launch of the driver takes eleven arguments; the stand-in reads none of the last three (the stream, the parameters
 * and the extra), and a function that names fewer arguments than its caller passes ignores the rest on the ABIs of this
 * tree, so it names the first eight only.
 */
CUresult
cuLaunchKernel(CUhandle fn, unsigned gx, unsigned gy, unsigned gz, unsigned bx, unsigned by, unsigned bz, unsigned shared)
{
   (void)fn;
   (void)gx;
   (void)gy;
   (void)gz;
   (void)bx;
   (void)by;
   (void)bz;
   (void)shared;
   return STANDIN_SUCCESS; /* nothing is computed */
}

CUresult
cuCtxSynchronize(void)
{
   return STANDIN_SUCCESS;
}

CUresult
cuGetErrorName(CUresult error, const char **name)
{
   *name = error ? "STANDIN_ERROR" : "CUDA_SUCCESS";
   return STANDIN_SUCCESS;
}
