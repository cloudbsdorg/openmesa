/*
 * Copyright (c) 2026 REVYTECH, Inc.
 * SPDX-License-Identifier: MIT
 */

/*
 * middle/ptx_nir_facts.h: what the NIR builder of libnvptx (CloudBSD fork)
 * knows about values while it builds, and the device printf that needs it.
 *
 * A fact is a value that the builder can compute at build time: the address
 * of an object, a constant, a sum of those.  A register keeps the value of
 * its last write when that value is a fact, and a store to the local memory
 * at a known address keeps the value it stored, so that a pointer spilled to
 * the stack and loaded back is still a fact.
 *
 * A fact holds along a straight line of code and nowhere else.  A label is a
 * join where another path may arrive with other values, and a guarded
 * instruction may or may not have run: both forget every fact
 * (ptx_nir_facts_forget).  A store to the local memory at an address that is
 * not a fact forgets the values stored (it may have overwritten any of
 * them).  What is not a fact is unknown, and a use that needs a fact
 * (the format of a vprintf) is refused without it, never guessed.
 */

#ifndef PTX_NIR_FACTS_H
#define PTX_NIR_FACTS_H

#include "ptx_nir_private.h"

/*
 * The most values the builder keeps for the local memory.  A fact only has
 * to live from the stores that set up a call to the call; past the limit the
 * builder forgets them all (it stays sound: a use that needs one is refused).
 */
#define PTX_NIR_MAX_FACTS 256u

/* The value of an operand: an integer, the address of an object, or a fact. */
bool
ptx_nir_known_value(struct ptx_nir_ctx *ctx, const struct ptx_operand *op,
                    uint64_t *value);

/* The register is now known to hold the value. */
void
ptx_nir_set_reg_known(struct ptx_nir_ctx *ctx, const char *name,
                      uint64_t value);

/* Forget every fact: the registers of the function and the local memory. */
void
ptx_nir_facts_forget(struct ptx_nir_ctx *ctx);

/*
 * The absolute address in the local memory that an address operand names
 * (its base is the address of a .local or .param object, or a register that
 * holds a local address, plus its offset), when it is a fact.
 */
bool
ptx_nir_known_local_address(struct ptx_nir_ctx *ctx,
                            const struct ptx_operand *addr_op, uint64_t *addr);

/* Forget the values stored in the bytes [addr, addr + bytes) of the local memory. */
void
ptx_nir_facts_forget_range(struct ptx_nir_ctx *ctx, uint64_t addr, unsigned bytes);

/* A store of bytes to the local memory: remember the value, or forget. */
void
ptx_nir_facts_store(struct ptx_nir_ctx *ctx, const struct ptx_operand *addr_op,
                    unsigned bytes, const struct ptx_operand *value_op);

/* The value stored at a local address with this width, and its space. */
bool
ptx_nir_facts_value_at(struct ptx_nir_ctx *ctx, uint64_t addr, unsigned bytes,
                       uint64_t *value, enum ptx_nir_space *space);

/* A load: the register is a fact when the local address holds one. */
void
ptx_nir_facts_load(struct ptx_nir_ctx *ctx, const struct ptx_operand *addr_op,
                   unsigned bytes, const char *dst);

/* The space of the value stored at an address based on a variable or object. */
enum ptx_nir_space
ptx_nir_spill_lookup(struct ptx_nir_ctx *ctx, const void *base, uint64_t offset,
                     unsigned bytes);

/*
 * vprintf(format, args): the append of a record to the printf buffer of the
 * launch (ptx_launch.h).  False, with the reason in the diagnostic, when the
 * call cannot be lowered.
 */
bool
ptx_nir_lower_vprintf(struct ptx_nir_ctx *ctx, const struct ptx_insn *insn,
                      const struct ptx_nir_call *call);

/* Is the name one that the builder lowers itself, with no body to inline? */
bool
ptx_nir_is_builtin_call(const char *name);

/* The printf table of the kernel into the output of the build. */
void
ptx_nir_printf_report(struct ptx_nir_ctx *ctx);

/* The kind and the room of each conversion of a printf format. */
enum ptx_printf_kind {
   PTX_PRINTF_INT,    /* a 32-bit integer or a char, promoted */
   PTX_PRINTF_LONG,   /* a 64-bit integer (l, ll, z, j, t) */
   PTX_PRINTF_DOUBLE, /* a float, promoted to double */
   PTX_PRINTF_POINTER,/* %p */
   PTX_PRINTF_STRING, /* %s: a pointer to a string */
};

struct ptx_printf_conv {
   enum ptx_printf_kind kind;
   unsigned size;   /* bytes in the argument struct */
   unsigned offset; /* from the start of the struct, each at its alignment */
};

/*
 * Parse a printf format: the conversions in order, at most max of them.
 * False, with a message in err, for a format the builder does not lower.
 */
bool
ptx_printf_parse(const char *format, struct ptx_printf_conv *out, unsigned max,
                 unsigned *count, char *err, unsigned err_size);

#endif
