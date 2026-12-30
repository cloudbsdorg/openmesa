/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_launch.h: the contract between the code nvptx-compile makes and the
 * launch that runs it (CloudBSD fork, Track #2426).  Whoever fills the
 * constant buffer of a launch (libnvrm, libcuda, a test) includes this one
 * header: it holds the layout of constant buffer 0 and the layout of the
 * .param list, and it needs nothing but <stdint.h>.
 *
 * Constant buffer 0 of a launch:
 *
 *   PTX_CBUF_NCTAID   %nctaid.x, .y and .z, three 32-bit values
 *   PTX_CBUF_NTID     %ntid.x, .y and .z, three 32-bit values; read only by
 *                     a kernel that does not name its block with .reqntid
 *   PTX_CBUF_MODDATA  the device address of the module data region, one
 *                     64-bit value (below); zero when the module has none
 *   PTX_CBUF_PARAMS   the parameters of the kernel, laid out by
 *                     ptx_param_layout (each at its alignment, from offset
 *                     zero)
 *
 * The buffer holds PTX_CBUF_PARAMS plus the bytes of the parameters, up to
 * PTX_CBUF_MAX_PARAM_BYTES of them.
 *
 * Shared memory of a launch: the shared memory of a block is the static
 * shared memory the compiler reports (shared_bytes) followed by the dynamic
 * shared memory the launch asks for.  A kernel that declares an
 * "extern .shared" array finds it at offset shared_bytes: the compiler has
 * already padded shared_bytes up to the alignment of that array, so a launch
 * only adds its dynamic bytes (libcuda: static plus dynamic, see
 * cuda_compiler.c) and needs no other field.
 */

/*
 * Programmatic dependent launch (griddepcontrol, sm_90): the compiler builds
 * griddepcontrol.launch_dependents and griddepcontrol.wait to nothing.  That is
 * right when no grid starts before the grids it depends on have completed and
 * their memory is visible: .launch_dependents is a hint the ISA does not
 * guarantee, and .wait has nothing to wait for.  The CUDA library holds that
 * contract today: every launch is synchronous, it waits for the queue to
 * finish before it returns (lib/libcuda/cuda_nvrm_launch.c, "Synchronous: wait
 * for the queue"), so a launch never overlaps its predecessor, and
 * cuLaunchKernelEx takes CU_LAUNCH_ATTRIBUTE_PROGRAMMATIC_STREAM_SERIALIZATION
 * only as advice that changes nothing (lib/libcuda/cuda_launch_ex.c, rule
 * RULE_IGNORE; the test is tests/libcuda/kernel_launch_test.c, which launches
 * with the attribute and expects CUDA_SUCCESS).  The attribute that signals
 * an event (CU_LAUNCH_ATTRIBUTE_PROGRAMMATIC_EVENT) is refused by name.  A
 * launch path that ever overlaps grids must refuse a module with
 * griddepcontrol first, or NAK must emit the hardware wait (ACQBULK and
 * PREEXIT are not modelled there yet).
 */

#ifndef PTX_LAUNCH_H
#define PTX_LAUNCH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PTX_CBUF_INDEX 0
#define PTX_CBUF_NCTAID 0x00
#define PTX_CBUF_NTID 0x0c
#define PTX_CBUF_MODDATA 0x18
#define PTX_CBUF_PARAMS 0x20
#define PTX_CBUF_MAX_PARAM_BYTES 32764

/*
 * Constant buffer PTX_CBUF_CONST_INDEX of a launch holds the constant data of
 * the module: the values of its initialized .const and .global objects, at
 * the offsets the objects were given.  The compiler reports the bytes
 * (nvptx-compile: const_bytes, and NVPTXIMG 2); the launch binds them as the
 * constant buffer.  A launch that does not bind them runs a kernel whose
 * tables read as whatever the buffer holds, so a launch must refuse an image
 * that carries constant data when it cannot bind it.  The buffer is at most
 * PTX_CBUF_CONST_MAX_BYTES, the reach of the 16-bit offset of a constant
 * buffer read.
 */
#define PTX_CBUF_CONST_INDEX 1
#define PTX_CBUF_CONST_MAX_BYTES 65536

/*
 * The module data region: the .global objects of a module (with or without
 * values) live in one block of device memory, which cannot be a constant
 * buffer because a kernel may write it.  The compiler lays the objects out
 * from offset zero (nvptx-compile: the "module" and "var" lines of
 * NVPTXIMG 2); the launch allocates the region, fills the values, and writes
 * its device address as the 64-bit value at PTX_CBUF_MODDATA of constant
 * buffer 0 of every launch.  An object is at that address plus its offset.
 * A launch that does not place the region must refuse an image that has one:
 * the kernels would read and write through a null base.
 *
 * The region lives as long as the module: it is allocated and filled once,
 * when the module is loaded (libcuda: cuModuleLoadData), and the address is
 * written at every launch, so a value one launch wrote is what the next one
 * reads, until the module is unloaded.  The values travel in the image: the
 * objects that carry values take at most PTX_MODDATA_MAX_INIT_BYTES in all
 * (an object of zeros costs nothing in the image, however large).
 */
#define PTX_MODDATA_MAX_INIT_BYTES (1u << 20)
#define PTX_MODDATA_MAX_BYTES (1u << 30)
#define PTX_MODDATA_MAX_VARS 65536
#define PTX_MODDATA_MAX_ALIGN 4096
#define PTX_MODDATA_NAME_MAX 255

struct ptx_decl;

/* Where one parameter of a kernel lives in the parameter bytes. */
struct ptx_param_slot {
   uint64_t offset; /* from the first parameter byte, not from the buffer */
   uint64_t size;
   unsigned align;
};

/*
 * The size and the alignment of one declaration of a module: an array holds
 * its count of elements (a scalar holds one) and aligns to the larger of its
 * .align and the size of its element.  False, with the reason in why, for a
 * declaration that has no size here: a type without bytes (.pred), an array
 * whose size is set at launch, a type the PTX has no width for.
 *
 * This is the one source of every size in the compiler: the room of an
 * object in shared and local memory and the room of a parameter.
 */
int
ptx_decl_geometry(const struct ptx_decl *decl, uint64_t *size,
                  unsigned *align, const char **why);

/*
 * The layout of the .param list of a kernel: each parameter at its
 * alignment, in order, from offset zero; total is the bytes the parameters
 * take.  slots holds n entries.  Returns 1; on failure returns 0 and names
 * the parameter in err (err may be NULL).
 *
 * The NIR builder (middle/) lays the parameters out with this function and
 * nvptx-compile reports them with it, so they cannot differ; the test
 * nvptx_nir ties the two together on mixed alignments.
 */
int
ptx_param_layout(const struct ptx_decl *params, unsigned n,
                 struct ptx_param_slot *slots, uint64_t *total, char *err,
                 unsigned err_size);

#ifdef __cplusplus
}
#endif

#endif
