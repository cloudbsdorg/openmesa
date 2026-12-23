/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * ptx_ops.h: the instruction forms a module uses (the dry run of
 * nvptx-compile).  ptx.h includes this file; the types of the module are
 * there.
 */

#ifndef PTX_OPS_H
#define PTX_OPS_H

#ifdef __cplusplus
extern "C" {
#endif

struct ptx_module;

/*
 * One instruction form a module uses: the opcode and the modifiers that
 * follow it, joined with a dot ("ld.global.b32").
 */
struct ptx_op_form {
   const char *name;   /* the opcode and its modifiers, joined with a dot */
   const char *opcode; /* the opcode alone ("ld") */
   unsigned count;     /* how many times the module uses the form */
   unsigned first_line; /* the line of the first use of the form */
};

/*
 * The instruction forms a module uses, each one once, in the order of the
 * first use.  This is what a dry run reports: the forms of a module, so
 * that the forms the compiler cannot lower are known without a build.
 */
struct ptx_op_list {
   struct ptx_op_form *forms;
   unsigned nforms;
};

/*
 * The instruction forms of a module.  Everything the list holds is
 * allocated under mem_ctx.  A module with no instruction has a list with
 * no form in it.
 */
struct ptx_op_list *
ptx_ops_collect(void *mem_ctx, const struct ptx_module *m);

#ifdef __cplusplus
}
#endif

#endif
