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
 *   PTX_CBUF_PRINTF   the 64-bit address of the printf buffer, set by a launch
 *                     of a kernel that calls vprintf (see Device printf below)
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

#ifndef PTX_LAUNCH_H
#define PTX_LAUNCH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PTX_CBUF_INDEX 0
#define PTX_CBUF_NCTAID 0x00
#define PTX_CBUF_NTID 0x0c
#define PTX_CBUF_PARAMS 0x20
#define PTX_CBUF_MAX_PARAM_BYTES 32764

/*
 * Device printf: the contract between a kernel that calls vprintf and the
 * launch that prints what it wrote (version PTX_PRINTF_VERSION).
 *
 * The launch of a kernel whose image carries a printf table (NVPTXIMG 3, see
 * nvptx-compile(1)) allocates a buffer of device memory, writes its header,
 * and puts the 64-bit address of the buffer in constant buffer 0 at
 * PTX_CBUF_PRINTF (two 32-bit words, low word first).  A launch that cannot
 * do this must refuse the image: a kernel that prints must print, so it is
 * never run with the buffer left out.  After the launch has finished (the
 * synchronize) the host reads the buffer, prints every record and clears
 * write_offset and dropped.
 *
 * The buffer, all values little endian:
 *
 *   PTX_PRINTF_OFF_VERSION   u32 PTX_PRINTF_VERSION, written by the launch
 *   PTX_PRINTF_OFF_CAPACITY  u32 the bytes of the records area, set by the
 *                            launch (a multiple of PTX_PRINTF_RECORD_ALIGN,
 *                            at most PTX_PRINTF_MAX_CAPACITY)
 *   PTX_PRINTF_OFF_WRITE     u32 the bytes of records the kernels reserved,
 *                            advanced atomically, and only while it is below
 *                            the capacity: it passes the capacity by the
 *                            records in flight at most, so it cannot wrap
 *                            while the capacity is at most
 *                            PTX_PRINTF_MAX_CAPACITY (the launch clamps it)
 *   PTX_PRINTF_OFF_DROPPED   u32 the count of records that did not fit
 *   PTX_PRINTF_RECORDS       the records, one after the other
 *
 * A record is PTX_PRINTF_RECORD_HEADER bytes (u32 size, u32 table index of
 * the format) followed by one PTX_PRINTF_SLOT_BYTES slot per conversion of
 * the format, in the order of the format.  size counts the whole record.  A
 * slot holds the bits of the argument zero-extended to 64 bits: an integer,
 * a pointer, or a double.  The slot of an "%s" holds the table index of the
 * string.  A record whose reserved range ends past the capacity is not
 * written and counts in dropped; no record after it fits either, because
 * write_offset only grows.  A kernel that finds write_offset at or past the
 * capacity counts the record in dropped and does not reserve.  The host reads
 * records from PTX_PRINTF_RECORDS up to min(write_offset, capacity).
 *
 * The table: the format strings and the "%s" strings of the kernel, written
 * into the image by the compiler: a u32 count, then for each entry a u32
 * length and that many bytes (no terminator).
 */
#define PTX_PRINTF_VERSION 1
#define PTX_CBUF_PRINTF 0x18
#define PTX_PRINTF_OFF_VERSION 0
#define PTX_PRINTF_OFF_CAPACITY 4
#define PTX_PRINTF_OFF_WRITE 8
#define PTX_PRINTF_OFF_DROPPED 12
#define PTX_PRINTF_RECORDS 16
#define PTX_PRINTF_RECORD_HEADER 8
#define PTX_PRINTF_OFF_FORMAT_ID 4 /* in a record, after its size */
#define PTX_PRINTF_TABLE_WORD 4    /* the count and the lengths of the table */
#define PTX_PRINTF_MAX_CAPACITY 0x80000000u
#define PTX_PRINTF_SLOT_BYTES 8
#define PTX_PRINTF_RECORD_ALIGN 8
#define PTX_PRINTF_MAX_ARGS 32
#define PTX_PRINTF_MAX_FORMAT_BYTES 1024
#define PTX_PRINTF_MAX_ENTRIES 4096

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
